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

#include "gui/about_dialog/about_details.h"

#include <QCoreApplication>
#include <QDir>
#include <string>

#include "absl/strings/str_cat.h"
#include "base/file_util.h"
#include "base/process.h"
#include "base/run_level.h"
#include "base/system_util.h"
#include "base/version.h"
#include "gui/about_dialog/model_info.h"
#include "gui/base/util.h"

namespace mozc::gui::about {
namespace {
void defaultLinkActivated(const QString &str) {
  QByteArray utf8 = str.toUtf8();
  Process::OpenBrowser(std::string(utf8.data(), utf8.length()));
}

inline void Replace(QString &str, const char pattern[], const char repl[]) {
  str.replace(QLatin1String(pattern), QLatin1String(repl));
}

inline void Replace(QString &str, const char pattern[], const QString &repl) {
  str.replace(QLatin1String(pattern), repl);
}

}  // namespace

QString ReplaceString(const QString &str) {
  QString replaced(str);
  Replace(replaced, "[ProductName]", GuiUtil::ProductName());

#ifdef GOOGLE_JAPANESE_INPUT_BUILD
  Replace(replaced, "[ProductUrl]", "https://www.google.co.jp/ime/");
  Replace(replaced, "[ForumUrl]",
          "https://support.google.com/gboard/community?hl=ja");
  Replace(replaced, "[ForumName]", QObject::tr("product forum"));
#else  // GOOGLE_JAPANESE_INPUT_BUILD
  // Mozlumi: the product page on カレンラボ, and the repository (issues are
  // not used).
  Replace(replaced, "[ProductUrl]",
          "https://note.curren-lumi.blog/mozlumi-download/");
  Replace(replaced, "[ForumUrl]", "https://github.com/Curren-Lumi-Project/mozlumi");
  Replace(replaced, "[ForumName]", "GitHub");
#endif  // GOOGLE_JAPANESE_INPUT_BUILD

#ifdef __APPLE__
  const std::string credit_filepath = QDir::cleanPath(
      QDir(QCoreApplication::applicationDirPath()).filePath("../../../credits_en.html")).toStdString();
#else
  const std::string credit_filepath =
      FileUtil::JoinPath(SystemUtil::GetDocumentDirectory(), "credits_en.html");
#endif
  Replace(replaced, "credits_en.html", QString::fromStdString(credit_filepath));

  return replaced;
}

QString ModelText() {
  const QDir app(QCoreApplication::applicationDirPath());
#ifdef __APPLE__
  // Each settings tool is nested in the parent app's Resources.
  // Resolve its sibling runtime even when inspecting an unpacked package.
  const std::string runtime =
      QDir::cleanPath(app.filePath("../../../ZenzRuntime")).toStdString();
  const std::string notices;
#else
  const std::string runtime = app.absolutePath().toStdString();
#ifdef _WIN32
  const std::string notices = app.filePath("licenses").toStdString();
#else
  const std::string notices = SystemUtil::GetDocumentDirectory();
#endif
#endif
  switch (GetBundledModel(runtime, notices)) {
    case BundledModel::kCurrenV2Small:
      return QCoreApplication::translate(
          "AboutDialog",
          "AI model: Curren v2 small (fine-tuned by Curren Lumi Project from "
          "zenz-v3.2-small, CC BY-SA 4.0)");
    case BundledModel::kZenzV32Small:
      return QCoreApplication::translate(
          "AboutDialog", "AI model: zenz-v3.2-small (Miwa-Keita, CC BY-SA 4.0)");
    case BundledModel::kUnknown:
      return {};
  }
  return {};
}

QString VersionText() {
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
  const std::string version_info = "(" + Version::GetMozcVersion() + ")";
#else  // GOOGLE_JAPANESE_INPUT_BUILD
  const std::string version_info = absl::StrCat(
      Version::GetMozkeyReleaseVersion(), " (Build ",
      Version::GetMozlumiBuild(), ")");
#endif  // GOOGLE_JAPANESE_INPUT_BUILD
  return QString::fromStdString(version_info);
}

void OpenLink(const QString &link, LinkCallbackInterface* callback) {
  // we don't activate the link if about dialog is running as root
  if (!RunLevel::IsValidClientRunLevel()) {
    return;
  }
  if (callback != nullptr) {
    callback->linkActivated(link);
  } else {
    defaultLinkActivated(link);
  }
}

}  // namespace mozc::gui::about
