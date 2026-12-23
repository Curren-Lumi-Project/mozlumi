#include "zenz_scorer/spec_response.h"

#include <cmath>
#include <utility>

#include "nlohmann/json.hpp"

namespace mozc::zenz_scorer {
namespace {
using Json = nlohmann::json;

bool ReadText(const Json& value, std::string* text) {
  if (!value.is_string()) return false;
  const auto& s = value.get_ref<const std::string&>();
  if (s.size() > 8192 || s.find_first_of("\0\t\r\n", 0, 4) != std::string::npos) {
    return false;
  }
  *text = s;
  return true;
}

bool ReadLogprob(const Json& value, double* result) {
  if (!value.is_number()) return false;
  *result = value.get<double>();
  return std::isfinite(*result) && *result >= -1e9 && *result <= 0;
}
}  // namespace

bool ParseSpecResponseCpp(const std::string& json, size_t jobs, std::string* text,
                          std::vector<zenz::ZenzTypoBatchResult>* scores) {
  if (json.size() > 65536 || json.find('\0') != std::string::npos) return false;
  const Json root = Json::parse(json, nullptr, false);
  if (!root.is_object()) return false;
  if (!jobs) return root.contains("content") && ReadText(root["content"], text);
  if (!root.contains("results")) return false;
  const auto& rows = root["results"];
  if (!rows.is_array() || rows.size() != jobs) return false;
  std::vector<zenz::ZenzTypoBatchResult> parsed;
  for (const auto& row : rows) {
    zenz::ZenzTypoBatchResult result;
    if (!row.contains("ok") || row["ok"] != true ||
        !row.contains("forced_logprob") || !row.contains("value_logprob") ||
        !row.contains("value") ||
        !ReadLogprob(row["forced_logprob"], &result.forced_logprob) ||
        !ReadLogprob(row["value_logprob"], &result.value_logprob) ||
        !ReadText(row["value"], &result.value)) {
      return false;
    }
    result.ok = true;
    parsed.push_back(std::move(result));
  }
  *scores = std::move(parsed);
  return true;
}

#if defined(__linux__)
bool ParseSpecResponse(const std::string& json, size_t jobs, std::string* text,
                       std::vector<zenz::ZenzTypoBatchResult>* scores) {
  return ParseSpecResponseCpp(json, jobs, text, scores);
}
#endif
}  // namespace mozc::zenz_scorer
