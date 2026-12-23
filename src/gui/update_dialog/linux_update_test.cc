#include "gui/update_dialog/linux_update.h"

#include <QTemporaryDir>

#include "testing/gunit.h"

namespace mozc::gui {
namespace {
const QByteArray data = R"({
    "tag_name":"v1.4.0-build122",
    "body":"## Mozlumi\n\n更新の**要約**\nです。\n\n次の段落",
    "assets":[
      {"name":"Mozlumi_v1.4.0_build122_linux_amd64.deb","size":99,
       "browser_download_url":"https://github.com/Curren-Lumi-Project/mozlumi/releases/download/v1.4.0-build122/Mozlumi_v1.4.0_build122_linux_amd64.deb"},
      {"name":"Mozlumi_v1.4.0_build122_linux_amd64.deb.sha256",
       "browser_download_url":"https://github.com/Curren-Lumi-Project/mozlumi/releases/download/v1.4.0-build122/Mozlumi_v1.4.0_build122_linux_amd64.deb.sha256"}
    ]})";
TEST(LinuxUpdateTest, ReleaseDecisions) {
  LinuxRelease release;
  const QString current = "v1.4.0-build121";
  const QString next = "v1.4.0-build122";
  EXPECT_EQ(ParseLinuxRelease(data, current, {}, &release), UpdateState::Available);
  EXPECT_TRUE(release.summary == "更新の要約です。");
  EXPECT_EQ(ParseLinuxRelease(data, next, {}, &release), UpdateState::Current);
  EXPECT_EQ(ParseLinuxRelease(data, "v1.4.0-build1000", {}, &release), UpdateState::Current);
  EXPECT_EQ(ParseLinuxRelease(data, "v1.5.0-build1", {}, &release), UpdateState::Current);
  EXPECT_EQ(ParseLinuxRelease(data, current, next, &release), UpdateState::Skipped);
  EXPECT_EQ(ParseLinuxRelease(data.chopped(1), current, {}, &release), UpdateState::Invalid);
  for (const char* replacement : {"http://github.com", "https://github.com.example.org"}) {
    EXPECT_EQ(ParseLinuxRelease(QByteArray(data).replace("https://github.com", replacement),
                                current, {}, &release), UpdateState::Invalid);
  }
  EXPECT_EQ(ParseLinuxRelease(QByteArray(data).replace("_linux_amd64", "_other"),
                              current, {}, &release), UpdateState::Missing);
  EXPECT_EQ(ParseLinuxRelease(QByteArray(data).replace("v1.4.0-build122", "bad"),
                              current, {}, &release), UpdateState::Invalid);
}

TEST(LinuxUpdateTest, RetryAfterFailureAndThrottleAfterSuccess) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QDir dir(tmp.path());
  int calls = 0;
  QString current = "v1.4.0-build122";
  auto check = [&](const QByteArray& response) {
    QLockFile lock(dir.filePath("update_check.lock"));
    LinuxRelease release;
    return PrepareLinuxUpdate(dir, true, lock,
        {[&] { ++calls; return response; }, {}, {}, {}}, current, release);
  };
  EXPECT_EQ(check({}), CheckResult::Failed);
  EXPECT_EQ(check("{"), CheckResult::Failed);
  EXPECT_FALSE(dir.exists("update_last_check"));
  EXPECT_EQ(check(data), CheckResult::Done);
  EXPECT_TRUE(dir.exists("update_last_check"));
  EXPECT_EQ(check({}), CheckResult::Done);
  EXPECT_EQ(calls, 3);
}

TEST(LinuxUpdateTest, ManualWhileWaitingAndRecheckInstalledVersion) {
  for (bool upgraded : {true, false}) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QDir dir(tmp.path());
    const QString path = dir.filePath("update_check.lock");
    QLockFile automatic(path);
    QString current = "v1.4.0-build121";
    LinuxRelease release;
    int calls = 0;
    QString message;
    LinuxUpdateActions actions;
    actions.fetch = [&] { ++calls; return data; };
    actions.message = [&](const QString& text) { message = text; };
    actions.notify = [&](const QString&) {
      EXPECT_FALSE(automatic.isLocked());
      QLockFile manual(path);
      LinuxRelease other;
      EXPECT_EQ(PrepareLinuxUpdate(dir, false, manual, actions, current, other),
                CheckResult::ShowDialog);
      EXPECT_TRUE(manual.isLocked());
      QLockFile busy(path);
      EXPECT_EQ(PrepareLinuxUpdate(dir, false, busy, actions, current, other),
                CheckResult::Done);
      EXPECT_TRUE(message.contains("進行中"));
      return true;
    };
    actions.installed_tag = [&] {
      EXPECT_TRUE(automatic.isLocked());
      return upgraded ? QString("v1.4.0-build122") : current;
    };
    EXPECT_EQ(PrepareLinuxUpdate(dir, true, automatic, actions, current, release),
              upgraded ? CheckResult::Done : CheckResult::ShowDialog);
    EXPECT_EQ(calls, 2);
  }
}
}  // namespace
}  // namespace mozc::gui
