// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.

#include "prediction/typo_self_fix_store.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "base/file_stream.h"
#include "base/file_util.h"
#include "base/hash.h"
#include "base/system_util.h"

namespace mozc {
namespace prediction {
namespace {

constexpr char kFileName[] = "typo_self_fixes.tsv";

bool IsRomaji(std::string_view s) {
  return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || c == '-';
  });
}

// Mozlumi (Build 84): the mark of a whole-input fix (LearnWhole()) at the
// start of its line in the file of Builds 84 to 91 (read only).
constexpr char kWholeMark = '=';

// Mozlumi (Build 92): the first field of the lines of the file. Builds before
// 92 skip such lines (they are neither romaji nor kWholeMark).
//   S <salt>
//   P <hash> <length> <prefix> <remove> <insert> <count>  (FindFixes())
//   W <hash> <length> <prefix> <remove> <insert> <count>  (FindWholeFix())
// <salt> and <hash> are 16 hexadecimal digits; the fields are separated by
// tabs.
constexpr absl::string_view kSaltField = "S";
constexpr absl::string_view kPatternField = "P";
constexpr absl::string_view kWholeField = "W";

bool IsWholeInput(std::string_view s) {
  return !s.empty() && s.size() <= TypoSelfFixStore::kMaxWholeChars &&
         std::all_of(s.begin(), s.end(),
                     [](char c) { return c >= 0x21 && c <= 0x7e; });
}

bool IsRomajiOrEmpty(std::string_view s) { return s.empty() || IsRomaji(s); }

bool IsWholeInputOrEmpty(std::string_view s) {
  return s.empty() || IsWholeInput(s);
}

std::string Hex16(uint64_t value) {
  return absl::StrCat(absl::Hex(value, absl::kZeroPad16));
}

bool ParseSize(absl::string_view s, size_t* value) {
  uint32_t v = 0;
  if (!absl::SimpleAtoi(s, &v)) {
    return false;
  }
  *value = v;
  return true;
}

}  // namespace

std::optional<TypoSelfFixStore::Edit> TypoSelfFixStore::MakeEdit(
    std::string_view from, std::string_view to) {
  size_t prefix = 0;
  while (prefix < from.size() && prefix < to.size() &&
         from[prefix] == to[prefix]) {
    ++prefix;
  }
  size_t suffix = 0;
  while (suffix < from.size() - prefix && suffix < to.size() - prefix &&
         from[from.size() - 1 - suffix] == to[to.size() - 1 - suffix]) {
    ++suffix;
  }
  Edit edit;
  edit.prefix = prefix;
  edit.remove = from.size() - prefix - suffix;
  edit.insert = std::string(to.substr(prefix, to.size() - prefix - suffix));
  if ((edit.remove == 0 && edit.insert.empty()) ||
      edit.remove > kMaxEditChars || edit.insert.size() > kMaxEditChars) {
    return std::nullopt;
  }
  return edit;
}

std::optional<std::string> TypoSelfFixStore::ApplyEdit(std::string_view from,
                                                       const Edit& edit) {
  if (edit.prefix > from.size() || edit.remove > from.size() - edit.prefix) {
    return std::nullopt;
  }
  return absl::StrCat(from.substr(0, edit.prefix), edit.insert,
                      from.substr(edit.prefix + edit.remove));
}

uint64_t TypoSelfFixStore::HashLocked(std::string_view text) const {
  return CityFingerprintWithSeed(text, salt_);
}

void TypoSelfFixStore::NewSaltLocked() {
  absl::BitGen gen;
  salt_ = absl::Uniform<uint64_t>(gen);
}

TypoSelfFixStore::TypoSelfFixStore(std::string path) : path_(std::move(path)) {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadLocked();
}

TypoSelfFixStore* TypoSelfFixStore::Get() {
  const std::string path =
      FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(), kFileName);
  static TypoSelfFixStore* const store = new TypoSelfFixStore(path);
  // A process can switch profiles. Never clear the previous profile's file
  // or carry its undo records into the new one.
  std::lock_guard<std::mutex> lock(store->mutex_);
  if (store->path_ != path) {
    store->undo_.Invalidate();
    store->path_ = path;
    store->LoadLocked();
  }
  return store;
}

std::optional<std::pair<std::string, std::string>>
TypoSelfFixStore::ExtractPattern(std::string_view typed,
                                 std::string_view committed) {
  if (!IsRomaji(typed) || !IsRomaji(committed) || typed == committed) {
    return std::nullopt;
  }
  size_t prefix = 0;
  while (prefix < typed.size() && prefix < committed.size() &&
         typed[prefix] == committed[prefix]) {
    ++prefix;
  }
  size_t suffix = 0;
  while (suffix < typed.size() - prefix && suffix < committed.size() - prefix &&
         typed[typed.size() - 1 - suffix] ==
             committed[committed.size() - 1 - suffix]) {
    ++suffix;
  }
  const size_t typed_edit = typed.size() - prefix - suffix;
  const size_t committed_edit = committed.size() - prefix - suffix;
  if (std::max(typed_edit, committed_edit) > kMaxEditChars) {
    return std::nullopt;
  }
  // Mozlumi (Build 87): kContextChars keys on each side, and more on one side
  // when the other side is short (at the end of the input, up to
  // 2 * kContextChars keys before the edit).
  const size_t before = std::min(
      prefix, 2 * kContextChars - std::min(suffix, kContextChars));
  const size_t after = std::min(
      suffix, 2 * kContextChars - std::min(prefix, kContextChars));
  const size_t begin = prefix - before;
  std::string wrong(
      typed.substr(begin, typed.size() - suffix + after - begin));
  std::string right(
      committed.substr(begin, committed.size() - suffix + after - begin));
  if (wrong.size() < kMinPatternChars || right.size() < kMinPatternChars) {
    return std::nullopt;
  }
  return std::make_pair(std::move(wrong), std::move(right));
}

bool TypoSelfFixStore::Learn(std::string_view typed,
                             std::string_view committed) {
  const auto pattern = ExtractPattern(typed, committed);
  if (!pattern.has_value()) {
    return false;
  }
  const std::optional<Edit> edit = MakeEdit(pattern->first, pattern->second);
  if (!edit.has_value()) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const uint64_t hash = HashLocked(pattern->first);
  undo_.BeforeChange(mutex_, fixes_, hash, [this] { SaveLocked(); });
  auto it = fixes_.find(hash);
  if (it != fixes_.end() && it->second.length == pattern->first.size() &&
      it->second.edit == *edit) {
    it->second.count = std::min(kMaxCount, it->second.count + 1);
  } else {
    if (it == fixes_.end() && fixes_.size() >= kMaxPatterns) {
      // Forget the least used one.
      auto least = std::min_element(
          fixes_.begin(), fixes_.end(), [](const auto& a, const auto& b) {
            return a.second.count < b.second.count;
          });
      undo_.BeforeChange(mutex_, fixes_, least->first,
                         [this] { SaveLocked(); });
      fixes_.erase(least);
    }
    fixes_[hash] = {pattern->first.size(), *edit, 1};
  }
  SaveLocked();
  return true;
}

bool TypoSelfFixStore::LearnWhole(std::string_view typed,
                                  std::string_view committed) {
  if (!IsWholeInput(typed) || !IsWholeInput(committed) || typed == committed) {
    return false;
  }
  const std::optional<Edit> edit = MakeEdit(typed, committed);
  if (!edit.has_value()) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const uint64_t hash = HashLocked(typed);
  undo_.BeforeChange(mutex_, whole_fixes_, hash, [this] { SaveLocked(); });
  auto it = whole_fixes_.find(hash);
  if (it != whole_fixes_.end() && it->second.length == typed.size() &&
      it->second.edit == *edit) {
    it->second.count = std::min(kMaxCount, it->second.count + 1);
  } else {
    if (it == whole_fixes_.end() && whole_fixes_.size() >= kMaxWholeFixes) {
      // Forget the least used one.
      auto least = std::min_element(
          whole_fixes_.begin(), whole_fixes_.end(),
          [](const auto& a, const auto& b) {
            return a.second.count < b.second.count;
          });
      undo_.BeforeChange(mutex_, whole_fixes_, least->first,
                         [this] { SaveLocked(); });
      whole_fixes_.erase(least);
    }
    whole_fixes_[hash] = {typed.size(), *edit, 1};
  }
  SaveLocked();
  return true;
}

std::optional<TypoSelfFixStore::Fix> TypoSelfFixStore::FindWholeFix(
    std::string_view raw) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = whole_fixes_.find(HashLocked(raw));
  if (it == whole_fixes_.end() || it->second.length != raw.size()) {
    return std::nullopt;
  }
  std::optional<std::string> fixed = ApplyEdit(raw, it->second.edit);
  if (!fixed.has_value() || *fixed == raw) {
    return std::nullopt;
  }
  return Fix{*std::move(fixed), it->second.count};
}

std::vector<TypoSelfFixStore::Fix> TypoSelfFixStore::FindFixes(
    std::string_view raw, size_t max_fixes) const {
  std::vector<Fix> result;
  std::lock_guard<std::mutex> lock(mutex_);
  // Build 92: the patterns are found by the hashes of the parts of `raw` of
  // their lengths, at the first place.
  std::set<size_t> lengths;
  for (const auto& [hash, entry] : fixes_) {
    lengths.insert(entry.length);
  }
  std::map<uint64_t, size_t> found;  // hash -> the first place in `raw`
  for (const size_t length : lengths) {
    for (size_t pos = 0; length <= raw.size() && pos + length <= raw.size();
         ++pos) {
      const uint64_t hash = HashLocked(raw.substr(pos, length));
      const auto it = fixes_.find(hash);
      if (it != fixes_.end() && it->second.length == length) {
        found.emplace(hash, pos);
      }
    }
  }
  for (const auto& [hash, pos] : found) {
    const Entry& entry = fixes_.at(hash);
    const std::string_view wrong = raw.substr(pos, entry.length);
    const std::optional<std::string> right = ApplyEdit(wrong, entry.edit);
    if (!right.has_value() || *right == wrong) {
      continue;
    }
    std::string fixed(raw);
    fixed.replace(pos, wrong.size(), *right);
    if (std::any_of(result.begin(), result.end(),
                    [&](const Fix& f) { return f.romaji == fixed; })) {
      continue;
    }
    result.push_back({std::move(fixed), entry.count, std::string(wrong)});
  }
  std::stable_sort(result.begin(), result.end(),
                   [](const Fix& a, const Fix& b) { return a.count > b.count; });
  if (result.size() > max_fixes) {
    result.resize(max_fixes);
  }
  return result;
}

void TypoSelfFixStore::Feedback(std::string_view pattern, bool chosen) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = fixes_.find(HashLocked(pattern));
  if (it == fixes_.end() || it->second.length != pattern.size()) {
    return;
  }
  undo_.BeforeChange(mutex_, fixes_, it->first, [this] { SaveLocked(); });
  if (chosen) {
    it->second.count = std::min(kMaxCount, it->second.count + 1);
  } else {
    it->second.count /= 2;
    if (it->second.count <= 0) {
      fixes_.erase(it);
    }
  }
  SaveLocked();
}

bool TypoSelfFixStore::Clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  undo_.Invalidate();
  fixes_.clear();
  whole_fixes_.clear();
  NewSaltLocked();
  return SaveLocked();
}

void TypoSelfFixStore::LoadLocked() {
  fixes_.clear();
  whole_fixes_.clear();
  salt_ = 0;
  bool has_salt = false;
  if (path_.empty()) {
    NewSaltLocked();
    return;
  }
  // Mozlumi (Build 92): the plain lines of Builds before 92, converted after
  // the salt is known.
  std::vector<std::vector<std::string>> plain_lines;
  bool has_plain_lines = false;
  // Mozlumi: InputFileStream/OutputFileStream take UTF-8 paths on Windows
  // too (a user name in Japanese makes the profile path non-ASCII).
  InputFileStream in(path_);
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    const std::vector<std::string> fields = absl::StrSplit(line, '\t');
    if (fields.size() == 2 && fields[0] == kSaltField) {
      uint64_t salt = 0;
      if (!has_salt && fields[1].size() == 16 &&
          absl::SimpleHexAtoi(fields[1], &salt)) {
        salt_ = salt;
        has_salt = true;
      }
      continue;
    }
    if (fields.size() == 7 &&
        (fields[0] == kPatternField || fields[0] == kWholeField)) {
      const bool whole = fields[0] == kWholeField;
      uint64_t hash = 0;
      Entry entry;
      int count = 0;
      if (fields[1].size() != 16 || !absl::SimpleHexAtoi(fields[1], &hash) ||
          !ParseSize(fields[2], &entry.length) ||
          !ParseSize(fields[3], &entry.edit.prefix) ||
          !ParseSize(fields[4], &entry.edit.remove) ||
          !absl::SimpleAtoi(fields[6], &count) || count <= 0) {
        continue;
      }
      entry.edit.insert = fields[5];
      entry.count = std::min(kMaxCount, count);
      const size_t fixed_length =
          entry.length - std::min(entry.length, entry.edit.remove) +
          entry.edit.insert.size();
      if (entry.length == 0 || entry.length > kMaxWholeChars ||
          entry.edit.prefix > entry.length ||
          entry.edit.remove > entry.length - entry.edit.prefix ||
          entry.edit.remove > kMaxEditChars ||
          entry.edit.insert.size() > kMaxEditChars ||
          (entry.edit.remove == 0 && entry.edit.insert.empty()) ||
          (whole ? !IsWholeInputOrEmpty(entry.edit.insert)
                 : (!IsRomajiOrEmpty(entry.edit.insert) ||
                    entry.length < kMinPatternChars ||
                    fixed_length < kMinPatternChars))) {
        continue;
      }
      auto& map = whole ? whole_fixes_ : fixes_;
      if (map.size() < (whole ? kMaxWholeFixes : kMaxPatterns)) {
        map[hash] = std::move(entry);
      }
      continue;
    }
    if (fields.size() == 3) {
      // A plain line of Builds before 92: "wrong right count", or
      // "=typed fix count" for a whole input (Builds 84 to 91).
      has_plain_lines = true;
      plain_lines.push_back(fields);
    }
  }
  // Mozlumi (Build 93): closed before SaveLocked() below. On Windows, the file
  // cannot be replaced (FileUtil::AtomicRename()) while it is open.
  in.close();
  if (!has_salt) {
    // A file of Builds before 92, or a new file: the hashes of the plain
    // lines (none was saved with another salt).
    fixes_.clear();
    whole_fixes_.clear();
    NewSaltLocked();
  }
  for (const std::vector<std::string>& fields : plain_lines) {
    const bool whole = !fields[0].empty() && fields[0][0] == kWholeMark;
    const std::string_view wrong =
        std::string_view(fields[0]).substr(whole ? 1 : 0);
    const std::string_view right = fields[1];
    if (wrong == right) {
      continue;
    }
    // Mozlumi (Build 87): patterns shorter than kMinPatternChars, learned
    // before Build 87, are dropped (and not saved again).
    if (whole ? (!IsWholeInput(wrong) || !IsWholeInput(right) ||
                 whole_fixes_.size() >= kMaxWholeFixes)
              : (!IsRomaji(wrong) || !IsRomaji(right) ||
                 wrong.size() < kMinPatternChars ||
                 right.size() < kMinPatternChars ||
                 fixes_.size() >= kMaxPatterns)) {
      continue;
    }
    int count = 0;
    if (!absl::SimpleAtoi(fields[2], &count) || count <= 0) {
      continue;
    }
    const std::optional<Edit> edit = MakeEdit(wrong, right);
    if (!edit.has_value()) {
      continue;
    }
    (whole ? whole_fixes_ : fixes_)[HashLocked(wrong)] = {
        wrong.size(), *edit, std::min(kMaxCount, count)};
  }
  if (has_plain_lines) {
    // Build 92: the plain lines do not stay in the file.
    SaveLocked();
  }
}

bool TypoSelfFixStore::SaveLocked() const {
  if (path_.empty()) {
    return true;
  }
  const std::string tmp = path_ + ".tmp";
  {
    OutputFileStream out(tmp, std::ios::trunc);
    if (!out) {
      return false;
    }
    out << kSaltField << '\t' << Hex16(salt_) << '\n';
    const auto write = [&](absl::string_view field,
                           const std::map<uint64_t, Entry>& entries) {
      for (const auto& [hash, entry] : entries) {
        out << field << '\t' << Hex16(hash) << '\t' << entry.length << '\t'
            << entry.edit.prefix << '\t' << entry.edit.remove << '\t'
            << entry.edit.insert << '\t' << entry.count << '\n';
      }
    };
    write(kPatternField, fixes_);
    write(kWholeField, whole_fixes_);
    out.close();
    if (!out) {
      return false;
    }
  }
  // Mozlumi: std::rename() does not replace an existing file on Windows, so
  // only the first save survived there. AtomicRename() replaces it.
  if (absl::Status s = FileUtil::AtomicRename(tmp, path_); !s.ok()) {
    LOG(ERROR) << "AtomicRename failed: " << s;
    return false;
  }
  return true;
}

}  // namespace prediction
}  // namespace mozc
