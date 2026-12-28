// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

// The main function of configure dialog for Mozc.

#include <QApplication>
#include <QDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <memory>
#include <QStringList>
#include <QtGui>
#include <string>

#include "base/system_util.h"
#include "gui/base/singleton_window_helper.h"
#include "gui/base/util.h"
#include "gui/config_dialog/config_dialog.h"

#include "gui/config_dialog/settings_window.h"

// Q_INIT_RESOURCE needs to resolve the generated symbols in the global namespace.
static void LoadSettingsResources() {
  Q_INIT_RESOURCE(qrc_config_dialog);
  Q_INIT_RESOURCE(qrc_about_dialog);
}

namespace mozc::gui {
std::unique_ptr<ConfigDialog> CreateSettingsWindow(
    SingletonWindowHelper& helper, SettingsStart start, ConfigDialog::LoginItems login) {
  if (helper.FindPreviousWindow()) {
#ifdef _WIN32
    helper.ActivatePreviousWindow();
#endif
    return nullptr;
  }
  auto dialog = std::make_unique<ConfigDialog>(login);
#ifndef _WIN32
  // The POSIX mutex opens its file with O_TRUNC before attempting F_SETLK.
  // Another launch therefore changes the lock file even if the lock is held.
  // Watch that change instead of trying to read the now empty PID record.
  auto* watcher = new QFileSystemWatcher(dialog.get());
  const QString lock = QString::fromStdString(helper.lock_filename());
  watcher->addPath(lock);
  // If creation is delayed, watch the parent only until the lock returns.
  const QString parent = QFileInfo(lock).absolutePath();
  auto rewatch = [watcher, lock, parent] {
    if (watcher->files().contains(lock)) {
      if (QFileInfo::exists(lock)) return;
      // Linux can keep watching the unlinked inode until ProcessMutex
      // closes its descriptor. Drop that stale watch before re-registering.
      watcher->removePath(lock);
    }
    if (!QFileInfo::exists(lock) && !watcher->directories().contains(parent)) {
      watcher->addPath(parent);
    }
    if (QFileInfo::exists(lock) && watcher->addPath(lock) &&
        watcher->directories().contains(parent)) {
      watcher->removePath(parent);
    }
  };
  QObject::connect(watcher, &QFileSystemWatcher::directoryChanged, dialog.get(),
                   rewatch);
  QObject::connect(watcher, &QFileSystemWatcher::fileChanged, dialog.get(),
                   [window = dialog.get(), rewatch] {
    rewatch();
    if (window->isMinimized()) window->showNormal();
    window->raise();
    window->activateWindow();
  });
#endif
  if (start == SettingsStart::kAbout) dialog->OpenAbout();
  return dialog;
}

int RunSettings(int argc, char* argv[], SettingsStart start) {
  LoadSettingsResources();
  auto app = GuiUtil::InitQt(argc, argv);
  GuiUtil::InstallTranslator("config_dialog");
  GuiUtil::InstallTranslator("keymap");
  GuiUtil::InstallTranslator("about_dialog");
  SingletonWindowHelper helper("config_dialog." + SystemUtil::GetDesktopNameAsString());
  auto window = CreateSettingsWindow(helper, start, ConfigDialog::LoginItems::kSystem);
  if (!window) return -1;
  window->show();
  window->raise();
  return app->exec();
}
}  // namespace mozc::gui

int RunConfigDialog(int argc, char *argv[]) {
  return mozc::gui::RunSettings(argc, argv, mozc::gui::SettingsStart::kTyping);
}
