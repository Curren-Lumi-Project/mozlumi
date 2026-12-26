#ifndef MOZC_ENGINE_STRAY_ROMAJI_FIX_H_
#define MOZC_ENGINE_STRAY_ROMAJI_FIX_H_

#include <cstddef>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"

namespace mozc {
namespace engine {

// Mozlumi (1.3.6 Build 82): typo fixes offered when Enter is pressed on a
// composition with a stray romaji letter.
//
// A user who commits with Enter right after typing often leaves a letter that
// did not become kana: "だkら" (dakara typed as dakra), "ではm" (a comma
// typed as m), "だとそうだけd" (dakedo typed as daked). Instead of committing
// such a composition, the session shows fixes of the letters (EngineConverter::
// AddStrayRomajiFixes). The rules here only decide when to do that and which
// romaji to try; the converter checks and ranks them.

// True when `preedit` (the composition shown) has a lower-case Latin letter
// (half or full width) together with kana, and no upper-case letter (upper
// case means the user types Latin on purpose: "あPI", "API"). Not when the
// letters are only a trailing run of "w" (laughing, "くさｗｗ") and "おk" (OK)
// at the end or before a character that is neither kana nor a letter
// ("おk、", Build 86).
// Mozlumi (Build 94): a word typed in the alphabet on purpose (a run of Latin
// letters with a capital letter, "ChiFi", "PV") and what is before it are not
// looked at: only the letters after the last such word count.
bool HasStrayRomaji(absl::string_view preedit);

// The lower-case Latin letters of `preedit` (half width), in order. Build 94:
// only those after AlphabetWordPrefixLength(preedit).
std::string StrayRomajiLetters(absl::string_view preedit);

// Mozlumi (Build 94): the length in characters of `text` up to the end of its
// last word typed in the alphabet on purpose: a run of Latin letters of the
// same width (half or full) with a capital letter ("まあChiFiしじょう" -> 7).
// 0 when there is none. The typo fixes keep this part as typed and change
// only what follows: the romaji cannot be typed again with the switch back to
// kana. Build 95: a letter of the other width right after the word is not
// part of it (romaji left is shown in full width: "まあChiFiｋら" -> 7).
size_t AlphabetWordPrefixLength(absl::string_view text);

// Mozlumi (Build 95): whether `text` has Latin letters from the character
// `start`.
bool HasLatinFrom(absl::string_view text, size_t start);

// Mozlumi (Build 94): whether `text` has Latin letters (romaji not turned
// into kana) after AlphabetWordPrefixLength(text).
bool HasLatinAfterAlphabetWords(absl::string_view text);

// A stray letter in the segment may be part of a dictionary word. Protect
// it if Mozc expanded a run of Latin letters into a longer ASCII word.
bool HasExpandedLatinWord(absl::string_view key, absl::string_view value);

struct StrayRomajiEdit {
  enum Type {
    kInsertVowel = 0,   // A vowel was not typed ("dakra" -> "dakara").
    kDelete,            // An extra key ("deham" -> "deha").
    kPunctuation,       // A key next to "," or "." ("deham" -> "deha,").
    kSubstitute,        // A neighbor key on QWERTY.
    kTranspose,         // Two keys swapped.
  };
  std::string romaji;
  Type type = kInsertVowel;
  // Smaller is more plausible. Added to the sentence cost after scaling.
  float cost = 1.0f;
  // The typo, for the typing habits (prediction::TypoHabitStore), in the
  // format of prediction::RomanTypoCandidate::edit: "d:<extra key>",
  // "s:<intended><typed>", "t:<typed two keys>". Build 85: a missed vowel has
  // the stray letter too, "i:<letter><vowel>" after it ("i:ka" for "dakra" ->
  // "dakara") and "i:<vowel><letter>" before it, so that the habit of one
  // letter does not move the fixes of the others, and it is counted apart
  // from the "i:<vowel>" of the other typo fixes.
  std::string edit;
};

// Returns one-key fixes of `raw` (the typed romaji) at the positions of the
// letters in `stray_letters` (only those positions, so that few conversions
// are needed), in the order to try: vowel insertions, deletions, punctuation,
// neighbor keys, swaps. `raw` itself and duplicates are not returned. Empty
// when `raw` is longer than 64 bytes or has a byte other than printable ASCII.
std::vector<StrayRomajiEdit> GenerateStrayRomajiEdits(
    absl::string_view raw, absl::string_view stray_letters);

}  // namespace engine
}  // namespace mozc

#endif  // MOZC_ENGINE_STRAY_ROMAJI_FIX_H_
