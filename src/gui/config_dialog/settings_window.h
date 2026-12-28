// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.
#ifndef MOZC_GUI_CONFIG_DIALOG_SETTINGS_WINDOW_H_
#define MOZC_GUI_CONFIG_DIALOG_SETTINGS_WINDOW_H_

#include <memory>

#include "gui/config_dialog/config_dialog.h"

namespace mozc::gui {
class SingletonWindowHelper;

enum class SettingsStart { kTyping, kAbout };
std::unique_ptr<ConfigDialog> CreateSettingsWindow(
    SingletonWindowHelper& helper, SettingsStart start, ConfigDialog::LoginItems login);
int RunSettings(int argc, char* argv[], SettingsStart start);
}  // namespace mozc::gui
#endif  // MOZC_GUI_CONFIG_DIALOG_SETTINGS_WINDOW_H_
