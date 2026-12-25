// Copyright 2026 Curren Lumi Project
// Licensed under the same terms as Mozc.

#ifndef MOZC_GUI_ABOUT_DIALOG_MODEL_INFO_H_
#define MOZC_GUI_ABOUT_DIALOG_MODEL_INFO_H_

#include "absl/strings/string_view.h"

namespace mozc::gui {

enum class BundledModel { kUnknown, kCurrenV2Small, kZenzV32Small };

// Use the package's own records and model file, never a user profile.
BundledModel GetBundledModel(absl::string_view runtime_dir,
                             absl::string_view notices_dir);

}  // namespace mozc::gui

#endif  // MOZC_GUI_ABOUT_DIALOG_MODEL_INFO_H_
