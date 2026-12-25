// Copyright 2026 Curren Lumi Project
// Licensed under the same terms as Mozc.

#include "gui/about_dialog/model_info.h"

#include <string>

#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "base/file_util.h"

namespace mozc::gui {
namespace {

constexpr absl::string_view kCurrenFile = "curren-v2-small-Q5_K_M.gguf";
constexpr absl::string_view kZenzFile = "zenz-v3.2-small-Q5_K_M.gguf";
constexpr absl::string_view kZenzRepo = "Miwa-Keita/zenz-v3.2-small-gguf";

// The Mac contract also records runtime_input_model_* for the original
// runtime. Only exact, unambiguous keys describe the packaged model.
absl::string_view Field(absl::string_view data, absl::string_view prefix) {
  absl::string_view value;
  bool found = false;
  for (absl::string_view line : absl::StrSplit(data, '\n')) {
    if (!absl::ConsumePrefix(&line, prefix)) continue;
    if (found) return {};
    found = true;
    value = absl::StripAsciiWhitespace(line);
  }
  return value;
}

}  // namespace

BundledModel GetBundledModel(absl::string_view runtime_dir,
                             absl::string_view notices_dir) {
  const auto has_model = [&](absl::string_view file) {
    const std::string path = FileUtil::JoinPath({runtime_dir, "models", file});
    return FileUtil::FileExists(path).ok() &&
           !FileUtil::DirectoryExists(path).ok();
  };
  const auto contract = FileUtil::GetContents(
      FileUtil::JoinPath(runtime_dir, "BUILD-CONTRACT.txt"));
  if (contract.ok()) {
    const auto repo = Field(*contract, "model_repository=");
    const auto file = Field(*contract, "model_output_file=");
    if (repo == "local/curren-v2-small" && file == kCurrenFile &&
        has_model(kCurrenFile)) {
      return BundledModel::kCurrenV2Small;
    }
    if (repo == kZenzRepo && file == kZenzFile && has_model(kZenzFile)) {
      return BundledModel::kZenzV32Small;
    }
    return BundledModel::kUnknown;
  }

  // MSI and deb ship the model notice instead of BUILD-CONTRACT.txt.
  if (!notices_dir.empty() && has_model(kZenzFile) && !has_model(kCurrenFile)) {
    const auto notice = FileUtil::GetContents(
        FileUtil::JoinPath(notices_dir, "zenz-v3.2-small-gguf.txt"));
    if (notice.ok() &&
        Field(*notice, "  Hugging Face model repository: ") == kZenzRepo) {
      return BundledModel::kZenzV32Small;
    }
  }
  return BundledModel::kUnknown;
}

}  // namespace mozc::gui
