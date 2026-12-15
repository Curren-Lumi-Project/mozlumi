#include "engine/typing_correction_hint.h"

#include <cstddef>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "base/util.h"

namespace mozc {
namespace engine {

std::string TypingCorrectionHint(absl::string_view shown,
                                 absl::string_view fix) {
  if (fix.empty() || fix == shown) {
    return "";
  }
  const std::vector<std::string> chars = Util::SplitStringToUtf8Chars(fix);
  if (chars.size() <= kTypingCorrectionHintChars) {
    return std::string(fix);
  }
  // The first character that differs from the conversion shown.
  const std::vector<std::string> shown_chars =
      Util::SplitStringToUtf8Chars(shown);
  size_t changed = 0;
  while (changed < chars.size() && changed < shown_chars.size() &&
         chars[changed] == shown_chars[changed]) {
    ++changed;
  }
  size_t begin = changed > kTypingCorrectionHintLead
                     ? changed - kTypingCorrectionHintLead
                     : 0;
  const bool head_cut = begin > 0;
  size_t length = kTypingCorrectionHintChars - (head_cut ? 1 : 0);
  if (begin + length > chars.size()) {
    // Near the end: the last characters.
    begin = chars.size() - length;
  }
  const bool tail_cut = begin + length < chars.size();
  if (tail_cut) {
    --length;
  }
  std::string hint = head_cut ? "…" : "";
  for (size_t i = begin; i < begin + length; ++i) {
    hint += chars[i];
  }
  if (tail_cut) {
    hint += "…";
  }
  return hint;
}

}  // namespace engine
}  // namespace mozc
