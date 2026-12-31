#include "server/mozc_server.h"

#include <string>

#include "absl/status/status.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc::server {

class MozcServerTestPeer {
 public:
  static int Start(int (*loop)()) {
    return MozcServer::RunWithSessionLoop(loop);
  }
};

namespace {

std::string LegacyPath() {
  return FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                            "query_of_death.log");
}

int CheckProfileAtSessionStart() {
  return absl::IsNotFound(FileUtil::FileExists(LegacyPath())) ? 0 : 1;
}

class MozcServerTest : public testing::TestWithTempUserProfile {};

TEST_F(MozcServerTest, StartWithLegacyFile) {
  ASSERT_TRUE(FileUtil::SetContents(LegacyPath(), "星綿晶").ok());
  ASSERT_TRUE(FileUtil::FileExists(LegacyPath()).ok());
  EXPECT_EQ(MozcServerTestPeer::Start(CheckProfileAtSessionStart), 0);
  EXPECT_TRUE(absl::IsNotFound(FileUtil::FileExists(LegacyPath())));
}

TEST_F(MozcServerTest, StartWithCleanProfile) {
  ASSERT_TRUE(absl::IsNotFound(FileUtil::FileExists(LegacyPath())));
  EXPECT_EQ(MozcServerTestPeer::Start(CheckProfileAtSessionStart), 0);
}

}  // namespace
}  // namespace mozc::server
