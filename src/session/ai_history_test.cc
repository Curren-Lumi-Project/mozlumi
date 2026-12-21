// Regression tests for Mozlumi's automatic AI ranking with conversion history.
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "composer/table.h"
#include "config/config_handler.h"
#include "converter/segments.h"
#include "data_manager/oss/oss_data_manager.h"
#include "engine/engine.h"
#include "engine/engine_converter_interface.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/ime_context.h"
#include "session/keymap.h"
#include "session/session.h"
#include "session/zenz_client_factory.h"
#include "session/zenz_live_corrector.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "zenz/zenz_typo_batch.h"

namespace mozc::session {

class SessionTestPeer {
 public:
  static void Prepare(Session& session, std::unique_ptr<ZenzClient> reply,
                      const std::string& preceding) {
    session.context_->mutable_client_context()->set_preceding_text(preceding);
    session.zenz_live_corrector_ =
        std::make_unique<ZenzLiveCorrector>(std::move(reply));
    session.context_->mutable_composer()->SetPreeditTextForTestOnly("はんえい");
    session.context_->set_state(ImeContext::COMPOSITION);
  }

  static bool CheckingSameWord(const Session& session) {
    return !session.pending_ai_rank_.same_checks.empty();
  }

  static bool Ranking(const Session& session) {
    return session.pending_ai_rank_.pending;
  }
};

namespace {

// Supply only the model answer and scores. Session still schedules, validates,
// projects, ranks and commits using the OSS dictionary and real rewriters.
class FixedReply : public ZenzClient {
 public:
  FixedReply(std::string answer, std::string recheck)
      : answer_(std::move(answer)), recheck_(std::move(recheck)) {}
  bool IsAvailable() const override { return true; }
  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.key = request.key;
    response.ok = true;
    std::string prefix;
    std::vector<std::string> jobs;
    if (zenz::DecodeZenzTypoBatchPrompt(request.prompt, &prefix, &jobs)) {
      response.value = zenz::EncodeZenzTypoBatchResponse(
          {{true, -12.0, -1.0, ""}, {true, -1.0, -1.0, recheck_}});
    } else {
      response.value = answer_;
    }
    return response;
  }

 private:
  std::string answer_;
  std::string recheck_;
};

std::string Shown(const commands::Command& command) {
  std::string value;
  for (const auto& part : command.output().preedit().segment()) {
    value += part.value();
  }
  return value;
}

class AiHistoryTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    SetZenzClientDisabledForTest(true);
    engine_ =
        Engine::CreateEngine(std::make_unique<oss::OssDataManager>()).value();
    engine_->Wait();
  }

  void TearDown() override {
    session_.reset();
    engine_.reset();
    SetZenzClientDisabledForTest(false);
  }

  // Use a fresh composition and context for each conversion. Only the engine
  // and its isolated history survive between the two sessions.
  void Convert(const std::string& ai, const std::string& expected_initial,
               const std::string& recheck = "") {
    const std::string preceding = recheck.empty() ? "" : "反映した。";
    auto config = config::ConfigHandler::GetProductDefaultConfig();
    config.set_use_ai_conversion(!ai.empty());
    config.set_ai_candidate_first(false);
    config.set_ai_candidate_auto_first(true);
    config.set_enter_commit_candidate(config::Config::ENTER_COMMIT_AFTER_AI);
    commands::Request request;
    auto table = std::make_shared<composer::Table>();
    ASSERT_TRUE(table->InitializeWithRequestAndConfig(request, config));
    session_ = std::make_unique<Session>(*engine_);
    session_->SetConfig(config);
    session_->SetRequest(request);
    session_->SetTable(table);
    session_->SetKeyMapManager(std::make_shared<keymap::KeyMapManager>(config));
    SessionTestPeer::Prepare(*session_, std::make_unique<FixedReply>(ai, recheck),
                             preceding);
    commands::Command command;
    auto* input = command.mutable_input();
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_context()->set_preceding_text(preceding);
    input->mutable_key()->set_special_key(commands::KeyEvent::SPACE);
    ASSERT_TRUE(session_->SendKey(&command));
    ASSERT_EQ(Shown(command), expected_initial);
    ASSERT_EQ(command.output().preedit().segment_size(), 1);
    protected_ = session_->context().converter().CountUserChosenTopSegments(
        {{0, "はんえい", ai}});
    ranked_ = false;
    same_word_ = false;
    if (!ai.empty()) {
      ASSERT_TRUE(command.output().has_callback());
    }
    for (int i = 0; command.output().has_callback(); ++i) {
      ASSERT_LT(i, 300);
      const auto callback = command.output().callback();
      std::this_thread::sleep_for(
          std::chrono::milliseconds(callback.delay_millisec()));
      command.Clear();
      auto* in = command.mutable_input();
      in->set_type(commands::Input::SEND_COMMAND);
      in->mutable_context()->set_preceding_text(preceding);
      *in->mutable_command() = callback.session_command();
      ASSERT_TRUE(session_->SendCommand(&command));
      ranked_ |= SessionTestPeer::Ranking(*session_);
      same_word_ |= SessionTestPeer::CheckingSameWord(*session_);
    }
    shown_ = Shown(command);
  }

  void Commit(const std::string& expected, bool next) {
    commands::Command command;
    if (next) {
      ASSERT_TRUE(session_->ConvertNext(&command));
      ASSERT_EQ(Shown(command), expected);
      command.Clear();
    }
    ASSERT_TRUE(session_->Commit(&command));
    ASSERT_EQ(command.output().result().value(), expected);
    session_.reset();
    engine_->Wait();
  }

  // In this private test profile, remove prediction history first. A successful
  // deletion then witnesses a conversion-history entry, independent of rank.
  bool RemoveLearning(const std::string& value) {
    engine_->ClearUserPrediction();
    engine_->Wait();
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("はんえい");
    auto* c = segment->add_candidate();
    c->key = c->content_key = "はんえい";
    c->value = c->content_value = value;
    return engine_->GetConverter()->DeleteCandidateFromHistory(segments, 0, 0);
  }

  std::unique_ptr<Engine> engine_;
  std::unique_ptr<Session> session_;
  std::string shown_;
  size_t protected_ = 0;
  bool ranked_ = false;
  bool same_word_ = false;
};

TEST_F(AiHistoryTest, KeepLearnedDictionaryFirst) {
  ASSERT_NO_FATAL_FAILURE(Convert("繁栄", "反映"));
  ASSERT_EQ(protected_, 0u);
  ASSERT_TRUE(ranked_);
  ASSERT_EQ(shown_, "繁栄");
  ASSERT_NO_FATAL_FAILURE(Commit("反映", true));
  ASSERT_NO_FATAL_FAILURE(Convert("繁栄", "反映"));
  EXPECT_EQ(protected_, 1u);
  EXPECT_FALSE(ranked_);
  EXPECT_EQ(shown_, "反映");
}

TEST_F(AiHistoryTest, SameWordCheckRespectsLearning) {
  // A previous occurrence prompts a recheck even when the AI initially
  // agrees with the dictionary. Only the second answer differs.
  ASSERT_NO_FATAL_FAILURE(Convert("反映", "反映", "繁栄"));
  ASSERT_TRUE(same_word_);
  ASSERT_EQ(shown_, "繁栄");
  ASSERT_NO_FATAL_FAILURE(Commit("反映", true));
  ASSERT_NO_FATAL_FAILURE(Convert("反映", "反映", "繁栄"));
  EXPECT_TRUE(same_word_);
  EXPECT_EQ(shown_, "反映");
}

TEST_F(AiHistoryTest, KeepLearnedDictionarySecond) {
  ASSERT_NO_FATAL_FAILURE(Convert("", "反映"));
  ASSERT_NO_FATAL_FAILURE(Commit("繁栄", true));
  ASSERT_NO_FATAL_FAILURE(Convert("反映", "繁栄"));
  EXPECT_EQ(protected_, 1u);
  EXPECT_FALSE(ranked_);
  EXPECT_EQ(shown_, "繁栄");
}

TEST_F(AiHistoryTest, ChoosingDemotedDictionaryFirstWritesLearning) {
  ASSERT_NO_FATAL_FAILURE(Convert("繁栄", "反映"));
  ASSERT_EQ(shown_, "繁栄");
  ASSERT_NO_FATAL_FAILURE(Commit("反映", true));
  EXPECT_TRUE(RemoveLearning("反映"));
  EXPECT_FALSE(RemoveLearning("反映"));
}

TEST_F(AiHistoryTest, EnterOnAutoPromotedWordDoesNotTeachIt) {
  ASSERT_NO_FATAL_FAILURE(Convert("繁栄", "反映"));
  ASSERT_EQ(shown_, "繁栄");
  ASSERT_NO_FATAL_FAILURE(Commit("繁栄", false));
  EXPECT_FALSE(RemoveLearning("繁栄"));
  ASSERT_NO_FATAL_FAILURE(Convert("", "反映"));
  EXPECT_EQ(protected_, 0u);
}
}  // namespace
}  // namespace mozc::session
