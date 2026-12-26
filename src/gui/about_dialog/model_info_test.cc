// Copyright 2026 Curren Lumi Project
// Licensed under the same terms as Mozc.

#include "gui/about_dialog/model_info.h"

#include <string>

#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc::gui {
namespace {

class ModelInfoTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(FileUtil::CreateDirectory(models_).ok());
  }

  const TempDirectory dir_ = testing::MakeTempDirectoryOrDie();
  const TempDirectory docs_ = testing::MakeTempDirectoryOrDie();
  const std::string models_ = FileUtil::JoinPath(dir_.path(), "models");
  const std::string contract_ =
      FileUtil::JoinPath(dir_.path(), "BUILD-CONTRACT.txt");
  const std::string zenz_ =
      FileUtil::JoinPath(models_, "zenz-v3.2-small-Q5_K_M.gguf");
  const std::string curren_ =
      FileUtil::JoinPath(models_, "curren-v2-small-Q5_K_M.gguf");
  const std::string notice_ =
      FileUtil::JoinPath(docs_.path(), "zenz-v3.2-small-gguf.txt");
};

TEST_F(ModelInfoTest, UsesPackagedModelNotRuntimeInput) {
  ASSERT_TRUE(FileUtil::SetContents(
      contract_,
      "runtime_input_model_repository=Miwa-Keita/zenz-v3.2-small-gguf\n"
      "runtime_input_model_output_file=zenz-v3.2-small-Q5_K_M.gguf\n"
      "model_repository=Curren-Lumi-Project/curren-v2-small-gguf\n"
      "model_output_file=curren-v2-small-Q5_K_M.gguf\n").ok());
  EXPECT_EQ(GetBundledModel(dir_.path(), ""), BundledModel::kUnknown);
  ASSERT_TRUE(FileUtil::SetContents(curren_, "test").ok());
  EXPECT_EQ(GetBundledModel(dir_.path(), ""), BundledModel::kCurrenV2Small);
}

TEST_F(ModelInfoTest, RecognizesZenzWithMacContract) {
  ASSERT_TRUE(FileUtil::SetContents(zenz_, "test").ok());
  ASSERT_TRUE(FileUtil::SetContents(
      contract_, "model_repository=Miwa-Keita/zenz-v3.2-small-gguf\n"
                 "model_output_file=zenz-v3.2-small-Q5_K_M.gguf\n").ok());
  EXPECT_EQ(GetBundledModel(dir_.path(), ""), BundledModel::kZenzV32Small);
}

TEST_F(ModelInfoTest, CurrenNoticeNeedsMatchingFileAndRepository) {
  const auto model = [this] {
    return GetBundledModel(dir_.path(), docs_.path());
  };
  const auto path = FileUtil::JoinPath(docs_.path(), "curren-v2.txt");
  ASSERT_TRUE(FileUtil::SetContents(curren_, "test").ok());
  EXPECT_EQ(model(), BundledModel::kUnknown);
  ASSERT_TRUE(FileUtil::SetContents(
      path, "  Hugging Face model repository: wrong/repo\n").ok());
  EXPECT_EQ(model(), BundledModel::kUnknown);
  for (const char* end : {"\n", "\r\n"}) {
    ASSERT_TRUE(FileUtil::SetContents(
        path, std::string("  Hugging Face model repository: "
                          "Curren-Lumi-Project/curren-v2-small-gguf") + end).ok());
    EXPECT_EQ(model(), BundledModel::kCurrenV2Small);
  }
  ASSERT_TRUE(FileUtil::SetContents(zenz_, "test").ok());
  EXPECT_EQ(model(), BundledModel::kUnknown);
}

TEST_F(ModelInfoTest, ZenzNoticeNeedsMatchingFileAndNoAmbiguity) {
  ASSERT_TRUE(FileUtil::SetContents(
      notice_, "Source:\r\n  Hugging Face model repository: "
               "Miwa-Keita/zenz-v3.2-small-gguf\r\n").ok());
  EXPECT_EQ(GetBundledModel(dir_.path(), docs_.path()), BundledModel::kUnknown);
  ASSERT_TRUE(FileUtil::SetContents(zenz_, "test").ok());
  EXPECT_EQ(GetBundledModel(dir_.path(), docs_.path()),
            BundledModel::kZenzV32Small);
  ASSERT_TRUE(FileUtil::SetContents(curren_, "test").ok());
  EXPECT_EQ(GetBundledModel(dir_.path(), docs_.path()), BundledModel::kUnknown);
}

TEST_F(ModelInfoTest, OmitsUnknownOrConflictingRecords) {
  ASSERT_TRUE(FileUtil::SetContents(zenz_, "test").ok());
  EXPECT_EQ(GetBundledModel(dir_.path(), docs_.path()), BundledModel::kUnknown);
  for (const char* record : {"model_repository=unrecognized\n",
                             "model_repository=Curren-Lumi-Project/curren-v2-small-gguf\n",
                             "model_repository=Miwa-Keita/zenz-v3.2-small-gguf\n"
                             "model_repository=Curren-Lumi-Project/curren-v2-small-gguf\n"}) {
    ASSERT_TRUE(FileUtil::SetContents(
        contract_, std::string(record) +
                       "model_output_file=zenz-v3.2-small-Q5_K_M.gguf\n").ok());
    EXPECT_EQ(GetBundledModel(dir_.path(), docs_.path()), BundledModel::kUnknown);
  }
}

}  // namespace
}  // namespace mozc::gui
