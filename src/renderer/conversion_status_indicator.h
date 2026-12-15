#ifndef MOZC_RENDERER_CONVERSION_STATUS_INDICATOR_H_
#define MOZC_RENDERER_CONVERSION_STATUS_INDICATOR_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

#include "base/coordinates.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"

namespace mozc::renderer {

// This is the DISPLAY status, not a per-character provenance claim.
enum class ConversionDisplayStatus {
  kHidden,
  kReading,
  kMozc,
  kZenzPending,
  kZenz,
  // Mozlumi: the AI conversion differs and is available as a candidate.
  kAiCandidate,
  // Mozlumi: a typing correction is available as a candidate.
  kTypoCandidate,
  // Mozlumi: one of Mozlumi's own misreading entries is a candidate.
  kMisreadingCandidate,
};

inline ConversionDisplayStatus ResolveConversionDisplayStatus(
    const commands::Output& output) {
  if (!output.has_preedit() || output.preedit().segment_size() == 0) {
    return ConversionDisplayStatus::kHidden;
  }
  if (output.zenz_live_correction_pending()) {
    return ConversionDisplayStatus::kZenzPending;
  }
  // Mozlumi (Build 80): a misreading entry is shown before the AI badges.
  if (!output.mozlumi_misreading_correction().empty()) {
    return ConversionDisplayStatus::kMisreadingCandidate;
  }
  if (output.zenz_live_correction_applied() || output.ai_candidate_applied()) {
    return ConversionDisplayStatus::kZenz;
  }
  if (output.ai_candidate_available()) {
    return ConversionDisplayStatus::kAiCandidate;
  }
  if (output.typing_correction_available()) {
    return ConversionDisplayStatus::kTypoCandidate;
  }
  if (output.live_conversion()) {
    return ConversionDisplayStatus::kMozc;
  }
  // Before live conversion starts, or when the user is composing normally,
  // there is no materialized Mozc/Zenz conversion to attribute.
  return ConversionDisplayStatus::kReading;
}

// Unfocused suggestions are companions to ongoing composition, whether or
// not live conversion has started. Hide only when navigating a focused
// suggestion, conversion, or prediction list.
inline bool ShouldHideConversionStatusForCandidate(
    const commands::Output& output, bool candidate_window_visible) {
  if (!candidate_window_visible) return false;
  // Mozlumi: keep the AI badges while choosing a candidate, so that the user
  // can see that the AI result is in the list (placed beside the list).
  if (output.ai_candidate_available() || output.ai_candidate_applied() ||
      output.typing_correction_available() ||
      !output.mozlumi_misreading_correction().empty()) {
    return false;
  }
  if (output.has_candidate_window()) {
    const auto& candidate = output.candidate_window();
    if (candidate.has_category() &&
        candidate.category() == commands::SUGGESTION &&
        candidate.candidate_size() > 0 &&
        !candidate.has_focused_index()) {
      return false;
    }
  }
  return true;
}

// Mozlumi: the text shown after the label on the badge. The correct reading
// for a misreading entry, the typo fix (Build 100) for a typo fix, otherwise
// the differing AI words (as before).
inline const std::string& ConversionStatusHint(ConversionDisplayStatus status,
                                               const commands::Output& output) {
  if (status == ConversionDisplayStatus::kMisreadingCandidate) {
    return output.mozlumi_misreading_correction();
  }
  if (status == ConversionDisplayStatus::kTypoCandidate) {
    return output.typing_correction_hint();
  }
  return output.ai_candidate_hint();
}

// Mozlumi (1.3.7 Build 101): whether the badge shows the typo fix itself
// ("補正：..."), for the debug log of the session (only true or false is
// logged): the badge is turned on and shows text, the typo badge is the one
// shown (not an AI badge or a misreading badge), and it has the fix.
inline bool ConversionStatusShowsTypoFix(const commands::Output& output,
                                         const config::Config& config) {
  if (!config.show_conversion_status_indicator()) return false;
  const auto& style = config.conversion_status_indicator_style();
  if (style.label() != config::Config::CONVERSION_STATUS_FULL_LABEL ||
      style.shape() == config::Config::CONVERSION_STATUS_CIRCLE) {
    return false;
  }
  const ConversionDisplayStatus status = ResolveConversionDisplayStatus(output);
  return status == ConversionDisplayStatus::kTypoCandidate &&
         !ConversionStatusHint(status, output).empty();
}

inline uint32_t ConversionStatusColor(
    ConversionDisplayStatus status,
    const config::Config::ConversionStatusIndicatorStyle& style) {
  switch (status) {
    case ConversionDisplayStatus::kMozc: return style.mozc_color();
    case ConversionDisplayStatus::kZenzPending: return style.zenz_pending_color();
    case ConversionDisplayStatus::kZenz: return style.zenz_color();
    case ConversionDisplayStatus::kAiCandidate:
      return style.ai_candidate_color();
    case ConversionDisplayStatus::kTypoCandidate:
      return style.typo_candidate_color();
    case ConversionDisplayStatus::kMisreadingCandidate:
      return style.misreading_candidate_color();
    case ConversionDisplayStatus::kReading: return style.reading_color();
    case ConversionDisplayStatus::kHidden: return style.reading_color();
  }
  return style.reading_color();
}

// Reduce only the displayed full-name label in vertical writing.  Circle
// badges render a symbol even when FULL_LABEL is configured.  Font size remains
// a user preference in points; 2 is a logical-pixel (DIP) rendering adjustment.
inline int ConversionStatusVerticalFullLabelFontReduction(
    const config::Config::ConversionStatusIndicatorStyle& style,
    bool vertical) {
  return vertical &&
                 style.label() == config::Config::CONVERSION_STATUS_FULL_LABEL &&
                 style.shape() != config::Config::CONVERSION_STATUS_CIRCLE
             ? 2
             : 0;
}

// Mozlumi (Build 86): the composition to keep the indicator off, in
// horizontal writing. The preedit rectangle of the candidate window is only
// the character at its anchor (applications answer one character at a time),
// so the indicator placed beside it covered the rest of the composition.
// `first` and `last` are the rectangles of the first and the last characters.
// On one line, `text` covers them and `anchor`. When the composition goes on
// to other lines, `text` is the first line from the first character to the
// right of `work`, and `lines` covers all its lines across `work`, so that the
// indicator goes only above or below it.
// Build 92: when `first` and `last` do not fit `anchor` (the anchor is not
// on their lines, the last character is above the first one, or either is
// out of `work` vertically or horizontally to the left), they are not used
// and `text` is `anchor` alone, as before Build 86.
struct ConversionStatusComposition {
  Rect text;
  bool multiline = false;
  Rect lines;
};

inline ConversionStatusComposition GetConversionStatusComposition(
    const Rect& anchor, const Rect& first, const Rect& last, const Rect& work) {
  ConversionStatusComposition result;
  const auto in_work = [&](const Rect& r) {
    return r.Top() >= work.Top() && r.Bottom() <= work.Bottom() &&
           r.Left() >= work.Left() && r.Left() < work.Right();
  };
  const int anchor_middle = anchor.Top() + anchor.Height() / 2;
  if (!in_work(first) || !in_work(last) || last.Top() < first.Top() ||
      anchor_middle < first.Top() || anchor_middle > last.Bottom()) {
    result.text = anchor;
    return result;
  }
  const int top = std::min({anchor.Top(), first.Top(), last.Top()});
  const int bottom = std::max({anchor.Bottom(), first.Bottom(), last.Bottom()});
  if (first.Top() < last.Bottom() && last.Top() < first.Bottom()) {
    const int left = std::min({anchor.Left(), first.Left(), last.Left()});
    const int right = std::max({anchor.Right(), first.Right(), last.Right()});
    result.text = Rect(left, top, right - left, bottom - top);
    return result;
  }
  result.multiline = true;
  result.text = Rect(first.Left(), first.Top(),
                     std::max(0, work.Right() - first.Left()), first.Height());
  result.lines = Rect(work.Left(), top, work.Width(), bottom - top);
  return result;
}

// All rectangles use the Mozc top-left screen coordinate system. The placement
// never covers the composition, ruby or candidate obstacle. The caller may
// omit the ruby/obstacle rectangles. Return false rather than covering text.
// Mozlumi (Build 86): `lines` (optional) is the area of a composition on more
// lines (ConversionStatusComposition::lines); "below" is below it, and
// "above" is above it (Build 92).
inline bool PlaceConversionStatusIndicator(
    const Rect& preedit, const Rect* ruby, const Rect* obstacle,
    const Rect& work, const Size& size, bool vertical,
    const config::Config::ConversionStatusIndicatorStyle& style, Rect* result,
    const Rect* lines = nullptr) {
  if (result == nullptr || work.Width() <= 0 || work.Height() <= 0 ||
      size.width <= 0 || size.height <= 0 ||
      size.width > work.Width() || size.height > work.Height()) {
    return false;
  }
  const int gap = std::clamp(static_cast<int>(style.gap()), 0, 60);
  const int dx = std::clamp(style.offset_x(), -100, 100);
  const int dy = std::clamp(style.offset_y(), -100, 100);
  const auto intersects = [](const Rect& a, const Rect& b) {
    return a.Left() < b.Right() && b.Left() < a.Right() &&
           a.Top() < b.Bottom() && b.Top() < a.Bottom();
  };
  const auto check = [&](int x, int y) {
    Rect rect(x + dx, y + dy, size.width, size.height);
    if (rect.Left() < work.Left() || rect.Right() > work.Right() ||
        rect.Top() < work.Top() || rect.Bottom() > work.Bottom() ||
        intersects(rect, preedit) ||
        (lines != nullptr && intersects(rect, *lines)) ||
        (ruby != nullptr && intersects(rect, *ruby)) ||
        (obstacle != nullptr && intersects(rect, *obstacle))) {
      return false;
    }
    *result = rect;
    return true;
  };
  const int below_y = (lines != nullptr ? lines->Bottom() : preedit.Bottom()) + gap;
  const int above_y =
      (lines != nullptr ? lines->Top() : preedit.Top()) - size.height - gap;
  const auto above_preedit = [&]() { return check(preedit.Left(), above_y); };
  const auto below_preedit = [&]() { return check(preedit.Left(), below_y); };
  // Center the indicator *only when it follows the ruby reading axis*:
  // horizontally beside the ruby in horizontal writing, or below the ruby
  // in vertical writing.  Other placements retain their leading-edge
  // anchors (including ruby-above and all preedit-based placements).
  // check() applies the user-configured x/y offsets after this alignment.
  const auto centered_x_on_ruby = [&]() {
    return ruby->Left() + (ruby->Width() - size.width) / 2;
  };
  const auto centered_y_on_ruby = [&]() {
    return ruby->Top() + (ruby->Height() - size.height) / 2;
  };
  // In vertical writing, the reading direction flows downward within a
  // column.  Thus "beside ruby" follows the ruby column (below it), while
  // "above ruby" means outside the ruby column (right, then left).
  const auto ruby_side = [&]() {
    if (!ruby) return false;
    if (vertical) {
      return check(centered_x_on_ruby(), ruby->Bottom() + gap);
    }
    return check(ruby->Right() + gap, centered_y_on_ruby()) ||
           check(ruby->Left() - size.width - gap, centered_y_on_ruby());
  };
  const auto ruby_above = [&]() {
    if (!ruby) return false;
    if (vertical) {
      return check(ruby->Right() + gap, ruby->Top()) ||
             check(ruby->Left() - size.width - gap, ruby->Top());
    }
    return check(ruby->Left(), ruby->Top() - size.height - gap);
  };
  const auto preedit_side = [&]() { return check(preedit.Right() + gap, preedit.Top()) ||
                                           check(preedit.Left() - size.width - gap, preedit.Top()); };
  // For explicit placement, stay on the requested side. An obstacle may
  // require horizontal adjustment, but must not silently turn "below" into
  // "above" (or vice versa). Returning false hides an unplaceable indicator.
  const auto on_requested_row = [&](int x, int y) {
    if (check(x, y)) return true;
    if (ruby && (check(ruby->Right() + gap, y) ||
                 check(ruby->Left() - size.width - gap, y))) {
      return true;
    }
    return obstacle &&
           (check(obstacle->Right() + gap, y) ||
            check(obstacle->Left() - size.width - gap, y));
  };
  switch (style.placement()) {
    case config::Config::CONVERSION_STATUS_RUBY_SIDE:
      return ruby ? ruby_side()
                  : (vertical ? below_preedit() : preedit_side());
    case config::Config::CONVERSION_STATUS_RUBY_ABOVE:
      if (vertical) return ruby ? ruby_above() : preedit_side();
      return ruby ? on_requested_row(ruby->Left(),
                          ruby->Top() - size.height - gap)
                  : on_requested_row(preedit.Left(), above_y);
    case config::Config::CONVERSION_STATUS_PREEDIT_ABOVE:
      return on_requested_row(preedit.Left(), above_y);
    case config::Config::CONVERSION_STATUS_PREEDIT_BELOW:
      return on_requested_row(preedit.Left(), below_y);
    case config::Config::CONVERSION_STATUS_AUTO:
      if (ruby != nullptr && (ruby_side() || ruby_above())) return true;
      if (vertical && preedit_side()) return true;
      if (above_preedit()) return true;
      return below_preedit() || preedit_side();
  }
  return false;
}

}  // namespace mozc::renderer

#endif  // MOZC_RENDERER_CONVERSION_STATUS_INDICATOR_H_
