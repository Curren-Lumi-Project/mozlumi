#include "zenz_scorer/spec_response.h"

#include "testing/gunit.h"

namespace mozc::zenz_scorer {
namespace {
void Check(const std::string& json, size_t jobs, bool valid) {
  std::string text;
  std::vector<zenz::ZenzTypoBatchResult> scores;
  ASSERT_EQ(ParseSpecResponseCpp(json, jobs, &text, &scores), valid);
  if (valid && !jobs) EXPECT_EQ(text, "春🌸");
  if (valid && jobs) {
    ASSERT_EQ(scores.size(), jobs);
    EXPECT_TRUE(scores[0].ok);
    EXPECT_EQ(scores[0].value, "春");
    EXPECT_EQ(scores[0].forced_logprob, -2.5);
    EXPECT_EQ(scores[0].value_logprob, 0);
  }
#if defined(__APPLE__)
  std::string mac_text;
  std::vector<zenz::ZenzTypoBatchResult> mac_scores;
  ASSERT_EQ(ParseSpecResponse(json, jobs, &mac_text, &mac_scores), valid);
  if (valid) {
    EXPECT_EQ(text, mac_text);
    ASSERT_EQ(scores.size(), mac_scores.size());
    for (size_t i = 0; i < scores.size(); ++i) {
      EXPECT_EQ(scores[i].value, mac_scores[i].value);
      EXPECT_EQ(scores[i].ok, mac_scores[i].ok);
      EXPECT_EQ(scores[i].forced_logprob, mac_scores[i].forced_logprob);
      EXPECT_EQ(scores[i].value_logprob, mac_scores[i].value_logprob);
    }
  }
#endif
}

TEST(SpecResponseTest, RejectsOversizedOrNulEncodedResponse) {
  std::string json = R"({"content":"春🌸"})";
  json.resize(65536, ' ');
  Check(json, 0, true);
  Check(json + " ", 0, false);
  // Foundation accepts UTF-16 without a BOM. The wire format is UTF-8.
  std::string wide;
  for (char ch : std::string(R"({"content":"a"})")) {
    wide += ch;
    wide += '\0';
  }
  Check(wide, 0, false);
}

TEST(SpecResponseTest, Generation) {
  Check(R"({"content":"春\ud83c\udf38"})", 0, true);
  Check(R"({"content":"春")", 0, false);
  Check(R"({"content":"a\tb"})", 0, false);
  Check(R"({"content":false})", 0, false);
  Check("{\"content\":\"" + std::string(8193, 'x') + "\"}", 0, false);
}

TEST(SpecResponseTest, RejectsIncompleteGenerationOrScore) {
  Check(R"({"content":"春","stop_type":"limit"})", 0, false);
  Check(R"({"content":"春","truncated":true})", 0, false);
  Check(R"({"results":[{"ok":true,"forced_logprob":-1,"value":"春",)"
        R"("value_logprob":0,"stop_type":"limit"}]})", 1, false);
}

TEST(SpecResponseTest, CompletionReservesTheWholeBudget) {
  const auto check = [](const std::string& json, int output, bool ok) {
    EXPECT_EQ(IsCompleteLlamaResponseCpp(json, output), ok);
#if defined(__APPLE__)
    EXPECT_EQ(IsCompleteLlamaResponse(json, output), ok);
#endif
  };
  check(R"({"tokens_evaluated":12})", 128, true);
  check(R"({"tokens_evaluated":12.0})", 128, false);
  check(R"({"tokens_evaluated":1.2e1})", 128, false);
  check(R"({"tokens_evaluated":false})", 128, false);
  check(R"({"tokens_evaluated":384,"stop_type":"eos"})", 128, true);
  check(R"({"tokens_evaluated":385,"stop_type":"eos"})", 128, false);
  check(R"({"tokens_evaluated":255,"stop_type":"word"})", 257, true);
  check(R"({"tokens_evaluated":256,"stop_type":"word"})", 257, false);
  check(R"({"tokens_evaluated":-1})", 128, false);
  check(R"({"tokens_evaluated":64,"truncated":true})", 128, false);
  check(R"({"tokens_evaluated":64,"stop_type":"limit"})", 128, false);
}

TEST(SpecResponseTest, Scores) {
  const std::string row = R"({"ok":true,"forced_logprob":-2.5,"value":"春","value_logprob":)";
  Check("{\"results\":[" + row + "0}," + row + "0}]}", 2, true);
  Check("{\"results\":[" + row + "0}]}", 2, false);
  for (const char* bad : {"NaN", "1e999", "-1000000001", "0.1", "true", "null"}) {
    SCOPED_TRACE(bad);
    Check("{\"results\":[" + row + "0}," + row + bad + "}]}", 2, false);
  }
}
}  // namespace
}  // namespace mozc::zenz_scorer
