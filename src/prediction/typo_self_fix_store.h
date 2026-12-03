// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.

#ifndef MOZC_PREDICTION_TYPO_SELF_FIX_STORE_H_
#define MOZC_PREDICTION_TYPO_SELF_FIX_STORE_H_

#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mozc {
namespace prediction {

// Mozlumi: typos the user fixed by typing again. When a converted romaji
// input was edited by one or two keys before committing (for example,
// "issunn" converted to 一寸, then retyped as "issyunn" for 一瞬), the edited
// part with a few keys around it is remembered ("issunn" -> "issyunn"). The
// next time the input contains it, the fix is offered as a candidate even if
// the conversion of the input itself looks natural.
//
// Mozlumi (Build 87): a pattern has at least kMinPatternChars (6) keys; an
// edit at the end of the input takes more keys before it. A short pattern
// such as an ending ("kedo" -> "kede") matched too many inputs where the
// typed text was right. A fix that is offered and not chosen loses half its
// count (Feedback()), so that a wrong one goes away by itself.
//
// Mozlumi (Build 84): it also remembers the fix the user chose for a whole
// input, e.g. the Enter fix of stray romaji "dakedo" for "daked" (stored as
// the whole typed input and the whole fix). Only the same whole input gets it
// back (FindWholeFix()); it is not a pattern for other inputs.
class TypoSelfFixStore {
 public:
  static constexpr size_t kContextChars = 3;
  static constexpr size_t kMinPatternChars = 6;
  static constexpr size_t kMaxEditChars = 2;
  static constexpr size_t kMaxPatterns = 200;
  static constexpr int kMaxCount = 20;
  static constexpr size_t kMaxWholeFixes = 200;
  static constexpr size_t kMaxWholeChars = 80;

  struct Fix {
    std::string romaji;  // The whole input with the fix applied.
    int count = 0;       // How many times the user made this fix.
    // Mozlumi (Build 87): the wrong pattern found in the input (FindFixes()),
    // for Feedback(). Empty for FindWholeFix().
    std::string pattern;
  };

  // `path` is the file to load from and save to. An empty path keeps the
  // fixes in memory only.
  explicit TypoSelfFixStore(std::string path);
  TypoSelfFixStore(const TypoSelfFixStore&) = delete;
  TypoSelfFixStore& operator=(const TypoSelfFixStore&) = delete;

  // The store shared by the converter process, saved in the user profile
  // directory.
  static TypoSelfFixStore* Get();

  // The remembered pattern for `typed` retyped as `committed`, or nullopt
  // when they differ by more than a small local edit.
  static std::optional<std::pair<std::string, std::string>> ExtractPattern(
      std::string_view typed, std::string_view committed);

  // Learns the pattern of `typed` retyped as `committed`. Returns true if
  // one was learned.
  bool Learn(std::string_view typed, std::string_view committed);

  // Fixes for the romaji input `raw`, most frequent first.
  std::vector<Fix> FindFixes(std::string_view raw, size_t max_fixes) const;

  // Mozlumi (Build 87): the fix of the wrong `pattern` (Fix::pattern) was
  // offered, and the user committed it (`chosen`: the count goes up by one)
  // or something else (the count is halved, and the pattern is forgotten at
  // 0).
  void Feedback(std::string_view pattern, bool chosen);

  // Mozlumi (Build 84): learns that the user chose `committed` for the whole
  // input `typed` (both printable ASCII without spaces, at most
  // kMaxWholeChars bytes). Another choice for the same input replaces the
  // previous one. Returns true if learned.
  bool LearnWhole(std::string_view typed, std::string_view committed);

  // Mozlumi (Build 84): the fix the user chose for exactly the whole input
  // `raw`, if any.
  std::optional<Fix> FindWholeFix(std::string_view raw) const;

  // Mozlumi (Build 69): forgets everything learned, also in the file. Called
  // when the user clears the learning ("学習履歴のクリア").
  void Clear();

 private:
  void LoadLocked();
  void SaveLocked() const;

  const std::string path_;
  mutable std::mutex mutex_;
  // wrong pattern -> (right pattern, count)
  std::map<std::string, std::pair<std::string, int>, std::less<>> fixes_;
  // Mozlumi (Build 84): whole typed input -> (whole fix, count)
  std::map<std::string, std::pair<std::string, int>, std::less<>> whole_fixes_;
};

}  // namespace prediction
}  // namespace mozc

#endif  // MOZC_PREDICTION_TYPO_SELF_FIX_STORE_H_
