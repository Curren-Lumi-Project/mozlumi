// Regression tests for Mozlumi's automatic AI ranking with conversion history.
#include <atomic>
#include <chrono>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "composer/table.h"
#include "config/config_handler.h"
#include "converter/segments.h"
#include "data_manager/oss/oss_data_manager.h"
#include "engine/engine.h"
#include "engine/curren_platform.h"
#include "engine/engine_converter_interface.h"
#include "engine/reading_clock.h"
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

  static void PrepareTypo(Session& s, std::unique_ptr<ZenzClient> reply,
                          const std::string& raw) {
    s.zenz_live_corrector_ =
        std::make_unique<ZenzLiveCorrector>(std::move(reply));
    // One key at a time: the composer's automatic mode switch runs at
    // word boundaries, which a single InsertCharacter(raw) would skip.
    for (char c : raw) {
      commands::Command cmd;
      auto* input = cmd.mutable_input();
      input->set_type(commands::Input::SEND_KEY);
      auto* key = input->mutable_key();
      key->set_activated(true);
      key->set_mode(commands::HIRAGANA);
      key->set_key_code(c);
      ASSERT_TRUE(s.SendKey(&cmd));
    }
  }

  static void OfferCorrectionUnderTypedKey(Session& s) {
    // Exercise the history boundary even for an offer retaining the input
    // key. Real spelling fixes normally carry their corrected key.
    const auto& composer = s.context_->composer();
    ASSERT_EQ(s.context_->mutable_converter()->ReplaceSentenceTypoFixes(
                  {{composer.GetQueryForConversion(), "卵", "", "補正", false}},
                  composer.GetRawString()), 1);
  }

  static bool CanPromote(Session& s, const std::string& preedit) {
    auto* composer = s.context_->mutable_composer();
    composer->Reset();
    composer->SetPreeditTextForTestOnly(preedit);
    EXPECT_EQ(composer->GetStringForPreedit(), preedit);
    return s.CanPromoteTypoFix();
  }

  static double CorrectionMargin(bool latin, size_t length) {
    return Session::AiCorrectionMargin(latin, length);
  }

#if MOZLUMI_CURREN_DESKTOP
  static void PrepareEnterStage(Session& s, const std::string& typed,
                                bool rank) {
    const auto& c = s.context_->composer();
    const auto& converter = s.context_->converter();
    std::string key;
    ASSERT_TRUE(s.pending_ai_candidates_.pending);
    const auto fixes = converter.GetSentenceTypoFixesForZenz(&key);
    ASSERT_FALSE(fixes.empty());
    ASSERT_TRUE(converter.GetKanaTypoPromotions(c, {}).empty());
    ASSERT_TRUE(s.CanScoreAiReadingFix());
    ASSERT_FALSE(s.CanPromoteTypoFix());
    if (!rank) return;
    // Enter between submitting a same-reading comparison and consuming it.
    s.ClearAiCandidates();
    auto& prepared = s.pending_ai_rank_;
    prepared.prepared = true;
    prepared.key = key;
    prepared.mozc_value = typed;
    prepared.ai_value = "田名子";
    prepared.changed.push_back({0, key, prepared.ai_value});
    commands::Command poll;
    s.MaybeScheduleAiRank(&poll);
    ASSERT_TRUE(s.pending_ai_rank_.pending);
  }

  static void CheckNoLatinWait(Session& s, commands::Command* initial) {
    ASSERT_FALSE(s.CanScoreAiReadingFix());
    ASSERT_TRUE(s.CanScoreAiReadingFix(/*allow_latin=*/true));
    ASSERT_FALSE(s.CanPromoteTypoFix());
    s.ClearAiCandidates();
    initial->mutable_output()->clear_callback();
    s.MaybeScheduleTypoZenz(initial);
    ASSERT_TRUE(s.pending_typo_zenz_.pending);
    ASSERT_FALSE(s.pending_typo_zenz_.has_forced_scores());
    s.FinishAiWorkBeforeCommit();
    // Waiting would consume the callback even if the reply is already ready.
    EXPECT_TRUE(s.pending_typo_zenz_.pending);
  }

  // Make both sources available at once, independently of dictionary costs.
  static void CompareBothOffers(Session& s, const std::string& original,
                                commands::Command* cmd) {
    ASSERT_TRUE(s.pending_ai_candidates_.pending);
    Session::PendingTypoZenz previous;
    previous.issued_at = s.pending_ai_candidates_.issued_at;
    previous.original = original;
    previous.key = s.context_->composer().GetQueryForConversion();
    previous.prefix = "\uEE02\uEE00";
    s.ClearAiCandidates();
    auto* converter = s.context_->mutable_converter();
    ASSERT_TRUE(converter->InsertAiReadingCorrection("でんち", "電池"));
    const auto raw = s.context_->composer().GetRawString();
    ASSERT_EQ(converter->ReplaceSentenceTypoFixes(
                  {{"でんしゃ", "電車", "", "AI補正", false}}, raw), 1);
    ASSERT_EQ(converter->GetAiCorrectionOffers(raw, original).size(), 2);
    cmd->Clear();
    s.MaybeRankAiCorrections(cmd, previous, /*stray_allowed=*/false);
    ASSERT_FALSE(cmd->output().has_callback());
    s.MaybeRankAiCorrections(cmd, previous, /*stray_allowed=*/true);
    ASSERT_TRUE(cmd->output().has_callback());
  }
#endif

  static void UndoWithPendingConversion(Session& s) {
    s.PushUndoContext();
    SeedPending(s);
    commands::Command undo;
    ASSERT_TRUE(s.Undo(&undo));
    EXPECT_FALSE(s.HasUndoContext());
    ExpectCleared(s);
  }

  // Start the clock at the scheduling boundary. In a debug build the
  // preceding conversion can use the whole Enter budget before this point.
  static void SubmitDuringEnter(Session& s, bool rank, bool expired = false) {
    s.ClearAiCandidates();
    if (rank) {
      auto& prepared = s.pending_ai_rank_;
      prepared.prepared = true;
      prepared.key = s.context_->composer().GetQueryForConversion();
      prepared.mozc_value = "反映";
      prepared.ai_value = "繁栄";
      prepared.changed.push_back({0, prepared.key, prepared.ai_value});
    }
    commands::Command poll;
    s.finishing_ai_before_commit_ = true;
    s.ai_commit_deadline_ = expired ? absl::InfinitePast()
                                    : absl::Now() + absl::Milliseconds(200);
    if (rank) {
      s.MaybeScheduleAiRank(&poll);
    } else {
      s.MaybeScheduleTypoZenz(&poll);
    }
    EXPECT_EQ(poll.output().has_callback(), !expired);
    if (rank) EXPECT_EQ(s.pending_ai_rank_.pending, !expired);
  }

  static void CheckExpiredSubmission(Session& s) {
    s.ClearAiCandidates();
    s.finishing_ai_before_commit_ = true;
    s.ai_commit_deadline_ = absl::InfinitePast();
    commands::Command poll;
    s.MaybeScheduleTypoZenz(&poll);
    EXPECT_FALSE(s.pending_typo_zenz_.pending);
    EXPECT_FALSE(poll.output().has_callback());
  }

  static void WaitForKanaScore(Session& s) {
    s.ClearAiCandidates();
    auto& pending = s.pending_typo_zenz_;
    pending.pending = true;
    pending.generation = ++s.zenz_live_generation_;
    pending.key = s.context_->composer().GetQueryForConversion();
    pending.original = "田中";
    pending.fixes.emplace_back();
    pending.issued_at = absl::Now();
    ZenzLiveRequest request;
    request.generation = pending.generation;
    request.key = pending.key;
    request.prompt = zenz::EncodeZenzTypoBatchPrompt(
        "\uEE02\uEE00", {"タナカ\uEE01", "タナガ\uEE01"});
    request.timeout_msec = 100;
    request.issued_at = pending.issued_at;
    s.zenz_live_corrector_->Submit(std::move(request));
    s.FinishAiWorkBeforeCommit();
    EXPECT_FALSE(s.pending_typo_zenz_.pending);
  }

  static bool ReadingScorePending(const Session& s) {
    return s.pending_typo_zenz_.pending &&
           s.pending_typo_zenz_.reading_fix.has_value();
  }

  static bool CanScoreReading(const Session& s) {
    return s.CanScoreAiReadingFix();
  }

  static void SetAiHint(Session& s) {
    s.ai_candidate_badge_ = Session::AiCandidateBadge::kAvailable;
    s.ai_candidate_hint_ = "駅";
  }

  static void AgeShown(Session& s) {
    s.shown_before_ai_first_time_ -= absl::Milliseconds(301);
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

  static bool HasSpaceRequest(const Session& s, const std::string& reading) {
    return s.pending_ai_candidates_.pending &&
           s.pending_ai_candidates_.key == reading;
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

// Use the real dictionary and polling path, with deterministic scores.
class TypoReply : public ZenzClient {
 public:
  enum class Mode { kStrong, kSmall, kTimeout, kSlow, kPreferAllFixes, kSameFix };
  explicit TypoReply(Mode mode) : mode_(mode) {}
  bool IsAvailable() const override { return true; }

  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.key = request.key;
    response.ok = true;
    std::string prefix;
    std::vector<std::string> jobs;
    const bool scoring =
        zenz::DecodeZenzTypoBatchPrompt(request.prompt, &prefix, &jobs);
    if (mode_ == Mode::kSlow) {
      // Each phase fits in 300 ms, but the two together do not.
      std::this_thread::sleep_for(std::chrono::milliseconds(210));
    }
    if (!scoring) {
      response.value = mode_ == Mode::kSameFix ? "電車" : request.mozc_value;
      return response;
    }
    response.timeout = mode_ == Mode::kTimeout;
    std::vector<zenz::ZenzTypoBatchResult> scores;
    for (const auto& job : jobs) {
      const bool target = !scores.empty() &&
                          (mode_ == Mode::kPreferAllFixes ||
                           mode_ == Mode::kSmall ||
                           job.starts_with("デンシャ") ||
                           job.starts_with("サカナヲタベル"));
      const double score = target ? (mode_ == Mode::kSmall ? -26 : -1) : -30;
      scores.push_back({true, score, 0.0, ""});
    }
    response.value = zenz::EncodeZenzTypoBatchResponse(scores);
    return response;
  }

 private:
  Mode mode_;
};

#if MOZLUMI_CURREN_DESKTOP
// Exercise both complete-surface scores in one batch. The ordinary
// continuation gain is deliberately different from the forced gain.
class KanaReply : public ZenzClient {
 public:
  explicit KanaReply(double kana, double ai = 0)
      : kana_(kana), ai_(ai) {}
  bool IsAvailable() const override { return true; }
  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.key = request.key;
    response.ok = true;
    std::string prefix;
    std::vector<std::string> jobs;
    if (!zenz::DecodeZenzTypoBatchPrompt(request.prompt, &prefix, &jobs)) {
      typed_ = request.mozc_value;
      response.value = ai_ ? "魚と食べる" : typed_;
      return response;
    }
    std::vector<zenz::ZenzTypoBatchResult> scores;
    int regular = 0, baseline = 0, ai = 0;
    for (const auto& job : jobs) {
      double score = -30;
      if (job == "サカナヲタベル\uEE01魚を食べる") {
        score += kana_;
        ++regular;
      } else if (job == "サカナエオタベル\uEE01" + typed_) {
        ++baseline;
      } else if (job == "サカナトタベル\uEE01魚と食べる") {
        score += ai_;
        ++ai;
      } else if (job == "サカナヲタベル\uEE01") {
        score = -1;
      }
      scores.push_back({true, score, job.ends_with("食べる") ? -100.0 : 0.0, ""});
    }
    EXPECT_EQ(regular, 1);
    EXPECT_EQ(baseline, 1);
    EXPECT_EQ(ai, ai_ ? 1 : 0);
    response.value = zenz::EncodeZenzTypoBatchResponse(scores);
    return response;
  }

 private:
  double kana_;
  double ai_;
  std::string typed_;
};

class MultiKeyReply : public ZenzClient {
 public:
  explicit MultiKeyReply(double gain, double ordinary = 0)
      : gain_(gain), ordinary_(ordinary) {}
  bool IsAvailable() const override { return true; }
  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.key = request.key;
    response.ok = true;
    std::string prefix;
    std::vector<std::string> jobs;
    if (!zenz::DecodeZenzTypoBatchPrompt(request.prompt, &prefix, &jobs)) {
      response.value = ordinary_ > 0 ? "電池" : "卵";
      return response;
    }
    std::vector<zenz::ZenzTypoBatchResult> scores;
    for (const auto& job : jobs) {
      if (job == "タマゴ\uEE01卵" || job == "デンチ\uEE01電池") {
        scores.push_back({true, -100 + gain_, -200, ""});
      } else if (job == "デンシャ\uEE01") {
        scores.push_back({true, -100 + ordinary_, 0, ""});
      } else {
        scores.push_back({true, -100, 0, ""});
      }
    }
    response.value = zenz::EncodeZenzTypoBatchResponse(scores);
    return response;
  }

 private:
  double gain_;
  double ordinary_;
};

class ObservedScoreReply : public ZenzClient {
 public:
  explicit ObservedScoreReply(std::string answer, bool multi = false)
      : answer_(std::move(answer)), multi_(multi) {}
  bool IsAvailable() const override { return true; }
  ZenzLiveResponse Convert(const ZenzLiveRequest& req) override {
    ZenzLiveResponse response;
    response.generation = req.generation;
    response.key = req.key;
    response.ok = true;
    std::string prefix;
    std::vector<std::string> jobs;
    if (!zenz::DecodeZenzTypoBatchPrompt(req.prompt, &prefix, &jobs)) {
      response.value = answer_.empty() ? req.mozc_value : answer_;
      return response;
    }
    if (req.timeout_msec > max_timeout.load()) max_timeout = req.timeout_msec;
    std::vector<zenz::ZenzTypoBatchResult> scores;
    for (const auto& job : jobs) {
      const bool match = job.ends_with("\uEE01" + answer_) &&
                         !answer_.empty();
      const bool same = job.starts_with(req.reading_katakana + "\uEE01");
      if (match && !same) ++forced;
      scores.push_back({true, match && (multi_ != same) ? -1.0 : -100.0,
                        0, ""});
    }
    response.value = zenz::EncodeZenzTypoBatchResponse(scores);
    return response;
  }
  std::atomic<int> forced{0};
  std::atomic<int> max_timeout{0};

 private:
  const std::string answer_;
  const bool multi_;
};

// The first batch adds a previously unoffered correction. Only the
// subsequent comparison with the typed reading can promote it.
class EnterBatchReply : public ZenzClient {
 public:
  bool IsAvailable() const override { return true; }
  ZenzLiveResponse Convert(const ZenzLiveRequest& req) override {
    ZenzLiveResponse response;
    response.generation = req.generation;
    response.key = req.key;
    response.ok = true;
    std::string prefix;
    std::vector<std::string> jobs;
    if (!zenz::DecodeZenzTypoBatchPrompt(req.prompt, &prefix, &jobs)) {
      response.value = req.mozc_value;
      return response;
    }
    EXPECT_GT(req.timeout_msec, 0);
    const bool batch = jobs.front().ends_with("\uEE01");
    const bool rank = jobs.size() == 2 && jobs.back().ends_with("\uEE01田名子");
    if (!rank) EXPECT_LE(req.timeout_msec, 300);
    if (batch) {
      ++batches;
    } else if (!rank) {
      ++checks;
    }
    std::vector<zenz::ZenzTypoBatchResult> scores;
    for (size_t i = 0; i < jobs.size(); ++i) {
      scores.push_back({true, i && !rank ? -1.0 : -100.0, 0, ""});
    }
    response.value = zenz::EncodeZenzTypoBatchResponse(scores);
    return response;
  }

  std::atomic<int> batches{0};
  std::atomic<int> checks{0};
};

class TypedReadingReply : public ZenzClient {
 public:
  TypedReadingReply(std::string answer, double gain, bool prior = false)
      : answer_(std::move(answer)), gain_(gain), prior_(prior) {}
  bool IsAvailable() const override { return true; }
  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.key = request.key;
    response.ok = true;
    std::string prefix;
    std::vector<std::string> jobs;
    if (!zenz::DecodeZenzTypoBatchPrompt(request.prompt, &prefix, &jobs)) {
      original_ = request.mozc_value;
      response.value = answer_;
      return response;
    }
    const auto typed = request.reading_katakana + "\uEE01";
    const bool same = jobs.size() == 2 && jobs.front() == typed + original_ &&
                      jobs.back() == typed + answer_;
    if (same) {
      EXPECT_FALSE(prior_);
      ++checks;
    }
    std::vector<zenz::ZenzTypoBatchResult> scores;
    for (const auto& job : jobs) {
      // Forced scores alone favor the offer. The continuation decides.
      if (same && job == typed + answer_) {
        scores.push_back({true, -1, gain_ - 29.0, ""});
      } else if (prior_ && job == "タマゴ\uEE01卵") {
        scores.push_back({true, -2, -100, ""});
      } else {
        scores.push_back({true, -30, 0, ""});
      }
    }
    response.value = zenz::EncodeZenzTypoBatchResponse(scores);
    return response;
  }
  int checks = 0;

 private:
  std::string answer_;
  double gain_;
  bool prior_;
  std::string original_;
};

class ReadingReply : public ZenzClient {
 public:
  enum Mode { kStrong, kBoundary, kMissing, kTimeout, kInvalid, kSlow };
  explicit ReadingReply(Mode mode) : mode_(mode) {}
  bool IsAvailable() const override { return true; }

  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.key = request.key;
    response.ok = true;
    std::string prefix;
    std::vector<std::string> jobs;
    if (!zenz::DecodeZenzTypoBatchPrompt(request.prompt, &prefix, &jobs)) {
      original_ = request.mozc_value;
      response.value = "卵";
      return response;
    }
    if (mode_ == kSlow) {
      std::this_thread::sleep_for(std::chrono::milliseconds(350));
    }
    response.timeout = mode_ == kTimeout;
    EXPECT_GE(jobs.size(), 2u);
    if (jobs.size() < 2) return response;
    EXPECT_EQ(jobs[jobs.size() - 2], "タナゴ\uEE01" + original_);
    if (jobs.back() == "タナゴ\uEE01卵") {
      // The second pass uses the typed reading for both surfaces.
      EXPECT_EQ(jobs.size(), 2u);
      response.value = zenz::EncodeZenzTypoBatchResponse(
          {{true, -15.0, 0, ""}, {true, -1.0, -100.0, ""}});
      return response;
    }
    EXPECT_EQ(jobs.back(), "タマゴ\uEE01卵");
    std::vector<zenz::ZenzTypoBatchResult> scores(jobs.size());
    // A deliberately adverse continuation must not affect the forced score.
    scores[jobs.size() - 2] = {true, -15, 0, ""};
    double score = mode_ == kBoundary ? -4.0 : -3.9999;
    if (mode_ == kInvalid) score = std::numeric_limits<double>::infinity();
    scores.back() = {mode_ != kMissing, score, -100, ""};
    response.value = zenz::EncodeZenzTypoBatchResponse(scores);
    return response;
  }

 private:
  Mode mode_;
  std::string original_;
};
#endif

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

  enum class Pause { kNone, kBeforeAnswer, kBeforeRank, kReadingScore };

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
               std::string preceding = "", Pause pause = Pause::kNone,
               bool force_first = false) {
    if (!recheck.empty()) {
      preceding = "反映した。";
    }
    auto config = config::ConfigHandler::GetProductDefaultConfig();
    config.set_use_ai_conversion(!ai.empty());
    config.set_ai_candidate_first(force_first);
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

  void StartTypo(bool commit_shown,
                 TypoReply::Mode mode = TypoReply::Mode::kStrong,
                 bool weak = false, const std::string& raw = "denhsa",
                 std::unique_ptr<ZenzClient> reading = nullptr) {
    auto config = config::ConfigHandler::GetProductDefaultConfig();
    config.set_use_ai_conversion(true);
    config.set_ai_candidate_first(false);
#ifndef NDEBUG
    // These scripted replies test ranking, not how fast a debug build can
    // replay a reading. Keep the search clock stable through Poll and Enter.
    // The real Enter deadline and the worker timeouts are independent.
    if (reading) {
      reading_clock_.emplace();
    } else {
      reading_clock_.reset();
    }
#endif
    config.set_ai_candidate_auto_first(reading != nullptr);
    config.set_enter_commit_candidate(commit_shown
        ? config::Config::ENTER_COMMIT_SHOWN
        : config::Config::ENTER_COMMIT_AFTER_AI);
    if (weak) {
      config.set_typo_correction_strength(config::Config::TYPO_CORRECTION_WEAK);
    }
    commands::Request request;
    auto table = std::make_shared<composer::Table>();
    ASSERT_TRUE(table->InitializeWithRequestAndConfig(request, config));
    session_ = std::make_unique<Session>(*engine_);
    session_->SetConfig(config);
    session_->SetRequest(request);
    session_->SetTable(table);
    session_->SetKeyMapManager(std::make_shared<keymap::KeyMapManager>(config));
    if (!reading) reading = std::make_unique<TypoReply>(mode);
    SessionTestPeer::PrepareTypo(*session_, std::move(reading), raw);
    pending_.Clear();
    pending_.mutable_input()->set_type(commands::Input::SEND_KEY);
    pending_.mutable_input()->mutable_key()->set_special_key(
        commands::KeyEvent::SPACE);
    ASSERT_TRUE(session_->SendKey(&pending_));
    ASSERT_TRUE(pending_.output().has_callback());
    typed_ = Shown(pending_);
    ASSERT_FALSE(typed_.empty());
    ASSERT_NE(typed_, "電車");
  }

  std::string Enter() {
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SEND_KEY);
    command.mutable_input()->mutable_key()->set_special_key(
        commands::KeyEvent::ENTER);
    EXPECT_TRUE(session_->SendKey(&command));
    return command.output().result().value();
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
      if ((pause == Pause::kBeforeRank && ranked_) ||
          (pause == Pause::kReadingScore &&
           SessionTestPeer::ReadingScorePending(*session_))) {
        pending_ = std::move(command);
        return;
      }
    }
    shown_ = Shown(command);
    hint_ = command.output().ai_candidate_hint();
    last_ = command.output();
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

  // Clear the other store before checking for an actual entry.
  bool RemoveLearning(const std::string& value,
                      const std::string& key = "はんえい",
                      bool prediction = false) {
    if (prediction) {
      engine_->ClearUserHistory();
    } else {
      engine_->ClearUserPrediction();
    }
    engine_->Wait();
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key(key);
    auto* c = segment->add_candidate();
    c->key = c->content_key = key;
    c->value = c->content_value = value;
    return engine_->GetConverter()->DeleteCandidateFromHistory(segments, 0, 0);
  }

  // Isolate the two learning stores before checking for an actual entry.
  // An ordinary user choice is a positive control for each store.
  void CheckCorrectionHistory(bool prediction) {
    ASSERT_NO_FATAL_FAILURE(Convert("", "反映"));
    ASSERT_NO_FATAL_FAILURE(Commit("繁栄", true));
    ASSERT_TRUE(RemoveLearning("繁栄", "はんえい", prediction));
    ASSERT_FALSE(RemoveLearning("繁栄", "はんえい", prediction));

    ASSERT_NO_FATAL_FAILURE(StartTypo(false, TypoReply::Mode::kSmall));
    ASSERT_NO_FATAL_FAILURE(Poll(std::move(pending_)));
    const auto typed = session_->context().composer().GetQueryForConversion();
    ASSERT_NE(typed, "でんしゃ");
    ASSERT_NO_FATAL_FAILURE(Commit("電車", true));
    EXPECT_FALSE(RemoveLearning("電車", typed, prediction));
    EXPECT_FALSE(RemoveLearning("電車", "でんしゃ", prediction));

    ASSERT_NO_FATAL_FAILURE(
        StartTypo(false, TypoReply::Mode::kSmall, false, "tanago"));
    ASSERT_NO_FATAL_FAILURE(Poll(std::move(pending_)));
    ASSERT_EQ(session_->context().composer().GetQueryForConversion(), "たなご");
    ASSERT_NO_FATAL_FAILURE(
        SessionTestPeer::OfferCorrectionUnderTypedKey(*session_));
    ASSERT_NO_FATAL_FAILURE(Commit("卵", true));
    EXPECT_FALSE(RemoveLearning("卵", "たなご", prediction));
  }

#ifndef NDEBUG
  std::optional<engine::ScopedReadingClockForTest> reading_clock_;
#endif
  std::unique_ptr<Engine> engine_;
  std::unique_ptr<Session> session_;
  commands::Command pending_;
  commands::Output last_;
  std::string typed_;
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

TEST_F(AiHistoryTest, PromotionAndEnterWaitRequireCorrectionAndStrayRomaji) {
  Session s(*engine_);
  auto config = config::ConfigHandler::GetProductDefaultConfig();
  s.SetConfig(config);
  EXPECT_FALSE(SessionTestPeer::CanPromote(s, "くさwww"));
  EXPECT_FALSE(SessionTestPeer::CanPromote(s, "おk"));
  EXPECT_FALSE(SessionTestPeer::CanPromote(s, "だｋらChiFiの"));
  EXPECT_FALSE(SessionTestPeer::CanPromote(s, "おはよう"));
  EXPECT_TRUE(SessionTestPeer::CanPromote(s, "だｋら"));
  config.set_use_typing_correction(false);
  s.SetConfig(config);
  EXPECT_FALSE(SessionTestPeer::CanPromote(s, "だｋら"));
  config.set_use_typing_correction(true);
  config.set_use_typo_correction_conversion(false);
  s.SetConfig(config);
  EXPECT_FALSE(SessionTestPeer::CanPromote(s, "だｋら"));
  config.set_use_typo_correction_conversion(true);
  config.set_typo_correction_strength(config::Config::TYPO_CORRECTION_WEAK);
  s.SetConfig(config);
  EXPECT_FALSE(SessionTestPeer::CanPromote(s, "だｋら"));
  config.set_typo_correction_strength(config::Config::TYPO_CORRECTION_STRONG);
  s.SetConfig(config);
  EXPECT_TRUE(SessionTestPeer::CanPromote(s, "だｋら"));
}

TEST_F(AiHistoryTest, EnterWaitsForStrayTypoAfterAiCandidate) {
  StartTypo(false);
  EXPECT_EQ(Enter(), "電車");
}

TEST_F(AiHistoryTest, EnterUsesOneBudgetForGenerationAndTypo) {
  StartTypo(false, TypoReply::Mode::kSlow);
  EXPECT_EQ(Enter(), typed_);
}

TEST_F(AiHistoryTest, PromotedTypoClearsAiBadgeAndHonorsShownEnter) {
  StartTypo(true);
  SessionTestPeer::SetAiHint(*session_);
  Poll(std::move(pending_));
  ASSERT_EQ(shown_, "電車");
  EXPECT_TRUE(last_.typing_correction_available());
  EXPECT_TRUE(last_.typing_correction_hint().empty());
  EXPECT_FALSE(last_.ai_candidate_available());
  EXPECT_FALSE(last_.ai_candidate_applied());
  EXPECT_TRUE(hint_.empty());
  EXPECT_EQ(Enter(), typed_);
}

TEST_F(AiHistoryTest, ShownEnterKeepsVisibleFixAfterGracePeriod) {
  StartTypo(true);
  Poll(std::move(pending_));
  ASSERT_EQ(shown_, "電車");
  SessionTestPeer::AgeShown(*session_);
  EXPECT_EQ(Enter(), "電車");
}

TEST_F(AiHistoryTest, SpaceAfterPromotedTypoRestoresTheTypedConversion) {
  StartTypo(true);
  Poll(std::move(pending_));
  ASSERT_EQ(shown_, "電車");
  commands::Command next;
  next.mutable_input()->set_type(commands::Input::SEND_KEY);
  next.mutable_input()->mutable_key()->set_special_key(
      commands::KeyEvent::SPACE);
  ASSERT_TRUE(session_->SendKey(&next));
  EXPECT_EQ(Shown(next), typed_);
  EXPECT_EQ(Enter(), typed_);
}

TEST_F(AiHistoryTest, NoPromotionWithWeakCorrectionSmallGainOrTimeout) {
  for (auto mode : {TypoReply::Mode::kStrong, TypoReply::Mode::kSmall,
                    TypoReply::Mode::kTimeout}) {
    StartTypo(false, mode, /*weak=*/mode == TypoReply::Mode::kStrong);
    Poll(std::move(pending_));
    EXPECT_EQ(shown_, typed_);
  }
}

TEST_F(AiHistoryTest, AutoSwitchedEnglishWordSurvivesHighScoringFix) {
  StartTypo(false, TypoReply::Mode::kPreferAllFixes, false, "googlede");
  ASSERT_EQ(typed_, "googleで");
  Poll(std::move(pending_));
  EXPECT_TRUE(last_.typing_correction_available());
  EXPECT_FALSE(last_.typing_correction_hint().empty());
  EXPECT_EQ(shown_, typed_);
  EXPECT_EQ(Enter(), typed_);
}

TEST_F(AiHistoryTest, SmallGainKeepsDmFirst) {
  StartTypo(false, TypoReply::Mode::kSmall, false, "dmwokaku");
  ASSERT_EQ(typed_, "dmを書く");
  Poll(std::move(pending_));
  EXPECT_EQ(shown_, typed_);
  EXPECT_EQ(Enter(), typed_);
}

TEST_F(AiHistoryTest, NoStrayRomajiKeepsTypedFirstAndFixAsHint) {
  StartTypo(false, TypoReply::Mode::kStrong, false, "sakanaeotaberu");
  Poll(std::move(pending_));
  EXPECT_EQ(shown_, typed_);
  EXPECT_TRUE(last_.typing_correction_available());
  EXPECT_FALSE(last_.typing_correction_hint().empty());
  EXPECT_EQ(Enter(), typed_);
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

TEST_F(AiHistoryTest, SpaceUsesTheEntireReadingUpTo96Characters) {
  auto config = config::ConfigHandler::GetProductDefaultConfig();
  config.set_use_ai_conversion(true);
  commands::Request request;
  auto table = std::make_shared<composer::Table>();
  ASSERT_TRUE(table->InitializeWithRequestAndConfig(request, config));
  for (int length : {64, 65, 96, 97}) {
    SCOPED_TRACE(length);
    session_ = std::make_unique<Session>(*engine_);
    session_->SetConfig(config);
    session_->SetRequest(request);
    session_->SetTable(table);
    session_->SetKeyMapManager(std::make_shared<keymap::KeyMapManager>(config));
    std::string reading;
    for (int i = 0; i < length / 4; ++i) reading += "あしたは";
    if (length % 4) reading += "ね";
    SessionTestPeer::Prepare(
        *session_, std::make_unique<FixedReply>("明日", "", ScoreJobs{}),
        "", reading);
    commands::Command command;
    auto* input = command.mutable_input();
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::SPACE);
    ASSERT_TRUE(session_->SendKey(&command));
    EXPECT_FALSE(Shown(command).empty());
    EXPECT_EQ(SessionTestPeer::HasSpaceRequest(*session_, reading), length <= 96);
    EXPECT_EQ(command.output().has_callback(), length <= 96);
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
  // Keep the joined candidate available without overriding the user's resize.
  EXPECT_TRUE(ranked_);
  EXPECT_EQ(shown_, "反映？");
  ASSERT_NO_FATAL_FAILURE(Commit("繁栄？", true));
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

#if MOZLUMI_CURREN_DESKTOP
TEST_F(AiHistoryTest, AutoFirstProtectsRecognizedEnglishBothScores) {
  for (bool multi : {false, true}) {
    StartTypo(false, TypoReply::Mode::kStrong, false, "googlede",
              std::make_unique<ObservedScoreReply>("午後で", multi));
    ASSERT_EQ(typed_, "googleで");
    Poll(std::move(pending_));
    EXPECT_EQ(shown_, typed_) << multi;
  }
}

TEST_F(AiHistoryTest, ExplicitCorrectionDoesNotTrainMistypedReading) {
  StartTypo(false, TypoReply::Mode::kSmall);
  Poll(std::move(pending_));
  ASSERT_EQ(shown_, typed_);
  const auto key = session_->context().composer().GetQueryForConversion();
  Commit("電車", true);
  EXPECT_FALSE(RemoveLearning("電車", key));
}

TEST_F(AiHistoryTest, NoForcedPairForOneLatinEdit) {
  auto reply = std::make_unique<ObservedScoreReply>("卵", true);
  auto* observed = reply.get();
  StartTypo(false, TypoReply::Mode::kStrong, false, "tamgo", std::move(reply));
  Poll(std::move(pending_));
  EXPECT_EQ(observed->forced.load(), 0);
  EXPECT_EQ(shown_, typed_);
}

TEST_F(AiHistoryTest, EnterWaitsForKanaBeforeTypedReadingCheck) {
  StartTypo(false, TypoReply::Mode::kStrong, false, "tanaka",
            std::make_unique<TypoReply>(TypoReply::Mode::kTimeout));
  SessionTestPeer::WaitForKanaScore(*session_);
}

TEST_F(AiHistoryTest, EnterDuringGenerationOrRankWaitsForTypedReading) {
  for (bool rank : {false, true}) {
    SCOPED_TRACE(rank);
    auto reply = std::make_unique<EnterBatchReply>();
    auto* observed = reply.get();
    StartTypo(false, TypoReply::Mode::kStrong, false, "tanago", std::move(reply));
    ASSERT_NO_FATAL_FAILURE(
        SessionTestPeer::PrepareEnterStage(*session_, typed_, rank));
    EXPECT_NE(Enter(), typed_);
    EXPECT_EQ(observed->batches.load(), 1);
    EXPECT_EQ(observed->checks.load(), 1);
  }
}

TEST_F(AiHistoryTest, EnterSkipsUnpromotableLatinScoring) {
  StartTypo(false, TypoReply::Mode::kStrong, false, "ChiFitamago",
            std::make_unique<ObservedScoreReply>(""));
  SessionTestPeer::CheckNoLatinWait(*session_, &pending_);
  EXPECT_EQ(Enter(), typed_);
}

TEST_F(AiHistoryTest, ExpiredEnterCannotScheduleRank) {
  StartTypo(false, TypoReply::Mode::kStrong, false, "hanei",
            std::make_unique<ObservedScoreReply>("繁栄"));
  SessionTestPeer::SubmitDuringEnter(*session_, true, /*expired=*/true);
}

TEST_F(AiHistoryTest, ExpiredEnterCannotStartNewWork) {
  StartTypo(false);
  SessionTestPeer::CheckExpiredSubmission(*session_);
}

TEST_F(AiHistoryTest, WorkerTimeoutWithinEnterBudget) {
  for (bool rank : {false, true}) {
    auto reply = std::make_unique<ObservedScoreReply>(rank ? "繁栄" : "");
    auto* observed = reply.get();
    StartTypo(false, TypoReply::Mode::kStrong, false,
              rank ? "hanei" : "denhsa", std::move(reply));
    SessionTestPeer::SubmitDuringEnter(*session_, rank);
    for (int i = 0; i < 200 && observed->max_timeout.load() == 0; ++i) {
      absl::SleepFor(absl::Milliseconds(5));
    }
    EXPECT_GT(observed->max_timeout.load(), 0) << rank;
    EXPECT_LE(observed->max_timeout.load(), 200) << rank;
  }
}

TEST_F(AiHistoryTest, UndoClearsAllConversionWork) {
  StartTypo(false);
  SessionTestPeer::UndoWithPendingConversion(*session_);
}

TEST_F(AiHistoryTest, CommittedFixLeavesNoConversionHistory) {
  CheckCorrectionHistory(false);
}

TEST_F(AiHistoryTest, CommittedFixLeavesNoSuggestionHistory) {
  CheckCorrectionHistory(true);
}

TEST_F(AiHistoryTest, ReadingCorrectionUsesTypedKeyAndContinuation) {
  EXPECT_EQ(SessionTestPeer::CorrectionMargin(false, 4), 8.0);
  EXPECT_EQ(SessionTestPeer::CorrectionMargin(false, 3), 8.5);
  EXPECT_EQ(SessionTestPeer::CorrectionMargin(true, 4), 14.0);
  EXPECT_EQ(SessionTestPeer::CorrectionMargin(true, 3), 14.5);
  for (double gain : {8.4999, 8.5}) {
    auto reply = std::make_unique<TypedReadingReply>("卵", gain);
    auto* observed = reply.get();
    StartTypo(false, TypoReply::Mode::kStrong, false, "tanago", std::move(reply));
    Poll(std::move(pending_));
    ASSERT_EQ(observed->checks, 1);
    EXPECT_EQ(shown_, gain < 8.5 ? typed_ : "卵");
    if (gain < 8.5) continue;
    EXPECT_TRUE(last_.typing_correction_available());
    commands::Command next;
    ASSERT_TRUE(session_->ConvertNext(&next));
    EXPECT_EQ(Shown(next), typed_);
    ASSERT_GE(next.output().all_candidate_words().candidates_size(), 2);
    EXPECT_EQ(next.output().all_candidate_words().candidates(0)
                  .annotation().description(), "AI補正");
  }
}

TEST_F(AiHistoryTest, ReadingCorrectionRequiresStrayPermissionForLatin) {
  for (double gain : {13.9999, 14.0}) {
    auto reply = std::make_unique<TypedReadingReply>("電池", gain);
    auto* observed = reply.get();
    StartTypo(false, TypoReply::Mode::kStrong, false, "denhsa", std::move(reply));
    Poll(std::move(pending_));
    ASSERT_EQ(observed->checks, 1);
    EXPECT_EQ(shown_, gain < 14.0 ? typed_ : "電池");
  }
  auto reply = std::make_unique<TypedReadingReply>("卵", 25);
  auto* observed = reply.get();
  StartTypo(false, TypoReply::Mode::kStrong, false, "tamgo", std::move(reply));
  Poll(std::move(pending_));
  EXPECT_EQ(observed->checks, 0);
  EXPECT_EQ(shown_, typed_);
}

TEST_F(AiHistoryTest, HighestTypedReadingGainWinsAcrossBothAiLabels) {
  StartTypo(false, TypoReply::Mode::kStrong, false, "denhsa",
            std::make_unique<FixedReply>(
                "", "", ScoreJobs{{"", -30}, {"電池", -15}, {"電車", -10}}));
  ASSERT_NO_FATAL_FAILURE(
      SessionTestPeer::CompareBothOffers(*session_, typed_, &pending_));
  Poll(std::move(pending_));
  ASSERT_EQ(shown_, "電車");
  EXPECT_TRUE(last_.typing_correction_available());
  commands::Command next;
  ASSERT_TRUE(session_->ConvertNext(&next));
  EXPECT_EQ(Shown(next), typed_);
  const auto& words = next.output().all_candidate_words();
  ASSERT_GE(words.candidates_size(), 3);
  EXPECT_EQ(words.candidates(0).annotation().description(), "AI補正");
  EXPECT_EQ(words.candidates(2).value(), "電池");
}

TEST_F(AiHistoryTest, ReadingCorrectionDoesNotOverrideEarlierPromotion) {
  auto reply = std::make_unique<TypedReadingReply>("卵", 25, true);
  auto* observed = reply.get();
  StartTypo(false, TypoReply::Mode::kStrong, false, "tanago", std::move(reply));
  Poll(std::move(pending_));
  EXPECT_EQ(shown_, "卵");
  EXPECT_EQ(observed->checks, 0);
}

TEST_F(AiHistoryTest, ReadingCorrectionHonorsShownEnter) {
  StartTypo(true, TypoReply::Mode::kStrong, false, "tanago",
            std::make_unique<TypedReadingReply>("卵", 9));
  Poll(std::move(pending_));
  ASSERT_EQ(shown_, "卵");
  EXPECT_EQ(Enter(), typed_);
}

TEST_F(AiHistoryTest, KanaPromotionUsesStrictForcedMarginAndRestoresSpace) {
  for (double gain : {13.0, 13.0001}) {
    StartTypo(false, TypoReply::Mode::kStrong, false, "sakanaeotaberu",
              std::make_unique<KanaReply>(gain));
    Poll(std::move(pending_));
    EXPECT_TRUE(last_.typing_correction_available());
    if (gain == 13.0) {
      EXPECT_EQ(shown_, typed_);
      EXPECT_FALSE(last_.typing_correction_hint().empty());
    } else {
      ASSERT_EQ(shown_, "魚を食べる");
      EXPECT_TRUE(last_.typing_correction_hint().empty());
      EXPECT_FALSE(last_.ai_candidate_applied());
      commands::Command next;
      ASSERT_TRUE(session_->ConvertNext(&next));
      EXPECT_EQ(Shown(next), typed_);
    }
  }
}

TEST_F(AiHistoryTest, KanaAndAiCorrectionsCompeteByForcedGain) {
  for (double ai : {15.0, 16.0, 17.0}) {
    StartTypo(false, TypoReply::Mode::kStrong, false, "sakanaeotaberu",
              std::make_unique<KanaReply>(16.0, ai));
    Poll(std::move(pending_));
    EXPECT_EQ(shown_, ai < 16.0 ? "魚を食べる" : "魚と食べる");
    commands::Command next;
    ASSERT_TRUE(session_->ConvertNext(&next));
    EXPECT_EQ(Shown(next), typed_);
    ASSERT_GE(next.output().all_candidate_words().candidates_size(), 3);
    EXPECT_EQ(next.output().all_candidate_words().candidates(2).value(),
              ai < 16.0 ? "魚と食べる" : "魚を食べる");
  }
}

TEST_F(AiHistoryTest, KanaPromotionHonorsShownEnter) {
  StartTypo(true, TypoReply::Mode::kStrong, false, "sakanaeotaberu",
            std::make_unique<KanaReply>(18.0));
  Poll(std::move(pending_));
  ASSERT_EQ(shown_, "魚を食べる");
  EXPECT_EQ(Enter(), typed_);
}

TEST_F(AiHistoryTest, ReadingPromotionNeedsAllSettingsAndNoLatin) {
  StartTypo(false, TypoReply::Mode::kStrong, false, "tanago",
            std::make_unique<ReadingReply>(ReadingReply::kStrong));
  ASSERT_TRUE(SessionTestPeer::CanScoreReading(*session_));
  const auto initial = session_->context().GetConfig();
  for (int i = 0; i < 6; ++i) {
    auto config = initial;
    switch (i) {
      case 0: config.set_use_typing_correction(false); break;
      case 1: config.set_use_typo_correction_conversion(false); break;
      case 2:
        config.set_typo_correction_strength(config::Config::TYPO_CORRECTION_WEAK);
        break;
      case 3: config.set_ai_candidate_auto_first(false); break;
      case 4: config.set_ai_candidate_first(true); break;
      case 5: config.set_use_ai_conversion(false); break;
    }
    session_->SetConfig(config);
    EXPECT_FALSE(SessionTestPeer::CanScoreReading(*session_)) << i;
  }
  StartTypo(false, TypoReply::Mode::kStrong, false, "denhsa",
            std::make_unique<ReadingReply>(ReadingReply::kStrong));
  EXPECT_FALSE(SessionTestPeer::CanScoreReading(*session_));
}

TEST_F(AiHistoryTest, MultiKeyReadingUsesStrictForcedGain) {
  for (const char* raw : {"kanago", "kanako", "katmgo"}) {
    for (double gain : {60.0, 60.001}) {
      StartTypo(false, TypoReply::Mode::kStrong, false, raw,
                std::make_unique<MultiKeyReply>(gain));
      Poll(std::move(pending_));
      ASSERT_TRUE(last_.typing_correction_available()) << raw;
      if (gain == 60.0) {
        EXPECT_EQ(shown_, typed_) << raw;
      } else {
        ASSERT_EQ(shown_, "卵") << raw;
        EXPECT_FALSE(last_.ai_candidate_applied());
        commands::Command next;
        ASSERT_TRUE(session_->ConvertNext(&next));
        EXPECT_EQ(Shown(next), typed_);
      }
    }
  }
}

TEST_F(AiHistoryTest, MultiKeyReadingCompetesWithStrayRomaji) {
  for (double ordinary : {55.0, 70.0}) {
    StartTypo(false, TypoReply::Mode::kStrong, false, "denhsa",
              std::make_unique<MultiKeyReply>(61.0, ordinary));
    Poll(std::move(pending_));
    EXPECT_EQ(shown_, ordinary < 61.0 ? "電池" : "電車") << ordinary;
    commands::Command next;
    ASSERT_TRUE(session_->ConvertNext(&next));
    EXPECT_EQ(Shown(next), typed_);
  }
}

TEST_F(AiHistoryTest, MultiKeyReadingRejectsOutOfRangeAndOneLatinEdit) {
  for (const char* raw : {"kanaki", "tamgo"}) {
    StartTypo(false, TypoReply::Mode::kStrong, false, raw,
              std::make_unique<MultiKeyReply>(80.0));
    Poll(std::move(pending_), "", Pause::kReadingScore);
    const bool score = SessionTestPeer::ReadingScorePending(*session_);
    EXPECT_FALSE(score);
    if (score) Poll(std::move(pending_));
    EXPECT_EQ(shown_, typed_) << raw;
  }
}

TEST_F(AiHistoryTest, WholeReadingScoreMustBeUsableAndStrictlyAboveMargin) {
  for (auto mode : {ReadingReply::kBoundary, ReadingReply::kMissing,
                    ReadingReply::kTimeout, ReadingReply::kInvalid}) {
    StartTypo(false, TypoReply::Mode::kStrong, false, "tanago",
              std::make_unique<ReadingReply>(mode));
    Poll(std::move(pending_));
    EXPECT_EQ(shown_, typed_);
    EXPECT_TRUE(last_.typing_correction_available());
    commands::Command next;
    ASSERT_TRUE(session_->ConvertNext(&next));
    EXPECT_EQ(Shown(next), "卵");
  }
}

TEST_F(AiHistoryTest, ReadingPromotionRestoresSpaceAndShownEnter) {
  StartTypo(true, TypoReply::Mode::kStrong, false, "tanago",
            std::make_unique<ReadingReply>(ReadingReply::kStrong));
  Poll(std::move(pending_));
  ASSERT_EQ(shown_, "卵");
  EXPECT_TRUE(last_.typing_correction_available());
  EXPECT_FALSE(last_.ai_candidate_available());
  EXPECT_FALSE(last_.ai_candidate_applied());
  EXPECT_TRUE(hint_.empty());
  EXPECT_EQ(Enter(), typed_);
}

TEST_F(AiHistoryTest, PromotedReadingDoesNotLearnTheWrongKey) {
  StartTypo(false, TypoReply::Mode::kStrong, false, "tanago",
            std::make_unique<ReadingReply>(ReadingReply::kStrong));
  // A cold reverse dictionary can take longer than the entire wait on a
  // debug build. Press Enter while the score is pending, before its callback.
  Poll(std::move(pending_), "", Pause::kReadingScore);
  ASSERT_TRUE(SessionTestPeer::ReadingScorePending(*session_));
  ASSERT_EQ(Enter(), "卵");
  session_.reset();
  engine_->Wait();
  EXPECT_FALSE(RemoveLearning("卵", "たなご"));
}

TEST_F(AiHistoryTest, ReadingPromotionDoesNotExtendEnterDeadline) {
  StartTypo(false, TypoReply::Mode::kStrong, false, "tanago",
            std::make_unique<ReadingReply>(ReadingReply::kSlow));
  // A cold reverse dictionary can take longer than the entire wait on a
  // debug build. Press Enter while the score is pending, before its callback.
  Poll(std::move(pending_), "", Pause::kReadingScore);
  ASSERT_TRUE(SessionTestPeer::ReadingScorePending(*session_));
  EXPECT_EQ(Enter(), typed_);
}

TEST_F(AiHistoryTest, NextSpaceReturnsToTheOriginalAfterReadingPromotion) {
  StartTypo(true, TypoReply::Mode::kStrong, false, "tanago",
            std::make_unique<ReadingReply>(ReadingReply::kStrong));
  Poll(std::move(pending_));
  ASSERT_EQ(shown_, "卵");
  commands::Command next;
  next.mutable_input()->set_type(commands::Input::SEND_KEY);
  next.mutable_input()->mutable_key()->set_special_key(commands::KeyEvent::SPACE);
  ASSERT_TRUE(session_->SendKey(&next));
  EXPECT_EQ(Shown(next), typed_);
}

TEST_F(AiHistoryTest, ChangedReadingIsSecondAndDoesNotTeachMistypedKey) {
  // Keep the typed-reading comparison below the promotion threshold.
  ASSERT_NO_FATAL_FAILURE(Convert("遠足", "反映", "", "はんえい",
                                  {{"反映", -8.0}, {"遠足", -1.0}}));
  EXPECT_FALSE(ranked_);
  EXPECT_EQ(shown_, "反映");
  EXPECT_TRUE(last_.typing_correction_available());
  EXPECT_FALSE(last_.ai_candidate_available());
  EXPECT_FALSE(last_.ai_candidate_applied());
  ASSERT_NO_FATAL_FAILURE(Commit("遠足", true));
  EXPECT_FALSE(RemoveLearning("遠足"));
  ASSERT_NO_FATAL_FAILURE(Convert("", "反映"));
}

TEST_F(AiHistoryTest, PromotedReadingDoesNotTeachMistypedKey) {
  ASSERT_NO_FATAL_FAILURE(Convert("遠足", "反映", "", "はんえい",
                                  {{"反映", -9.0}, {"遠足", -1.0}}));
  ASSERT_EQ(shown_, "遠足");
  ASSERT_NO_FATAL_FAILURE(Commit("遠足", false));
  EXPECT_FALSE(RemoveLearning("遠足"));
  ASSERT_NO_FATAL_FAILURE(Convert("", "反映"));
}

TEST_F(AiHistoryTest, SameReadingStillRanks) {
  ASSERT_NO_FATAL_FAILURE(Convert("繁栄", "反映"));
  EXPECT_TRUE(ranked_);
  EXPECT_EQ(shown_, "繁栄");
  EXPECT_TRUE(last_.ai_candidate_applied());
}

TEST_F(AiHistoryTest, ExplicitAiFirstStillWinsForDifferentReading) {
  ASSERT_NO_FATAL_FAILURE(Convert("遠足", "反映", "", "はんえい", {}, "",
                                  Pause::kNone, /*force_first=*/true));
  EXPECT_EQ(shown_, "遠足");
  EXPECT_TRUE(last_.ai_candidate_applied());
}

TEST_F(AiHistoryTest, StrongTypoPromotionReplacesDuplicateReadingFix) {
  StartTypo(false, TypoReply::Mode::kSameFix);
  ASSERT_NO_FATAL_FAILURE(Poll(std::move(pending_)));
  EXPECT_EQ(shown_, "電車");
  EXPECT_TRUE(last_.typing_correction_available());
  commands::Command next;
  ASSERT_TRUE(session_->ConvertNext(&next));
  EXPECT_EQ(Shown(next), typed_);
  int copies = 0;
  for (const auto& c : next.output().all_candidate_words().candidates()) {
    if (c.value() == "電車") ++copies;
  }
  EXPECT_EQ(copies, 1);
}
#endif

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
