// Copyright 2026
// Licensed under the same terms as Mozc.

#ifndef MOZC_MAC_CANDIDATE_RECTANGLE_H_
#define MOZC_MAC_CANDIDATE_RECTANGLE_H_

#include "protocol/renderer_command.pb.h"

namespace mozc::mac {

// Mozlumi (1.3.4 Build 70): some applications answer
// attributesForCharacterIndex:lineHeightRectangle: with a line that is not
// where the composition is drawn (for example right after the input field
// grows).  When the application is also asked with
// firstRectForCharacterRange:actualRange: and that answer points to another
// line close by, the rectangle that the candidate window avoids is widened to
// cover both lines, so that the window covers neither of them.
//
// |first_x|, |first_y|, |first_width| and |first_height| are the answer of
// firstRectForCharacterRange:actualRange: in Cocoa screen coordinates (Y grows
// upward from the bottom of the base screen).  |base_height| is the height of
// the base screen.  |rectangle| is in the coordinates of RendererCommand (Y
// grows downward from the top of the base screen).
//
// Returns true if |rectangle| was widened.  |rectangle| is left as it was when
// either answer is empty, when both answers are on the same line, or when the
// second answer is too far away or too tall to be the line of the composition.
bool WidenCandidateRectangle(double first_x, double first_y,
                             double first_width, double first_height,
                             double base_height,
                             commands::RendererCommand::Rectangle *rectangle);

}  // namespace mozc::mac

#endif  // MOZC_MAC_CANDIDATE_RECTANGLE_H_
