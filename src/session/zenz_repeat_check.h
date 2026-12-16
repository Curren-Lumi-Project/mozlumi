// Copyright 2026
// Licensed under the same terms as Mozc.

#ifndef MOZC_SESSION_ZENZ_REPEAT_CHECK_H_
#define MOZC_SESSION_ZENZ_REPEAT_CHECK_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"

namespace mozc {
namespace session {

// Mozlumi: Zenz (zenz-v3.2-small) tends to make a word the same as a word of
// the same reading before or after it: "同期してたら同期がした" for
// "どうきしてたらどうきがした" (eval/zenz_cases_20261125c.tsv). When the AI
// conversion changes a word into a word that is also in the sentence or in
// the preceding text, the change is judged again without the other word: the
// preceding text is cut after it, and the text after the segment is left out.
// Then Zenz chose the right words, also for a sentence that really repeats a
// word (eval/zenz_cases_20261125d.tsv, 2026-11-25).
//
// The normal conversion can be wrong too ("動機" for "どうき" where "動悸" is
// right), so Zenz also writes its own answer without the other word, and the
// best of the three is taken (Build 58).

// One segment of the conversion compared by the AI rank, in order.
struct ZenzRankPart {
  // Index into the conversion segments (as ExternalSegmentCandidate).
  size_t segment_index = 0;
  std::string key;
  std::string mozc_value;
  std::string ai_value;
  // True when the AI conversion changes this segment.
  bool changed = false;
};

// A changed segment to judge again.
struct ZenzRepeatCheck {
  size_t segment_index = 0;
  std::string key;
  std::string mozc_value;
  std::string ai_value;
  // The text before the segment (the preceding text and the AI conversion
  // before it), cut after the other word when it is there.
  std::string left_context;
};

// The scores (log-probabilities; larger is better) of a check, with the same
// prompt: the reading and the value, and what Zenz writes after it.
struct ZenzRepeatCheckScores {
  double mozc = 0.0;
  // std::nullopt when the job failed.
  std::optional<double> ai;
  // Zenz's own answer; std::nullopt when the job failed or the answer is not
  // usable.
  std::optional<double> local;
  std::string local_value;
};

// The value to put first for the checked segment: the AI conversion or Zenz's
// own answer, whichever is better, when it is better than the normal
// conversion by `margin`. Empty to keep the normal conversion.
std::string ChooseZenzRepeatCheckValue(const ZenzRepeatCheck& check,
                                       const ZenzRepeatCheckScores& scores,
                                       double margin);

// The part of `ai_value` that differs from `mozc_value`: the common beginning
// and end (whole characters) are removed. "同期してたら" and "動悸してたら"
// give "動悸".
std::string ZenzChangedWord(absl::string_view mozc_value,
                            absl::string_view ai_value);

// The changed segments of `parts` whose new word (2 characters or more, with
// kanji or katakana) is also in `left_context` or in the AI conversion of the
// other parts. At most `max_checks`, from the beginning.
std::vector<ZenzRepeatCheck> FindZenzRepeatChecks(
    absl::string_view left_context, absl::Span<const ZenzRankPart> parts,
    size_t max_checks);

// Mozlumi (Build 60): Zenz and the normal conversion can also both copy a word
// from the text before it, e.g. "高校の肛門" after "みと肛門クリニック". An
// unchanged segment whose leading word (kanji, 2 characters or more) is also
// in the text before it is judged again the same way: Zenz writes its own
// answer without the other word, and the answer is put first when it changes
// only that word and is better by the margin.
struct ZenzSameWordCheck {
  size_t segment_index = 0;
  std::string key;
  // The conversion of the segment (the normal conversion and the AI agree).
  std::string value;
  // The leading word of `value`, also found in the text before it.
  std::string word;
  // The text before the segment, cut after that word.
  std::string left_context;
};

// The leading kanji and katakana of `value`: "肛門から" gives "肛門".
std::string ZenzLeadingWord(absl::string_view value);

// The unchanged segments of `parts` whose leading word (2 characters or more,
// with kanji) is also in `left_context` or in the parts before it. At most
// `max_checks`, from the beginning.
std::vector<ZenzSameWordCheck> FindZenzSameWordChecks(
    absl::string_view left_context, absl::Span<const ZenzRankPart> parts,
    size_t max_checks);

// True when `answer` changes only the leading word of the segment: it does not
// begin with the word, and it keeps the rest ("校門から" for "肛門から").
bool IsZenzSameWordAnswer(const ZenzSameWordCheck& check,
                          absl::string_view answer);

// Mozlumi (Build 77): true when the AI answer writes a segment that the normal
// conversion writes with kanji in kana only ("夜が" -> "ヨガ", "指す" -> "さす",
// "買ってんだろうけど" -> "かってんだろうけど"). Such an answer is not put
// first. An answer that keeps some kanji ("日本を" -> "に本を") is not.
bool IsZenzKanaOnlyAnswer(absl::string_view mozc_value,
                          absl::string_view ai_value);

// Mozlumi (Build 94): the AI is sure enough (the whole AI conversion scores at
// least this much higher) to put first a kana-only answer that is the reading
// of the segment itself. Measured on eval/kayo-20261205 and the earlier
// cases (168 sentences): "あるの通って" -> "あるのかよって" 7.52, "マジ通って"
// -> "マジかよって" 11.81; the kana answers kept out were 1.45 or lower
// ("指す" -> "さす").
inline constexpr double kZenzKanaReadingPromoteMargin = 3.0;

// Mozlumi (Build 94): true when the AI answer of a segment is kept out of the
// first place: a kana-only answer (IsZenzKanaOnlyAnswer()), unless it is the
// reading of the segment (`key`) itself and `margin` (the score difference of
// the whole conversions) is at least kZenzKanaReadingPromoteMargin. "通って"
// -> "かよって" (key "かよって") with 7.52 is put first; "夜が明けた" ->
// "ヨガあけた" (key "よがあけた", 6.46) stays out.
// Mozlumi (1.3.7 Build 103): always kept out while a typo fix is a candidate
// (`typo_fix_offered`). The reading of a mistyped text ("さかなえおたべる")
// scores far above its broken conversion (13.76 on 2026-12-15), so it was put
// first, before the fixes, and the badge showed "AI" instead of the fix.
bool IsZenzKanaOnlyAnswerKeptOut(absl::string_view key,
                                 absl::string_view mozc_value,
                                 absl::string_view ai_value, double margin,
                                 bool typo_fix_offered = false);

// Mozlumi (1.3.7 Build 103): true when the AI conversion changes at least one
// segment (ZenzRankPart::changed) and writes every changed segment in kana
// only (IsZenzKanaOnlyAnswer()): "学校" -> "がっこう". Such an AI conversion
// is still a candidate, but gets no badge of its own ("AI候補：がっこう"):
// the kana is among the candidates anyway. When the AI rank puts it first
// (IsZenzKanaOnlyAnswerKeptOut()), the badge shows "AI" as before.
bool AreZenzChangesKanaOnly(const std::vector<ZenzRankPart>& parts);

// Mozlumi (Build 99): with a reading of at most this many characters (the
// whole conversion), the AI conversion needs kZenzShortReadingExtraMargin
// more to go first. In zenz_debug.log of 2026-12-10 to 12-13, the user chose
// another candidate or cancelled right after the AI conversion went first in
// 14 of 35 such short readings (28 of 167 longer ones), and in 4 of 5 of them
// with a margin below 1.0 (3 of 24 longer ones).
inline constexpr size_t kZenzShortReadingChars = 3;
inline constexpr double kZenzShortReadingExtraMargin = 0.5;

// Mozlumi (Build 99): the margin the AI conversion of `key` (the reading of
// the whole conversion) needs to go first: `base_margin` (the setting),
// raised by kZenzShortReadingExtraMargin when the reading has at most
// kZenzShortReadingChars characters. An empty reading keeps `base_margin`.
double ZenzRankPromoteMargin(double base_margin, absl::string_view key);

// Mozlumi (1.3.7 Build 104): with "押したときに見えていた候補で確定する"
// (Config::ENTER_COMMIT_SHOWN), an Enter that comes less than
// kAiFirstUnseenMsec after the AI conversion went first was pressed for the
// conversion shown before it. The AI conversion goes first 0.11-0.30 s after
// the conversion, and on 2026-12-15 (Build 103, debug log) Enter came 0.08,
// 0.24 and 0.25 s after it. Only when the Enter is the first key after the
// change (`keys_since` = 1): another key in between (moving the focus,
// typing) means what is shown has changed again, and no key means the
// application committed it.
inline constexpr int64_t kAiFirstUnseenMsec = 300;
bool IsAiFirstUnseenAtCommit(int64_t msec_since, uint32_t keys_since);

}  // namespace session
}  // namespace mozc

#endif  // MOZC_SESSION_ZENZ_REPEAT_CHECK_H_
