#ifndef MOZC_GUI_UPDATE_DIALOG_LINUX_UPDATE_H_
#define MOZC_GUI_UPDATE_DIALOG_LINUX_UPDATE_H_

#include <QByteArray>
#include <QString>

namespace mozc::gui {
enum class UpdateState { Invalid, Current, Skipped, Missing, Available };
struct LinuxRelease {
  QString tag, name, url, summary;
  qint64 bytes = 0;
};
UpdateState ParseLinuxRelease(const QByteArray& data, const QString& current,
                              const QString& skip, LinuxRelease* release);
int RunLinuxUpdate(int argc, char** argv, bool automatic);
}  // namespace mozc::gui
#endif
