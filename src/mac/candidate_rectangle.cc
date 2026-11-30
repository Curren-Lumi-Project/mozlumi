// Copyright 2026
// Licensed under the same terms as Mozc.

#include "mac/candidate_rectangle.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "protocol/renderer_command.pb.h"

namespace mozc::mac {
namespace {

// The second answer is used only when it is this close to the first one, and
// only when it is not taller than this: at least this many pixels, or this
// many lines.
constexpr double kMinWidenLimit = 100.0;
constexpr double kWidenLimitLines = 4.0;

}  // namespace

bool WidenCandidateRectangle(double first_x, double first_y,
                             double first_width, double first_height,
                             double base_height,
                             commands::RendererCommand::Rectangle *rectangle) {
  if (rectangle == nullptr || base_height <= 0) {
    return false;
  }
  // The application did not answer.
  if (first_height <= 0 || first_width < 0 ||
      (first_x == 0 && first_y == 0)) {
    return false;
  }
  const double top = rectangle->top();
  const double bottom = rectangle->bottom();
  if (bottom <= top) {
    return false;
  }

  const double line = std::max(1.0, bottom - top);
  const double limit = std::max(kMinWidenLimit, kWidenLimitLines * line);
  if (first_height > limit) {
    return false;
  }

  const double first_bottom = base_height - first_y;
  const double first_top = first_bottom - first_height;

  // Both answers are on the same line.  Lines of different heights are
  // compared by their centers.
  const double distance =
      std::abs((first_top + first_bottom) / 2 - (top + bottom) / 2);
  if (distance < std::max(line, first_height) / 2) {
    return false;
  }
  // Too far away to be the line of the composition.
  if (distance > limit) {
    return false;
  }

  rectangle->set_top(std::min<int32_t>(
      rectangle->top(), static_cast<int32_t>(std::floor(first_top))));
  rectangle->set_bottom(std::max<int32_t>(
      rectangle->bottom(), static_cast<int32_t>(std::ceil(first_bottom))));
  return true;
}

}  // namespace mozc::mac
