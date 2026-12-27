#include "session/zenz_feedback_store.h"

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <istream>
#include <map>
#include <mutex>
#include <ostream>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/crc/crc32c.h"
#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/file_stream.h"
#include "base/file_util.h"
#include "base/strings/unicode.h"
#include "base/system_util.h"
#include "storage/encrypted_string_storage.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mozc {
namespace session {
namespace {

constexpr int kAcceptThreshold = 1;

// Count Unicode scalar values, not UTF-8 bytes or Roman keystrokes.
// Persisted feedback keys are UTF-8 validated by the store.
bool ExcludesAutomaticFeedback(absl::string_view key,
                               const ZenzFeedbackReusePolicy& policy) {
  if (!policy.minimum_key_length_enabled ||
      policy.minimum_key_length <= 1) {
    return false;
  }
  const size_t char_count = std::count_if(
      key.begin(), key.end(), [](unsigned char c) {
        return (c & 0xC0) != 0x80;
      });
  return char_count < policy.minimum_key_length;
}

// Stored records are full-sequence observations for one Zenz request/response
// pair.  Do not add segment-local or lexical-unit records here; those should be
// learned through Mozc history so phrase-boundary and dictionary semantics stay
// owned by the converter/history layers.
//
// Feedback is interpreted as a ranking signal.  Accepted feedback is a strong
// positive observation.  Rejected feedback is usually a weak or medium negative
// observation: Space after a visible Zenz result often means "show me the
// normal candidates now", not "never show this candidate again".
constexpr int kAcceptedFeedbackWeight = 1000;
constexpr int kSpaceRevertRejectWeight = 150;
constexpr int kPredictAfterZenzRejectWeight = 200;
constexpr int kExplicitConversionRejectWeight = 400;
constexpr int kLegacyRejectWeight = 400;
constexpr int kHardRejectWeight = 2000;

#if defined(_WIN32)

std::wstring Utf8ToWide(absl::string_view s) {
  if (s.empty()) {
    return std::wstring();
  }

  const int input_size = static_cast<int>(s.size());
  const int wide_size =
      ::MultiByteToWideChar(CP_UTF8, 0, s.data(), input_size, nullptr, 0);
  if (wide_size <= 0) {
    return L"<invalid utf8>";
  }

  std::wstring w(wide_size, L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), input_size, w.data(), wide_size);
  return w;
}

std::string WideToUtf8(const std::wstring& w) {
  if (w.empty()) {
    return "";
  }

  const int utf8_size = ::WideCharToMultiByte(
      CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr,
      nullptr);
  if (utf8_size <= 0) {
    return "";
  }

  std::string s(utf8_size, '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        s.data(), utf8_size, nullptr, nullptr);
  return s;
}

void StoreDebugOutputWide(const std::wstring& message) {
  std::wstring line = L"[zenz-feedback-store] ";
  line.append(message);
  line.push_back(L'\n');
  ::OutputDebugStringW(line.c_str());
}

void StoreDebugOutput(absl::string_view message) {
  StoreDebugOutputWide(Utf8ToWide(message));
}

std::wstring RedactedWidePathStats(const wchar_t* label,
                                   const std::wstring& path) {
  std::wstring output(label);
  output.append(L"_chars=");
  output.append(std::to_wstring(path.size()));
  return output;
}

bool EnsureDirectoryExists(const std::wstring& dir);
std::wstring GetUserProfileDir() {
  wchar_t buffer[MAX_PATH] = {};
  const DWORD n = ::GetEnvironmentVariableW(L"USERPROFILE", buffer, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) {
    return L"";
  }
  return std::wstring(buffer, n);
}

std::wstring GetLocalLowAppDataDir() {
  const std::wstring user_profile = GetUserProfileDir();
  if (user_profile.empty()) {
    return L"";
  }
  return user_profile + L"\\AppData\\LocalLow";
}

std::wstring GetFeedbackDirWide() {
  const std::wstring local_low = GetLocalLowAppDataDir();
  if (local_low.empty()) {
    StoreDebugOutputWide(L"LocalLow path unavailable");
    return L"";
  }

  // Mozlumi: the same folder as SystemUtil::GetUserProfileDirectory(), kept
  // separate from Mozc/Mozkey ("LocalLow\\Mozc").
  const std::wstring dir = local_low + L"\\Mozlumi";

  if (!EnsureDirectoryExists(dir)) {
    StoreDebugOutputWide(
      std::wstring(L"LocalLow Mozc dir cannot be created ")
          .append(RedactedWidePathStats(L"dir", dir)));
    return L"";
  }

  return dir;
}

bool EnsureDirectoryExists(const std::wstring& dir) {
  if (dir.empty()) {
    StoreDebugOutputWide(L"directory path is empty");
    return false;
  }

  const DWORD attr = ::GetFileAttributesW(dir.c_str());
  if (attr != INVALID_FILE_ATTRIBUTES) {
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
      StoreDebugOutputWide(
        std::wstring(L"directory already exists ")
            .append(RedactedWidePathStats(L"dir", dir)));
      return true;
    }
    StoreDebugOutputWide(
      std::wstring(L"path exists but is not directory ")
          .append(RedactedWidePathStats(L"dir", dir)));
    return false;
  }

  if (::CreateDirectoryW(dir.c_str(), nullptr)) {
    StoreDebugOutputWide(
      std::wstring(L"CreateDirectoryW ok ")
          .append(RedactedWidePathStats(L"dir", dir)));
    return true;
  }

  const DWORD error = ::GetLastError();
  if (error == ERROR_ALREADY_EXISTS) {
    StoreDebugOutputWide(
      std::wstring(L"CreateDirectoryW already exists ")
          .append(RedactedWidePathStats(L"dir", dir)));
    return true;
  }

  StoreDebugOutputWide(
    std::wstring(L"CreateDirectoryW failed error=")
        .append(std::to_wstring(error))
        .append(L" ")
        .append(RedactedWidePathStats(L"dir", dir)));
  return false;
}

#else

void StoreDebugOutput(absl::string_view) {}

#endif

#if defined(__APPLE__)
std::string GetFeedbackDir() {
  const std::string dir = SystemUtil::GetUserProfileDirectory();
  if (dir.empty()) {
    return "";
  }
  if (!FileUtil::DirectoryExists(dir).ok() &&
      !FileUtil::CreateDirectory(dir).ok() &&
      !FileUtil::DirectoryExists(dir).ok()) {
    return "";
  }
  return dir;
}

#endif  // defined(__APPLE__)

std::string EscapeTsv(absl::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (const char c : s) {
    switch (c) {
      case '\t':
        out.append("\\t");
        break;
      case '\r':
        out.append("\\r");
        break;
      case '\n':
        out.append("\\n");
        break;
      case '\\':
        out.append("\\\\");
        break;
      default:
        out.push_back(c);
        break;
    }
  }
  return out;
}

std::vector<std::string> SplitTab(const std::string& line) {
  std::vector<std::string> fields;
  std::string current;

  for (char c : line) {
    if (c == '\t') {
      fields.push_back(current);
      current.clear();
    } else {
      current.push_back(c);
    }
  }

  fields.push_back(current);
  return fields;
}

void StripUtf8BomFromFirstField(std::vector<std::string>* fields) {
  if (fields == nullptr || fields->empty()) {
    return;
  }

  std::string& first = (*fields)[0];
  constexpr absl::string_view kUtf8Bom = "\xEF\xBB\xBF";
  if (absl::StartsWith(first, kUtf8Bom)) {
    first.erase(0, kUtf8Bom.size());
  }
}

std::string RedactedStats(absl::string_view label, absl::string_view text) {
  return absl::StrCat(label, "_bytes=", text.size());
}

std::string UnescapeTsv(absl::string_view s) {
  std::string out;
  out.reserve(s.size());

  bool escaping = false;
  for (const char c : s) {
    if (!escaping) {
      if (c == '\\') {
        escaping = true;
      } else {
        out.push_back(c);
      }
      continue;
    }

    switch (c) {
      case 't':
        out.push_back('\t');
        break;
      case 'r':
        out.push_back('\r');
        break;
      case 'n':
        out.push_back('\n');
        break;
      case '\\':
        out.push_back('\\');
        break;
      default:
        out.push_back(c);
        break;
    }
    escaping = false;
  }

  if (escaping) {
    out.push_back('\\');
  }

  return out;
}

bool ContainsUnsafeTsvTextChar(absl::string_view s) {
  for (const char c : s) {
    if (c == '\t' || c == '\r' || c == '\n') {
      return true;
    }
  }
  return false;
}

bool IsValidUtf8ForFeedback(absl::string_view s) {
  return s.find('\0') == absl::string_view::npos && strings::IsValidUtf8(s);
}

bool IsKnownContextClass(absl::string_view context_class) {
  return context_class == "empty" ||
         context_class == "japanese_only" ||
         context_class == "japanese_with_punctuation" ||
         context_class == "mixed_japanese_ascii" ||
         context_class == "symbol_or_other" ||
         context_class == "ascii_or_digit" ||
         context_class == "sensitive_like" ||
         context_class == "legacy";
}

std::string NormalizeContextClass(absl::string_view context_class) {
  return context_class.empty() ? std::string("empty")
                               : std::string(context_class);
}

struct ParsedFeedbackRecord {
  std::string action;
  std::string key;
  std::string context_class;
  std::string value;
  std::string reason;
};

bool IsSafeFeedbackRecord(const ParsedFeedbackRecord& record) {
  if (record.action != "accepted" &&
      record.action != "accepted_rollback" &&
      record.action != "rejected") {
    return false;
  }

  if (record.key.empty() || record.value.empty()) {
    return false;
  }

  if (!IsKnownContextClass(record.context_class)) {
    return false;
  }

  constexpr size_t kMaxKeyBytes = 512;
  constexpr size_t kMaxContextClassBytes = 64;
  constexpr size_t kMaxValueBytes = 512;
  constexpr size_t kMaxReasonBytes = 128;

  if (record.key.size() > kMaxKeyBytes ||
      record.context_class.size() > kMaxContextClassBytes ||
      record.value.size() > kMaxValueBytes ||
      record.reason.size() > kMaxReasonBytes) {
    return false;
  }

  if (ContainsUnsafeTsvTextChar(record.action) ||
      ContainsUnsafeTsvTextChar(record.key) ||
      ContainsUnsafeTsvTextChar(record.context_class) ||
      ContainsUnsafeTsvTextChar(record.value) ||
      ContainsUnsafeTsvTextChar(record.reason)) {
    return false;
  }

  return IsValidUtf8ForFeedback(record.key) &&
         IsValidUtf8ForFeedback(record.context_class) &&
         IsValidUtf8ForFeedback(record.value) &&
         IsValidUtf8ForFeedback(record.reason);
}

bool ParseFeedbackRecord(const std::vector<std::string>& fields,
                         ParsedFeedbackRecord* record) {
  if (record == nullptr) {
    return false;
  }

  // v2:
  //   v2  accepted|accepted_rollback|rejected
  //       key  context_class  value  reason
  //
  // The key/value fields are full-sequence reading/correction pairs.  The TSV
  // intentionally has no columns for segment-local evidence or raw left
  // context.  Context is persisted only as a coarse non-reversible class.
  if (fields.size() >= 5 && fields[0] == "v2") {
    ParsedFeedbackRecord parsed;
    parsed.action = UnescapeTsv(fields[1]);
    parsed.key = UnescapeTsv(fields[2]);
    parsed.context_class =
        NormalizeContextClass(UnescapeTsv(fields[3]));
    parsed.value = UnescapeTsv(fields[4]);
    parsed.reason = fields.size() >= 6 ? UnescapeTsv(fields[5]) : "";

    if (!IsSafeFeedbackRecord(parsed)) {
      return false;
    }

    *record = std::move(parsed);
    return true;
  }

  // v1 legacy:
  //   accepted|rejected  key  context  value  reason
  //
  // The v1 context field may contain raw or reversible left context.  Never use
  // it as a lookup key after the privacy migration.  Keep only a coarse legacy
  // bucket so old feedback can still influence non-contextual decisions without
  // preserving or comparing raw context.
  if (fields.size() >= 4 &&
      (fields[0] == "accepted" || fields[0] == "rejected")) {
    ParsedFeedbackRecord parsed;
    parsed.action = UnescapeTsv(fields[0]);
    parsed.key = UnescapeTsv(fields[1]);
    parsed.context_class = "legacy";
    parsed.value = UnescapeTsv(fields[3]);
    parsed.reason = fields.size() >= 5 ? UnescapeTsv(fields[4]) : "";

    if (!IsSafeFeedbackRecord(parsed)) {
      return false;
    }

    *record = std::move(parsed);
    return true;
  }

  return false;
}

struct Counts {
  int accepted = 0;
  int rejected = 0;
  int auto_block_rejected = 0;
  int positive_score = 0;
  int negative_score = 0;
  bool hard_rejected = false;
};

int TotalScore(const Counts& c) {
  return c.positive_score - c.negative_score;
}

bool IsHardRejectReason(absl::string_view reason) {
  return reason == "hard_reject" ||
         reason == "user_hard_reject" ||
         reason == "manual_hard_reject" ||
         reason == "explicit_hard_reject";
}

int RejectWeightForReason(absl::string_view reason) {
  if (IsHardRejectReason(reason)) {
    return kHardRejectWeight;
  }
  if (reason == "space_revert_zenz_to_mozc" ||
      reason == "auto_block_shadow_compare") {
    return kSpaceRevertRejectWeight;
  }
  if (reason == "predict_after_zenz") {
    return kPredictAfterZenzRejectWeight;
  }
  if (reason == "explicit_conversion_after_zenz" ||
      reason == "cancel_visible_zenz_to_composition") {
    return kExplicitConversionRejectWeight;
  }
  return kLegacyRejectWeight;
}

void AddAccepted(Counts* c) {
  ++c->accepted;
  c->positive_score += kAcceptedFeedbackWeight;
}

void RollbackAccepted(Counts* c) {
  if (c->accepted <= 0) {
    return;
  }
  --c->accepted;
  c->positive_score =
      std::max(0, c->positive_score - kAcceptedFeedbackWeight);
}

void AddRejected(absl::string_view reason, Counts* c) {
  ++c->rejected;
  c->negative_score += RejectWeightForReason(reason);
  if (!IsHardRejectReason(reason)) {
    ++c->auto_block_rejected;
  }
  c->hard_rejected |= IsHardRejectReason(reason);
}

void MergeCounts(const Counts& src, Counts* dest) {
  dest->accepted += src.accepted;
  dest->rejected += src.rejected;
  dest->auto_block_rejected += src.auto_block_rejected;
  dest->positive_score += src.positive_score;
  dest->negative_score += src.negative_score;
  dest->hard_rejected |= src.hard_rejected;
}

ZenzFeedbackAutoBlockPolicy NormalizeAutoBlockPolicy(
    ZenzFeedbackAutoBlockPolicy policy) {
  if (!policy.enabled || policy.minimum_reject_count <= 0 ||
      policy.minimum_reject_percentage <= 0) {
    return ZenzFeedbackAutoBlockPolicy();
  }
  policy.minimum_reject_percentage =
      std::min(policy.minimum_reject_percentage, 100);
  return policy;
}

int AutoBlockRejectPercentage(const Counts& c) {
  const int64_t accepted = c.accepted;
  const int64_t rejected = c.auto_block_rejected;
  const int64_t observations = accepted + rejected;
  if (observations <= 0) {
    return 0;
  }
  return static_cast<int>((rejected * 100) / observations);
}

bool IsAutoBlockedByPolicy(
    const Counts& c,
    const ZenzFeedbackAutoBlockPolicy& auto_block_policy) {
  const ZenzFeedbackAutoBlockPolicy policy =
      NormalizeAutoBlockPolicy(auto_block_policy);
  if (!policy.enabled ||
      c.auto_block_rejected < policy.minimum_reject_count) {
    return false;
  }

  const int64_t accepted = c.accepted;
  const int64_t rejected = c.auto_block_rejected;
  const int64_t observations = accepted + rejected;
  return observations > 0 &&
         rejected * 100 >=
             static_cast<int64_t>(policy.minimum_reject_percentage) *
                 observations;
}

bool IsRejectCountDominant(const Counts& c) {
  return c.auto_block_rejected > c.accepted;
}

void ApplyRejectDominanceDecision(const Counts& exact_counts,
                                  ZenzFeedbackDecision* decision) {
  if (decision == nullptr || decision->hard_rejected ||
      decision->auto_blocked ||
      decision->action != ZenzFeedbackAction::kPrefer) {
    return;
  }

  decision->auto_block_reject_count = exact_counts.auto_block_rejected;
  if (!IsRejectCountDominant(exact_counts)) {
    return;
  }

  decision->action = ZenzFeedbackAction::kNeutral;
  decision->reason = "feedback_reject_count_dominant";
}

void ApplyAutoBlockDecision(
    const Counts& exact_counts,
    const ZenzFeedbackAutoBlockPolicy& auto_block_policy,
    ZenzFeedbackDecision* decision) {
  if (decision == nullptr || decision->hard_rejected) {
    return;
  }

  decision->auto_block_reject_count = exact_counts.auto_block_rejected;
  if (!IsAutoBlockedByPolicy(exact_counts, auto_block_policy)) {
    return;
  }

  decision->action = ZenzFeedbackAction::kReject;
  decision->reason = "feedback_auto_blocked";
  decision->auto_blocked = true;
}

using FeedbackKey = std::tuple<std::string, std::string, std::string>;

bool IsSensitiveFeedbackContextClass(absl::string_view context_class) {
  return context_class == "sensitive_like";
}

bool IsSharedPromotionContextClass(absl::string_view context_class) {
  // These buckets do not contain raw left context.  They are coarse classes
  // only, so feedback learned in one safe text context can be reused in normal
  // conversion.  This is important for cases such as:
  //
  //   learned: key + japanese_only
  //   lookup:  key + empty / symbol_or_other
  //
  // The correction itself is key/value feedback and should not be lost merely
  // because the later conversion has no preceding text or because the preceding
  // text was rejected as non-Japanese context.
  return context_class == "empty" ||
         context_class == "japanese_only" ||
         context_class == "japanese_with_punctuation" ||
         context_class == "mixed_japanese_ascii" ||
         context_class == "symbol_or_other" ||
         context_class == "legacy";
}

bool IsPromotionCompatibleContextClass(
    absl::string_view requested_context_class,
    absl::string_view record_context_class) {
  // Exact bucket reuse is allowed even for sensitive_like.
  //
  // This does not expose or compare raw left context.  It only reuses the
  // non-reversible context class already stored in feedback TSV.
  //
  // Important:
  //   sensitive_like -> sensitive_like is allowed for live fast path.
  //   sensitive_like -> normal context is still forbidden.
  //   normal context -> sensitive_like is still forbidden.
  if (requested_context_class == record_context_class) {
    return true;
  }

  if (IsSensitiveFeedbackContextClass(requested_context_class) ||
      IsSensitiveFeedbackContextClass(record_context_class)) {
    return false;
  }

  if (IsSharedPromotionContextClass(requested_context_class) &&
      IsSharedPromotionContextClass(record_context_class)) {
    return true;
  }

  return false;
}

bool IsDecisionCompatibleContextClass(
    absl::string_view requested_context_class,
    absl::string_view record_context_class) {
  if (requested_context_class == record_context_class) {
    return true;
  }

  if (IsSensitiveFeedbackContextClass(requested_context_class) ||
      IsSensitiveFeedbackContextClass(record_context_class)) {
    return false;
  }

  if (IsSharedPromotionContextClass(requested_context_class) &&
      IsSharedPromotionContextClass(record_context_class)) {
    return true;
  }

  return false;
}

ZenzFeedbackDecision BuildDecisionFromCounts(const Counts& c) {
  ZenzFeedbackDecision decision;
  decision.accepted_count = c.accepted;
  decision.rejected_count = c.rejected;
  decision.auto_block_reject_count = c.auto_block_rejected;
  decision.positive_score = c.positive_score;
  decision.negative_score = c.negative_score;
  decision.total_score = TotalScore(c);
  decision.hard_rejected = c.hard_rejected;

  if (c.hard_rejected) {
    decision.action = ZenzFeedbackAction::kReject;
    decision.reason = "feedback_hard_rejected";
    return decision;
  }

  if (c.accepted >= kAcceptThreshold && decision.total_score > 0) {
    decision.action = ZenzFeedbackAction::kPrefer;
    decision.reason = "feedback_preferred";
    return decision;
  }

  decision.action = ZenzFeedbackAction::kNeutral;
  decision.reason = c.rejected > 0 ? "feedback_downgraded"
                                   : "feedback_neutral";
  return decision;
}

void WriteRecordToStream(const ParsedFeedbackRecord& record,
                         std::ostream* output) {
  *output << "v2" << '\t'
          << EscapeTsv(record.action) << '\t'
          << EscapeTsv(record.key) << '\t'
          << EscapeTsv(NormalizeContextClass(record.context_class)) << '\t'
          << EscapeTsv(record.value) << '\t'
          << EscapeTsv(record.reason) << '\n';
}

bool WriteRecordsToStream(const std::vector<ParsedFeedbackRecord>& records,
                          std::ostream* output) {
  if (output == nullptr) {
    return false;
  }

  for (const ParsedFeedbackRecord& record : records) {
    if (!IsSafeFeedbackRecord(record)) {
      return false;
    }
    WriteRecordToStream(record, output);
  }

  output->flush();
  return static_cast<bool>(*output);
}

bool LoadRecordsFromStream(std::istream* input,
                           bool strict,
                           std::vector<ParsedFeedbackRecord>* records) {
  if (input == nullptr || records == nullptr) {
    return false;
  }

  records->clear();

  bool ok = true;
  std::string line;
  while (std::getline(*input, line)) {
    if (line.empty()) {
      continue;
    }

    std::vector<std::string> fields = SplitTab(line);
    StripUtf8BomFromFirstField(&fields);

    ParsedFeedbackRecord record;
    // Validate even the discarded legacy context and any trailing fields.
    if (!IsValidUtf8ForFeedback(line) || !ParseFeedbackRecord(fields, &record)) {
      ok = false;
      if (strict) {
        return false;
      }
      continue;
    }

    records->push_back(std::move(record));
  }

  return input->eof() && !input->bad() && (ok || !strict);
}

using Records = std::vector<ParsedFeedbackRecord>;

#if defined(_WIN32) || defined(__APPLE__)
std::string FeedbackDirectory() {
#ifdef _WIN32
  return WideToUtf8(GetFeedbackDirWide());
#else
  return GetFeedbackDir();
#endif
}

std::filesystem::path NativePath(const std::string& utf8) {
#ifdef _WIN32
  return Utf8ToWide(utf8);
#else
  return utf8;
#endif
}

// Reserve case variants for export on case-insensitive volumes, but
// only delete exact filenames produced by the old writers.
bool IsLegacyTempName(absl::string_view name, bool for_export) {
  constexpr absl::string_view base = "zenz_feedback.tsv.tmp";
  if (for_export ? !absl::StartsWithIgnoreCase(name, base)
                 : !absl::StartsWith(name, base)) {
    return false;
  }
  name.remove_prefix(base.size());
  if (name.empty()) return true;
  return name.size() > 1 && name.front() == '.' &&
         name.find_first_not_of("0123456789", 1) == absl::string_view::npos;
}

// Explicit exports are plaintext. Never export over the managed files.
bool IsStorePath(absl::string_view path) {
  const std::string dir = FeedbackDirectory();
  if (dir.empty() || path.empty()) return true;
  const std::string normalized = FileUtil::NormalizeDirectorySeparator(path);
  const std::string parent = FileUtil::Dirname(normalized);
  const std::string basename = FileUtil::Basename(normalized);
  const bool same_dir = FileUtil::IsEquivalent(
      parent.empty() ? "." : parent, dir).value_or(false);
  if (same_dir && IsLegacyTempName(basename, /*for_export=*/true)) return true;
  for (const char* name : {"zenz_feedback.db", "zenz_feedback.tsv",
                           "zenz_feedback.tsv.tmp", "zenz_feedback.db.new",
                           "zenz_feedback.db.new.tmp", "zenz_feedback.lock"}) {
    if ((same_dir && absl::EqualsIgnoreCase(basename, name)) ||
        FileUtil::IsEquivalent(path, FileUtil::JoinPath(dir, name))
            .value_or(false)) {
      return true;
    }
  }
  return false;
}

// Lock a stable sibling, not the DB inode: each successful update replaces it.
// The OS releases this lock on exit, including a crash during migration.
class FeedbackLock {
 public:
  explicit FeedbackLock(const std::string& path) {
#ifdef _WIN32
    handle_ = ::CreateFileW(Utf8ToWide(path).c_str(), GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    OVERLAPPED offset = {};
    locked_ = handle_ != INVALID_HANDLE_VALUE &&
              ::LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &offset);
#else
    fd_ = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd_ < 0) return;
    while (flock(fd_, LOCK_EX) != 0) {
      if (errno != EINTR) return;
    }
    locked_ = true;
#endif
  }

  ~FeedbackLock() {
#ifdef _WIN32
    OVERLAPPED offset = {};
    if (locked_) ::UnlockFileEx(handle_, 0, 1, 0, &offset);
    if (handle_ != INVALID_HANDLE_VALUE) ::CloseHandle(handle_);
#else
    if (fd_ >= 0) close(fd_);
#endif
  }

  FeedbackLock(const FeedbackLock&) = delete;
  FeedbackLock& operator=(const FeedbackLock&) = delete;
  bool locked() const { return locked_; }

 private:
  bool locked_ = false;
#ifdef _WIN32
  HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
  int fd_ = -1;
#endif
};

bool Serialize(const Records& records, std::string* text) {
  std::ostringstream out;
  if (!WriteRecordsToStream(records, &out)) return false;
  *text = std::move(out).str();
  return true;
}

// Inside the encrypted payload only. The checksum detects accidental damage;
// the migration length identifies a retried import without deduplicating
// legitimate repeated observations within the old file.
std::string Envelope(absl::string_view text, size_t migrated) {
  const auto crc = static_cast<uint32_t>(absl::ComputeCrc32c(text));
  return absl::StrCat("feedback-v1\t", migrated, "\t", crc, "\n", text);
}

bool Decode(const std::string& payload, Records* records, size_t* migrated) {
  const auto nl = payload.find('\n');
  if (nl == std::string::npos) return false;
  const auto header = SplitTab(payload.substr(0, nl));
  const std::string text = payload.substr(nl + 1);
  if (header.size() != 3 || !absl::SimpleAtoi(header[1], migrated) ||
      *migrated > text.size() || Envelope(text, *migrated) != payload) {
    return false;
  }
  std::istringstream input(text);
  // Only after verifying the entire envelope, tolerate individual old
  // records that no longer satisfy the text validation rules.
  return LoadRecordsFromStream(&input, /*strict=*/false, records);
}

// Read-only reuse, serialized by the writer and the interprocess lock.
// Compare actual ciphertext rather than timestamps. Writes always decrypt
// again, so a lost key can never turn a cache hit into an overwrite.
struct ReadCache {
  std::string path;
  std::string encrypted;
  Records records;

  bool Matches(const std::string& db) const {
    if (path != db || encrypted.empty()) return false;
    InputFileStream file(db, std::ios::binary | std::ios::ate);
    if (!file || file.tellg() != static_cast<std::streamoff>(encrypted.size())) {
      return false;
    }
    file.seekg(0);
    std::string bytes(encrypted.size(), '\0');
    return file.read(bytes.data(), bytes.size()) && bytes == encrypted;
  }
};

ReadCache g_read_cache;

// Accessed only by serialized transactions. Sweep orphaned snapshots on
// first use of the profile, even if the old writer never published a TSV.
std::string g_swept_db;

class FeedbackFiles {
 public:
  explicit FeedbackFiles(const std::string& dir)
      : db_(FileUtil::JoinPath(dir, "zenz_feedback.db")),
        legacy_(FileUtil::JoinPath(dir, "zenz_feedback.tsv")) {}

  bool Empty() const {
    return absl::IsNotFound(FileUtil::FileExists(db_)) &&
           absl::IsNotFound(FileUtil::FileExists(legacy_));
  }

  bool Swept() const { return g_swept_db == db_; }

  bool RemoveLegacyTemps() const {
    namespace fs = std::filesystem;
    g_swept_db.clear();
    std::error_code ec;
    const auto dir = NativePath(legacy_).parent_path();
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
#ifdef _WIN32
      const std::string name = WideToUtf8(it->path().filename().native());
#else
      const std::string name = it->path().filename().native();
#endif
      if (!IsLegacyTempName(name, /*for_export=*/false)) continue;
      const auto status = it->symlink_status(ec);
      if (ec) return false;
      if (!fs::is_regular_file(status)) continue;
      fs::remove(it->path(), ec);
      if (ec) return false;
    }
    if (ec) return false;
    g_swept_db = db_;
    return true;
  }

  bool Clear() const {
    // Failure to remove a temporary file must not spare the database.
    bool ok = RemoveLegacyTemps();
    ok &= FileUtil::UnlinkIfExists(legacy_).ok();
    ok &= FileUtil::UnlinkIfExists(db_ + ".new.tmp").ok();
    ok &= FileUtil::UnlinkIfExists(db_ + ".new").ok();
    ok &= FileUtil::UnlinkIfExists(db_).ok();
    return ok;
  }

  bool Save(const Records& records, size_t migrated = 0) const {
    std::string text;
    if (!Serialize(records, &text)) return false;
    const std::string payload = Envelope(text, migrated);
    const std::string staging = db_ + ".new";
    storage::EncryptedStringStorage file(staging);
    std::string check;
    // A short write or an unreadable encrypted file must never replace a
    // good database. Only the encrypted staging file is ever written.
    return file.Save(payload) && file.Load(&check) && check == payload &&
           FileUtil::AtomicRename(staging, db_).ok();
  }

  bool Load(Records* records, bool reading) const {
    const auto exists = FileUtil::FileExists(db_);
    const auto old = FileUtil::FileExists(legacy_);
    if (reading && Swept() && exists.ok() && absl::IsNotFound(old) &&
        g_read_cache.Matches(db_)) {
      *records = g_read_cache.records;
      return true;
    }
    g_read_cache = {};
    storage::EncryptedStringStorage file(db_);
    size_t migrated = 0;
    std::string payload;
    if (!absl::IsNotFound(exists) &&
        (!exists.ok() || !file.Load(&payload) ||
         !Decode(payload, records, &migrated))) {
      return false;
    }

    if (absl::IsNotFound(old)) {
      if (!Swept()) RemoveLegacyTemps();
      if (exists.ok() && reading) {
        auto bytes = FileUtil::GetContents(db_);
        if (bytes.ok()) g_read_cache = {db_, *std::move(bytes), *records};
      }
      return true;
    }
    if (!old.ok()) return false;
    Records incoming;
    {
      // Match the original TSV reader for malformed rows, but never
      // migrate a partial read. Some file streams report I/O errors as EOF.
      std::error_code ec;
      if (!std::filesystem::is_regular_file(NativePath(legacy_), ec)) {
        return false;
      }
      InputFileStream input(legacy_, std::ios::binary | std::ios::ate);
      const auto size = input.tellg();
      if (size < 0 || !input.seekg(0) ||
          !LoadRecordsFromStream(&input, /*strict=*/false, &incoming)) {
        return false;
      }
      input.clear();
      if (input.tellg() != size) return false;
    }
    std::string source;
    if (!Serialize(incoming, &source)) return false;
    if (payload.empty() || migrated != source.size() ||
        !absl::EndsWith(payload, source)) {
      records->insert(records->end(), incoming.begin(), incoming.end());
      if (!Save(*records, source.size())) return false;
    }

    Records verified;
    std::string expected;
    if (!file.Load(&payload) || !Decode(payload, &verified, &migrated) ||
        verified.size() != records->size() || !Serialize(*records, &expected) ||
        payload != Envelope(expected, source.size())) {
      return false;
    }
    return RemoveLegacyTemps() && FileUtil::UnlinkIfExists(legacy_).ok();
  }

 private:
  const std::string db_;
  const std::string legacy_;
};
#endif

enum class Operation { kRead, kUpdate, kClear };

#if defined(_WIN32) || defined(__APPLE__)
// Serialize read/migrate/modify/replace with the settings dialog as well as
// other sessions. The worker never takes the submission mutex.
template <typename Callback>
bool Transact(const std::string& dir, Operation op, Callback callback) {
  if (dir.empty()) return false;
  const FeedbackFiles files(dir);
  if (op == Operation::kRead && files.Swept() && files.Empty()) return true;
  const FeedbackLock lock(FileUtil::JoinPath(dir, "zenz_feedback.lock"));
  if (!lock.locked()) return false;
  if (op == Operation::kClear) {
    g_read_cache = {};
    return files.Clear();
  }
  Records records;
  if (!files.Load(&records, op == Operation::kRead)) return false;
  return !callback(records) || files.Save(records);
}

// One FIFO worker for the conversion process. A read, deletion or explicit
// export must see the result of all earlier submissions, regardless of which
// ZenzFeedbackStore instance submitted them.
class FeedbackWriter {
 public:
  ~FeedbackWriter() {
    {
      const std::lock_guard<std::mutex> guard(mu_);
      stop_ = true;
    }
    ready_.notify_one();
    if (worker_.joinable()) worker_.join();
  }

  std::shared_future<bool> Submit(std::packaged_task<bool()> task) {
    const std::lock_guard<std::mutex> guard(mu_);
    if (!worker_.joinable()) worker_ = std::thread([this] { Run(); });
    last_ = task.get_future().share();
    writes_.push_back(std::move(task));
    ready_.notify_one();
    return last_;
  }

  void Drain() {
    if (last_.valid()) last_.wait();
  }

 private:
  void Run() {
    for (;;) {
      std::packaged_task<bool()> task;
      {
        std::unique_lock<std::mutex> lock(mu_);
        ready_.wait(lock, [this] { return stop_ || !writes_.empty(); });
        if (writes_.empty()) return;
        task = std::move(writes_.front());
        writes_.pop_front();
      }
      task();
    }
  }

  std::mutex mu_;
  std::condition_variable ready_;
  bool stop_ = false;
  std::deque<std::packaged_task<bool()>> writes_;
  std::thread worker_;
  std::shared_future<bool> last_;
};

std::mutex g_submission_mutex;
FeedbackWriter& Writer() {
  static FeedbackWriter writer;
  return writer;
}
#endif

template <typename Callback>
bool WithFeedback(Operation op, Callback callback) {
#if defined(_WIN32) || defined(__APPLE__)
  const std::lock_guard<std::mutex> guard(g_submission_mutex);
  Writer().Drain();
  return Transact(FeedbackDirectory(), op, callback);
#else
  return false;
#endif
}

std::shared_future<bool> QueueRecord(ParsedFeedbackRecord record) {
#if defined(_WIN32) || defined(__APPLE__)
  if (!IsSafeFeedbackRecord(record)) return {};
  const std::lock_guard<std::mutex> guard(g_submission_mutex);
  return Writer().Submit(std::packaged_task<bool()>(
      [dir = FeedbackDirectory(), record = std::move(record)] {
        return Transact(dir, Operation::kUpdate, [&](Records& records) {
          records.push_back(record);
          return true;
        });
      }));
#else
  return {};
#endif
}

bool LoadFeedbackRecords(Records* result) {
  result->clear();
  return WithFeedback(Operation::kRead, [&](Records& records) {
    result->swap(records);
    return false;
  });
}

Records LoadFeedbackRecords() {
  Records result;
  LoadFeedbackRecords(&result);
  return result;
}

bool ImportRecords(const Records& incoming, ZenzFeedbackImportMode mode) {
  return WithFeedback(Operation::kUpdate, [&](Records& records) {
    if (mode == ZenzFeedbackImportMode::kReplace) records.clear();
    records.insert(records.end(), incoming.begin(), incoming.end());
    return true;
  });
}

std::map<FeedbackKey, Counts> LoadCounts() {
  std::map<FeedbackKey, Counts> counts;

  for (const ParsedFeedbackRecord& record : LoadFeedbackRecords()) {
    Counts& c = counts[FeedbackKey(
        record.key, record.context_class, record.value)];

    if (record.action == "accepted") {
      AddAccepted(&c);
    } else if (record.action == "accepted_rollback") {
      RollbackAccepted(&c);
    } else if (record.action == "rejected") {
      AddRejected(record.reason, &c);
    }
  }

  // A fully compensated accepted observation has no remaining learning signal.
  // Drop the zero-count key so ListEntries() does not expose a ghost neutral
  // entry while Decide() still behaves as if no record existed.
  for (auto it = counts.begin(); it != counts.end();) {
    if (it->second.accepted == 0 && it->second.rejected == 0) {
      it = counts.erase(it);
    } else {
      ++it;
    }
  }

  return counts;
}

#if defined(_WIN32)
bool WriteRecordsToPath(const std::wstring& path,
                        const std::vector<ParsedFeedbackRecord>& records) {
  if (path.empty()) {
    return false;
  }

  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    StoreDebugOutputWide(
        std::wstring(L"write open failed ")
            .append(RedactedWidePathStats(L"path", path)));
    return false;
  }

  return WriteRecordsToStream(records, &file);
}

#elif defined(__APPLE__)
bool WriteRecordsToPath(
    absl::string_view path,
    const std::vector<ParsedFeedbackRecord>& records) {
  if (path.empty()) {
    return false;
  }
  OutputFileStream file(
      path, std::ios::out | std::ios::binary | std::ios::trunc);
  if (!file) {
    return false;
  }
  return WriteRecordsToStream(records, &file);
}

#endif

bool AppendRecord(absl::string_view action,
                  absl::string_view key,
                  absl::string_view context_class,
                  absl::string_view value,
                  absl::string_view reason) {
  ParsedFeedbackRecord record;
  record.action = std::string(action);
  record.key = std::string(key);
  record.context_class = NormalizeContextClass(context_class);
  record.value = std::string(value);
  record.reason = std::string(reason);

  if (!IsSafeFeedbackRecord(record)) {
    StoreDebugOutput(absl::StrCat(
        "append rejected invalid record action=", action,
        " ", RedactedStats("key", key),
        " context_class=", record.context_class,
        " ", RedactedStats("value", value),
        " reason=", reason));
    return false;
  }

  return WithFeedback(Operation::kUpdate, [&](Records& records) {
    records.push_back(std::move(record));
    return true;
  });
}

}  // namespace

ZenzFeedbackDecision ZenzFeedbackStore::Decide(
    absl::string_view key,
    absl::string_view context_class,
    absl::string_view value) const {
  return Decide(key, context_class, value, ZenzFeedbackAutoBlockPolicy());
}

ZenzFeedbackDecision ZenzFeedbackStore::Decide(
    absl::string_view key,
    absl::string_view context_class,
    absl::string_view value,
    const ZenzFeedbackAutoBlockPolicy& auto_block_policy) const {
  ZenzFeedbackReusePolicy policy;
  policy.auto_block_policy = auto_block_policy;
  return Decide(key, context_class, value, policy);
}

ZenzFeedbackDecision ZenzFeedbackStore::Decide(
    absl::string_view key, absl::string_view context_class,
    absl::string_view value,
    const ZenzFeedbackReusePolicy& reuse_policy) const {
  const std::map<FeedbackKey, Counts> counts = LoadCounts();

  const std::string normalized_key(key);
  const std::string normalized_context_class =
      NormalizeContextClass(context_class);
  const std::string normalized_value(value);

  Counts aggregated;
  Counts exact;

  for (const auto& item : counts) {
    const FeedbackKey& feedback_key = item.first;
    const Counts& c = item.second;

    const std::string& record_key = std::get<0>(feedback_key);
    const std::string& record_context_class = std::get<1>(feedback_key);
    const std::string& record_value = std::get<2>(feedback_key);

    if (record_key != normalized_key || record_value != normalized_value) {
      continue;
    }

    if (record_context_class == normalized_context_class) {
      MergeCounts(c, &exact);
    }

    if (!IsDecisionCompatibleContextClass(
            normalized_context_class, record_context_class)) {
      continue;
    }

    MergeCounts(c, &aggregated);
  }

  ZenzFeedbackDecision decision = BuildDecisionFromCounts(aggregated);
  if (ExcludesAutomaticFeedback(key, reuse_policy)) {
    // Explicit manual hard blocks are intentionally exempt.
    if (!decision.hard_rejected) {
      decision.action = ZenzFeedbackAction::kNeutral;
      decision.reason = "feedback_key_length_excluded";
    }
    return decision;
  }
  ApplyRejectDominanceDecision(exact, &decision);
  ApplyAutoBlockDecision(exact, reuse_policy.auto_block_policy, &decision);
  return decision;
}

bool ZenzFeedbackStore::IsManuallyBlocked(
    absl::string_view key, absl::string_view context_class,
    absl::string_view value) const {
  const std::string normalized_key(key);
  const std::string normalized_context_class =
      NormalizeContextClass(context_class);
  const std::string normalized_value(value);
  const std::map<FeedbackKey, Counts> counts = LoadCounts();
  for (const auto& item : counts) {
    const FeedbackKey& feedback_key = item.first;
    if (!item.second.hard_rejected || std::get<0>(feedback_key) != normalized_key ||
        std::get<2>(feedback_key) != normalized_value) {
      continue;
    }
    if (IsDecisionCompatibleContextClass(normalized_context_class,
                                         std::get<1>(feedback_key))) {
      return true;
    }
  }
  return false;
}

std::vector<ZenzFeedbackCandidate> ZenzFeedbackStore::GetRankedCandidates(
    absl::string_view key,
    absl::string_view context_class) const {
  return GetRankedCandidates(key, context_class,
                             ZenzFeedbackAutoBlockPolicy());
}

std::vector<ZenzFeedbackCandidate> ZenzFeedbackStore::GetRankedCandidates(
    absl::string_view key,
    absl::string_view context_class,
    const ZenzFeedbackAutoBlockPolicy& auto_block_policy) const {
  ZenzFeedbackReusePolicy policy;
  policy.auto_block_policy = auto_block_policy;
  return GetRankedCandidates(key, context_class, policy);
}

std::vector<ZenzFeedbackCandidate> ZenzFeedbackStore::GetRankedCandidates(
    absl::string_view key, absl::string_view context_class,
    const ZenzFeedbackReusePolicy& reuse_policy) const {
  if (ExcludesAutomaticFeedback(key, reuse_policy)) {
    return {};
  }
  const std::map<FeedbackKey, Counts> counts = LoadCounts();

  const std::string normalized_key(key);
  const std::string normalized_context_class =
      NormalizeContextClass(context_class);

  std::map<std::string, Counts> value_counts;
  std::map<std::string, Counts> exact_value_counts;

  for (const auto& item : counts) {
    const FeedbackKey& feedback_key = item.first;
    const Counts& c = item.second;

    const std::string& record_key = std::get<0>(feedback_key);
    const std::string& record_context_class = std::get<1>(feedback_key);
    const std::string& record_value = std::get<2>(feedback_key);

    if (record_key != normalized_key) {
      continue;
    }

    if (record_context_class == normalized_context_class) {
      Counts& exact = exact_value_counts[record_value];
      MergeCounts(c, &exact);
    }

    if (!IsPromotionCompatibleContextClass(
            normalized_context_class, record_context_class)) {
      continue;
    }

    Counts& aggregated = value_counts[record_value];
    MergeCounts(c, &aggregated);
  }

  std::vector<ZenzFeedbackCandidate> candidates;

  for (const auto& item : value_counts) {
    const std::string& value = item.first;
    const Counts& c = item.second;

    const auto exact_it = exact_value_counts.find(value);
    const Counts exact_counts =
        exact_it == exact_value_counts.end() ? Counts() : exact_it->second;

    if (c.hard_rejected ||
        IsAutoBlockedByPolicy(exact_counts, reuse_policy.auto_block_policy) ||
        IsRejectCountDominant(exact_counts) ||
        c.accepted < kAcceptThreshold ||
        TotalScore(c) <= 0) {
      continue;
    }

    ZenzFeedbackCandidate candidate;
    candidate.value = value;
    candidate.accepted_count = c.accepted;
    candidate.rejected_count = c.rejected;
    candidate.positive_score = c.positive_score;
    candidate.negative_score = c.negative_score;
    candidate.total_score = TotalScore(c);
    candidate.auto_block_reject_count = exact_counts.auto_block_rejected;
    candidate.hard_rejected = c.hard_rejected;
    candidate.auto_blocked = false;
    candidate.reason = "feedback_preferred";
    candidates.push_back(std::move(candidate));
  }

  std::sort(candidates.begin(), candidates.end(),
            [](const ZenzFeedbackCandidate& a,
               const ZenzFeedbackCandidate& b) {
              if (a.total_score != b.total_score) {
                return a.total_score > b.total_score;
              }
              if (a.positive_score != b.positive_score) {
                return a.positive_score > b.positive_score;
              }
              if (a.negative_score != b.negative_score) {
                return a.negative_score < b.negative_score;
              }
              return a.value < b.value;
            });

  return candidates;
}

std::vector<ZenzFeedbackCandidate> ZenzFeedbackStore::GetAcceptedCandidates(
    absl::string_view key,
    absl::string_view context_class) const {
  return GetRankedCandidates(key, context_class);
}

std::vector<ZenzFeedbackCandidate> ZenzFeedbackStore::GetAcceptedCandidates(
    absl::string_view key,
    absl::string_view context_class,
    const ZenzFeedbackAutoBlockPolicy& auto_block_policy) const {
  return GetRankedCandidates(key, context_class, auto_block_policy);
}

std::vector<ZenzFeedbackCandidate> ZenzFeedbackStore::GetAcceptedCandidates(
    absl::string_view key, absl::string_view context_class,
    const ZenzFeedbackReusePolicy& reuse_policy) const {
  return GetRankedCandidates(key, context_class, reuse_policy);
}

std::vector<ZenzFeedbackEntry> ZenzFeedbackStore::ListEntries() const {
  return ListEntries(ZenzFeedbackAutoBlockPolicy());
}

std::vector<ZenzFeedbackEntry> ZenzFeedbackStore::ListEntries(
    const ZenzFeedbackAutoBlockPolicy& auto_block_policy) const {
  ZenzFeedbackReusePolicy policy;
  policy.auto_block_policy = auto_block_policy;
  return ListEntries(policy);
}

std::vector<ZenzFeedbackEntry> ZenzFeedbackStore::ListEntries(
    const ZenzFeedbackReusePolicy& reuse_policy) const {
  const std::map<FeedbackKey, Counts> counts = LoadCounts();

  std::vector<ZenzFeedbackEntry> entries;
  entries.reserve(counts.size());

  for (const auto& item : counts) {
    const FeedbackKey& feedback_key = item.first;
    const Counts& c = item.second;
    ZenzFeedbackDecision decision = BuildDecisionFromCounts(c);
    ApplyRejectDominanceDecision(c, &decision);
    ApplyAutoBlockDecision(c, reuse_policy.auto_block_policy, &decision);

    ZenzFeedbackEntry entry;
    entry.key = std::get<0>(feedback_key);
    entry.context_class = std::get<1>(feedback_key);
    entry.value = std::get<2>(feedback_key);
    entry.accepted_count = c.accepted;
    entry.rejected_count = c.rejected;
    entry.auto_block_reject_count = c.auto_block_rejected;
    entry.auto_block_reject_percentage = AutoBlockRejectPercentage(c);
    entry.hard_rejected = decision.hard_rejected;
    entry.auto_blocked = decision.auto_blocked;
    entry.reuse_excluded = !decision.hard_rejected &&
        ExcludesAutomaticFeedback(entry.key, reuse_policy);
    entry.reason = decision.reason;
    entries.push_back(std::move(entry));
  }

  std::sort(entries.begin(), entries.end(),
            [](const ZenzFeedbackEntry& a,
               const ZenzFeedbackEntry& b) {
              if (a.key != b.key) {
                return a.key < b.key;
              }
              if (a.value != b.value) {
                return a.value < b.value;
              }
              return a.context_class < b.context_class;
            });

  return entries;
}

bool ZenzFeedbackStore::ExportToFile(absl::string_view path) const {
#if defined(_WIN32)
  return ExportToFile(Utf8ToWide(path));
#elif defined(__APPLE__)
  if (IsStorePath(path)) return false;
  Records records;
  return LoadFeedbackRecords(&records) && WriteRecordsToPath(path, records);
#else
  StoreDebugOutput(
      "export failed: zenz feedback store persistence is unsupported");
  return false;
#endif
}

bool ZenzFeedbackStore::ImportFromFile(
    absl::string_view path,
    ZenzFeedbackImportMode mode) {
#if defined(_WIN32)
  return ImportFromFile(Utf8ToWide(path), mode);
#elif defined(__APPLE__)
  if (path.empty()) {
    return false;
  }

  InputFileStream file(path, std::ios::in | std::ios::binary);
  if (!file) {
    return false;
  }

  std::vector<ParsedFeedbackRecord> imported_records;
  if (!LoadRecordsFromStream(&file, true, &imported_records)) {
    return false;
  }

  return ImportRecords(imported_records, mode);
#else
  StoreDebugOutput(
      "import failed: zenz feedback store persistence is unsupported");
  return false;
#endif
}

bool ZenzFeedbackStore::ExportToFile(const std::wstring& path) const {
#if defined(_WIN32)
  if (IsStorePath(WideToUtf8(path))) return false;
  Records records;
  return LoadFeedbackRecords(&records) && WriteRecordsToPath(path, records);
#else
  StoreDebugOutput("export failed: zenz feedback store is Windows-only");
  return false;
#endif
}

bool ZenzFeedbackStore::ImportFromFile(
    const std::wstring& path,
    ZenzFeedbackImportMode mode) {
#if defined(_WIN32)
  if (path.empty()) {
    return false;
  }

  std::ifstream file(path, std::ios::binary);
  if (!file) {
    StoreDebugOutputWide(
        std::wstring(L"import open failed ")
            .append(RedactedWidePathStats(L"path", path)));
    return false;
  }

  std::vector<ParsedFeedbackRecord> imported_records;
  if (!LoadRecordsFromStream(&file, true, &imported_records)) {
    StoreDebugOutputWide(
        std::wstring(L"import parse failed ")
            .append(RedactedWidePathStats(L"path", path)));
    return false;
  }

  return ImportRecords(imported_records, mode);
#else
  StoreDebugOutput("import failed: zenz feedback store is Windows-only");
  return false;
#endif
}

bool ZenzFeedbackStore::DeleteEntry(absl::string_view key,
                                    absl::string_view context_class,
                                    absl::string_view value) {
  const std::string normalized = NormalizeContextClass(context_class);
  return WithFeedback(Operation::kUpdate, [&](Records& records) {
    const auto end = std::remove_if(records.begin(), records.end(),
                                    [&](const ParsedFeedbackRecord& record) {
      return record.key == key && record.context_class == normalized &&
             record.value == value;
    });
    if (end == records.end()) return false;
    records.erase(end, records.end());
    return true;
  });
}

bool ZenzFeedbackStore::HasUnreadableRecords() const {
#if defined(_WIN32) || defined(__APPLE__)
  return !WithFeedback(Operation::kRead, [](Records&) { return false; });
#else
  return false;
#endif
}

bool ZenzFeedbackStore::ClearAll() {
  return WithFeedback(Operation::kClear, [](Records&) { return false; });
}

ZenzFeedbackStore::~ZenzFeedbackStore() {
  if (last_write_.valid()) last_write_.wait();
}

std::shared_future<bool> ZenzFeedbackStore::RecordAcceptedAsync(
    absl::string_view key, absl::string_view context_class,
    absl::string_view value) {
  last_write_ = QueueRecord({"accepted", std::string(key),
                             NormalizeContextClass(context_class),
                             std::string(value), ""});
  return last_write_;
}

void ZenzFeedbackStore::RecordRejectedAsync(
    absl::string_view key, absl::string_view context_class,
    absl::string_view value, absl::string_view reason) {
  last_write_ = QueueRecord({"rejected", std::string(key),
                             NormalizeContextClass(context_class),
                             std::string(value), std::string(reason)});
}

bool ZenzFeedbackStore::RecordAccepted(
    absl::string_view key,
    absl::string_view context_class,
    absl::string_view value) {
  // The caller is responsible for passing the complete Zenz reading/correction
  // pair.  This store must not synthesize or persist segment-local derivatives.
  return AppendRecord("accepted", key, context_class, value, "");
}

void ZenzFeedbackStore::RecordAcceptedRollback(
    absl::string_view key,
    absl::string_view context_class,
    absl::string_view value,
    absl::string_view reason) {
  // This cancels positive evidence only. It must never be interpreted as a
  // rejected Zenz observation.
  AppendRecord("accepted_rollback", key, context_class, value, reason);
}

void ZenzFeedbackStore::RecordRejected(
    absl::string_view key,
    absl::string_view context_class,
    absl::string_view value,
    absl::string_view reason) {
  // A rejected record is also full-sequence scoped.  It may lower ranking of the
  // same full correction, but it must not become lexical-unit negative evidence.
  AppendRecord("rejected", key, context_class, value, reason);
}

bool ZenzFeedbackStore::RecordManualBlock(
    absl::string_view key, absl::string_view context_class,
    absl::string_view value) {
  if (IsManuallyBlocked(key, context_class, value)) {
    return true;
  }
  return AppendRecord("rejected", key, context_class, value,
                      "hard_reject");
}

}  // namespace session
}  // namespace mozc
