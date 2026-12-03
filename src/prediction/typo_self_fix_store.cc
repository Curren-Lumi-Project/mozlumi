// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.

#include "prediction/typo_self_fix_store.h"

#include <algorithm>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "base/file_stream.h"
#include "base/file_util.h"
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
// start of its line in the file. Builds before 84 skip such lines (they are
// not romaji).
constexpr char kWholeMark = '=';

bool IsWholeInput(std::string_view s) {
  return !s.empty() && s.size() <= TypoSelfFixStore::kMaxWholeChars &&
         std::all_of(s.begin(), s.end(),
                     [](char c) { return c >= 0x21 && c <= 0x7e; });
}

}  // namespace

TypoSelfFixStore::TypoSelfFixStore(std::string path) : path_(std::move(path)) {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadLocked();
}

TypoSelfFixStore* TypoSelfFixStore::Get() {
  static TypoSelfFixStore* const store = new TypoSelfFixStore(
      FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(), kFileName));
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
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = fixes_.find(pattern->first);
  if (it != fixes_.end() && it->second.first == pattern->second) {
    it->second.second = std::min(kMaxCount, it->second.second + 1);
  } else {
    if (it == fixes_.end() && fixes_.size() >= kMaxPatterns) {
      // Forget the least used one.
      auto least = std::min_element(
          fixes_.begin(), fixes_.end(), [](const auto& a, const auto& b) {
            return a.second.second < b.second.second;
          });
      fixes_.erase(least);
    }
    fixes_[pattern->first] = {pattern->second, 1};
  }
  SaveLocked();
  return true;
}

bool TypoSelfFixStore::LearnWhole(std::string_view typed,
                                  std::string_view committed) {
  if (!IsWholeInput(typed) || !IsWholeInput(committed) || typed == committed) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = whole_fixes_.find(typed);
  if (it != whole_fixes_.end() && it->second.first == committed) {
    it->second.second = std::min(kMaxCount, it->second.second + 1);
  } else {
    if (it == whole_fixes_.end() && whole_fixes_.size() >= kMaxWholeFixes) {
      // Forget the least used one.
      auto least = std::min_element(
          whole_fixes_.begin(), whole_fixes_.end(),
          [](const auto& a, const auto& b) {
            return a.second.second < b.second.second;
          });
      whole_fixes_.erase(least);
    }
    whole_fixes_[std::string(typed)] = {std::string(committed), 1};
  }
  SaveLocked();
  return true;
}

std::optional<TypoSelfFixStore::Fix> TypoSelfFixStore::FindWholeFix(
    std::string_view raw) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = whole_fixes_.find(raw);
  if (it == whole_fixes_.end()) {
    return std::nullopt;
  }
  return Fix{it->second.first, it->second.second};
}

std::vector<TypoSelfFixStore::Fix> TypoSelfFixStore::FindFixes(
    std::string_view raw, size_t max_fixes) const {
  std::vector<Fix> result;
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& [wrong, value] : fixes_) {
    const size_t pos = raw.find(wrong);
    if (pos == std::string_view::npos) {
      continue;
    }
    std::string fixed(raw);
    fixed.replace(pos, wrong.size(), value.first);
    if (std::any_of(result.begin(), result.end(),
                    [&](const Fix& f) { return f.romaji == fixed; })) {
      continue;
    }
    result.push_back({std::move(fixed), value.second, wrong});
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
  auto it = fixes_.find(pattern);
  if (it == fixes_.end()) {
    return;
  }
  if (chosen) {
    it->second.second = std::min(kMaxCount, it->second.second + 1);
  } else {
    it->second.second /= 2;
    if (it->second.second <= 0) {
      fixes_.erase(it);
    }
  }
  SaveLocked();
}

void TypoSelfFixStore::Clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  fixes_.clear();
  whole_fixes_.clear();
  SaveLocked();
}

void TypoSelfFixStore::LoadLocked() {
  fixes_.clear();
  whole_fixes_.clear();
  if (path_.empty()) {
    return;
  }
  // Mozlumi: InputFileStream/OutputFileStream take UTF-8 paths on Windows
  // too (a user name in Japanese makes the profile path non-ASCII).
  InputFileStream in(path_);
  std::string line;
  while (std::getline(in, line)) {
    const size_t tab1 = line.find('\t');
    if (tab1 == std::string::npos) {
      continue;
    }
    const size_t tab2 = line.find('\t', tab1 + 1);
    if (tab2 == std::string::npos) {
      continue;
    }
    // Mozlumi (Build 84): a whole-input fix (LearnWhole()).
    const bool whole = line[0] == kWholeMark;
    const size_t begin = whole ? 1 : 0;
    const std::string wrong = line.substr(begin, tab1 - begin);
    const std::string right = line.substr(tab1 + 1, tab2 - tab1 - 1);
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
    try {
      count = std::stoi(line.substr(tab2 + 1));
    } catch (...) {
      continue;
    }
    if (count > 0) {
      (whole ? whole_fixes_ : fixes_)[wrong] = {right,
                                                std::min(kMaxCount, count)};
    }
  }
}

void TypoSelfFixStore::SaveLocked() const {
  if (path_.empty()) {
    return;
  }
  const std::string tmp = path_ + ".tmp";
  {
    OutputFileStream out(tmp, std::ios::trunc);
    if (!out) {
      return;
    }
    for (const auto& [wrong, value] : fixes_) {
      out << wrong << '\t' << value.first << '\t' << value.second << '\n';
    }
    for (const auto& [typed, value] : whole_fixes_) {
      out << kWholeMark << typed << '\t' << value.first << '\t'
          << value.second << '\n';
    }
    if (!out) {
      return;
    }
  }
  // Mozlumi: std::rename() does not replace an existing file on Windows, so
  // only the first save survived there. AtomicRename() replaces it.
  if (absl::Status s = FileUtil::AtomicRename(tmp, path_); !s.ok()) {
    LOG(ERROR) << "AtomicRename failed: " << s;
  }
}

}  // namespace prediction
}  // namespace mozc
