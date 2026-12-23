#ifndef MOZC_GUI_UPDATE_DIALOG_LINUX_UPDATE_H_
#define MOZC_GUI_UPDATE_DIALOG_LINUX_UPDATE_H_

#include <functional>

#include <QByteArray>
#include <QDir>
#include <QLockFile>
#include <QString>

namespace mozc::gui {
enum class UpdateState { Invalid, Current, Skipped, Missing, Available };
struct LinuxRelease {
  QString tag, name, url, summary;
  qint64 bytes = 0;
};
UpdateState ParseLinuxRelease(const QByteArray& data, const QString& current,
                              const QString& skip, LinuxRelease* release);
struct LinuxUpdateActions {
  std::function<QByteArray()> fetch;
  std::function<bool(const QString&)> notify;
  std::function<QString()> installed_tag;
  std::function<void(const QString&)> message;
};
enum class CheckResult { Done, Failed, ShowDialog };
// The caller owns the lock through the dialog and installation.
CheckResult PrepareLinuxUpdate(const QDir& state, bool automatic, QLockFile& lock,
                               const LinuxUpdateActions& actions, QString& current,
                               LinuxRelease& release);
int RunLinuxUpdate(int argc, char** argv, bool automatic);
}  // namespace mozc::gui
#endif
