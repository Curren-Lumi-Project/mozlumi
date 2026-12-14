#ifndef MOZC_ENGINE_TYPING_CORRECTION_HINT_H_
#define MOZC_ENGINE_TYPING_CORRECTION_HINT_H_

#include <cstddef>
#include <string>

#include "absl/strings/string_view.h"

namespace mozc {
namespace engine {

// Mozlumi (1.3.6 Build 100): the text shown on the purple conversion status
// badge ("補正：…") when a typo fix is offered in the candidates. Until Build 99
// the badge said only "補正あり", and the user often typed the input again
// instead of choosing the fix that was already in the list (44 of the 115
// inputs typed again from 12/10 to 12/14 had a fix offered, in the debug log).

inline constexpr size_t kTypingCorrectionHintChars = 12;
inline constexpr size_t kTypingCorrectionHintLead = 2;

// The fix `fix` as shown on the badge, for the conversion `shown`. The whole
// fix when it has at most kTypingCorrectionHintChars characters. Otherwise
// that many characters, "…" for the cut parts included, from
// kTypingCorrectionHintLead characters before the first character that
// differs from `shown` (the last characters when that is near the end).
// Empty when `fix` is empty or the same as `shown`.
std::string TypingCorrectionHint(absl::string_view shown,
                                 absl::string_view fix);

}  // namespace engine
}  // namespace mozc

#endif  // MOZC_ENGINE_TYPING_CORRECTION_HINT_H_
