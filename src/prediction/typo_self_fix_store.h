// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.

#ifndef MOZC_PREDICTION_TYPO_SELF_FIX_STORE_H_
#define MOZC_PREDICTION_TYPO_SELF_FIX_STORE_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "prediction/typo_learning_undo.h"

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
// input, e.g. the Enter fix of stray romaji "dakedo" for "daked". Only the
// same whole input gets it back (FindWholeFix()); it is not a pattern for
// other inputs.
//
// Mozlumi (Build 92): what the user typed is not kept as it is, also in the
// file. A wrong pattern and a whole input are kept as a hash (with a random
// salt of the file) and the length, and the fix as the edit of at most
// kMaxEditChars keys (Edit: where, how many keys go, which keys come). The
// fix is rebuilt from the input when the same pattern or input is typed
// again. The plain lines of the files of older builds are converted when the
// file is loaded, and saved again without them.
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
  // previous one. Returns true if learned. Build 92: only when they differ by
  // at most kMaxEditChars keys at one place (the Enter fixes of stray romaji
  // change one key, or swap two).
  bool LearnWhole(std::string_view typed, std::string_view committed);

  // Mozlumi (Build 84): the fix the user chose for exactly the whole input
  // `raw`, if any.
  std::optional<Fix> FindWholeFix(std::string_view raw) const;

  // Mozlumi (Build 69): forgets everything learned, also in the file. Called
  // when the user clears the learning ("学習履歴のクリア"). Build 92: the salt
  // is also made again.
  bool Clear();

 private:
  // Mozlumi (Build 92): `to` is `from` with `remove` bytes after the first
  // `prefix` bytes replaced with `insert`.
  struct Edit {
    size_t prefix = 0;
    size_t remove = 0;
    std::string insert;
    bool operator==(const Edit& other) const = default;
  };
  struct Entry {
    size_t length = 0;  // The length of the wrong pattern or the input.
    Edit edit;
    int count = 0;
  };

  // The edit from `from` to `to`, if it changes at most kMaxEditChars keys.
  static std::optional<Edit> MakeEdit(std::string_view from,
                                      std::string_view to);
  // `from` with `edit`, or nullopt when it does not fit.
  static std::optional<std::string> ApplyEdit(std::string_view from,
                                              const Edit& edit);
  uint64_t HashLocked(std::string_view text) const;
  void NewSaltLocked();
  void LoadLocked();
  bool SaveLocked() const;

  std::string path_;
  mutable std::mutex mutex_;
  TypoLearningUndo undo_;
  uint64_t salt_ = 0;
  // hash of the wrong pattern -> the fix
  std::map<uint64_t, Entry> fixes_;
  // Mozlumi (Build 84): hash of the whole typed input -> the fix
  std::map<uint64_t, Entry> whole_fixes_;
};

}  // namespace prediction
}  // namespace mozc

#endif  // MOZC_PREDICTION_TYPO_SELF_FIX_STORE_H_
