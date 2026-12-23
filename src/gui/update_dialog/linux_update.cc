#include "gui/update_dialog/linux_update.h"

#include <array>
#include <csignal>
#include <optional>

#include <QtCore>

#include "base/system_util.h"
#include "base/version.h"

namespace mozc::gui {
namespace {
constexpr auto kTool = "/usr/lib/mozlumi/mozlumi_tool";
constexpr auto kInstaller = "/usr/lib/mozlumi/install-update";
constexpr auto kLatest =
    "https://api.github.com/repos/Curren-Lumi-Project/mozlumi/releases/latest";
constexpr auto kDownload =
    "https://github.com/Curren-Lumi-Project/mozlumi/releases/download/";

using Key = std::array<int, 4>;
std::optional<Key> VersionKey(const QString& tag) {
  static const QRegularExpression pattern(
      R"(\Av([0-9]{1,6})\.([0-9]{1,6})\.([0-9]{1,6})-build([0-9]{1,9})\z)");
  const auto m = pattern.match(tag);
  if (!m.hasMatch()) return std::nullopt;
  return Key{m.captured(1).toInt(), m.captured(2).toInt(),
             m.captured(3).toInt(), m.captured(4).toInt()};
}

QString Summary(QString body) {
  QString text;
  bool title = false;
  for (const auto& line : body.remove('\r').split('\n')) {
    if (!title) {
      title = line.startsWith("## ");
    } else if (!line.trimmed().isEmpty()) {
      text += line;
    } else if (!text.isEmpty()) {
      break;
    }
  }
  if (text.isEmpty() || QString("#-*|>").contains(text.front())) return {};
  text.remove("**").remove(QChar(96)).remove(QRegularExpression(R"([\x00-\x1f\x7f])"));
  return text.toUtf8().size() <= 1000 ? text : QString();
}

QByteArray Read(const QString& path, qint64 limit = 4096) {
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly) || f.size() > limit) return {};
  return f.read(limit);
}

bool Write(const QString& path, const QByteArray& bytes) {
  QSaveFile f(path);
  return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit();
}

int Dialog(const QString& kind, const QString& text) {
  return QProcess::execute(kTool, {"--mode=update_dialog",
      "--update_dialog_type=" + kind, "--update_dialog_text=" + text});
}

bool Download(const QString& url, const QString& path, qint64 limit,
              const QString& progress = {}) {
  QProcess curl;
  curl.start("/usr/bin/curl", {"-q", "--proto", "=https", "--proto-redir",
      "=https", "--fail", "--silent", "--location", "--max-redirs", "4",
      "--connect-timeout", "15", "--max-time", progress.isEmpty() ? "40" : "900",
      "--max-filesize", QString::number(limit), "--output", path, url});
  if (!curl.waitForStarted()) return false;
  while (!curl.waitForFinished(200) && curl.state() != QProcess::NotRunning) {
    if (!progress.isEmpty()) {
      const qint64 done = QFileInfo(path).size();
      Write(progress, QByteArray::number(double(done) / limit) + "\t" +
          QString("ダウンロード中… %1 / %2 MB").arg(done / 1000000).arg(limit / 1000000).toUtf8());
    }
  }
  return curl.exitStatus() == QProcess::NormalExit && curl.exitCode() == 0;
}

// Don't retry dismissal (126) or a generic authorization failure (127).
int Install(const QString& file, const QString& hash, QTemporaryDir& temp) {
  QProcess auth;
  auto env = QProcessEnvironment::systemEnvironment();
  env.insert("LC_MESSAGES", "C");
  auth.setProcessEnvironment(env);
  auth.start("/usr/bin/pkexec", {"--disable-internal-agent", kInstaller, file, hash});
  if (auth.waitForStarted()) {
    if (!auth.waitForFinished(-1) || auth.exitStatus() != QProcess::NormalExit) return 1;
    const auto error = auth.readAllStandardError().toLower();
    if (auth.exitCode() != 127 ||
        !(error.contains("no authentication agent") || error.contains("cannot open display") ||
          error.contains("cannot connect"))) return auth.exitCode();
  }
  const auto result = temp.filePath("terminal-result");
  if (QFileInfo::exists("/usr/bin/sudo") && QProcess::startDetached(
          "/usr/bin/x-terminal-emulator", {"-e", "/usr/lib/mozlumi/update-terminal",
          file, hash, result})) {
    for (int i = 0; i < 3000; ++i) {
      if (i > 50 && !QFileInfo::exists(result + ".started")) break;
      if (QFileInfo::exists(result)) {
        const auto code = Read(result).trimmed();
        if (code == "0") return 0;
        return code == "126" ? 126 : 1;
      }
      QThread::msleep(200);
    }
  }
  temp.setAutoRemove(false);
  Dialog("message", QString("端末で次のコマンドを実行してください。\n\nsudo %1 %2 %3"
                            "\n\n更新後はログアウトして入り直してください。")
                      .arg(kInstaller, file, hash));
  return 126;
}
}  // namespace

UpdateState ParseLinuxRelease(const QByteArray& data, const QString& current,
                              const QString& skip, LinuxRelease* release) {
  const auto root = QJsonDocument::fromJson(data).object();
  const auto tag = root.value("tag_name").toString();
  const auto next = VersionKey(tag);
  const auto installed = VersionKey(current);
  if (!next || !installed || !root.value("assets").isArray() ||
      root.value("draft").toBool() || root.value("prerelease").toBool())
    return UpdateState::Invalid;
  if (*next <= *installed) return UpdateState::Current;
  if (skip == tag) return UpdateState::Skipped;
  const QString name = "Mozlumi_" + QString(tag).replace("-build", "_build") +
                       "_linux_amd64.deb";
  const QString url = QString(kDownload) + tag + "/" + name;
  bool package = false, checksum = false;
  qint64 bytes = 0;
  for (const auto& item : root.value("assets").toArray()) {
    const auto asset = item.toObject();
    const auto filename = asset.value("name").toString();
    if (filename != name && filename != name + ".sha256") continue;
    const bool is_deb = filename == name;
    bool& found = is_deb ? package : checksum;
    if (found || asset.value("browser_download_url").toString() !=
                     url + (is_deb ? "" : ".sha256")) return UpdateState::Invalid;
    found = true;
    if (is_deb) bytes = asset.value("size").toInteger();
  }
  if (!package || !checksum) return UpdateState::Missing;
  if (bytes < 1 || bytes > 512 * 1024 * 1024) return UpdateState::Invalid;
  *release = {tag, name, url, Summary(root.value("body").toString()), bytes};
  return UpdateState::Available;
}

int RunLinuxUpdate(int argc, char** argv, bool automatic) {
  // IBus may ignore SIGCHLD. QProcess needs the actual dialog exit status.
  std::signal(SIGCHLD, SIG_DFL);
  QCoreApplication app(argc, argv);
  QDir state(QString::fromStdString(SystemUtil::GetUserProfileDirectory()));
  if (automatic && state.exists("update_check_disabled")) return 0;
  QLockFile lock(state.filePath("update_check.lock"));
  lock.setStaleLockTime(0);
  if (!lock.tryLock()) return 0;
  const auto stamp = state.filePath("update_last_check");
  const auto skip = state.filePath("update_skipped_version");
  const auto now = QDateTime::currentSecsSinceEpoch();
  const auto last = Read(stamp).trimmed().toLongLong();
  if (automatic && now >= last && now - last < 86400) return 0;
  QTemporaryDir temp("/tmp/mozlumi-update-XXXXXX");
  const auto metadata = temp.filePath("latest.json");
  const auto message = [](const QString& text) { Dialog("message", text); };
  if (!temp.isValid() || !Write(stamp, QByteArray::number(now)) ||
      !Download(kLatest, metadata, 4 * 1024 * 1024)) {
    if (!automatic) message("更新情報を取得できませんでした。");
    return 1;
  }
  LinuxRelease release;
  const auto current = QString::fromStdString(Version::GetMozkeyReleaseVersion()) +
                       "-build" + QString::number(Version::GetMozlumiBuild());
  const auto status = ParseLinuxRelease(Read(metadata, 4 * 1024 * 1024), current,
      automatic ? QString::fromUtf8(Read(skip)).trimmed() : QString(), &release);
  if (status != UpdateState::Available) {
    if (!automatic) message(status == UpdateState::Invalid ? "更新情報を確認できませんでした。" :
        status == UpdateState::Missing ? "このリリースに Linux 版はありません。" :
                                        "最新のバージョンを使用しています。");
    return status == UpdateState::Invalid ? 1 : 0;
  }
  if (automatic) {
    QProcess notify;
    notify.start("/usr/bin/notify-send", {"--wait", "--action=default=更新内容を確認",
        "--expire-time=60000", "Mozlumi", release.tag + " に更新できます。"});
    if (notify.waitForStarted() && notify.waitForFinished(-1) &&
        notify.exitStatus() == QProcess::NormalExit && notify.exitCode() == 0) {
      // Some notification daemons accept the request but reject actions.
      const auto warning = notify.readAllStandardError().toLower();
      if (!warning.contains("not support") &&
          notify.readAllStandardOutput().trimmed() != "default") return 0;
    }
  }
  const int answer = Dialog("question", "Mozlumi " + current + " から " +
      release.tag + " に更新しますか？\n入力中の文字を確定してから更新してください。\n\n" +
      release.summary);
  if (answer == 12) Write(skip, release.tag.toUtf8());
  if (answer != 10) return 0;
  const auto file = temp.filePath(release.name);
  const auto progress = temp.filePath("progress");
  QProcess window;
  window.start(kTool, {"--mode=update_dialog", "--update_dialog_type=progress",
      "--update_progress_file=" + progress, "--update_parent_pid=" +
      QString::number(app.applicationPid())});
  const bool downloaded = Download(release.url + ".sha256", file + ".sha256", 4096) &&
      Download(release.url, file, release.bytes, progress);
  Write(progress, "1\tSHA-256 を確認中…");
  const auto sum = Read(file + ".sha256").simplified().split(' ');
  QCryptographicHash sha(QCryptographicHash::Sha256);
  QFile package(file);
  const bool valid = downloaded && sum.size() == 2 && sum[1] == release.name.toUtf8() &&
      package.size() == release.bytes && package.open(QIODevice::ReadOnly) &&
      sha.addData(&package) && sha.result().toHex() == sum[0].toLower();
  Write(progress, "quit");
  window.waitForFinished(5000);
  if (!valid) {
    message("ダウンロードまたは SHA-256 の確認に失敗しました。");
    return 1;
  }
  const int code = Install(file, QString::fromLatin1(sha.result().toHex()), temp);
  if (code == 126) return 0;
  if (code != 0) {
    message("インストールできませんでした。");
    return 1;
  }
  message("更新が完了しました。入力を確定して閉じると IBus を再起動します。");
  if (QProcess::execute("/usr/bin/ibus", {"restart"}) != 0)
    message("IBus を再起動できませんでした。ログアウトして入り直してください。");
  return 0;
}
}  // namespace mozc::gui
