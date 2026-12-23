// Regression tests for Mozlumi's automatic AI ranking with conversion history.
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/time/time.h"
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
    if (reply) {
      session.zenz_live_corrector_ =
          std::make_unique<ZenzLiveCorrector>(std::move(reply));
    }
    session.context_->mutable_composer()->SetPreeditTextForTestOnly(reading);
    session.context_->set_state(ImeContext::COMPOSITION);
  }

  static void ExpectNoWorker(const Session& s) {
    EXPECT_EQ(s.zenz_live_corrector_, nullptr);
    EXPECT_EQ(s.zenz_warmup_corrector_, nullptr);
    EXPECT_FALSE(s.zenz_warmup_pending_);
    ExpectCleared(s);
  }

  static void SeedPending(Session& s) {
    s.pending_ai_candidates_.pending = true;
    s.pending_ai_rank_.pending = true;
    s.pending_ai_rank_.key = "はんえい";
    s.pending_ai_rank_.issued_at = absl::InfiniteFuture();
    s.pending_typo_zenz_.pending = true;
    s.pending_typo_zenz_.key = "はんえい";
    s.pending_typo_zenz_.issued_at = absl::InfiniteFuture();
  }

  static void ExpectCleared(const Session& s) {
    EXPECT_FALSE(s.pending_ai_candidates_.pending);
    EXPECT_FALSE(s.pending_ai_rank_.pending);
    EXPECT_FALSE(s.pending_ai_rank_.prepared);
    EXPECT_FALSE(s.pending_typo_zenz_.pending);
  }

  static bool Force(Session& s, commands::Command* command) {
    return s.ForceZenzLiveCorrection(command, true);
  }

  static void CheckVisibleCorrection(Session& s) {
    SeedPending(s);
    // The ordinary Space conversion must keep polling for a pending score.
    commands::Command ordinary;
    s.ApplyTypoZenz(&ordinary);
    ASSERT_TRUE(ordinary.output().has_callback());
    ASSERT_TRUE(s.pending_typo_zenz_.pending);

    s.live_conversion_active_ = true;
    s.zenz_live_visible_generation_ = 42;
    s.zenz_live_key_ = s.live_conversion_key_ = "はんえい";
    s.zenz_live_mozc_value_ = s.live_conversion_value_ = "反映";
    s.zenz_live_value_ = "繁栄";
    ASSERT_TRUE(s.HasVisibleZenzLiveCorrection());
    commands::Command rank;
    s.ApplyAiRank(&rank);
    EXPECT_FALSE(rank.output().has_callback());
    EXPECT_FALSE(s.pending_ai_rank_.pending);
    commands::Command typo;
    s.ApplyTypoZenz(&typo);
    EXPECT_FALSE(typo.output().has_callback());
    EXPECT_FALSE(s.pending_typo_zenz_.pending);
  }

  static void RequestAfterResize(Session& s, commands::Command* command) {
    s.MaybeScheduleAiCandidates(command);
  }

  static void CheckStaleAggregate(Session& s,
                                  const std::vector<std::string>& keys) {
    Session::AiAggregate old;
    old.span.segment_index = 0;
    old.span.segment_keys = keys;
    old.key = "はんえいをかくにんする";
    old.mozc_value = "反映を確認する";
    old.ai_value = "繁栄を確認する";
    std::vector<engine::ExternalSegmentCandidate> replacements;
    size_t kana_kept = 0;
    EXPECT_EQ(s.MergeAiAggregatesForPromotion({old}, 10.0, false,
                                              &replacements, &kana_kept),
              0);
    EXPECT_TRUE(replacements.empty());
    EXPECT_EQ(kana_kept, 0);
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

  enum class Pause { kNone, kBeforeAnswer, kBeforeRank };

  // Exercise the product dictionary and the actual pre-Space suggestion list
  // with a fresh profile. No conversion command or AI response is involved.
  void ExpectSuggestion(const std::string& romaji, const std::string& reading,
                        const std::string& expected) {
    const auto config = config::ConfigHandler::GetProductDefaultConfig();
    commands::Request request;
    auto table = std::make_shared<composer::Table>();
    ASSERT_TRUE(table->InitializeWithRequestAndConfig(request, config));
    Session session(*engine_);
    session.SetConfig(config);
    session.SetRequest(request);
    session.SetTable(table);
    session.SetKeyMapManager(std::make_shared<keymap::KeyMapManager>(config));
    commands::Command command;
    for (const char c : romaji) {
      command.Clear();
      auto* input = command.mutable_input();
      input->set_type(commands::Input::SEND_KEY);
      auto* key = input->mutable_key();
      key->set_activated(true);
      key->set_mode(commands::HIRAGANA);
      key->set_key_code(c);
      ASSERT_TRUE(session.SendKey(&command));
    }
    ASSERT_EQ(Shown(command), reading);
    for (const auto& candidate : command.output().candidate_window().candidate()) {
      if (candidate.value() == expected) {
        return;
      }
    }
    FAIL() << "Missing suggestion for " << reading << ": " << expected;
  }

  // Use a fresh composition and context for each conversion. Only the engine
  // and its isolated history survive between the two sessions.
  void Convert(const std::string& ai, const std::string& expected_initial,
               const std::string& recheck = "",
               const std::string& reading = "はんえい",
               ScoreJobs score_jobs = {},
               std::string preceding = "", Pause pause = Pause::kNone) {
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
    if (pause == Pause::kBeforeAnswer) {
      pending_ = std::move(command);
      return;
    }
    Poll(std::move(command), preceding, pause);
  }

  void Poll(commands::Command command, const std::string& preceding = "",
            Pause pause = Pause::kNone) {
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
      if (pause == Pause::kBeforeRank && ranked_) {
        pending_ = std::move(command);
        return;
      }
    }
    shown_ = Shown(command);
    hint_ = command.output().ai_candidate_hint();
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
  commands::Command pending_;
  std::string hint_;
  std::string shown_;
  size_t protected_ = 0;
  bool ranked_ = false;
  bool same_word_ = false;
};

TEST_F(AiHistoryTest, SuggestsShiniseForRouhoBeforeSpace) {
  ExpectSuggestion("rouho", "ろうほ", "老舗");
}

TEST_F(AiHistoryTest, SuggestsFunikiForFuinkiBeforeSpace) {
  ExpectSuggestion("fuinki", "ふいんき", "雰囲気");
}

TEST_F(AiHistoryTest, TypoConversionWithoutScorer) {
  auto config = config::ConfigHandler::GetProductDefaultConfig();
  config.set_use_ai_conversion(false);
  commands::Request request;
  auto table = std::make_shared<composer::Table>();
  ASSERT_TRUE(table->InitializeWithRequestAndConfig(request, config));
  session_ = std::make_unique<Session>(*engine_);
  session_->SetConfig(config);
  session_->SetRequest(request);
  session_->SetTable(table);
  session_->SetKeyMapManager(std::make_shared<keymap::KeyMapManager>(config));
  commands::Command start;
  start.mutable_input()->set_type(commands::Input::SEND_COMMAND);
  auto* on = start.mutable_input()->mutable_command();
  on->set_type(commands::SessionCommand::TURN_ON_IME);
  on->set_composition_mode(commands::HIRAGANA);
  ASSERT_TRUE(session_->SendCommand(&start));

  for (char c : std::string("denhsa ")) {
    commands::Command cmd;
    cmd.mutable_input()->set_type(commands::Input::SEND_KEY);
    auto* key = cmd.mutable_input()->mutable_key();
    key->set_activated(true);
    key->set_mode(commands::HIRAGANA);
    if (c == ' ') {
      key->set_special_key(commands::KeyEvent::SPACE);
    } else {
      key->set_key_code(c);
    }
    ASSERT_TRUE(session_->SendKey(&cmd));
    ASSERT_TRUE(cmd.output().consumed());
    EXPECT_FALSE(cmd.output().has_callback());
    SessionTestPeer::ExpectNoWorker(*session_);
    if (c == ' ') {
      bool found = false;
      for (const auto& candidate : cmd.output().all_candidate_words().candidates()) {
        if (candidate.value() == "電車") found = true;
      }
      for (const auto& candidate : cmd.output().candidate_window().candidate()) {
        if (candidate.value() == "電車") found = true;
      }
      EXPECT_TRUE(found) << cmd.output().DebugString();
    }
  }
}

TEST_F(AiHistoryTest, NoScorerSkipsSpaceCallbackAndEnterWait) {
  // On unsupported CPUs even an imported AI setting must not schedule work.
  // On supported platforms check the normal AI-off path.
  auto config = config::ConfigHandler::GetProductDefaultConfig();
  if (!IsZenzPlatformSupported()) EXPECT_TRUE(config.use_ai_conversion());
  config.set_use_ai_conversion(!IsZenzPlatformSupported());
  config.set_enter_commit_candidate(config::Config::ENTER_COMMIT_AFTER_AI);
  commands::Request request;
  auto table = std::make_shared<composer::Table>();
  ASSERT_TRUE(table->InitializeWithRequestAndConfig(request, config));
  session_ = std::make_unique<Session>(*engine_);
  session_->SetConfig(config);
  session_->SetRequest(request);
  session_->SetTable(table);
  session_->SetKeyMapManager(std::make_shared<keymap::KeyMapManager>(config));
  SessionTestPeer::Prepare(*session_, nullptr, "", "はんえい");
  for (auto key : {commands::KeyEvent::SPACE, commands::KeyEvent::ENTER}) {
    commands::Command command;
    auto* input = command.mutable_input();
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(key);
    ASSERT_TRUE(session_->SendKey(&command));
    EXPECT_FALSE(command.output().has_callback());
    SessionTestPeer::ExpectNoWorker(*session_);
    if (key == commands::KeyEvent::SPACE) {
      EXPECT_EQ(Shown(command), "反映");
    } else {
      EXPECT_EQ(command.output().result().value(), "反映");
    }
  }
}

TEST_F(AiHistoryTest, EscapeDropsPendingScores) {
  ASSERT_NO_FATAL_FAILURE(Convert("反映", "反映"));
  SessionTestPeer::SeedPending(*session_);
  commands::Command cancel;
  cancel.mutable_input()->set_type(commands::Input::SEND_KEY);
  cancel.mutable_input()->mutable_key()->set_special_key(
      commands::KeyEvent::ESCAPE);
  ASSERT_TRUE(session_->SendKey(&cancel));
  ASSERT_NE(session_->context().state(), ImeContext::CONVERSION);
  SessionTestPeer::ExpectCleared(*session_);
}

TEST_F(AiHistoryTest, RevertDropsPendingScores) {
  ASSERT_NO_FATAL_FAILURE(Convert("反映", "反映"));
  SessionTestPeer::SeedPending(*session_);
  commands::Command cancel;
  cancel.mutable_input()->set_type(commands::Input::SEND_COMMAND);
  cancel.mutable_input()->mutable_command()->set_type(
      commands::SessionCommand::REVERT);
  ASSERT_TRUE(session_->SendCommand(&cancel));
  ASSERT_NE(session_->context().state(), ImeContext::CONVERSION);
  SessionTestPeer::ExpectCleared(*session_);
}

TEST_F(AiHistoryTest, ManualConversionDropsPendingScores) {
  ASSERT_NO_FATAL_FAILURE(Convert("反映", "反映"));
  SessionTestPeer::SeedPending(*session_);
  commands::Command manual;
  ASSERT_TRUE(SessionTestPeer::Force(*session_, &manual));
  SessionTestPeer::ExpectCleared(*session_);
}

TEST_F(AiHistoryTest, WithoutHistoryDropsPendingScores) {
  ASSERT_NO_FATAL_FAILURE(Convert("反映", "反映"));
  SessionTestPeer::SeedPending(*session_);
  commands::Command fresh;
  ASSERT_TRUE(session_->ConvertWithoutHistory(&fresh));
  SessionTestPeer::ExpectCleared(*session_);
}

TEST_F(AiHistoryTest, VisibleManualConversionRejectsScores) {
  ASSERT_NO_FATAL_FAILURE(Convert("反映", "反映"));
  SessionTestPeer::CheckVisibleCorrection(*session_);
}

TEST_F(AiHistoryTest, OldPollDoesNotConsumeManualResult) {
  ZenzLiveCorrector worker(
      std::make_unique<FixedReply>("繁栄", "", ScoreJobs{}));
  ZenzLiveRequest manual;
  manual.generation = 42;
  manual.key = "はんえい";
  worker.Submit(std::move(manual));
  for (int i = 0; i < 100; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_FALSE(worker.TakeResult(41).has_value());
    if (auto result = worker.TakeResult(42)) {
      EXPECT_EQ(result->value, "繁栄");
      EXPECT_FALSE(worker.TakeResult(42).has_value());
      return;
    }
  }
  FAIL() << "The newer response did not reach the manual conversion";
}

TEST_F(AiHistoryTest, AttachedQuestionMarkRetainsAiCandidate) {
  ASSERT_NO_FATAL_FAILURE(Convert("繁栄？", "反映？", "", "はんえい？", {}, "",
                                  Pause::kBeforeAnswer));
  commands::Command joined;
  ASSERT_TRUE(session_->SegmentWidthExpand(&joined));
  ASSERT_EQ(joined.output().preedit().segment_size(), 1);
  ASSERT_EQ(Shown(joined), "反映？");
  SessionTestPeer::RequestAfterResize(*session_, &joined);
  ASSERT_TRUE(joined.output().has_callback());
  ASSERT_NO_FATAL_FAILURE(Poll(std::move(joined)));
  EXPECT_TRUE(ranked_);
  EXPECT_EQ(shown_, "繁栄？");
}

TEST_F(AiHistoryTest, LateRankDoesNotReplaceResizedSegment) {
  for (bool expand : {false, true}) {
    SCOPED_TRACE(expand);
    ASSERT_NO_FATAL_FAILURE(Convert("繁栄を確認する", "反映を確認する", "",
                                    "はんえいをかくにんする", {}, "",
                                    Pause::kBeforeRank));
    ASSERT_TRUE(SessionTestPeer::Ranking(*session_));
    std::vector<std::string> original_keys;
    ASSERT_TRUE(session_->context().converter().GetConversionSegmentKeys(
        &original_keys));
    ASSERT_GE(original_keys.size(), 2);
    const auto& first = pending_.output().preedit().segment(0);
    ASSERT_EQ(first.value(), "反映を");
    commands::Command resized;
    ASSERT_TRUE(expand ? session_->SegmentWidthExpand(&resized)
                       : session_->SegmentWidthShrink(&resized));
    ASSERT_TRUE(SessionTestPeer::Ranking(*session_));
    ASSERT_NE(resized.output().preedit().segment(0).key(), first.key());
    SessionTestPeer::CheckStaleAggregate(*session_, original_keys);
    ASSERT_NO_FATAL_FAILURE(Poll(std::move(pending_)));
    EXPECT_FALSE(SessionTestPeer::Ranking(*session_));
    EXPECT_EQ(shown_, Shown(resized));
    EXPECT_TRUE(hint_.empty());
  }
}

TEST_F(AiHistoryTest, RejectedWordIsNotAdvertisedByAnUnchangedLabel) {
  ASSERT_NO_FATAL_FAILURE(Convert("反映を確忍する", "反映を確認する", "",
                                  "はんえいをかくにんする", {}, "",
                                  Pause::kBeforeAnswer));
  commands::Command focus;
  ASSERT_TRUE(session_->SegmentFocusRight(&focus));
  commands::Command resized;
  ASSERT_TRUE(session_->SegmentWidthShrink(&resized));
  ASSERT_EQ(resized.output().preedit().segment(0).value(), "反映を");
  ASSERT_NO_FATAL_FAILURE(Poll(std::move(pending_)));
  EXPECT_TRUE(hint_.empty());
  EXPECT_FALSE(ranked_);
}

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
