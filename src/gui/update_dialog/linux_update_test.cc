#include "gui/update_dialog/linux_update.h"

#include "testing/gunit.h"

namespace mozc::gui {
TEST(LinuxUpdateTest, ReleaseDecisions) {
  const QByteArray data = R"({
    "tag_name":"v1.4.0-build122",
    "body":"## Mozlumi\n\n更新の**要約**\nです。\n\n次の段落",
    "assets":[
      {"name":"Mozlumi_v1.4.0_build122_linux_amd64.deb","size":99,
       "browser_download_url":"https://github.com/Curren-Lumi-Project/mozlumi/releases/download/v1.4.0-build122/Mozlumi_v1.4.0_build122_linux_amd64.deb"},
      {"name":"Mozlumi_v1.4.0_build122_linux_amd64.deb.sha256",
       "browser_download_url":"https://github.com/Curren-Lumi-Project/mozlumi/releases/download/v1.4.0-build122/Mozlumi_v1.4.0_build122_linux_amd64.deb.sha256"}
    ]})";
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
}  // namespace mozc::gui
