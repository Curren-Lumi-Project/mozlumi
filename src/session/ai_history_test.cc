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
                      const std::string& preceding,
                      const std::string& reading) {
    session.context_->mutable_client_context()->set_preceding_text(preceding);
    session.zenz_live_corrector_ =
        std::make_unique<ZenzLiveCorrector>(std::move(reply));
    session.context_->mutable_composer()->SetPreeditTextForTestOnly(reading);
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

using ScoreJobs = std::vector<std::pair<std::string, double>>;

// Supply only the model answer and scores. Session still schedules, validates,
// projects, ranks and commits using the OSS dictionary and real rewriters.
class FixedReply : public ZenzClient {
 public:
  FixedReply(std::string answer, std::string recheck, ScoreJobs score_jobs)
      : answer_(std::move(answer)),
        recheck_(std::move(recheck)),
        score_jobs_(std::move(score_jobs)) {}
  bool IsAvailable() const override { return true; }
  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.key = request.key;
    response.ok = true;
    std::string prefix;
    std::vector<std::string> jobs;
    if (zenz::DecodeZenzTypoBatchPrompt(request.prompt, &prefix, &jobs)) {
      if (score_jobs_.empty()) {
        response.value = zenz::EncodeZenzTypoBatchResponse(
            {{true, -12.0, -1.0, ""}, {true, -1.0, -1.0, recheck_}});
      } else {
        EXPECT_EQ(jobs.size(), score_jobs_.size());
        if (jobs.size() != score_jobs_.size()) {
          response.ok = false;
          return response;
        }
        std::vector<zenz::ZenzTypoBatchResult> scores;
        for (size_t i = 0; i < jobs.size(); ++i) {
          EXPECT_TRUE(jobs[i].ends_with(score_jobs_[i].first)) << jobs[i];
          scores.push_back({true, score_jobs_[i].second, 0.0, ""});
        }
        response.value = zenz::EncodeZenzTypoBatchResponse(scores);
      }
    } else {
      response.value = answer_;
    }
    return response;
  }

 private:
  std::string answer_;
  std::string recheck_;
  ScoreJobs score_jobs_;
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
               const std::string& recheck = "",
               const std::string& reading = "はんえい",
               ScoreJobs score_jobs = {},
               std::string preceding = "") {
    if (!recheck.empty()) {
      preceding = "反映した。";
    }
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
    SessionTestPeer::Prepare(
        *session_, std::make_unique<FixedReply>(ai, recheck, std::move(score_jobs)),
        preceding, reading);
    commands::Command command;
    auto* input = command.mutable_input();
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_context()->set_preceding_text(preceding);
    input->mutable_key()->set_special_key(commands::KeyEvent::SPACE);
    ASSERT_TRUE(session_->SendKey(&command));
    ASSERT_EQ(Shown(command), expected_initial);
    if (reading == "はんえい") {
      ASSERT_EQ(command.output().preedit().segment_size(), 1);
    }
    protected_ = session_->context().converter().CountUserChosenTopSegments(
        {{0, reading, ai}});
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

TEST_F(AiHistoryTest, ContextIndependentLearningNeedsItsOwnMargin) {
  ASSERT_NO_FATAL_FAILURE(Convert("", "聞いて", "", "きいて"));
  ASSERT_NO_FATAL_FAILURE(Commit("聴いて", true));
  constexpr char kReading[] = "AIがきいてもんだいない。かいじゅうにへんしんした";
  constexpr char kInitial[] = "AIが聴いて問題ない。怪獣に返信した";
  constexpr char kKept[] = "AIが聴いて問題ない。怪獣に変身した";
  constexpr char kAi[] = "AIが効いて問題ない。怪獣に変身した";
  // The unrelated correction has a large gain, but itself cannot justify
  // replacing the learned word.
  ASSERT_NO_FATAL_FAILURE(Convert(kAi, kInitial, "", kReading,
                                   {{kInitial, -12}, {kAi, -1}, {kKept, -3}},
                                   "特撮を見た。"));
  EXPECT_TRUE(ranked_);
  EXPECT_EQ(shown_, kKept);
  ASSERT_NO_FATAL_FAILURE(Convert(kAi, kInitial, "", kReading,
                                   {{kInitial, -12}, {kAi, -1}, {kKept, -4}}));
  EXPECT_TRUE(ranked_);
  EXPECT_EQ(shown_, kAi);
}

TEST_F(AiHistoryTest, SingleHistoryRemainsProtected) {
  ASSERT_NO_FATAL_FAILURE(Convert("", "聞いて", "", "きいて"));
  ASSERT_NO_FATAL_FAILURE(Commit("聴いて", true));
  // The single-segment conversion is protected even if the score would
  // greatly favor the alternative.
  ASSERT_NO_FATAL_FAILURE(Convert("効いて", "聴いて", "", "きいて"));
  EXPECT_FALSE(ranked_);
  EXPECT_EQ(shown_, "聴いて");
}

TEST_F(AiHistoryTest, LearnedKanaStaysFirst) {
  const std::pair<std::string, std::string> spellings[] = {
      {"できる", "出来る"}, {"ください", "下さい"}, {"こと", "事"}};
  for (const auto& [kana, kanji] : spellings) {
    SCOPED_TRACE(kana);
    // Move the kana below the forced AI answer, then explicitly select it.
    // Moving away and straight back to candidate zero cannot teach it.
    ASSERT_NO_FATAL_FAILURE(Convert(kanji, kana, "", kana));
    ASSERT_EQ(shown_, kanji);
    ASSERT_NO_FATAL_FAILURE(Commit(kana, true));
    for (const std::string& preceding : {std::string(), std::string("確認した。")}) {
      ASSERT_NO_FATAL_FAILURE(Convert(kanji, kana, "", kana, {}, preceding));
      EXPECT_FALSE(ranked_);
      EXPECT_EQ(shown_, kana);
    }
  }
}

TEST_F(AiHistoryTest, ScoresSentenceKeepingMatchingNeighbors) {
  constexpr char kTraining[] = "AIがきいてもんだいない";
  ASSERT_NO_FATAL_FAILURE(Convert("", "AIが聞いて問題ない", "", kTraining));
  commands::Command command;
  ASSERT_TRUE(session_->SegmentFocusRight(&command));
  ASSERT_NO_FATAL_FAILURE(Commit("AIが聴いて問題ない", true));

  constexpr char kReading[] = "AIがきいてもんだいない。かいじゅうにへんしんした";
  constexpr char kInitial[] = "AIが聴いて問題ない。怪獣に返信した";
  constexpr char kKept[] = "AIが聴いて問題ない。怪獣に変身した";
  ASSERT_NO_FATAL_FAILURE(Convert("AIが効いて問題ない。怪獣に変身した",
                                   kInitial, "", kReading,
                                   {{kInitial, -10}, {kKept, -3}}));
  EXPECT_TRUE(ranked_);
  EXPECT_EQ(shown_, kKept);
}

TEST_F(AiHistoryTest, ScoresEachOfTwoContextIndependentWords) {
  ASSERT_NO_FATAL_FAILURE(Convert("", "聞いて", "", "きいて"));
  commands::Command command;
  ASSERT_TRUE(session_->ConvertNext(&command));
  ASSERT_NO_FATAL_FAILURE(Commit("効いて", true));
  ASSERT_NO_FATAL_FAILURE(Convert("", "返信", "", "へんしん"));
  ASSERT_NO_FATAL_FAILURE(Commit("変身", true));

  constexpr char kReading[] = "おんがくをきいて、めーるにへんしん";
  constexpr char kInitial[] = "音楽を効いて、メールに変身";
  constexpr char kAi[] = "音楽を聴いて、メールに返信";
  constexpr char kKeptFirst[] = "音楽を効いて、メールに返信";
  constexpr char kKeptSecond[] = "音楽を聴いて、メールに変身";
  ASSERT_NO_FATAL_FAILURE(Convert(kAi, kInitial, "", kReading,
                                   {{kInitial, -14}, {kAi, -1},
                                    {kInitial, -14}, {kKeptFirst, -5},
                                    {kKeptSecond, -2}}));
  EXPECT_EQ(shown_, kInitial);
  ASSERT_NO_FATAL_FAILURE(Convert(kAi, kInitial, "", kReading,
                                   {{kInitial, -14}, {kAi, -1},
                                    {kInitial, -14}, {kKeptFirst, -5},
                                    {kKeptSecond, -6}},
                                   "連絡が来た。"));
  EXPECT_EQ(shown_, kAi);
}

}  // namespace
}  // namespace mozc::session
