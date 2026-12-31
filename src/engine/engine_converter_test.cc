// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

// Tests for session converter.
//
// Note that we have a lot of tests which assume that the converter fills
// T13Ns. If you want to add test case related to T13Ns, please make sure
// you set T13Ns to the result for a mock converter.

#include "engine/engine_converter.h"

#include <chrono>
#include <thread>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "absl/log/check.h"
#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/strings/japanese.h"
#include "base/util.h"
#include "composer/composer.h"
#include "composer/table.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/converter_mock.h"
#include "converter/inner_segment.h"
#include "converter/segments.h"
#include "converter/segments_matchers.h"
#include "data_manager/testing/mock_data_manager.h"
#include "engine/candidate_list.h"
#include "engine/curren_platform.h"
#include "engine/engine_converter_interface.h"
#include "engine/reading_clock.h"
#include "prediction/typo_habit_store.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "request/request_test_util.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/testing_util.h"
#include "transliteration/transliteration.h"

namespace mozc {
namespace engine {
namespace {

using ::mozc::commands::Context;
using ::mozc::commands::Request;
using ::mozc::config::Config;
using ::testing::_;
using ::testing::DoAll;
using ::testing::Eq;
using ::testing::Invoke;
using ::testing::Mock;
using ::testing::Pointee;
using ::testing::Property;
using ::testing::Return;
using ::testing::SaveArgPointee;
using ::testing::SetArgPointee;

constexpr char kChars_Aiueo[] = "あいうえお";
constexpr char kChars_Mo[] = "も";
constexpr char kChars_Mozuku[] = "もずく";
constexpr char kChars_Mozukusu[] = "もずくす";
constexpr char kChars_Momonga[] = "ももんが";
}  // namespace

void AddSegmentWithSingleCandidate(Segments* segments, absl::string_view key,
                                   absl::string_view value) {
  Segment* seg = segments->add_segment();
  seg->set_key(key);
  converter::Candidate* cand = seg->add_candidate();
  cand->key.assign(key.data(), key.size());
  cand->content_key = cand->key;
  cand->value.assign(value.data(), value.size());
  cand->content_value = cand->value;
}

class EngineConverterTest : public testing::TestWithTempUserProfile {
 protected:
  static bool UserEdited(const EngineConverter& converter) {
    return converter.user_edited_conversion_;
  }

  bool ReplayWithoutClock(absl::string_view target) const {
    // Compare reachability, not the OS scheduling of 1024 debug calls.
    // The real deadline and work limit are tested separately below.
    return EngineConverter::CanReplayOneEdit(*composer_, target,
                                             [] { return false; });
  }

  void SetUp() override {
    config_ = std::make_shared<Config>();
    config_->set_use_cascading_window(true);
    request_ = std::make_shared<Request>();

    table_ = std::make_shared<composer::Table>();
    table_->InitializeWithRequestAndConfig(*request_, *config_);
    composer_ =
        std::make_unique<composer::Composer>(table_, *request_, *config_);
  }

  void TearDown() override {
    table_.reset();
    composer_.reset();
  }

  void PrepareStrayConversion(MockConverter& mock, EngineConverter& converter,
                              const std::string& value, bool user_word = false) {
    composer_->InsertCharacter("denhsa");
    const std::string typed = composer_->GetQueryForConversion();
    EXPECT_CALL(mock, StartConversion(_, _))
        .WillRepeatedly(Invoke([typed, value, user_word](const ConversionRequest& request,
                                              Segments* segments) {
          const std::string key = request.composer().GetQueryForConversion();
          segments->Clear();
          auto* segment = segments->add_segment();
          segment->set_key(key);
          auto* c = segment->add_candidate();
          c->key = c->content_key = key;
          c->value = c->content_value = key == typed ? value : key;
          if (user_word && key == typed) {
            c->attributes |= converter::Attribute::USER_DICTIONARY;
          }
          c->cost = key == "でんしゃ" ? 1000 : 20000;
          return true;
        }));
    ASSERT_TRUE(converter.Convert(*composer_));
    converter.AddTypingCorrectionCandidates(*composer_, commands::Context());
    std::string key;
    ASSERT_FALSE(converter.GetSentenceTypoFixesForZenz(&key).empty());
  }

  static void GetSegments(const EngineConverter& converter, Segments* dest) {
    CHECK(dest);
    *dest = converter.segments_;
  }

  static const Segments& GetSegments(const EngineConverter& converter) {
    return converter.segments_;
  }

  void PreparePair(MockConverter& mock, EngineConverter& converter,
                   bool trailing = false) {
    composer_->InsertCharacter(trailing ? "denshak" : "kamabokonoinbou");
    Segments pair;
    if (trailing) {
      AddSegmentWithSingleCandidate(&pair, "でんしゃ", "電車");
      AddSegmentWithSingleCandidate(&pair, "ｋ", "ｋ");
    } else {
      SetKamaboko(&pair);
    }
    FillT13Ns(&pair, composer_.get());
    EXPECT_CALL(mock, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(pair), Return(true)));
    ASSERT_TRUE(converter.Convert(*composer_));
    converter.sentence_typo_pool_.emplace_back();
    for (const auto& seg : pair.conversion_segments()) {
      converter.sentence_typo_original_.push_back(
          {converter.sentence_typo_original_.size(), std::string(seg.key()),
           seg.candidate(0).value});
    }
  }

  static void SaveBeforeMerge(EngineConverter& converter) {
    converter.before_kana_ai_merge_ =
        std::make_shared<Segments>(converter.segments_);
  }

  static bool IsHistoryTypoKey(absl::string_view key) {
    return EngineConverter::IsHistoryTypoKey(key);
  }

  bool TryShortCorrections(EngineConverter& converter) {
    return converter.AddShortCorrections(*composer_, {}, composer_->GetRawString(),
                                         composer_->GetQueryForConversion(), 1);
  }

  static void SeedSentencePool(EngineConverter& converter, std::string key) {
    converter.sentence_typo_pool_.emplace_back().key = std::move(key);
  }

  static size_t SavedSpan(const EngineConverter& converter) {
    return converter.before_kana_ai_merge_->conversion_segments_size();
  }

  static bool RestoreOriginal(EngineConverter& c) {
    return c.RestoreTypedSegmentsForTypoPromotion();
  }

  static void ExpectNoSavedCorrection(const EngineConverter& c) {
    EXPECT_TRUE(c.sentence_typo_original_.empty());
    EXPECT_TRUE(c.sentence_typo_pool_.empty());
    EXPECT_FALSE(c.before_kana_ai_merge_);
  }

  static void SaveOriginalForPromotion(EngineConverter& converter) {
    converter.typing_correction_offered_ = true;
    converter.sentence_typo_original_ = {
        {0, "かまぼこの", "かまぼこの"}, {1, "いんぼう", "陰謀"}};
  }

  static void SetSegments(const Segments& src, EngineConverter* converter) {
    CHECK(converter);
    converter->segments_ = src;
  }

  static const commands::Result& GetResult(const EngineConverter& converter) {
    return converter.result_;
  }

  static const CandidateList& GetCandidateList(
      const EngineConverter& converter) {
    return converter.candidate_list_;
  }

  static EngineConverterInterface::State GetState(
      const EngineConverter& converter) {
    return converter.state_;
  }

  static void SetState(EngineConverterInterface::State state,
                       EngineConverter* converter) {
    converter->state_ = state;
  }

  static size_t GetSegmentIndex(const EngineConverter& converter) {
    return converter.segment_index_;
  }

  static size_t GetExternalLearningRevertHandleCount(
      const EngineConverter& converter) {
    return converter.external_learning_revert_segments_.size();
  }

  static bool IsCandidateListVisible(const EngineConverter& converter) {
    return converter.candidate_list_visible_;
  }

  static const commands::Request& GetRequest(const EngineConverter& converter) {
    return *converter.request_;
  }

  static void GetPreedit(const EngineConverter& converter, size_t index,
                         size_t size, std::string* conversion) {
    converter.GetPreedit(index, size, conversion);
  }

  static void GetConversion(const EngineConverter& converter, size_t index,
                            size_t size, std::string* conversion) {
    converter.GetConversion(index, size, conversion);
  }

  static size_t GetSegmentSpan(const EngineConverter& converter,
                               size_t segment_index) {
    return converter.GetSegmentSpan(segment_index);
  }

  static bool IsFullSentenceCandidateSelected(
      const EngineConverter& converter) {
    return converter.IsFullSentenceCandidateSelected();
  }


  static void AppendCandidateList(ConversionRequest::RequestType request_type,
                                  EngineConverter* converter) {
    ConversionRequest::Options unused_options;
    converter->SetRequestType(request_type, unused_options);
    converter->AppendCandidateList();
  }

  // set result for "あいうえお"
  static void SetAiueo(Segments* segments) {
    segments->Clear();
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments->add_segment();
    segment->set_key("あいうえお");
    candidate = segment->add_candidate();
    candidate->key = "あいうえお";
    candidate->content_key = candidate->key;
    candidate->value = candidate->key;
    candidate->content_value = candidate->value;
    candidate = segment->add_candidate();
    candidate->key = "あいうえお";
    candidate->content_key = candidate->key;
    candidate->value = "アイウエオ";
    candidate->content_value = candidate->value;
  }

  // set result for "かまぼこのいんぼう"
  static void SetKamaboko(Segments* segments) {
    Segment* segment;
    converter::Candidate* candidate;

    segments->Clear();
    segment = segments->add_segment();

    segment->set_key("かまぼこの");
    candidate = segment->add_candidate();
    candidate->key = "かまぼこの";
    candidate->content_key = candidate->key;
    candidate->value = "かまぼこの";
    candidate->content_value = candidate->value;
    candidate = segment->add_candidate();
    candidate->key = "かまぼこの";
    candidate->content_key = candidate->key;
    candidate->value = "カマボコの";
    candidate->content_value = candidate->value;
    segment = segments->add_segment();
    segment->set_key("いんぼう");
    candidate = segment->add_candidate();
    candidate->key = "いんぼう";
    candidate->content_key = candidate->key;
    candidate->value = "陰謀";
    candidate->content_value = candidate->value;
    candidate = segment->add_candidate();
    candidate->key = "いんぼう";
    candidate->content_key = candidate->key;
    candidate->value = "印房";
    candidate->content_value = candidate->value;

    // Set dummy T13Ns
    std::vector<converter::Candidate>* meta_candidates =
        segment->mutable_meta_candidates();
    meta_candidates->resize(transliteration::NUM_T13N_TYPES);
    for (size_t i = 0; i < transliteration::NUM_T13N_TYPES; ++i) {
      meta_candidates->at(i).value = segment->key();
      meta_candidates->at(i).content_value = segment->key();
      meta_candidates->at(i).content_key = segment->key();
    }
  }

  // set T13N candidates to segments using composer
  static void FillT13Ns(Segments* segments,
                        const composer::Composer* composer) {
    size_t composition_pos = 0;
    for (Segment& segment : segments->conversion_segments()) {
      const size_t composition_len = Util::CharsLen(segment.key());
      std::vector<std::string> t13ns;
      composer->GetSubTransliterations(composition_pos, composition_len,
                                       &t13ns);
      std::vector<converter::Candidate>* meta_candidates =
          segment.mutable_meta_candidates();
      meta_candidates->resize(transliteration::NUM_T13N_TYPES);
      for (size_t j = 0; j < transliteration::NUM_T13N_TYPES; ++j) {
        meta_candidates->at(j).value = t13ns[j];
        meta_candidates->at(j).content_value = t13ns[j];
        meta_candidates->at(j).key = segment.key();
        meta_candidates->at(j).content_key = segment.key();
      }
      composition_pos += composition_len;
    }
  }

  // Sets the result for "like"
  void SetLike(Segments* segments) {
    composer_->InsertCharacterKeyAndPreedit("li", "ぃ");
    composer_->InsertCharacterKeyAndPreedit("ke", "け");

    Segment* segment;
    converter::Candidate* candidate;

    segments->Clear();
    segment = segments->add_segment();

    segment->set_key("ぃ");
    candidate = segment->add_candidate();
    candidate->value = "ぃ";

    candidate = segment->add_candidate();
    candidate->value = "ィ";

    segment = segments->add_segment();
    segment->set_key("け");
    candidate = segment->add_candidate();
    candidate->value = "家";
    candidate = segment->add_candidate();
    candidate->value = "け";

    FillT13Ns(segments, composer_.get());
  }

  static Segments GetSegmentsTest() {
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("てすと");
    candidate = segment->add_candidate();
    candidate->value = "テスト";
    candidate->key = "てすと";
    candidate->content_key = "てすと";
    return segments;
  }

  static void InsertASCIISequence(absl::string_view text,
                                  composer::Composer* composer) {
    for (size_t i = 0; i < text.size(); ++i) {
      commands::KeyEvent key;
      key.set_key_code(text[i]);
      composer->InsertCharacterKeyEvent(key);
    }
  }

  static void ExpectSameEngineConverter(const EngineConverter& lhs,
                                        const EngineConverter& rhs) {
    EXPECT_EQ(lhs.IsActive(), rhs.IsActive());
    EXPECT_EQ(IsCandidateListVisible(lhs), IsCandidateListVisible(rhs));
    EXPECT_EQ(GetSegmentIndex(lhs), GetSegmentIndex(rhs));

    EXPECT_EQ(lhs.conversion_preferences().use_history,
              rhs.conversion_preferences().use_history);
    EXPECT_EQ(IsCandidateListVisible(lhs), IsCandidateListVisible(rhs));

    Segments segments_lhs, segments_rhs;
    GetSegments(lhs, &segments_lhs);
    GetSegments(rhs, &segments_rhs);
    EXPECT_EQ(segments_lhs.segments_size(), segments_rhs.segments_size());
    for (size_t i = 0; i < segments_lhs.segments_size(); ++i) {
      const Segment& segment_lhs = segments_lhs.segment(i);
      const Segment& segment_rhs = segments_rhs.segment(i);
      EXPECT_EQ(segment_lhs.key(), segment_rhs.key()) << " i=" << i;
      EXPECT_EQ(segment_lhs.segment_type(), segment_rhs.segment_type())
          << " i=" << i;
      EXPECT_EQ(segment_lhs.candidates_size(), segment_rhs.candidates_size());
    }

    const CandidateList& candidate_list_lhs = GetCandidateList(lhs);
    const CandidateList& candidate_list_rhs = GetCandidateList(rhs);
    EXPECT_EQ(candidate_list_lhs.name(), candidate_list_rhs.name());
    EXPECT_EQ(candidate_list_lhs.page_size(), candidate_list_rhs.page_size());
    EXPECT_EQ(candidate_list_lhs.size(), candidate_list_rhs.size());
    EXPECT_EQ(candidate_list_lhs.last_index(), candidate_list_rhs.last_index());
    EXPECT_EQ(candidate_list_lhs.focused_id(), candidate_list_rhs.focused_id());
    EXPECT_EQ(candidate_list_lhs.focused_index(),
              candidate_list_rhs.focused_index());
    EXPECT_EQ(candidate_list_lhs.focused(), candidate_list_rhs.focused());

    for (int i = 0; i < candidate_list_lhs.size(); ++i) {
      const Candidate& candidate_lhs = candidate_list_lhs.candidate(i);
      const Candidate& candidate_rhs = candidate_list_rhs.candidate(i);
      EXPECT_EQ(candidate_lhs.id(), candidate_rhs.id());
      EXPECT_EQ(candidate_lhs.attributes(), candidate_rhs.attributes());
      EXPECT_EQ(candidate_lhs.HasSubcandidateList(),
                candidate_rhs.HasSubcandidateList());
      if (candidate_lhs.HasSubcandidateList()) {
        EXPECT_EQ(candidate_lhs.subcandidate_list().size(),
                  candidate_rhs.subcandidate_list().size());
      }
    }

    EXPECT_PROTO_EQ(GetResult(lhs), GetResult(rhs));
    EXPECT_PROTO_EQ(GetRequest(lhs), GetRequest(rhs));
  }

  static ::testing::AssertionResult ExpectSelectedCandidateIndices(
      const char*, const char*, const EngineConverter& converter,
      absl::Span<const int> expected) {
    absl::Span<const int> actual = converter.selected_candidate_indices_;

    if (expected.size() != actual.size()) {
      return ::testing::AssertionFailure()
             << "Indices size mismatch.\n"
             << "Expected: " << expected.size() << "\n"
             << "Actual:   " << actual.size();
    }

    for (size_t i = 0; i < expected.size(); ++i) {
      if (expected[i] != actual[i]) {
        return ::testing::AssertionFailure()
               << "Index mismatch.\n"
               << "Expected: " << expected[i] << "\n"
               << "Actual:   " << actual[i];
      }
    }

    return ::testing::AssertionSuccess();
  }

  static void SetCommandCandidate(Segments* segments, int segment_index,
                                  int candidate_index,
                                  converter::Candidate::Command command) {
    segments->mutable_conversion_segment(segment_index)
        ->mutable_candidate(candidate_index)
        ->attributes |= converter::Attribute::COMMAND_CANDIDATE;
    segments->mutable_conversion_segment(segment_index)
        ->mutable_candidate(candidate_index)
        ->command = command;
  }

  std::unique_ptr<composer::Composer> composer_;
  std::shared_ptr<composer::Table> table_;
  std::shared_ptr<Request> request_;
  std::shared_ptr<Config> config_;

 private:
  const testing::MockDataManager mock_data_manager_;
};

#define EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, indices) \
  EXPECT_PRED_FORMAT2(ExpectSelectedCandidateIndices, converter, indices);

TEST_F(EngineConverterTest,
       ConfirmExternalLearningDiscardsRollbackStateAndCloneDoesNotOwnHandle) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  EXPECT_CALL(*mock_converter,
              LearnExternalConversionResultReversibly(_, "あめ", "雨", _))
      .WillOnce([](const ConversionRequest&, absl::string_view,
                   absl::string_view, Segments* revert_segments) {
        revert_segments->set_revert_id(12345);
        return true;
      });

  const uint64_t revert_id =
      converter.LearnExternalConversionResultReversibly(
          "あめ", "雨", Context::default_instance());
  ASSERT_EQ(revert_id, 12345);
  EXPECT_EQ(GetExternalLearningRevertHandleCount(converter), 1);

  std::unique_ptr<EngineConverter> cloned(converter.Clone());
  EXPECT_EQ(GetExternalLearningRevertHandleCount(*cloned), 0);
  EXPECT_FALSE(cloned->ConfirmExternalConversionLearning(revert_id));

  EXPECT_CALL(*mock_converter, DiscardConversionRevertState(_))
      .WillOnce([](Segments* segments) {
        ASSERT_NE(segments, nullptr);
        EXPECT_EQ(segments->revert_id(), 12345);
        segments->set_revert_id(0);
      });

  EXPECT_TRUE(converter.ConfirmExternalConversionLearning(revert_id));
  EXPECT_EQ(GetExternalLearningRevertHandleCount(converter), 0);
  EXPECT_FALSE(converter.ConfirmExternalConversionLearning(revert_id));
}

TEST_F(EngineConverterTest, DeleteOrSuppressCandidateUsesFocusedSubcandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  converter.set_use_cascading_window(true);
  EXPECT_CALL(*mock_converter, AddSuppressionEntry(_, _)).Times(0);
  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, _, 0)).Times(0);
  EXPECT_FALSE(converter.DeleteOrSuppressCandidate(std::nullopt));

  Segments segments;
  SetAiueo(&segments);
  composer_->InsertCharacterPreedit(kChars_Aiueo);
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, _, _))
      .WillRepeatedly(Return(true));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.CandidateNext(*composer_);
  converter.CandidateNext(*composer_);
  const CandidateList& list = GetCandidateList(converter);
  ASSERT_TRUE(list.focused_candidate().HasSubcandidateList());
  ASSERT_LT(list.focused_id(), 0);
  EXPECT_CALL(*mock_converter,
              DeleteCandidateFromHistory(_, 0, list.focused_id()))
      .WillOnce(Return(false));
  EXPECT_FALSE(converter.DeleteOrSuppressCandidate(std::nullopt));
  EXPECT_FALSE(
      converter.DeleteOrSuppressCandidate(std::numeric_limits<int>::min()));
}

TEST_F(EngineConverterTest, DeleteOrSuppressCandidateKeepsMeaningsSeparate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key("こうしょう");

  converter::Candidate* history_candidate = segment->add_candidate();
  history_candidate->key = "こうしょう";
  history_candidate->content_key = "こうしょう";
  history_candidate->value = "交渉";
  history_candidate->content_value = "交渉";
  history_candidate->attributes |=
      converter::Attribute::USER_SEGMENT_HISTORY_REWRITER;

  converter::Candidate* system_candidate = segment->add_candidate();
  system_candidate->key = "こうしょう";
  system_candidate->content_key = "こうしょう";
  system_candidate->value = "公称";
  system_candidate->content_value = "公称";

  converter::Candidate* user_dictionary_candidate = segment->add_candidate();
  user_dictionary_candidate->key = "こうしょう";
  user_dictionary_candidate->content_key = "こうしょう";
  user_dictionary_candidate->value = "ユーザー辞書";
  user_dictionary_candidate->content_value = "ユーザー辞書";
  user_dictionary_candidate->attributes |= converter::Attribute::USER_DICTIONARY;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("こうしょう");
  ASSERT_TRUE(converter.Convert(*composer_));

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 0))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, AddSuppressionEntry(_, _)).Times(0);
  EXPECT_TRUE(converter.DeleteOrSuppressCandidate(0));
  Mock::VerifyAndClearExpectations(&mock_converter);

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 1))
      .WillOnce(Return(false));
  EXPECT_CALL(*mock_converter, AddSuppressionEntry("こうしょう", "公称"))
      .WillOnce(Return(true));
  EXPECT_TRUE(converter.DeleteOrSuppressCandidate(1));
  Mock::VerifyAndClearExpectations(&mock_converter);

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 2))
      .WillOnce(Return(false));
  EXPECT_CALL(*mock_converter,
              AddSuppressionEntry("こうしょう", "ユーザー辞書"))
      .WillOnce(Return(true));
  EXPECT_TRUE(converter.DeleteOrSuppressCandidate(2));
}

TEST_F(EngineConverterTest,
       DeleteOrSuppressCandidateRefusesLastRegularCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key("ただひとつ");
  converter::Candidate* candidate = segment->add_candidate();
  candidate->key = "ただひとつ";
  candidate->content_key = "ただひとつ";
  candidate->value = "唯一";
  candidate->content_value = "唯一";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("ただひとつ");
  ASSERT_TRUE(converter.Convert(*composer_));

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 0))
      .WillOnce(Return(false));
  EXPECT_CALL(*mock_converter, AddSuppressionEntry(_, _)).Times(0);
  EXPECT_FALSE(converter.DeleteOrSuppressCandidate(0));
}

TEST_F(EngineConverterTest, SelectedProperNounSpansUseAbsoluteOffsets) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "きのう", "昨日");
  AddSegmentWithSingleCandidate(&segments, "とうきょうに", "東京に");
  converter::Candidate* candidate =
      segments.mutable_conversion_segment(1)->mutable_candidate(0);
  candidate->proper_noun_spans.push_back(
      {0, 0, "とうきょう", "東京", {"とうきょう"}});

  SetSegments(segments, &converter);
  SetState(EngineConverterInterface::CONVERSION, &converter);
  std::vector<converter::ProperNounSpan> spans;
  ASSERT_TRUE(converter.GetSelectedProperNounSpans(&spans));
  ASSERT_EQ(spans.size(), 1);
  EXPECT_EQ(spans[0].key, "とうきょう");
  EXPECT_EQ(spans[0].value, "東京");
  EXPECT_EQ(spans[0].key_offset, std::string("きのう").size());
  EXPECT_EQ(spans[0].value_offset, std::string("昨日").size());
}

TEST_F(EngineConverterTest, SelectedProperNounSpansRejectStaleCandidateText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "とうきょうに", "東京に");
  converter::Candidate* candidate =
      segments.mutable_conversion_segment(0)->mutable_candidate(0);
  candidate->proper_noun_spans.push_back(
      {0, 0, "とうきょう", "東京", {"とうきょう"}});
  // A rewriter may change the candidate without updating lexical metadata.
  candidate->value = "大阪に";
  candidate->content_value = candidate->value;

  SetSegments(segments, &converter);
  SetState(EngineConverterInterface::CONVERSION, &converter);
  std::vector<converter::ProperNounSpan> spans;
  EXPECT_FALSE(converter.GetSelectedProperNounSpans(&spans));
  EXPECT_TRUE(spans.empty());
}

TEST_F(EngineConverterTest, Convert) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  std::vector<int> expected_indices;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());
  expected_indices.push_back(0);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
  EXPECT_TRUE(output.has_preedit());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Preedit& conversion = output.preedit();
  EXPECT_EQ(conversion.segment_size(), 1);
  EXPECT_EQ(conversion.segment(0).annotation(),
            commands::Preedit::Segment::HIGHLIGHT);
  EXPECT_EQ(conversion.segment(0).value(), kChars_Aiueo);
  EXPECT_EQ(conversion.segment(0).key(), kChars_Aiueo);

  // Converter should be active before submission
  EXPECT_TRUE(converter.IsActive());
  EXPECT_FALSE(IsCandidateListVisible(converter));

  converter.Commit(*composer_, Context::default_instance());
  composer_->Reset();
  output.Clear();
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_FALSE(output.has_preedit());
  EXPECT_FALSE(output.has_candidate_window());
  expected_indices.clear();
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  const commands::Result& result = output.result();
  EXPECT_EQ(result.value(), kChars_Aiueo);
  EXPECT_EQ(result.key(), kChars_Aiueo);

  // Converter should be inactive after submission
  EXPECT_FALSE(converter.IsActive());
  EXPECT_FALSE(IsCandidateListVisible(converter));
}

TEST_F(EngineConverterTest, ExplicitZipcodeLiteralPriority) {
  for (const char* key : {"1000001", "100-0001"}) {
    for (const bool prefer_literal : {false, true}) {
      auto mock_converter = std::make_shared<MockConverter>();
      EngineConverter converter(mock_converter, request_, config_);
      // SetPreeditTextForTestOnly appends to the current composition.
      composer_->Reset();
      composer_->SetPreeditTextForTestOnly(key);
      Segments segments;
      segments.InitForConvert(key);
      Segment* segment = segments.mutable_conversion_segment(0);
      converter::Candidate* address = segment->add_candidate();
      address->key = key;
      address->content_key = key;
      address->value = "東京都千代田区千代田";
      address->content_value = address->value;
      converter::Candidate* literal = segment->add_candidate();
      literal->key = key;
      literal->content_key = key;
      literal->value = key;
      literal->content_value = literal->value;
      EXPECT_CALL(*mock_converter, StartConversion(_, _))
          .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
      ConversionPreferences preferences = converter.conversion_preferences();
      preferences.prefer_zipcode_literal_top = prefer_literal;
      ASSERT_TRUE(converter.Convert(*composer_, Context::default_instance(),
                                    preferences));
      const Segments& output_segments = GetSegments(converter);
      ASSERT_EQ(output_segments.conversion_segments_size(), 1);
      EXPECT_EQ(output_segments.conversion_segment(0).candidate(0).value,
                prefer_literal ? key : "東京都千代田区千代田");
    }
  }
}

TEST_F(EngineConverterTest, ExplicitZipcodeLiteralPriorityInSentence) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->SetPreeditTextForTestOnly("きょうは1000001です");
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "きょうは", "今日は");
  Segment* zipcode = segments.add_segment();
  zipcode->set_key("1000001");
  converter::Candidate* address = zipcode->add_candidate();
  address->key = "1000001";
  address->content_key = address->key;
  address->value = "東京都千代田区千代田";
  address->content_value = address->value;
  converter::Candidate* literal = zipcode->add_candidate();
  literal->key = "1000001";
  literal->content_key = literal->key;
  literal->value = "1000001";
  literal->content_value = literal->value;
  AddSegmentWithSingleCandidate(&segments, "です", "です");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ConversionPreferences preferences = converter.conversion_preferences();
  preferences.prefer_zipcode_literal_top = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context::default_instance(),
                                preferences));
  const Segments& output = GetSegments(converter);
  ASSERT_EQ(output.conversion_segments_size(), 3);
  EXPECT_EQ(output.conversion_segment(0).candidate(0).value, "今日は");
  EXPECT_EQ(output.conversion_segment(1).candidate(0).value, "1000001");
  EXPECT_EQ(output.conversion_segment(1).candidate(1).value,
            "東京都千代田区千代田");
}

TEST_F(EngineConverterTest, ExplicitZipcodeLiteralFromMetaCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->SetPreeditTextForTestOnly("1000001");
  Segments segments;
  segments.InitForConvert("1000001");
  Segment* segment = segments.mutable_conversion_segment(0);
  converter::Candidate* address = segment->add_candidate();
  address->key = "1000001";
  address->value = "東京都千代田区千代田";
  converter::Candidate* literal = segment->add_meta_candidate();
  literal->key = "1000001";
  literal->value = "1000001";
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ConversionPreferences preferences = converter.conversion_preferences();
  preferences.prefer_zipcode_literal_top = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context::default_instance(),
                                preferences));
  const Segments& output_segments = GetSegments(converter);
  ASSERT_EQ(output_segments.conversion_segments_size(), 1);
  EXPECT_EQ(output_segments.conversion_segment(0).candidate(0).value,
            "1000001");
}

TEST_F(EngineConverterTest, LiveZipcodeEnablesAliasAndPromotesLiteral) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  config_->set_use_zip_code_conversion(true);
  composer_->Reset();
  composer_->SetPreeditTextForTestOnly("1000001");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce([](const ConversionRequest& request, Segments* segments) {
        EXPECT_TRUE(request.options().use_zip_code_conversion);
        EXPECT_TRUE(request.options().enable_hyphenless_zipcode_alias);
        segments->InitForConvert(request.key());
        Segment* segment = segments->mutable_conversion_segment(0);
        converter::Candidate* address = segment->add_candidate();
        address->key = request.key();
        address->content_key = address->key;
        address->value = "東京都千代田区千代田";
        address->content_value = address->value;
        converter::Candidate* literal = segment->add_candidate();
        literal->key = request.key();
        literal->content_key = literal->key;
        literal->value = "1000001";
        literal->content_value = literal->value;
        return true;
      });
  ConversionPreferences preferences = converter.conversion_preferences();
  preferences.prefer_zipcode_literal_top = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context::default_instance(),
                                preferences));
  const Segments& result = GetSegments(converter);
  ASSERT_EQ(result.conversion_segments_size(), 1);
  EXPECT_EQ(result.conversion_segment(0).candidate(0).value, "1000001");
  EXPECT_EQ(result.conversion_segment(0).candidate(1).value,
            "東京都千代田区千代田");
  EXPECT_TRUE(config_->use_zip_code_conversion());
}

TEST_F(EngineConverterTest, ZipcodeDisabledDoesNotPromoteLiveLiteral) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  config_->set_use_zip_code_conversion(false);
  composer_->Reset();
  composer_->SetPreeditTextForTestOnly("1000001");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce([](const ConversionRequest& request, Segments* segments) {
        EXPECT_FALSE(request.options().use_zip_code_conversion);
        EXPECT_FALSE(request.options().enable_hyphenless_zipcode_alias);
        segments->InitForConvert(request.key());
        Segment* segment = segments->mutable_conversion_segment(0);
        converter::Candidate* first = segment->add_candidate();
        first->key = request.key();
        first->value = "東京都千代田区千代田";
        converter::Candidate* literal = segment->add_candidate();
        literal->key = request.key();
        literal->value = "1000001";
        return true;
      });
  ConversionPreferences preferences = converter.conversion_preferences();
  // Live conversion still sends this preference. With ZIP disabled it must
  // have no effect on the engine converter's candidate order.
  preferences.prefer_zipcode_literal_top = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context::default_instance(),
                                preferences));
  const Segments& result = GetSegments(converter);
  ASSERT_EQ(result.conversion_segments_size(), 1);
  EXPECT_EQ(result.conversion_segment(0).candidate(0).value,
            "東京都千代田区千代田");
  EXPECT_EQ(result.conversion_segment(0).candidate(1).value, "1000001");
}

TEST_F(EngineConverterTest, ConvertWithSpellingCorrection) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    segments.mutable_conversion_segment(0)->mutable_candidate(0)->attributes |=

        converter::Attribute::SPELLING_CORRECTION;
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());
  EXPECT_TRUE(IsCandidateListVisible(converter));
}

TEST_F(EngineConverterTest, ConvertWithA11yTalkbackEnabled) {
  request_->set_is_a11y_talkback_enabled(true);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());
  EXPECT_TRUE(IsCandidateListVisible(converter));
}

TEST_F(EngineConverterTest, ConvertToTransliteration) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterKeyAndPreedit("aiueo", kChars_Aiueo);
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  std::vector<int> expected_indices = {0};
  {  // Check the conversion #1
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "aiueo");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  {  // Check the conversion #2
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "AIUEO");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  {  // Check the conversion #3
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ＡＩＵＥＯ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  converter.Commit(*composer_, Context::default_instance());
}

TEST_F(EngineConverterTest, ConvertToTransliterationWithMultipleSegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  {
    Segments segments;
    SetLike(&segments);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  // Convert
  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices = {0, 0};
  {  // Check the conversion #1
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 2);
    EXPECT_EQ(conversion.segment(0).value(), "ぃ");
    EXPECT_EQ(conversion.segment(1).value(), "家");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  // Convert to half-width alphanumeric.
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  {  // Check the conversion #2
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 2);
    EXPECT_EQ(conversion.segment(0).value(), "li");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, ConvertToTransliterationWithoutCascadigWindow) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    {
      Segment* segment;
      converter::Candidate* candidate;
      segment = segments.add_segment();
      segment->set_key("dvd");
      candidate = segment->add_candidate();
      candidate->value = "dvd";
      candidate = segment->add_candidate();
      candidate->value = "DVD";
    }
    {  // Set OperationPreferences
      converter.set_use_cascading_window(false);
      converter.set_selection_shortcut(config::Config::NO_SHORTCUT);
    }
    composer_->InsertCharacterKeyAndPreedit("dvd", "ｄｖｄ");
    FillT13Ns(&segments, composer_.get());

    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  std::vector<int> expected_indices = {0};
  {  // Check the conversion #1
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｄｖｄ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  {  // Check the conversion #2
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ＤＶＤ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  {  // Check the conversion #3
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "Ｄｖｄ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, AddsTypingCorrectionCandidatesOnConversion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacter("sunkai");
  const std::string key = composer_->GetQueryForConversion();

  Segments segments;
  {
    Segment* segment = segments.add_segment();
    segment->set_key(key);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = key;
    candidate->content_key = key;
    candidate->value = "寸会";
    candidate->content_value = candidate->value;
  }
  Segments predicted;
  {
    Segment* segment = predicted.add_segment();
    segment->set_key(key);
    auto add = [segment](absl::string_view k, absl::string_view v,
                         bool typing_correction) {
      converter::Candidate* c = segment->add_candidate();
      c->key = std::string(k);
      c->content_key = c->key;
      c->value = std::string(v);
      c->content_value = c->value;
      if (typing_correction) {
        c->attributes |= converter::Attribute::TYPING_CORRECTION;
      }
    };
    add(key, "すんかい", false);
    add("しんかい", "深海", true);
    // Much longer than what the user typed: not added.
    add("しんかいたんさせんの", "深海探査船の", true);
  }
  // Later conversions are the sentence-level typo checks; converting to the
  // same text, they add nothing.
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(predicted), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_,
                                          commands::Context::default_instance());

  {
    // The first conversion result is unchanged.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_EQ(output.preedit().segment(0).value(), "寸会");
    // Build 101: the word fix has the badge too.
    EXPECT_TRUE(output.typing_correction_available());
    EXPECT_EQ(output.typing_correction_hint(), "深海");
  }
  EXPECT_EQ(converter.GetOfferedTypingCorrectionKeys(),
            std::vector<std::string>({"しんかい"}));
  converter.CandidateNext(*composer_);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment(0).value(), "深海");
  EXPECT_FALSE(output.has_typing_correction_hint());
  ASSERT_TRUE(output.has_candidate_window());
  EXPECT_EQ(output.candidate_window().candidate(1).value(), "深海");
  EXPECT_EQ(output.candidate_window().candidate(1).annotation().description(),
            "補正");
  for (int i = 0; i < output.candidate_window().candidate_size(); ++i) {
    EXPECT_NE(output.candidate_window().candidate(i).value(), "すんかい");
    EXPECT_NE(output.candidate_window().candidate(i).value(), "深海探査船の");
  }
}

TEST_F(EngineConverterTest, SmallKanaInitialDoesNotTriggerShortCorrections) {
  for (const auto* raw : {"like", "line", "list"}) {
    SCOPED_TRACE(raw);
    composer_->Reset();
    composer_->InsertCharacter(raw);
    const auto key = composer_->GetQueryForConversion();
    SCOPED_TRACE(key);
    ASSERT_TRUE(key.starts_with("ぃ"));
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    Segments typed;
    AddSegmentWithSingleCandidate(&typed, key, key);
    typed.mutable_conversion_segment(0)->mutable_candidate(0)->cost = 0;
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(typed), Return(true)));
    EXPECT_CALL(*mock, StartPrediction(_, _)).Times(0);
    ASSERT_TRUE(converter.Convert(*composer_));
    EXPECT_FALSE(TryShortCorrections(converter));
    const auto& top = GetSegments(converter).conversion_segment(0);
    ASSERT_EQ(top.candidates_size(), 1);
    EXPECT_EQ(top.candidate(0).value, key);
    EXPECT_FALSE(top.candidate(0).mozlumi_supplemental_fix);
  }
}

TEST_F(EngineConverterTest, SmallKanaInitialKeepsExistingConversionPath) {
  for (const auto* raw : {"like", "line", "list"}) {
    SCOPED_TRACE(raw);
    composer_->Reset();
    composer_->InsertCharacter(raw);
    const auto key = composer_->GetQueryForConversion();
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    // Only the existing dangling-romaji check can try the trailing "st".
    const bool dangling = key == "ぃst";
    int calls = 0;
    EXPECT_CALL(*mock, StartConversion(_, _))
        .Times(dangling ? 6 : 1)
        .WillRepeatedly(Invoke([&](const ConversionRequest& r, Segments* s) {
          EXPECT_FALSE(r.options().skip_slow_rewriters);
          if (++calls != 1) return false;
          AddSegmentWithSingleCandidate(s, key, key);
          return true;
        }));
    EXPECT_CALL(*mock, StartPrediction(_, _)).WillOnce(Return(false));
    ASSERT_TRUE(converter.Convert(*composer_));
    converter.AddTypingCorrectionCandidates(*composer_, {});
    const auto& top = GetSegments(converter).conversion_segment(0);
    ASSERT_EQ(top.candidates_size(), 1);
    EXPECT_EQ(top.candidate(0).value, key);
  }
}

TEST_F(EngineConverterTest, ShortSwapSkipsUncompetitiveConversions) {
  config_->set_use_typo_correction_learning(false);
  composer_->InsertCharacter("aiueo");
  // Swapping the first two keys carries an additional first-key penalty.
  for (const int cost : {0, 4400, 4401, 5300, 5301}) {
    SCOPED_TRACE(cost);
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    Segments typed;
    AddSegmentWithSingleCandidate(&typed, "あいうえお", "あいうえお");
    typed.mutable_conversion_segment(0)->mutable_candidate(0)->cost = cost;
    const int attempts = cost <= 4400 ? 0 : (cost <= 5300 ? 3 : 4);
    int calls = 0;
    bool swapped_first = false;
    EXPECT_CALL(*mock, StartConversion(_, _))
        .Times(1 + attempts)
        .WillRepeatedly(Invoke([&](const ConversionRequest& r, Segments* s) {
          if (++calls == 1) {
            *s = typed;
            return true;
          }
          swapped_first |= r.composer().GetQueryForConversion() == "いあうえお";
          return false;
        }));
    EXPECT_CALL(*mock, StartPrediction(_, _)).WillOnce(Return(false));
    ASSERT_TRUE(converter.Convert(*composer_));
    converter.AddTypingCorrectionCandidates(*composer_, {});
    EXPECT_EQ(swapped_first, cost > 5300);
    EXPECT_EQ(GetSegments(converter).conversion_segment(0).candidates_size(), 1);
  }
}

TEST_F(EngineConverterTest, ShortCorrectionCountsSamePositionWithoutMovingIt) {
  config_->set_use_typo_correction_learning(false);
  composer_->InsertCharacter("mtaa");
  for (bool weak : {false, true}) {
    config_->set_typo_correction_strength(weak ? Config::TYPO_CORRECTION_WEAK
                                               : Config::TYPO_CORRECTION_NORMAL);
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    Segments typed;
    AddSegmentWithSingleCandidate(&typed, "mたあ", "mたあ");
    auto* existing = typed.mutable_conversion_segment(0)->add_candidate();
    existing->key = existing->content_key = "また";
    existing->value = existing->content_value = "また";
    existing->description = "既存";
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(typed), Return(true)))
        .WillRepeatedly(Invoke([](const ConversionRequest& r, Segments* s) {
          const auto key = r.composer().GetQueryForConversion();
          if (key != "また" && key != "まあ") return false;
          s->Clear();
          AddSegmentWithSingleCandidate(s, key, key);
          s->mutable_conversion_segment(0)->mutable_candidate(0)->cost =
              key == "また" ? 0 : 10000;
          return true;
        }));
    EXPECT_CALL(*mock, StartPrediction(_, _)).WillOnce(Return(false));
    ASSERT_TRUE(converter.Convert(*composer_));
    converter.AddTypingCorrectionCandidates(*composer_, {});
    const auto& top = GetSegments(converter).conversion_segment(0);
    ASSERT_EQ(top.candidates_size(), weak ? 2 : 3);
    EXPECT_EQ(top.candidate(1).value, "また");
    EXPECT_EQ(top.candidate(1).description, "既存");
    EXPECT_FALSE(top.candidate(1).mozlumi_supplemental_fix);
    if (!weak) {
      EXPECT_EQ(top.candidate(2).value, "まあ");
      EXPECT_TRUE(top.candidate(2).mozlumi_supplemental_fix);
    }
  }
}

TEST_F(EngineConverterTest, ShortCorrectionsKeepTheTypedConversion) {
  struct Case {
    const char* raw;
    const char* reading;
    const char* value;
  };
  for (const Case& test : {Case{"hkao", "はこ", "箱"}, {"mtaa", "また", "また"},
                           {"ymaa", "やま", "山"}, {"nzao", "なぞ", "謎"},
                           {"tiako", "たいこ", "太鼓"}, {"nza", "ざ", "座"}}) {
    SCOPED_TRACE(test.raw);
    composer_->Reset();
    composer_->InsertCharacter(test.raw);
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillRepeatedly(Invoke([&](const ConversionRequest& r, Segments* s) {
          const auto key = r.composer().GetQueryForConversion();
          s->Clear();
          const bool match = key == test.reading;
          AddSegmentWithSingleCandidate(s, key, match ? test.value : key);
          s->mutable_conversion_segment(0)->mutable_candidate(0)->cost =
              match ? 100 : 20000;
          return true;
        }));
    if (std::string(test.raw) == "nza") {
      EXPECT_CALL(*mock, StartPrediction(_, _)).Times(0);
    } else {
      EXPECT_CALL(*mock, StartPrediction(_, _)).WillOnce(Return(false));
    }
    ASSERT_TRUE(converter.Convert(*composer_));
    converter.AddTypingCorrectionCandidates(*composer_, {});
    const auto& top = GetSegments(converter).conversion_segment(0);
    EXPECT_EQ(top.candidate(0).value, composer_->GetQueryForConversion());
    ASSERT_GE(top.candidates_size(), 2);
    const auto& c = top.candidate(1);
    EXPECT_EQ(c.value, test.value);
    EXPECT_EQ(c.description, "補正");
    EXPECT_TRUE(c.mozlumi_supplemental_fix);
    EXPECT_TRUE(c.attributes & converter::Attribute::NO_LEARNING);
    EXPECT_TRUE(converter.GetOfferedTypingCorrectionKeys().empty());
    EXPECT_TRUE(converter.GetKanaTypoPromotions(*composer_, {}).empty());
  }
}

TEST_F(EngineConverterTest, ShortSwapRespectsSettingsAndExistingWordFixes) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  for (int mode = 0; mode <= 6; ++mode) {
    SCOPED_TRACE(mode);
    config_->set_use_typing_correction(mode != 1);
    config_->set_use_typo_correction_conversion(mode != 2);
    config_->set_preedit_method(mode == 3 ? Config::KANA : Config::ROMAN);
    config_->set_typo_correction_strength(mode == 4 ? Config::TYPO_CORRECTION_WEAK
                                                   : Config::TYPO_CORRECTION_NORMAL);
    request_->set_mixed_conversion(mode == 5);
    composer_->Reset();
    composer_->InsertCharacter("tiako");
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillRepeatedly(Invoke([](const ConversionRequest& r, Segments* s) {
          const auto key = r.composer().GetQueryForConversion();
          s->Clear();
          AddSegmentWithSingleCandidate(s, key, key == "たいこ" ? "太鼓" : key);
          s->mutable_conversion_segment(0)->mutable_candidate(0)->cost =
              key == "たいこ" ? 100 : 20000;
          return true;
        }));
    Segments words;
    if (mode == 6) {
      AddSegmentWithSingleCandidate(&words, "たいこ", "太鼓");
      auto* word = words.mutable_conversion_segment(0)->mutable_candidate(0);
      word->attributes = converter::Attribute::TYPING_CORRECTION;
      word->description = "補正";
    }
    if (mode == 0 || mode == 4 || mode == 6) {
      EXPECT_CALL(*mock, StartPrediction(_, _))
          .WillOnce(DoAll(SetArgPointee<1>(words), Return(true)));
    } else {
      EXPECT_CALL(*mock, StartPrediction(_, _)).Times(0);
    }
    ASSERT_TRUE(converter.Convert(*composer_));
    converter.AddTypingCorrectionCandidates(*composer_, {});
    const auto& top = GetSegments(converter).conversion_segment(0);
    EXPECT_EQ(top.candidate(0).value, "ちあこ");
    if (mode != 0 && mode != 6) {
      EXPECT_EQ(top.candidates_size(), 1);
      continue;
    }
    ASSERT_EQ(top.candidates_size(), 2);
    EXPECT_EQ(top.candidate(1).mozlumi_supplemental_fix, mode == 0);
    const auto offers = converter.GetKanaTypoPromotions(*composer_, {});
    if (mode == 6) {
      ASSERT_EQ(offers.size(), 1);
      EXPECT_TRUE(converter.PromoteKanaTypoCorrection(offers.front()));
      EXPECT_EQ(top.candidate(0).value, "太鼓");
    } else {
      EXPECT_TRUE(offers.empty());
      EXPECT_FALSE(converter.PromoteKanaTypoCorrection(
          {"たいこ", "太鼓", "ちあこ", "tiako", {"ちあこ"}}));
    }
  }
}

TEST_F(EngineConverterTest, MergeReusesOrdinaryCandidatesForSupplementalFixes) {
  for (int match : {-1, 0, 1, 2}) {
    SCOPED_TRACE(match);
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    composer_->Reset();
    composer_->InsertCharacter("hoshi");
    Segments pair;
    AddSegmentWithSingleCandidate(&pair, "ほ", "帆");
    AddSegmentWithSingleCandidate(&pair, "し", "詩");
    for (const char* value : {"星", "干し"}) {
      auto* c = pair.mutable_conversion_segment(0)->add_candidate();
      c->key = c->content_key = "ほし";
      c->value = c->content_value = value;
      c->converted_segment_count = 2;
      c->mozlumi_supplemental_fix = true;
    }
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(pair), Return(true)));
    ASSERT_TRUE(converter.Convert(*composer_));

    Segments merged;
    Segment* segment = merged.add_segment();
    segment->set_key("ほし");
    if (match >= 0) {
      for (int i = 0; i < 3; ++i) {
        auto* c = segment->add_candidate();
        c->key = c->content_key = "ほし";
        c->value = c->content_value =
            i == match ? "星" : (i == 0 ? "ほし" : (i == 1 ? "ホシ" : "保志"));
      }
    }
    EXPECT_CALL(*mock, ResizeSegments(_, _, 0, _))
        .WillOnce(DoAll(SetArgPointee<0>(merged), Return(true)));
    ASSERT_TRUE(converter.ResizeConversionSegmentsForExternal(*composer_, {2}));
    const auto& top = GetSegments(converter).conversion_segment(0);
    if (match < 0) {
      EXPECT_EQ(top.candidates_size(), 0);
      EXPECT_EQ(GetCandidateList(converter).size(), 0);
      continue;
    }
    ASSERT_EQ(top.candidates_size(), 4);
    EXPECT_EQ(GetCandidateList(converter).size(), 4);
    EXPECT_EQ(top.candidate(0).value, match == 0 ? "星" : "ほし");
    const int index = match == 0 ? 0 : 1;
    EXPECT_EQ(top.candidate(index).value, "星");
    EXPECT_FALSE(top.candidate(index).mozlumi_supplemental_fix);
    EXPECT_EQ(top.candidate(index + 1).value, "干し");
    EXPECT_TRUE(top.candidate(index + 1).mozlumi_supplemental_fix);
    EXPECT_EQ(top.candidate(index + 1).effective_converted_segment_count(), 1);
    std::set<std::string> values;
    for (size_t i = 0; i < top.candidates_size(); ++i) {
      EXPECT_TRUE(values.insert(top.candidate(i).value).second);
    }
  }
}

TEST_F(EngineConverterTest, CorrectionRequestsRespectHistoryOverride) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  composer_->InsertCharacter("suika");
  const auto key = composer_->GetQueryForConversion();
  EXPECT_CALL(*mock, StartConversion(_, _))
      .Times(::testing::AtLeast(2))
      .WillRepeatedly(Invoke([&](const ConversionRequest& r, Segments* s) {
        EXPECT_FALSE(r.options().enable_user_history_for_conversion);
        if (r.composer().GetQueryForConversion() != key) return false;
        AddSegmentWithSingleCandidate(s, key, "西瓜");
        s->mutable_conversion_segment(0)->mutable_candidate(0)->cost = 18000;
        return true;
      }));
  EXPECT_CALL(*mock, StartPrediction(_, _))
      .WillOnce(Invoke([](const ConversionRequest& r, Segments*) {
        EXPECT_FALSE(r.options().enable_user_history_for_conversion);
        return false;
      }));
  auto prefs = converter.conversion_preferences();
  ASSERT_TRUE(prefs.use_history);
  prefs.use_history = false;
  ASSERT_TRUE(converter.Convert(*composer_, prefs));
  converter.AddTypingCorrectionCandidates(*composer_, {});
}

TEST_F(EngineConverterTest, CorrectionKeepsSecondChoiceFocused) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  composer_->InsertCharacter("mori");
  Segments typed;
  AddSegmentWithSingleCandidate(&typed, "もり", "森");
  auto* second = typed.mutable_conversion_segment(0)->add_candidate();
  second->key = second->content_key = "もり";
  second->value = second->content_value = "盛り";
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(typed), Return(true)));
  Segments predicted;
  AddSegmentWithSingleCandidate(&predicted, "もみ", "樅");
  predicted.mutable_conversion_segment(0)->mutable_candidate(0)->attributes =
      converter::Attribute::TYPING_CORRECTION;
  EXPECT_CALL(*mock, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(predicted), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.CandidateNext(*composer_);
  ASSERT_EQ(GetCandidateList(converter).focused_id(), 1);
  converter.AddTypingCorrectionCandidates(*composer_, {});
  const auto& top = GetSegments(converter).conversion_segment(0);
  ASSERT_EQ(top.candidates_size(), 3);
  EXPECT_EQ(top.candidate(0).value, "森");
  EXPECT_EQ(top.candidate(1).value, "樅");
  EXPECT_EQ(GetCandidateList(converter).focused_id(), 2);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, std::vector<int>{2});
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 1);
  EXPECT_EQ(output.preedit().segment(0).value(), "盛り");
}

TEST_F(EngineConverterTest, KeepSpanningRegistrationsAfterAiMerge) {
  composer_->InsertCharacter("nuporamu");
  for (bool whole : {false, true}) {
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    Segments original;
    AddSegmentWithSingleCandidate(&original, "ぬ", "星雫");
    AddSegmentWithSingleCandidate(&original, "ぽ", "澄雫");
    AddSegmentWithSingleCandidate(&original, "らむ", "羽雫");
    auto add = [&](const char* value, int span) {
      auto* c = original.mutable_conversion_segment(0)->add_candidate();
      c->key = c->content_key = span == 3 ? "ぬぽらむ" : "ぬぽ";
      c->value = c->content_value = value;
      c->attributes |= converter::Attribute::USER_DICTIONARY;
      c->converted_segment_count = span;
    };
    add("綿晶", 2);
    add("星綿澄羽", 3);
    add("星綿羽雫", 3);
    add("星綿羽晶", 3);
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(original), Return(true)));
    ASSERT_TRUE(converter.Convert(*composer_));
    Segments merged;
    AddSegmentWithSingleCandidate(&merged, whole ? "ぬぽらむ" : "ぬぽ",
                                  "星綿羽雫");
    if (!whole) AddSegmentWithSingleCandidate(&merged, "らむ", "羽雫");
    EXPECT_CALL(*mock, ResizeSegments(_, _, 0, _))
        .WillOnce(DoAll(SetArgPointee<0>(merged), Return(true)));
    ASSERT_TRUE(whole ? converter.ResizeConversionSegmentsForExternal(
                            *composer_, {4})
                      : converter.ResizeConversionSegmentsForExternal(
                            *composer_, {2, 2}));
    const Segment& seg = GetSegments(converter).conversion_segment(0);
    ASSERT_EQ(seg.candidates_size(), 3);
    EXPECT_EQ(seg.candidate(0).value, "星綿羽雫");
    EXPECT_EQ(seg.candidate(1).value, "星綿澄羽");
    EXPECT_EQ(seg.candidate(2).value, "星綿羽晶");
    for (int i : {1, 2}) {
      const auto& c = seg.candidate(i);
      EXPECT_EQ(c.effective_converted_segment_count(), whole ? 1 : 2);
      EXPECT_EQ(c.key, "ぬぽらむ");
      EXPECT_TRUE(c.attributes & converter::Attribute::USER_DICTIONARY);
      EXPECT_FALSE(c.mozlumi_supplemental_fix);
    }
  }
}

TEST_F(EngineConverterTest, SkipSpanningAiHistoryReplacement) {
  class HistoryConverter : public MockConverter {
   public:
    bool AllowsAiHistoryReplacement(
        const converter::Candidate&,
        const converter::Candidate& replacement) const override {
      EXPECT_EQ(replacement.effective_converted_segment_count(), 1);
      return true;
    }
  };
  composer_->InsertCharacter("nuporamu");
  for (bool ordinary : {false, true}) {
    auto mock = std::make_shared<HistoryConverter>();
    EngineConverter converter(mock, request_, config_);
    Segments typed;
    AddSegmentWithSingleCandidate(&typed, "ぬぽ", "星綿");
    AddSegmentWithSingleCandidate(&typed, "らむ", "羽雫");
    auto* seg = typed.mutable_conversion_segment(0);
    seg->set_context_independent_top_for_ai("星綿");
    auto* word = seg->add_candidate();
    word->value = "星澄";
    word->converted_segment_count = 2;
    word->attributes |= converter::Attribute::USER_DICTIONARY;
    if (ordinary) seg->add_candidate()->value = "星澄";
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(typed), Return(true)));
    ASSERT_TRUE(converter.Convert(*composer_));
    EXPECT_EQ(converter.CanAiReplaceContextIndependentHistory(
                  {0, "ぬぽ", "星澄"}), ordinary);
  }
}

TEST_F(EngineConverterTest, AiHistoryReplacementSkipsSupplementalMatch) {
  class HistoryConverter : public MockConverter {
   public:
    bool AllowsAiHistoryReplacement(
        const converter::Candidate&,
        const converter::Candidate& replacement) const override {
      EXPECT_FALSE(replacement.mozlumi_supplemental_fix);
      return true;
    }
  };
  composer_->InsertCharacter("kumo");
  for (bool ordinary : {false, true}) {
    auto mock = std::make_shared<HistoryConverter>();
    EngineConverter converter(mock, request_, config_);
    Segments typed;
    AddSegmentWithSingleCandidate(&typed, "くも", "雲");
    Segment* top = typed.mutable_conversion_segment(0);
    top->set_context_independent_top_for_ai("雲");
    auto* fix = top->add_candidate();
    fix->value = "蜘蛛";
    fix->mozlumi_supplemental_fix = true;
    if (ordinary) top->add_candidate()->value = "蜘蛛";
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(typed), Return(true)));
    ASSERT_TRUE(converter.Convert(*composer_));
    EXPECT_EQ(converter.CanAiReplaceContextIndependentHistory(
                  {0, "くも", "蜘蛛"}), ordinary);
  }
}

TEST_F(EngineConverterTest, MovingOrdinaryMatchDoesNotRememberTypo) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  composer_->InsertCharacter("kiato");
  Segments typed;
  AddSegmentWithSingleCandidate(&typed, "きあと", "木跡");
  Segment* segment = typed.mutable_conversion_segment(0);
  segment->mutable_candidate(0)->cost = 18000;
  segment->add_candidate()->value = "キアト";
  segment->add_candidate()->value = "海斗";
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(typed), Return(true)))
      .WillRepeatedly(Invoke([](const ConversionRequest& r, Segments* s) {
        if (r.composer().GetQueryForConversion() != "かいと") return false;
        AddSegmentWithSingleCandidate(s, "かいと", "海斗");
        return true;
      }));
  EXPECT_CALL(*mock, StartPrediction(_, _)).WillOnce(Return(false));
  ASSERT_TRUE(converter.Convert(*composer_));
  auto* habits = prediction::TypoHabitStore::Get();
  const int before = habits->Count("t:ia");
  converter.AddTypingCorrectionCandidates(*composer_, {});
  const auto& top = GetSegments(converter).conversion_segment(0);
  ASSERT_EQ(top.candidates_size(), 3);
  EXPECT_EQ(top.candidate(1).value, "海斗");
  EXPECT_FALSE(top.candidate(1).mozlumi_supplemental_fix);
  EXPECT_FALSE(habits->LearnCommitted("kiato", "かいと"));
  EXPECT_EQ(habits->Count("t:ia"), before);
}

TEST_F(EngineConverterTest, SupplementalFixSurvivesAiMergeAndCommit) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  composer_->InsertCharacter("tiako");
  Segments pair;
  AddSegmentWithSingleCandidate(&pair, "ち", "地");
  AddSegmentWithSingleCandidate(&pair, "あこ", "亜子");
  pair.mutable_conversion_segment(0)->mutable_candidate(0)->cost = 20000;
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(pair), Return(true)))
      .WillRepeatedly(Invoke([](const ConversionRequest& r, Segments* s) {
        if (r.composer().GetQueryForConversion() != "たいこ") return false;
        s->Clear();
        AddSegmentWithSingleCandidate(s, "たいこ", "太鼓");
        return true;
      }));
  EXPECT_CALL(*mock, StartPrediction(_, _)).WillOnce(Return(false));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_, {});
  const auto& top = GetSegments(converter).conversion_segment(0);
  ASSERT_EQ(top.candidates_size(), 2);
  ASSERT_TRUE(top.candidate(1).mozlumi_supplemental_fix);
  EXPECT_EQ(top.candidate(1).effective_converted_segment_count(), 2);
  EXPECT_TRUE(converter.GetKanaTypoPromotions(*composer_, {}).empty());

  ASSERT_EQ(converter.InsertExternalSegmentCandidates({{0, "ち", "太鼓"}},
                                                       "AI", 0), 1);
  EXPECT_FALSE(top.candidate(0).mozlumi_supplemental_fix);
  EXPECT_EQ(top.candidate(0).effective_converted_segment_count(), 1);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 2);
  EXPECT_EQ(output.preedit().segment(0).value(), "太鼓");
  EXPECT_EQ(output.preedit().segment(1).value(), "亜子");

  Segments merged;
  AddSegmentWithSingleCandidate(&merged, "ちあこ", "千亜子");
  EXPECT_CALL(*mock, ResizeSegments(_, _, 0, _))
      .WillOnce(DoAll(SetArgPointee<0>(merged), Return(true)));
  ASSERT_TRUE(converter.ResizeConversionSegmentsForExternal(*composer_, {3}));
#if MOZLUMI_CURREN_DESKTOP
  EXPECT_EQ(SavedSpan(converter), 2);
#endif
  const auto& current = GetSegments(converter).conversion_segment(0);
  ASSERT_EQ(current.candidates_size(), 2);
  EXPECT_EQ(current.candidate(0).value, "千亜子");
  EXPECT_TRUE(current.candidate(1).mozlumi_supplemental_fix);
  EXPECT_EQ(current.candidate(1).effective_converted_segment_count(), 1);
  EXPECT_TRUE(converter.GetKanaTypoPromotions(*composer_, {}).empty());
  const int count = prediction::TypoHabitStore::Get()->Count("t:ia");
  converter.CandidateNext(*composer_);
  EXPECT_CALL(*mock, CommitSegmentValue(_, 0, 1))
      .WillOnce(Invoke([](Segments* s, size_t, int) {
        const auto& c = s->conversion_segment(0).candidate(1);
        EXPECT_EQ(c.key, "たいこ");
        EXPECT_TRUE(c.attributes & converter::Attribute::NO_LEARNING);
        return true;
      }));
  converter.Commit(*composer_, {});
  EXPECT_EQ(GetResult(converter).value(), "太鼓");
  EXPECT_EQ(prediction::TypoHabitStore::Get()->Count("t:ia"), count + 1);
}

TEST_F(EngineConverterTest, SupplementalFixYieldsOnlyToMatchingSentenceChoice) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  composer_->InsertCharacter("mtaa");
  Segments typed;
  AddSegmentWithSingleCandidate(&typed, "ｍたあ", "ｍたあ");
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(typed), Return(true)))
      .WillRepeatedly(Invoke([](const ConversionRequest& r, Segments* s) {
        if (r.composer().GetQueryForConversion() != "また") return false;
        s->Clear();
        AddSegmentWithSingleCandidate(s, "また", "また");
        return true;
      }));
  EXPECT_CALL(*mock, StartPrediction(_, _)).WillOnce(Return(false));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_, {});
  SeedSentencePool(converter, "また");
  ASSERT_EQ(converter.ReplaceSentenceTypoFixes({}, "mtaa"), 0);
  const auto& top = GetSegments(converter).conversion_segment(0);
  ASSERT_EQ(top.candidates_size(), 2);
  EXPECT_TRUE(top.candidate(1).mozlumi_supplemental_fix);
  ASSERT_EQ(converter.ReplaceSentenceTypoFixes(
                {{"また", "また", "", "補正", false}}, "mtaa"), 1);
  ASSERT_EQ(top.candidates_size(), 2);
  EXPECT_EQ(top.candidate(1).value, "また");
  EXPECT_FALSE(top.candidate(1).mozlumi_supplemental_fix);
}

TEST_F(EngineConverterTest, HistoryTypoSkipsLongPredictionInReadOnlyMode) {
  config_->set_history_learning_level(Config::READ_ONLY);
  composer_->InsertCharacter("mtaa");
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  Segments typed;
  AddSegmentWithSingleCandidate(&typed, "mたあ", "mたあ");
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(typed), Return(true)))
      .WillRepeatedly(Return(false));
  Segments predicted;
  auto* segment = predicted.add_segment();
  segment->set_key("mたあ");
  for (const auto* key : {"またあした", "ま", "また", "まあ"}) {
    auto* c = segment->add_candidate();
    c->key = c->content_key = key;
    c->value = c->content_value = key;
    c->attributes = converter::Attribute::USER_HISTORY_PREDICTION |
                    converter::Attribute::SPELLING_CORRECTION;
  }
  EXPECT_CALL(*mock, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(predicted), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_, {});
  const auto& top = GetSegments(converter).conversion_segment(0);
  ASSERT_EQ(top.candidates_size(), 2);
  EXPECT_EQ(top.candidate(1).value, "また");
  EXPECT_TRUE(top.candidate(1).mozlumi_supplemental_fix);
  EXPECT_TRUE(top.candidate(1).attributes & converter::Attribute::NO_LEARNING);
}

TEST_F(EngineConverterTest, HistoryTypoRequiresOneLowercaseLetter) {
  for (const auto key : {"ｍたあ", "mたあ", "あーｚ", "aー"}) {
    EXPECT_TRUE(IsHistoryTypoKey(key)) << key;
  }
  for (const auto key : {"Ｍたあ", "Mたあ", "?たあ", "！たあ", "ｍtあ",
                         "ｍ", "また", "マt", "a字"}) {
    EXPECT_FALSE(IsHistoryTypoKey(key)) << key;
  }
}

TEST_F(EngineConverterTest, HistoryTypoSharesWordPredictionAndHonorsPrivacy) {
  enum Mode { kNormal, kIncognito, kRequestPrivate, kReadOnly, kOff,
              kWithoutHistory, kTooLong, kMissingFlag, kTwoLetters };
  for (Mode mode : {kNormal, kIncognito, kRequestPrivate, kReadOnly, kOff,
                    kWithoutHistory, kTooLong, kMissingFlag, kTwoLetters}) {
    SCOPED_TRACE(mode);
    config_->set_incognito_mode(mode == kIncognito);
    request_->set_is_incognito_mode(mode == kRequestPrivate);
    config_->set_history_learning_level(mode == kOff ? Config::NO_HISTORY :
        mode == kReadOnly ? Config::READ_ONLY : Config::DEFAULT_HISTORY);
    composer_->Reset();
    composer_->InsertCharacter(mode == kTwoLetters ? "mktaa" : "mtaa");
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    const auto key = composer_->GetQueryForConversion();
    Segments typed;
    AddSegmentWithSingleCandidate(&typed, key, key);
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(typed), Return(true)))
        .WillRepeatedly(Return(false));
    Segments predicted;
    AddSegmentWithSingleCandidate(&predicted, "また", "又");
    auto* seg = predicted.mutable_conversion_segment(0);
    seg->mutable_candidate(0)->attributes = converter::Attribute::TYPING_CORRECTION;
    auto* c = seg->add_candidate();
    c->value = c->content_value = "また";
    c->key = c->content_key = mode == kTooLong ? "またあした" : "また";
    c->prefix = "→ ";
    c->mozlumi_misreading_correction = "また";
    c->attributes = converter::Attribute::SPELLING_CORRECTION;
    if (mode != kMissingFlag) c->attributes |= converter::Attribute::USER_HISTORY_PREDICTION;
    EXPECT_CALL(*mock, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(predicted), Return(true)));
    auto prefs = converter.conversion_preferences();
    prefs.use_history = mode != kWithoutHistory;
    ASSERT_TRUE(converter.Convert(*composer_, prefs));
    converter.AddTypingCorrectionCandidates(*composer_, {});
    const auto& top = GetSegments(converter).conversion_segment(0);
    EXPECT_EQ(top.candidate(0).value, key);
    const bool use_history = mode == kNormal || mode == kReadOnly;
    ASSERT_EQ(top.candidates_size(), use_history ? 3 : 2);
    EXPECT_EQ(top.candidate(top.candidates_size() - 1).value, "又");
    if (!use_history) continue;
    const auto& fix = top.candidate(1);
    EXPECT_EQ(fix.value, "また");
    EXPECT_TRUE(fix.mozlumi_supplemental_fix);
    EXPECT_TRUE(fix.attributes & converter::Attribute::NO_LEARNING);
    EXPECT_FALSE(fix.attributes & (converter::Attribute::SPELLING_CORRECTION |
                                   converter::Attribute::USER_HISTORY_PREDICTION));
    EXPECT_EQ(fix.description, "補正");
    EXPECT_TRUE(fix.prefix.empty());
    EXPECT_TRUE(fix.mozlumi_misreading_correction.empty());
  }
}

TEST_F(EngineConverterTest, HistoryTypoMovesExistingFullSpanCandidateIntact) {
  composer_->InsertCharacter("mta");
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  Segments typed;
  AddSegmentWithSingleCandidate(&typed, "m", "m");
  AddSegmentWithSingleCandidate(&typed, "た", "他");
  auto* top = typed.mutable_conversion_segment(0);
  auto* partial = top->add_candidate();
  partial->value = "また";
  auto* existing = top->add_candidate();
  existing->value = "また";
  existing->key = "また";
  existing->converted_segment_count = 2;
  existing->cost = 456;
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(typed), Return(true)))
      .WillRepeatedly(Return(false));
  Segments predicted;
  AddSegmentWithSingleCandidate(&predicted, "また", "また");
  predicted.mutable_conversion_segment(0)->mutable_candidate(0)->attributes =
      converter::Attribute::USER_HISTORY_PREDICTION |
      converter::Attribute::SPELLING_CORRECTION;
  EXPECT_CALL(*mock, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(predicted), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_, {});
  const auto& current = GetSegments(converter).conversion_segment(0);
  ASSERT_EQ(current.candidates_size(), 3);
  EXPECT_EQ(current.candidate(1).cost, 456);
  EXPECT_FALSE(current.candidate(1).mozlumi_supplemental_fix);
  EXPECT_EQ(current.candidate(2).effective_converted_segment_count(), 1);
}

TEST_F(EngineConverterTest, PutsDanglingRomajiFixFirst) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  // "よくやる" typed with "y" (next to "u") at the end.
  composer_->InsertCharacter("yokuyary");
  // Pending romaji is shown in full width with the default character form.
  const std::string preedit = composer_->GetStringForPreedit();
  ASSERT_TRUE(preedit.ends_with("ry") || preedit.ends_with("ｒｙ")) << preedit;

  // The mock converts any reading to itself, in one segment.
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .Times(2)
      .WillRepeatedly(
          Invoke([](const ConversionRequest& request, Segments* segments) {
            const std::string key = request.composer().GetQueryForConversion();
            segments->Clear();
            Segment* segment = segments->add_segment();
            segment->set_key(key);
            converter::Candidate* candidate = segment->add_candidate();
            candidate->key = key;
            candidate->content_key = key;
            candidate->value = key;
            candidate->content_value = key;
            return true;
          }));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_,
                                          commands::Context::default_instance());

  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_EQ(output.preedit().segment(0).value(), "よくやる");
    // Build 101: the badge shows that the conversion shown is a fix
    // ("補正あり": the fix is not repeated on it).
    EXPECT_TRUE(output.typing_correction_available());
    EXPECT_FALSE(output.has_typing_correction_hint());
  }
  // The typed text is the second candidate.
  EXPECT_EQ(GetSegments(converter).conversion_segment(0).candidate(0).attributes &
                converter::Attribute::NO_LEARNING,
            converter::Attribute::NO_LEARNING);
  converter.CandidateNext(*composer_);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_TRUE(output.has_candidate_window());
  EXPECT_EQ(output.candidate_window().candidate(0).value(), "よくやる");
  EXPECT_EQ(output.candidate_window().candidate(0).annotation().description(),
            "補正");
  EXPECT_NE(output.preedit().segment(0).value(), "よくやる");
}

TEST_F(EngineConverterTest, KeepsSingleDanglingLetter) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  // One pending letter is often intended ("おk").
  composer_->InsertCharacter("yokuyak");
  const std::string key = composer_->GetQueryForConversion();
  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key(key);
  converter::Candidate* candidate = segment->add_candidate();
  candidate->key = key;
  candidate->content_key = key;
  candidate->value = key;
  candidate->content_value = key;
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_,
                                          commands::Context::default_instance());
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment(0).value(), key);
}

TEST_F(EngineConverterTest, OffersSentenceTypoFixSecond) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  // "さかなをたべる" with "w" typed as the neighbor "e".
  composer_->InsertCharacter("sakanaeotaberu");

  // The mock converts any reading to itself; only the intended reading is
  // natural (low cost).
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(
          Invoke([](const ConversionRequest& request, Segments* segments) {
            const std::string key = request.composer().GetQueryForConversion();
            segments->Clear();
            Segment* segment = segments->add_segment();
            segment->set_key(key);
            converter::Candidate* candidate = segment->add_candidate();
            candidate->key = key;
            candidate->content_key = key;
            candidate->value = key == "さかなをたべる" ? "魚を食べる" : key;
            candidate->content_value = candidate->value;
            candidate->cost = key == "さかなをたべる" ? 1000 : 20000;
            return true;
          }));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_,
                                          commands::Context::default_instance());
  {
    // The conversion itself is unchanged, and the badge is requested.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_EQ(output.preedit().segment(0).value(), "さかなえおたべる");
    EXPECT_TRUE(output.typing_correction_available());
    // Build 100: the badge shows the fix.
    EXPECT_EQ(output.typing_correction_hint(), "魚を食べる");
  }
  // Build 100: the readings of the fixes, for the debug log.
  {
    const std::vector<std::string> keys =
        converter.GetOfferedTypingCorrectionKeys();
    ASSERT_FALSE(keys.empty());
    EXPECT_EQ(keys[0], "さかなをたべる");
  }
  EXPECT_EQ(GetSegments(converter).conversion_segment(0).candidate(1).attributes &
                converter::Attribute::NO_LEARNING,
            converter::Attribute::NO_LEARNING);
  converter.CandidateNext(*composer_);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment(0).value(), "魚を食べる");
  // Build 100: nothing more on the badge once the fix is shown.
  EXPECT_FALSE(output.has_typing_correction_hint());
  ASSERT_TRUE(output.has_candidate_window());
  EXPECT_EQ(output.candidate_window().candidate(1).annotation().description(),
            "補正");
}

// Mozlumi (1.3.7 Build 101): the badge goes when the fixes are gone after the
// segments are resized. Until Build 100 it stayed.
TEST_F(EngineConverterTest, NoTypoFixBadgeAfterSegmentResize) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  // "さかなをたべる" with "w" typed as the neighbor "e".
  composer_->InsertCharacter("sakanaeotaberu");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(
          Invoke([](const ConversionRequest& request, Segments* segments) {
            const std::string key = request.composer().GetQueryForConversion();
            segments->Clear();
            Segment* segment = segments->add_segment();
            segment->set_key(key);
            converter::Candidate* candidate = segment->add_candidate();
            candidate->key = key;
            candidate->content_key = key;
            candidate->value = key == "さかなをたべる" ? "魚を食べる" : key;
            candidate->content_value = candidate->value;
            candidate->cost = key == "さかなをたべる" ? 1000 : 20000;
            return true;
          }));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_,
                                          commands::Context::default_instance());
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    ASSERT_TRUE(output.typing_correction_available());
  }

  Segments resized;
  for (const absl::string_view key : {"さかなえ", "おたべる"}) {
    Segment* segment = resized.add_segment();
    segment->set_key(key);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = std::string(key);
    candidate->content_key = candidate->key;
    candidate->value = candidate->key;
    candidate->content_value = candidate->key;
  }
  FillT13Ns(&resized, composer_.get());
  EXPECT_CALL(*mock_converter, ResizeSegment(_, _, _, _))
      .WillOnce(DoAll(SetArgPointee<0>(resized), Return(true)));
  converter.SegmentWidthShrink(*composer_);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment_size(), 2);
  EXPECT_FALSE(output.typing_correction_available());
  EXPECT_FALSE(output.has_typing_correction_hint());
  EXPECT_TRUE(converter.GetOfferedTypingCorrectionKeys().empty());
}

// Mozlumi (Build 94): input with a word typed in the alphabet ("まあChiFi" and
// then kana) is corrected too; until Build 93 it was not corrected at all. The
// word is kept, and the romaji after it is fixed.
TEST_F(EngineConverterTest, OffersSentenceTypoFixAfterAlphabetWord) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacter("maa");
  composer_->SetInputMode(transliteration::HALF_ASCII);
  composer_->InsertCharacter("ChiFi");
  composer_->SetInputMode(transliteration::HIRAGANA);
  // "さかなをたべる" with "w" typed as the neighbor "e".
  composer_->InsertCharacter("sakanaeotaberu");
  const std::string preedit = composer_->GetStringForPreedit();
  ASSERT_TRUE(absl::StrContains(preedit, "ChiFi") ||
              absl::StrContains(preedit, "ＣｈｉＦｉ"))
      << preedit;
  ASSERT_TRUE(preedit.ends_with("さかなえおたべる")) << preedit;

  // The mock converts any reading to itself; only the intended reading is
  // natural (low cost).
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(Invoke([](const ConversionRequest& request,
                                Segments* segments) {
        const std::string key = request.composer().GetQueryForConversion();
        constexpr absl::string_view kNatural = "さかなをたべる";
        // Build 95: "sかなをたべる" (the "a" after "s" deleted) is natural
        // here too; it must not be offered (romaji left after "ChiFi").
        const bool natural =
            key.ends_with(kNatural) || key.ends_with("かなをたべる");
        segments->Clear();
        Segment* segment = segments->add_segment();
        segment->set_key(key);
        converter::Candidate* candidate = segment->add_candidate();
        candidate->key = key;
        candidate->content_key = key;
        candidate->value =
            key.ends_with(kNatural)
                ? key.substr(0, key.size() - kNatural.size()) + "魚を食べる"
                : key;
        candidate->content_value = candidate->value;
        candidate->cost = natural ? 1000 : 40000;
        return true;
      }));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(
      *composer_, commands::Context::default_instance());
  {
    // The conversion itself is unchanged, and the badge is requested.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(
        output.preedit().segment(0).value().ends_with("さかなえおたべる"));
    EXPECT_TRUE(output.typing_correction_available());
  }
  converter.CandidateNext(*composer_);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  const std::string fixed = output.preedit().segment(0).value();
  EXPECT_TRUE(fixed.ends_with("魚を食べる")) << fixed;
  EXPECT_TRUE(absl::StrContains(fixed, "ChiFi") ||
              absl::StrContains(fixed, "ＣｈｉＦｉ"))
      << fixed;
  ASSERT_TRUE(output.has_candidate_window());
  EXPECT_EQ(output.candidate_window().candidate(1).annotation().description(),
            "補正");
  // Build 95: no fix with romaji left right after "ChiFi".
  for (int i = 0; i < output.candidate_window().candidate_size(); ++i) {
    const std::string& value = output.candidate_window().candidate(i).value();
    EXPECT_FALSE(absl::StrContains(value, "ChiFis") ||
                 absl::StrContains(value, "ChiFiｓ") ||
                 absl::StrContains(value, "ＣｈｉＦｉｓ"))
        << value;
  }
}

// Mozlumi (Build 94): the Enter fixes after a word typed in the alphabet
// ("まあChiFiだkら"). Until Build 93 a capital letter turned them off.
TEST_F(EngineConverterTest, EnterFixAfterAlphabetWord) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacter("maa");
  composer_->SetInputMode(transliteration::HALF_ASCII);
  composer_->InsertCharacter("ChiFi");
  composer_->SetInputMode(transliteration::HIRAGANA);
  composer_->InsertCharacter("dakra");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(
          Invoke([](const ConversionRequest& request, Segments* segments) {
            const std::string key = request.composer().GetQueryForConversion();
            segments->Clear();
            Segment* segment = segments->add_segment();
            segment->set_key(key);
            converter::Candidate* candidate = segment->add_candidate();
            candidate->key = key;
            candidate->content_key = key;
            candidate->value = key;
            candidate->content_value = key;
            // Build 95: "ｄから" (the "a" after "d" deleted) is cheaper here;
            // it must not be offered (romaji left after "ChiFi").
            if (key.ends_with("ｄから") || key.ends_with("dから")) {
              candidate->cost = 500;
            } else {
              candidate->cost = key.ends_with("だから") ? 1000 : 20000;
            }
            return true;
          }));
  ASSERT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.AddStrayRomajiFixes(
      *composer_, commands::Context::default_instance()));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  const std::string fixed = output.preedit().segment(0).value();
  EXPECT_TRUE(fixed.starts_with("まあ")) << fixed;
  EXPECT_TRUE(fixed.ends_with("だから")) << fixed;
  EXPECT_TRUE(absl::StrContains(fixed, "ChiFi") ||
              absl::StrContains(fixed, "ＣｈｉＦｉ"))
      << fixed;
}

// Mozlumi: the fixes are kept for Zenz, and the session can replace them.
TEST_F(EngineConverterTest, ReplacesSentenceTypoFixesChosenByZenz) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacter("sakanaeotaberu");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(
          Invoke([](const ConversionRequest& request, Segments* segments) {
            const std::string key = request.composer().GetQueryForConversion();
            segments->Clear();
            Segment* segment = segments->add_segment();
            segment->set_key(key);
            converter::Candidate* candidate = segment->add_candidate();
            candidate->key = key;
            candidate->content_key = key;
            candidate->value = key == "さかなをたべる" ? "魚を食べる" : key;
            candidate->content_value = candidate->value;
            candidate->cost = key == "さかなをたべる" ? 1000 : 20000;
            return true;
          }));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_,
                                          commands::Context::default_instance());

  std::string typed_key;
  const std::vector<SentenceTypoFixForZenz> fixes =
      converter.GetSentenceTypoFixesForZenz(&typed_key);
  EXPECT_EQ(typed_key, "さかなえおたべる");
  ASSERT_FALSE(fixes.empty());
  EXPECT_LE(fixes.size(), 4);
  EXPECT_EQ(fixes[0].key, "さかなをたべる");
  EXPECT_EQ(fixes[0].value, "魚を食べる");
  EXPECT_TRUE(fixes[0].offered);

  // Zenz prefers the same reading with another conversion.
  const std::vector<SentenceTypoChoiceToApply> choices = {
      {"さかなをたべる", "魚をたべる", fixes[0].edit, "AI補正"}};
  EXPECT_EQ(converter.ReplaceSentenceTypoFixes(choices, "sakanaeotaberu"), 1);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    // The conversion itself is unchanged.
    EXPECT_EQ(output.preedit().segment(0).value(), "さかなえおたべる");
    EXPECT_TRUE(output.typing_correction_available());
    // Build 100: the badge shows Zenz's fix.
    EXPECT_EQ(output.typing_correction_hint(), "魚をたべる");
  }
  {
    const std::vector<std::string> keys =
        converter.GetOfferedTypingCorrectionKeys();
    ASSERT_FALSE(keys.empty());
    EXPECT_EQ(keys[0], "さかなをたべる");
  }
  converter.CandidateNext(*composer_);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment(0).value(), "魚をたべる");
  ASSERT_TRUE(output.has_candidate_window());
  EXPECT_EQ(output.candidate_window().candidate(1).annotation().description(),
            "AI補正");
  // Mozc's offer was replaced.
  for (const auto& candidate : output.candidate_window().candidate()) {
    EXPECT_NE(candidate.value(), "魚を食べる");
  }

  // Once the user has moved, nothing changes.
  EXPECT_EQ(converter.ReplaceSentenceTypoFixes({}, "sakanaeotaberu"), -1);
}

TEST_F(EngineConverterTest, PromotedFixThenTypedThenOtherFix) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PrepareStrayConversion(*mock, converter, "でんｈさ");
  const std::string key = composer_->GetQueryForConversion();
  ASSERT_EQ(converter.InsertExternalSegmentCandidates(
                {{0, key, "伝差"}}, "AI", 0), 1);
  bool promoted = false;
  ASSERT_EQ(converter.ReplaceSentenceTypoFixes(
                {{"でんしゃ", "電車", "t:hs", "補正", true},
                 {"でんさ", "電差", "d:h", "補正"}},
                "denhsa", &promoted), 2);
  ASSERT_TRUE(promoted);
  const Segment& segment = GetSegments(converter).conversion_segment(0);
  ASSERT_GE(segment.candidates_size(), 3);
  EXPECT_EQ(segment.candidate(0).value, "電車");
  EXPECT_EQ(segment.candidate(1).value, "でんｈさ");
  EXPECT_EQ(segment.candidate(2).value, "電差");
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.typing_correction_available());
  EXPECT_TRUE(output.typing_correction_hint().empty());
  EXPECT_EQ(output.preedit().segment(0).value(), "電車");
  converter.CandidateNext(*composer_);
  output.Clear();
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment(0).value(), "でんｈさ");
}

TEST_F(EngineConverterTest, PromotionReusesSurfaceOfExistingAiCandidate) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PrepareStrayConversion(*mock, converter, "でんｈさ");
  const std::string key = composer_->GetQueryForConversion();
  ASSERT_EQ(converter.InsertExternalSegmentCandidates(
                {{0, key, "電車"}}, "AI", 1), 1);
  bool promoted = false;
  ASSERT_EQ(converter.ReplaceSentenceTypoFixes(
                {{"でんしゃ", "電車", "t:hs", "補正", true}},
                "denhsa", &promoted), 1);
  ASSERT_TRUE(promoted);
  const auto& segment = GetSegments(converter).conversion_segment(0);
  EXPECT_EQ(segment.candidate(0).key, "でんしゃ");
  EXPECT_EQ(segment.candidate(1).value, "でんｈさ");
  for (size_t i = 1; i < segment.candidates_size(); ++i) {
    EXPECT_NE(segment.candidate(i).value, "電車");
  }
}

TEST_F(EngineConverterTest, PromotionVetoLeavesFixSecond) {
  for (const bool english : {false, true}) {
    composer_->Reset();
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    const std::string typed = english ? "desk" : "でんｈさ";
    PrepareStrayConversion(*mock, converter, typed);
    bool promoted = true;
    EXPECT_EQ(converter.ReplaceSentenceTypoFixes(
                  {{english ? "でんしゃ" : "でんｓゃ", "電車", "t:hs", "補正", true}},
                  "denhsa", &promoted), 1);
    EXPECT_FALSE(promoted);
    const auto& top = GetSegments(converter).conversion_segment(0);
    EXPECT_EQ(top.candidate(0).value, typed);
    EXPECT_EQ(top.candidate(1).value, "電車");
  }
}

TEST_F(EngineConverterTest, LatePromotionDoesNotMoveChosenCandidate) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PrepareStrayConversion(*mock, converter, "でんｈさ");
  converter.CandidateNext(*composer_);
  commands::Output before, after;
  converter.FillOutput(*composer_, &before);
  bool promoted = true;
  EXPECT_EQ(converter.ReplaceSentenceTypoFixes(
                {{"でんしゃ", "電車", "t:hs", "補正", true}}, "denhsa", &promoted),
            -1);
  EXPECT_FALSE(promoted);
  converter.FillOutput(*composer_, &after);
  EXPECT_EQ(before.preedit().SerializeAsString(),
            after.preedit().SerializeAsString());
  EXPECT_EQ(before.candidate_window().SerializeAsString(),
            after.candidate_window().SerializeAsString());
}

TEST_F(EngineConverterTest, PromotedTypoLearnsOnlyInOrdinaryInput) {
  auto* habits = prediction::TypoHabitStore::Get();
  for (int mode = 0; mode < 3; ++mode) {
    composer_->Reset();
    config_->set_incognito_mode(mode == 1);
    if (mode == 2) composer_->SetInputFieldType(commands::Context::PASSWORD);
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    PrepareStrayConversion(*mock, converter, "でんｈさ");
    const int count = habits->Count("t:hs");
    bool promoted = false;
    ASSERT_EQ(converter.ReplaceSentenceTypoFixes(
                  {{"でんしゃ", "電車", "t:hs", "補正", true}}, "denhsa", &promoted),
              1);
    ASSERT_TRUE(promoted);
    EXPECT_EQ(habits->Count("t:hs"), count);
    converter.MaybeLearnTypingCorrection(*composer_, commands::Context());
    EXPECT_EQ(habits->Count("t:hs"), count + (mode == 0 ? 1 : 0));
  }
}

TEST_F(EngineConverterTest, AiReadingUsesOriginalCandidatesBeforeReverse) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacterPreedit("かまぼこのいんぼう");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));

  EXPECT_CALL(*mock_converter, StartReverseConversion(_, _)).Times(0);
  EXPECT_TRUE(converter.ChangedAiReading(1, 1, "印房").empty());
  EXPECT_TRUE(converter.ChangedAiReading(0, 2, "カマボコの印房").empty());
  EXPECT_TRUE(converter.ChangedAiReading(1, 2, "別の文節").empty());

  Segments reverse;
  reverse.add_segment()->add_candidate()->value = "カマボコノ";
  EXPECT_CALL(*mock_converter, StartReverseConversion(_, "蒲鉾の"))
      .WillOnce(DoAll(SetArgPointee<0>(reverse), Return(true)));
  EXPECT_TRUE(converter.ChangedAiReading(0, 1, "蒲鉾の").empty());
  reverse.mutable_segment(0)->mutable_candidate(0)->value = "たまごの";
  EXPECT_CALL(*mock_converter, StartReverseConversion(_, "卵の"))
      .WillOnce(DoAll(SetArgPointee<0>(reverse), Return(true)));
  EXPECT_EQ(converter.ChangedAiReading(0, 1, "卵の"), "たまごの");
}

TEST_F(EngineConverterTest, OneKeyReadingUsesTheActiveComposer) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  auto matches = [&](const std::string& raw, const std::string& reading) {
    composer_->EditErase();
    for (char c : raw) composer_->InsertCharacter(std::string(1, c));
    return EngineConverter::IsOneKeyReadingFix(*composer_, reading);
  };
  EXPECT_TRUE(matches("tamao", "たまご"));       // insert
  EXPECT_TRUE(matches("tamaago", "タマゴ"));    // delete
  EXPECT_TRUE(matches("kamago", "ﾀﾏｺﾞ"));       // non-neighbor substitution
  EXPECT_TRUE(matches("tamaog", "たまご"));     // adjacent transposition
  EXPECT_TRUE(matches("kamagon", "たまごん"));  // terminal n
  EXPECT_TRUE(matches("kamagokamagokamagokamagokamago",
                      "かまごかまごかまごかまごたまご"));
  EXPECT_FALSE(matches("namako", "たまご"));
  EXPECT_FALSE(matches("tamago", "タマゴ"));
  EXPECT_FALSE(matches("", "あ"));
  // A noncanonical spelling in the active table still gets a full search.
  ASSERT_NE(table_->AddRule("qo", "ねこ", ""), nullptr);
  EXPECT_TRUE(matches("qa", "ねこ"));
  EXPECT_FALSE(EngineConverter::IsOneKeyReadingFix(*composer_, "ねこ",
                                                   [] { return true; }));
}

#ifndef NDEBUG
TEST_F(EngineConverterTest, ReadingSearchExpiresAtTwentyMilliseconds) {
  composer_->InsertCharacter("tanago");
  for (const int elapsed_ms : {19, 20}) {
    SCOPED_TRACE(elapsed_ms);
    ScopedReadingClockForTest reading_clock;
    bool advanced = false;
    const auto expired = [&] {
      if (!advanced) {
        reading_clock.Advance(std::chrono::milliseconds(elapsed_ms));
        advanced = true;
      }
      return false;
    };
    EXPECT_EQ(EngineConverter::ReadingKeyDistance(*composer_, "たまご", expired),
              elapsed_ms == 19 ? 1 : 0);
    EXPECT_TRUE(advanced);
  }
}
#endif  // NDEBUG

TEST_F(EngineConverterTest, ReadingKeyDistanceUsesClosestActualSpelling) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  const auto edits = [&](const std::string& raw, const std::string& key) {
    composer_->EditErase();
    for (char c : raw) composer_->InsertCharacter(std::string(1, c));
    return EngineConverter::ReadingKeyDistance(*composer_, key);
  };
  EXPECT_EQ(edits("tamago", "タマゴ"), 0);
  EXPECT_EQ(edits("tanago", "たまご"), 1);
  EXPECT_EQ(edits("kanago", "たまご"), 2);
  EXPECT_EQ(edits("kanako", "たまご"), 3);
  EXPECT_EQ(edits("kanaki", "たまご"), 0);
  EXPECT_EQ(edits("sikeno", "しろの"), 2);
  EXPECT_EQ(edits("shikeno", "しろの"), 2);
  EXPECT_EQ(edits("atamgo", "たまご"), 2);
  EXPECT_EQ(edits("gakuu", "がっこう"), 2);
  EXPECT_EQ(edits("komon", "かなん"), 3);
  EXPECT_EQ(edits("tmg", "たまご"), 3);
  EXPECT_EQ(edits("tammaggo", "たまご"), 2);
  ASSERT_NE(table_->AddRule("qo", "ねこ", ""), nullptr);
  EXPECT_EQ(edits("px", "ねこ"), 2);
  EXPECT_EQ(EngineConverter::ReadingKeyDistance(*composer_, "ねこ",
                                                [] { return true; }), 0);
}

TEST_F(EngineConverterTest, PromoteReadingOnlyOverRestorableUnlearnedText) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacter("kamabokonoinbou");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  AiReadingPromotion fix{"たまぼこのいんぼう", "玉鉾の陰謀", "かまぼこの陰謀",
                         composer_->GetRawString(), {"かまぼこの", "いんぼう"}};
  EXPECT_FALSE(converter.PromoteAiReadingCorrection(fix));
  ASSERT_TRUE(converter.InsertAiReadingCorrection(fix.key, fix.value));
  ASSERT_EQ(converter.AiReadingPromotionDistance(*composer_, fix), 1);
  auto old = fix;
  old.typed_value = "かまぼこの印房";
  EXPECT_FALSE(converter.PromoteAiReadingCorrection(old));
  old = fix;
  old.segment_keys[1] = "いん";
  EXPECT_FALSE(converter.PromoteAiReadingCorrection(old));
  Segments saved = GetSegments(converter);
  Segments learned = saved;
  learned.mutable_conversion_segment(1)->mutable_candidate(0)->attributes |=
      converter::Attribute::USER_SEGMENT_HISTORY_REWRITER;
  SetSegments(learned, &converter);
  EXPECT_FALSE(converter.PromoteAiReadingCorrection(fix));
  SetSegments(saved, &converter);
  ASSERT_TRUE(converter.PromoteAiReadingCorrection(fix));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 1);
  EXPECT_EQ(output.preedit().segment(0).value(), fix.value);
  EXPECT_TRUE(output.typing_correction_available());
  converter.CandidateNext(*composer_);
  output.Clear();
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 2);
  EXPECT_EQ(output.preedit().segment(0).value() +
                output.preedit().segment(1).value(), fix.typed_value);
}

TEST_F(EngineConverterTest, KanaPromotesOnlySurvivingOneKeyOffers) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacter("kamabokonoinbou");
  FillT13Ns(&segments, composer_.get());
  auto add = [&](const std::string& key, const std::string& value,
                 const std::string& label) {
    auto* c = segments.mutable_conversion_segment(0)->insert_candidate(1);
    c->key = c->content_key = key;
    c->value = c->content_value = value;
    c->description = label;
    c->converted_segment_count = 2;
    c->attributes = converter::Attribute::TYPING_CORRECTION;
  };
  add("たまごのいんぼう", "卵の陰謀", "補正");  // More than one key.
  add("たまぼこのいんぼう", "玉鉾の印房", "AI補正");
  add("たまぼこのいんぼう", "玉鉾の陰謀", "補正");
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  SaveOriginalForPromotion(converter);
  EXPECT_TRUE(converter.GetKanaTypoPromotions(*composer_, [] { return true; })
                  .empty());
  const auto fixes = converter.GetKanaTypoPromotions(*composer_, {});
  ASSERT_EQ(fixes.size(), 1);
  const auto& fix = fixes.front();
  EXPECT_EQ(fix.value, "玉鉾の陰謀");
  EXPECT_EQ(fix.typed_value, "かまぼこの陰謀");

  const Segments saved = GetSegments(converter);
  Segments changed = saved;
  changed.mutable_conversion_segment(0)->erase_candidate(1);
  SetSegments(changed, &converter);
  EXPECT_FALSE(converter.PromoteKanaTypoCorrection(fix));
  changed = saved;
  changed.mutable_conversion_segment(1)->mutable_candidate(0)->attributes |=
      converter::Attribute::USER_DICTIONARY;
  SetSegments(changed, &converter);
  EXPECT_FALSE(converter.PromoteKanaTypoCorrection(fix));
  changed = saved;
  changed.mutable_conversion_segment(1)->set_key("いん");
  SetSegments(changed, &converter);
  EXPECT_FALSE(converter.PromoteKanaTypoCorrection(fix));

  // A same-reading AI candidate has moved the original behind the offer.
  changed = saved;
  auto* top = changed.mutable_conversion_segment(0);
  top->move_candidate(0, 2);
  top->move_candidate(1, 0);
  changed.mutable_conversion_segment(1)->move_candidate(1, 0);
  SetSegments(changed, &converter);
  ASSERT_TRUE(converter.PromoteKanaTypoCorrection(fix));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 1);
  EXPECT_EQ(output.preedit().segment(0).value(), fix.value);
  EXPECT_TRUE(output.typing_correction_available());
  converter.CandidateNext(*composer_);
  output.Clear();
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 2);
  EXPECT_EQ(output.preedit().segment(0).value() +
                output.preedit().segment(1).value(), fix.typed_value);
  EXPECT_FALSE(converter.PromoteKanaTypoCorrection(fix));
}

#if MOZLUMI_CURREN_DESKTOP
TEST_F(EngineConverterTest, KanaRestoresSegmentsAfterAutomaticAiMerge) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  composer_->InsertCharacter("kamabokonoinbou");
  auto add_offer = [](Segments* segments) {
    auto* c = segments->mutable_conversion_segment(0)->insert_candidate(1);
    c->key = c->content_key = "たまぼこのいんぼう";
    c->value = c->content_value = "玉鉾の陰謀";
    c->description = "補正";
    c->converted_segment_count = segments->conversion_segments_size();
    c->attributes = converter::Attribute::TYPING_CORRECTION;
  };
  Segments segments;
  SetKamaboko(&segments);
  add_offer(&segments);
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  SaveOriginalForPromotion(converter);

  Segments merged;
  auto* segment = merged.add_segment();
  segment->set_key("かまぼこのいんぼう");
  auto* ai = segment->add_candidate();
  ai->key = ai->content_key = "かまぼこのいんぼう";
  ai->value = ai->content_value = "蒲鉾の陰謀";
  add_offer(&merged);
  FillT13Ns(&merged, composer_.get());
  static constexpr std::array<const uint8_t, 1> sizes = {9};
  static constexpr absl::Span<const uint8_t> whole = sizes;
  EXPECT_CALL(*mock, ResizeSegments(_, _, 0, whole))
      .WillOnce(DoAll(SetArgPointee<0>(merged), Return(true)));
  ASSERT_TRUE(converter.ResizeConversionSegmentsForExternal(*composer_, whole));
  const auto fixes = converter.GetKanaTypoPromotions(*composer_, {});
  ASSERT_EQ(fixes.size(), 1);
  ASSERT_TRUE(converter.PromoteKanaTypoCorrection(fixes.front()));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 1);
  EXPECT_EQ(output.preedit().segment(0).value(), "玉鉾の陰謀");
  EXPECT_TRUE(output.typing_correction_available());
  converter.CandidateNext(*composer_);
  output.Clear();
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 2);
  EXPECT_EQ(output.preedit().segment(0).value(), "かまぼこの");
  EXPECT_EQ(output.preedit().segment(1).value(), "陰謀");
}
#endif

TEST_F(EngineConverterTest, StrayCannotDemoteUserDictionary) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PrepareStrayConversion(*mock, converter, "電h差", true);
  bool promoted = false;
  converter.ReplaceSentenceTypoFixes(
      {{"でんしゃ", "電車", "", "補正", true}}, "denhsa", &promoted);
  EXPECT_FALSE(promoted);
}

#if MOZLUMI_CURREN_DESKTOP
TEST_F(EngineConverterTest, EarlierMergeSnapshotSurvivesAnotherMerge) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  SaveOriginalForPromotion(converter);
  Segments three = GetSegments(converter);
  AddSegmentWithSingleCandidate(&three, "の", "の");
  SetSegments(three, &converter);
  SaveBeforeMerge(converter);
  Segments pair;
  SetKamaboko(&pair);
  SetSegments(pair, &converter);
  Segments merged;
  AddSegmentWithSingleCandidate(&merged, "かまぼこのいんぼう", "蒲鉾の陰謀");
  FillT13Ns(&merged, composer_.get());
  EXPECT_CALL(*mock, ResizeSegments(_, _, 0, _))
      .WillOnce(DoAll(SetArgPointee<0>(merged), Return(true)));
  ASSERT_TRUE(converter.ResizeConversionSegmentsForExternal(*composer_, {9}));
  EXPECT_EQ(SavedSpan(converter), 3);
}

TEST_F(EngineConverterTest, RemovedWordFixIsNotScoredAfterMerge) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  composer_->InsertCharacter("kamabokonoinbou");
  Segments pair;
  SetKamaboko(&pair);
  auto* c = pair.mutable_conversion_segment(0)->insert_candidate(1);
  c->key = "たまぼこのいんぼう";
  c->value = "玉鉾の陰謀";
  c->description = "補正";
  c->attributes = converter::Attribute::TYPING_CORRECTION;
  c->converted_segment_count = 2;
  FillT13Ns(&pair, composer_.get());
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(pair), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  SaveOriginalForPromotion(converter);
  Segments merged;
  AddSegmentWithSingleCandidate(&merged, "かまぼこのいんぼう", "蒲鉾の陰謀");
  FillT13Ns(&merged, composer_.get());
  EXPECT_CALL(*mock, ResizeSegments(_, _, 0, _))
      .WillOnce(DoAll(SetArgPointee<0>(merged), Return(true)));
  ASSERT_TRUE(converter.ResizeConversionSegmentsForExternal(*composer_, {9}));
  EXPECT_TRUE(converter.GetKanaTypoPromotions(*composer_, {}).empty());
}
#endif

TEST_F(EngineConverterTest, TypoNeverCopiesLearningOrUserFlags) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PrepareStrayConversion(*mock, converter, "でんｈさ");
  using A = converter::Attribute;
  const auto flags = A::RERANKED | A::USER_SEGMENT_HISTORY_REWRITER |
                     A::USER_HISTORY_PREDICTION | A::USER_DICTIONARY;
  Segments clean = GetSegments(converter);
  auto* typed = clean.mutable_conversion_segment(0)->mutable_candidate(0);
  typed->attributes |= flags;
  SetSegments(clean, &converter);
  ASSERT_EQ(converter.ReplaceSentenceTypoFixes(
                {{"でんしゃ", "電車", "t:hs", "補正"}}, "denhsa", nullptr), 1);
  const auto& c = GetSegments(converter).conversion_segment(0).candidate(1);
  EXPECT_EQ(c.attributes & flags, 0);
  EXPECT_EQ(c.attributes & A::NO_LEARNING, A::NO_LEARNING);
  EXPECT_FALSE(c.mozlumi_ai_reading_fix);
}

TEST_F(EngineConverterTest, LeftOnWholeCorrectionKeepsOneLogicalSegment) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  bool promoted = false;
  ASSERT_EQ(converter.ReplaceSentenceTypoFixes(
                {{"たまぼこのいんぼう", "玉鉾の陰謀", "", "補正", true}},
                "", &promoted), 1);
  ASSERT_TRUE(promoted);
  converter.SegmentFocusLeft();
  ASSERT_EQ(GetSegmentIndex(converter), 0);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 1);
  EXPECT_EQ(output.preedit().segment(0).value(), "玉鉾の陰謀");
  size_t consumed = 0;
  converter.CommitFirstSegment(*composer_, Context::default_instance(), &consumed);
  EXPECT_EQ(GetResult(converter).value(), "玉鉾の陰謀");
}

TEST_F(EngineConverterTest, SpaceRestoresTrailingLetterWithSameHead) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter, true);
  bool promoted = false;
  ASSERT_EQ(converter.ReplaceSentenceTypoFixes(
                {{"でんしゃ", "電車", "", "補正", true}}, "denshak", &promoted), 1);
  ASSERT_TRUE(promoted);
  converter.CandidateNext(*composer_);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 2);
  EXPECT_EQ(output.preedit().segment(0).value() +
                output.preedit().segment(1).value(), "電車ｋ");
}

TEST_F(EngineConverterTest, RestoreSkipsSameSurfaceSpansAndCorrections) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter, true);
  Segments copy = GetSegments(converter);
  auto* first = copy.mutable_conversion_segment(0);
  auto c = first->candidate(0);
  c.attributes |= converter::Attribute::TYPING_CORRECTION;
  *first->insert_candidate(0) = c;
  c.attributes = 0;
  c.converted_segment_count = 2;
  *first->insert_candidate(0) = c;
  SetSegments(copy, &converter);
  ASSERT_TRUE(RestoreOriginal(converter));
  const auto& restored = GetSegments(converter).conversion_segment(0).candidate(0);
  EXPECT_EQ(restored.effective_converted_segment_count(), 1);
  EXPECT_FALSE(restored.attributes & converter::Attribute::TYPING_CORRECTION);
}

TEST_F(EngineConverterTest, LatePromotionAfterReturningToFirstSegment) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  converter.SegmentFocusRight();
  converter.CandidateNext(*composer_);
  converter.SegmentFocusLeft();
  EXPECT_EQ(converter.ReplaceSentenceTypoFixes(
                {{"たまぼこのいんぼう", "玉鉾の陰謀", "", "補正", true}},
                "", nullptr), -1);
}

TEST_F(EngineConverterTest, LateAiCannotReplaceAfterSegmentNavigation) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  converter.SegmentFocusRight();
  converter.SegmentFocusLeft();
  EXPECT_EQ(converter.InsertExternalSegmentCandidates(
                {{0, "かまぼこの", "蒲鉾の"}}, "AI", 0), 0);
}

TEST_F(EngineConverterTest, LateAiCannotReplaceAfterScriptSwitch) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  converter.SwitchKanaType(*composer_);
  EXPECT_EQ(converter.InsertExternalSegmentCandidates(
                {{0, "かまぼこの", "蒲鉾の"}}, "AI", 0), 0);
}

TEST_F(EngineConverterTest, MouseSelectionIsStickyUntilNewConversion) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  converter.CandidateMoveToId(1, *composer_);
  converter.CandidateMoveToId(0, *composer_);
  EXPECT_FALSE(converter.InsertAiReadingCorrection("たまご", "卵"));
}

TEST_F(EngineConverterTest, WholeCorrectionCannotDuplicateOriginal) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  bool promoted = false;
  converter.ReplaceSentenceTypoFixes(
      {{"かまぼこのいんぼう", "かまぼこの陰謀", "", "補正", true}},
      "", &promoted);
  EXPECT_FALSE(promoted);
}

TEST_F(EngineConverterTest, ReadingCorrectionComparesEntireSurface) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  AiReadingPromotion fix{"たまぼこのいんぼう", "かまぼこの陰謀",
                         "かまぼこの陰謀", "kamabokonoinbou",
                         {"かまぼこの", "いんぼう"}};
  ASSERT_TRUE(converter.InsertAiReadingCorrection(fix.key, fix.value));
  EXPECT_FALSE(converter.PromoteAiReadingCorrection(fix));
}

TEST_F(EngineConverterTest, ResizeWholeCorrectionUsesTypedLength) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  bool promoted = false;
  converter.ReplaceSentenceTypoFixes(
      {{"たまぼこのいんぼうだ", "玉鉾の陰謀だ", "", "補正", true}},
      "", &promoted);
  ASSERT_TRUE(promoted);
  EXPECT_CALL(*mock, ResizeSegment(_, _, 0, 3)).WillOnce(Return(true));
  converter.SegmentWidthShrink(*composer_);
  ExpectNoSavedCorrection(converter);
}

TEST_F(EngineConverterTest, PartialCommitDropsSavedCorrections) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  Segments rest;
  AddSegmentWithSingleCandidate(&rest, "いんぼう", "陰謀");
  FillT13Ns(&rest, composer_.get());
  EXPECT_CALL(*mock, CommitSegments(_, _))
      .WillOnce(DoAll(SetArgPointee<0>(rest), Return(true)));
  size_t consumed = 0;
  converter.CommitFirstSegment(*composer_, Context::default_instance(), &consumed);
  ExpectNoSavedCorrection(converter);
}

TEST_F(EngineConverterTest, AlreadyPromotedReadingCannotBeInsertedAgain) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PrepareStrayConversion(*mock, converter, "でんｈさ");
  AiReadingPromotion fix{"でんしゃ", "電車", "でんｈさ", "denhsa",
                         {composer_->GetQueryForConversion()}};
  ASSERT_TRUE(converter.InsertAiReadingCorrection(fix.key, fix.value));
  ASSERT_TRUE(converter.PromoteAiReadingCorrection(fix));
  EXPECT_FALSE(converter.InsertAiReadingCorrection("でんさ", "電差"));
  Segments copy = GetSegments(converter);
  auto* seg = copy.mutable_conversion_segment(0);
  while (seg->candidates_size() > 1) seg->erase_candidate(1);
  SetSegments(copy, &converter);
  EXPECT_EQ(converter.ReplaceSentenceTypoFixes({}, "denhsa", nullptr), -1);
}

TEST_F(EngineConverterTest, OneEditPrecedesAlternateReverseSpelling) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  // "wa" leaves x pending. The reverse index cannot start at this rule,
  // so the best path it can find on its own is more than one edit.
  table_ = std::make_shared<composer::Table>();
  ASSERT_NE(table_->AddRule("wa", "", "x"), nullptr);
  ASSERT_NE(table_->AddRule("xi", "け", ""), nullptr);
  ASSERT_NE(table_->AddRule("xo", "こ", ""), nullptr);
  ASSERT_NE(table_->AddRule("wzz", "け", ""), nullptr);
  composer_ = std::make_unique<composer::Composer>(table_, *request_, *config_);
  composer_->InsertCharacter("wao");
  ASSERT_EQ(composer_->GetQueryForConversion(), "こ");
  ASSERT_TRUE(ReplayWithoutClock("け"));
  EXPECT_EQ(EngineConverter::ReadingKeyDistance(*composer_, "け"), 1);
}

TEST_F(EngineConverterTest, OneEditSurvivesReverseSearchStepLimit) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  // Indexing 400 spellings at 90 offsets exceeds the reverse search limit.
  // The one-edit spelling "qo" is not the canonical hint for ねこ.
  table_ = std::make_shared<composer::Table>();
  ASSERT_NE(table_->AddRule("i", "い", ""), nullptr);
  ASSERT_NE(table_->AddRule("qo", "ねこ", ""), nullptr);
  ASSERT_NE(table_->AddRule("qi", "とり", ""), nullptr);
  ASSERT_NE(table_->AddRule("xy", "ぬ", ""), nullptr);
  for (int i = 0; i < 400; ++i) {
    ASSERT_NE(table_->AddRule("a" + std::to_string(i), "い", ""), nullptr);
  }
  composer_ = std::make_unique<composer::Composer>(table_, *request_, *config_);
  composer_->InsertCharacter(std::string(90, 'i') + "qi");
  std::string prefix;
  for (int i = 0; i < 90; ++i) prefix += "い";
  ASSERT_EQ(composer_->GetQueryForConversion(), prefix + "とり");
  ASSERT_TRUE(ReplayWithoutClock(prefix + "ねこ"));
  EXPECT_EQ(EngineConverter::ReadingKeyDistance(*composer_, prefix + "ねこ"), 1);
  // Two edits require the reverse search. Observe its cancellation checks
  // as well as the result so that exhausting a huge table cannot go unnoticed.
  size_t calls = 0;
  EXPECT_EQ(EngineConverter::ReadingKeyDistance(
                *composer_, prefix + "ぬ", [&] {
                  ++calls;
                  return false;
                }), 0);
  EXPECT_LT(calls, 36000);
}

TEST_F(EngineConverterTest, RepeatedKanaWindowIncludesWholeRule) {
  table_ = std::make_shared<composer::Table>();
  ASSERT_NE(table_->AddRule("q", "いい", ""), nullptr);
  ASSERT_NE(table_->AddRule("i", "い", ""), nullptr);
  composer_ = std::make_unique<composer::Composer>(table_, *request_, *config_);
  for (const auto* keys : {"qiiii", "iiqii", "iiiiq"}) {
    SCOPED_TRACE(keys);
    composer_->EditErase();
    composer_->InsertCharacter(keys);
    ASSERT_EQ(composer_->GetQueryForConversion(), "いいいいいい");
    EXPECT_TRUE(ReplayWithoutClock("いいいい"));
  }
}

// A user action invalidates delayed work even after returning to index zero.
TEST_F(EngineConverterTest, HistoryDeletionBlocksLatePromotion) {
  for (const bool suppress : {false, true}) {
    composer_->EditErase();
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    PreparePair(*mock, converter);
    EXPECT_CALL(*mock, DeleteCandidateFromHistory(_, 0, 0)).WillOnce(Return(true));
    ASSERT_TRUE(suppress ? converter.DeleteOrSuppressCandidate(std::nullopt)
                         : converter.DeleteCandidateFromHistory(std::nullopt));
    EXPECT_FALSE(converter.InsertAiReadingCorrection("たまご", "卵"));
  }
}

TEST_F(EngineConverterTest, PageAndShortcutBlockPromotionUntilNextConversion) {
  config_->set_candidate_shortcut_only_after_move(false);
  composer_->InsertCharacter("aiueo");
  for (int move = 0; move < 3; ++move) {
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    converter.set_selection_shortcut(config::Config::SHORTCUT_123456789);
    Segments segments;
    SetAiueo(&segments);
    auto* top = segments.mutable_conversion_segment(0);
    for (int i = 0; i < 12; ++i) {
      auto* c = top->add_candidate();
      c->key = c->content_key = "あいうえお";
      c->value = c->content_value = "候補" + std::to_string(i);
    }
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
    ASSERT_TRUE(converter.Convert(*composer_));
    converter.SetCandidateListVisible(true);
    if (move == 0) {
      converter.CandidateMoveToPageIndex(1);
      converter.CandidateMoveToPageIndex(0);
    } else if (move == 1) {
      converter.CandidateNextPage();
      converter.CandidatePrevPage();
    } else {
      ASSERT_TRUE(converter.CandidateMoveToShortcut('2'));
      ASSERT_TRUE(converter.CandidateMoveToShortcut('1'));
    }
    EXPECT_TRUE(UserEdited(converter));
    EXPECT_FALSE(converter.InsertAiReadingCorrection("あいうえの", "愛上野"));
    converter.Cancel();
    ASSERT_TRUE(converter.Convert(*composer_));
    EXPECT_FALSE(UserEdited(converter));
    ASSERT_TRUE(converter.InsertAiReadingCorrection("あいうえの", "愛上野"));
    AiReadingPromotion fix{"あいうえの", "愛上野", "あいうえお", "aiueo",
                           {"あいうえお"}};
    EXPECT_TRUE(converter.PromoteAiReadingCorrection(fix));
  }
}

TEST_F(EngineConverterTest, F6ToF10BlockLatePromotion) {
  for (const auto type : {transliteration::HIRAGANA,
                          transliteration::FULL_KATAKANA,
                          transliteration::HALF_KATAKANA,
                          transliteration::FULL_ASCII,
                          transliteration::HALF_ASCII}) {
    SCOPED_TRACE(static_cast<int>(type));
    composer_->EditErase();
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    PreparePair(*mock, converter);
    ASSERT_TRUE(converter.ConvertToTransliteration(*composer_, type));
    EXPECT_TRUE(UserEdited(converter));
    EXPECT_FALSE(converter.InsertAiReadingCorrection("たまご", "卵"));
  }
}

TEST_F(EngineConverterTest, StrayKanaFixDropsCopiedSelectionAndAiFlags) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PrepareStrayConversion(*mock, converter, "でんｈさ");
  using A = converter::Attribute;
  constexpr auto inherited = A::RERANKED | A::USER_SEGMENT_HISTORY_REWRITER |
                             A::USER_HISTORY_PREDICTION | A::USER_DICTIONARY;
  Segments seeded = GetSegments(converter);
  auto* source = seeded.mutable_conversion_segment(0)->mutable_candidate(0);
  source->attributes |= inherited;
  source->mozlumi_ai_reading_fix = true;
  SetSegments(seeded, &converter);
  ASSERT_TRUE(converter.AddStrayRomajiFixes(*composer_, commands::Context()));
  const auto& top = GetSegments(converter).conversion_segment(0);
  const auto& candidate = top.candidate(0);
  EXPECT_TRUE(candidate.attributes & A::TYPING_CORRECTION);
  EXPECT_EQ(candidate.attributes & A::NO_LEARNING, A::NO_LEARNING);
  EXPECT_EQ(candidate.attributes & inherited, 0);
  EXPECT_FALSE(candidate.mozlumi_ai_reading_fix);
}

TEST_F(EngineConverterTest, KanaOffersShareOneSearchDeadline) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PreparePair(*mock, converter);
  ASSERT_EQ(converter.ReplaceSentenceTypoFixes(
      {{"たまぼこのいんぼう", "玉鉾の陰謀", "", "補正", false},
       {"かまぼこのいんぽう", "蒲鉾の隠法", "", "補正", false}}, ""), 2);
  ASSERT_EQ(converter.GetKanaTypoPromotions(*composer_, {}).size(), 2);
  int calls = 0;
  const auto expired = [&] {
    if (++calls == 2) std::this_thread::sleep_for(std::chrono::milliseconds(30));
    return false;
  };
  // Time spent inside the first replay exhausts the whole offer list.
  EXPECT_TRUE(converter.GetKanaTypoPromotions(*composer_, expired).empty());
}

TEST_F(EngineConverterTest, ReadingEditsAtChunkBoundaries) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  const auto check = [&](const std::string& typed, const std::string& fixed) {
    SCOPED_TRACE(typed);
    composer_->EditErase();
    composer_->InsertCharacter(fixed);
    const auto target = composer_->GetQueryForConversion();
    composer_->EditErase();
    composer_->InsertCharacter(typed);
    ASSERT_NE(composer_->GetQueryForConversion(), target);
    EXPECT_TRUE(EngineConverter::IsOneKeyReadingFix(*composer_, target));
    EXPECT_EQ(EngineConverter::ReadingKeyDistance(*composer_, target), 1);
  };
  for (const char* raw : {"samago", "tanago", "tamagu",  // replace
                          "amago", "taago", "tamag",    // missing
                          "xtamago", "tamxago", "tamagox",  // extra
                          "atmago", "taamgo", "tamaog"}) {  // transpose
    check(raw, "tamago");
  }
  check("gako", "gakko");
  check("kippu", "kipu");
  check("sina", "sinna");
  check("kano", "kanno");
  check("kann", "kani");
  check("syuko", "syoko");
  check("takayu", "takyu");
  check("kyuuto", "kyuuton");
  check("sinyo", "sinnyo");
  check("sinn", "siQnn");
  check("shika", "s-hika");  // The long vowel mark becomes a minus.
  check("channo", "ch-anno");
  check("sinnkansenn", "sinngansenn");
  check("akashi,ka", "akashi,ga");
  check("kaze", "kaze7");
  check("kaze", "kaze!");
  check("kyou", "kyou.");

  // A voiced half-width kana is two code points before width folding.
  composer_->SetInputMode(transliteration::HALF_KATAKANA);
  check("kakigakukeko", "kakigakukero");
  EXPECT_EQ(composer_->GetConversionBoundaries().back().reading, 6);
}

TEST_F(EngineConverterTest, FixedReadingLeavesPendingKeysForNextChunk) {
  composer_->InsertCharacter("kan");
  size_t fixed = 0;
  EXPECT_EQ(composer_->GetFixedConversionPrefix(&fixed), "か");
  EXPECT_EQ(fixed, 2);
  composer_->InsertCharacter("a");
  EXPECT_EQ(composer_->GetFixedConversionPrefix(&fixed), "かな");
  EXPECT_EQ(fixed, 4);
  // A later key cannot repair an earlier, fixed difference.
  composer_->EditErase();
  composer_->InsertCharacter("kakikukeko");
  EXPECT_FALSE(ReplayWithoutClock("さきくけそ"));
}

TEST_F(EngineConverterTest, ReadingEditsReachLongNoncanonicalTail) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  for (const size_t length : {24, 190}) {
    std::string stem = "shia";  // The default reverse spelling starts with si.
    for (size_t i = 6; i < length; i += 2) stem += "ka";
    composer_->EditErase();
    composer_->InsertCharacter(stem + "ri");
    const auto target = composer_->GetQueryForConversion();
    composer_->EditErase();
    composer_->InsertCharacter(stem + "ru");
    ASSERT_EQ(composer_->GetRawString().size(), length);
    EXPECT_TRUE(EngineConverter::IsOneKeyReadingFix(*composer_, target));
    EXPECT_EQ(EngineConverter::ReadingKeyDistance(*composer_, target), 1);
  }
}

TEST_F(EngineConverterTest, DistantEditsSkipReplayButStillSearch) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  composer_->InsertCharacter("kakakakakakakakakakaka");
  const std::string target = "きかかかかかかかかかき";
  int checks = 0;
  EXPECT_FALSE(EngineConverter::IsOneKeyReadingFix(
      *composer_, target, [&] { return ++checks > 10; }));
  EXPECT_LT(checks, 10);
  EXPECT_EQ(EngineConverter::ReadingKeyDistance(*composer_, target), 2);
}

TEST_F(EngineConverterTest, LongCustomRulesCannotBeSplitAtVowels) {
  table_ = std::make_shared<composer::Table>();
  table_->AddRule("a", "あ", "");
  table_->AddRule("kaaaaaaaaa", "け", "");
  table_->AddRule("kiaaaaaaaaa", "き", "");
  composer_ = std::make_unique<composer::Composer>(table_, *request_, *config_);
  composer_->InsertCharacter("aaaaaaaaa");
  EXPECT_TRUE(ReplayWithoutClock("け"));
}

TEST_F(EngineConverterTest, ReadingWindowMatchesExhaustiveReplay) {
#ifndef NDEBUG
  ScopedReadingClockForTest reading_clock;
#endif
  // Reference: enumerate every legal single edit without using kana offsets.
  // Reuse each exhaustive result set for multiple independent target readings.
  std::mt19937 random(137);
  const std::vector<std::string> pieces = {
      "ka", "si", "shi", "su", "ttu", "n", "nn", "no", "kya",
      "mi", "na", "i", "o", "sya", "cha", "xyu", "ri", "kka"};
  auto word = [&]() {
    std::string raw;
    const int count = 2 + random() % 4;
    for (int i = 0; i < count; ++i) raw += pieces[random() % pieces.size()];
    return raw;
  };
  const auto normalize = [](const std::string& s) {
    return japanese::KatakanaToHiragana(japanese::HalfWidthToFullWidth(s));
  };
  constexpr int kRandomCases = 32;
  constexpr transliteration::TransliterationType modes[] = {
      transliteration::HALF_ASCII, transliteration::FULL_ASCII,
      transliteration::FULL_KATAKANA, transliteration::HALF_KATAKANA};
  const std::vector<std::string> extra = {"abc", "abc", "ika", "ika",
                                          "qiiii", "wao"};
  for (size_t round = 0; round < kRandomCases + extra.size(); ++round) {
    const std::string raw = round < kRandomCases ? word()
                                                : extra[round - kRandomCases];
    composer_->EditErase();
    if (round >= kRandomCases && round < kRandomCases + std::size(modes)) {
      composer_->SetInputMode(modes[round - kRandomCases]);
    } else if (raw == "qiiii" || raw == "wao") {
      table_ = std::make_shared<composer::Table>();
      table_->AddRule("q", "いい", "");
      table_->AddRule("i", "い", "");
      table_->AddRule("wa", "", "x");
      table_->AddRule("xi", "け", "");
      table_->AddRule("xo", "こ", "");
      composer_ = std::make_unique<composer::Composer>(table_, *request_, *config_);
    }
    composer_->InsertCharacter(raw);
    ASSERT_EQ(composer_->GetRawString(), raw);
    const auto typed = normalize(composer_->GetQueryForConversion());
    composer::Composer trial = *composer_;
    auto replay = [&](std::string keys) {
      trial.EditErase();
      trial.SetInputMode(composer_->GetInputMode());
      trial.InsertCharacter(std::move(keys));
      return normalize(trial.GetQueryForConversion());
    };
    std::set<std::string> reachable;
    for (size_t i = 0; i <= raw.size(); ++i) {
      if (i < raw.size()) reachable.insert(replay(std::string(raw).erase(i, 1)));
      if (i + 1 < raw.size()) {
        std::string swapped = raw;
        std::swap(swapped[i], swapped[i + 1]);
        reachable.insert(replay(swapped));
      }
      for (char c = ' '; c <= '~'; ++c) {
        reachable.insert(replay(std::string(raw).insert(i, 1, c)));
        if (i < raw.size()) {
          reachable.insert(replay(std::string(raw).replace(i, 1, 1, c)));
        }
      }
    }
    reachable.erase(typed);
    reachable.erase("");
    ASSERT_FALSE(reachable.empty());
    if (round >= kRandomCases) {
      for (const auto& target : {replay(raw.substr(1)), replay(raw + "i"),
                                 replay(raw.substr(0, raw.size() - 1) + "i"),
                                 replay("iiii"), replay("kaikaikaikai")}) {
        const bool found = reachable.contains(target);
        EXPECT_EQ(ReplayWithoutClock(target), found) << round << " " << target;
        EXPECT_EQ(EngineConverter::ReadingKeyDistance(*composer_, target) == 1,
                  found) << round << " " << target;
      }
      continue;
    }
    for (int i = 0; i < 32; ++i) {
      const auto target = i % 4 == 0
          ? replay(word())
          : *std::next(reachable.begin(), random() % reachable.size());
      EXPECT_EQ(ReplayWithoutClock(target), reachable.contains(target))
          << round << " " << raw << " " << target;
    }
  }
}

TEST_F(EngineConverterTest, ReadingSearchBoundsReplayWork) {
  composer_->InsertCharacter(std::string(96, 'a'));
  int checks = 0;
  EXPECT_FALSE(EngineConverter::IsOneKeyReadingFix(
      *composer_, "し", [&] { return ++checks >= 6000; }));
  EXPECT_LT(checks, 6000);
}

TEST_F(EngineConverterTest, ReadingSearchBoundsElapsedTime) {
  composer_->InsertCharacter("tanago");
  bool delayed = false;
  const auto expired = [&] {
    if (!delayed) {
      delayed = true;
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    return false;
  };
  EXPECT_EQ(EngineConverter::ReadingKeyDistance(*composer_, "たまご", expired), 0);
  delayed = false;
  EXPECT_FALSE(EngineConverter::IsOneKeyReadingFix(*composer_, "たまご", expired));
}

TEST_F(EngineConverterTest, LaterFixesCopyOnlyTheOriginalCandidate) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PrepareStrayConversion(*mock, converter, "でんｈさ");
  AiReadingPromotion fix{"でんしゃ", "電車", "でんｈさ", "denhsa",
                         {composer_->GetQueryForConversion()}};
  ASSERT_TRUE(converter.InsertAiReadingCorrection(fix.key, fix.value));
  // Force the engine transition independently of the session's Latin gate.
  ASSERT_TRUE(converter.PromoteAiReadingCorrection(fix));
  bool promoted = false;
  EXPECT_EQ(converter.ReplaceSentenceTypoFixes(
                {{"でんさ", "電差", "d:h", "補正", true},
                 {"でんしゃ", "電車", "t:hs", "AI補正"}},
                "denhsa", &promoted), 1);
  EXPECT_FALSE(promoted);
  const auto& top = GetSegments(converter).conversion_segment(0);
  ASSERT_GE(top.candidates_size(), 3);
  EXPECT_EQ(top.candidate(0).value, "電車");
  EXPECT_TRUE(top.candidate(0).mozlumi_ai_reading_fix);
  EXPECT_TRUE(top.candidate(0).attributes & converter::Attribute::NO_LEARNING);
  EXPECT_EQ(top.candidate(1).value, fix.typed_value);
  EXPECT_EQ(top.candidate(2).value, "電差");
  EXPECT_FALSE(top.candidate(2).mozlumi_ai_reading_fix);
  EXPECT_TRUE(top.candidate(2).attributes & converter::Attribute::NO_LEARNING);
}

TEST_F(EngineConverterTest, ReadingScoreAfterUserNavigationIsIgnored) {
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  PrepareStrayConversion(*mock, converter, "でんｈさ");
  AiReadingPromotion fix{"でんしゃ", "電車", "でんｈさ", "denhsa",
                         {composer_->GetQueryForConversion()}};
  ASSERT_TRUE(converter.InsertAiReadingCorrection(fix.key, fix.value));
  converter.CandidateNext(*composer_);
  EXPECT_FALSE(converter.PromoteAiReadingCorrection(fix));
  converter.CandidatePrev();
  EXPECT_FALSE(converter.PromoteAiReadingCorrection(fix));
  EXPECT_EQ(GetSegments(converter).conversion_segment(0).candidate(0).value,
            fix.typed_value);
}

TEST_F(EngineConverterTest, WholeReadingFixKeepsTheFirstAndSkipsLearning) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacterPreedit("かまぼこのいんぼう");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  for (int i = 0; i < 2; ++i) {
    ASSERT_TRUE(converter.InsertAiReadingCorrection("たまごのいんぼう",
                                                    "卵の陰謀"));
  }
  const Segment& top = GetSegments(converter).conversion_segment(0);
  ASSERT_EQ(top.candidates_size(), 3);
  EXPECT_EQ(top.candidate(0).value, "かまぼこの");
  const auto& fix = top.candidate(1);
  EXPECT_EQ(fix.value, "卵の陰謀");
  EXPECT_EQ(fix.key, "たまごのいんぼう");
  EXPECT_EQ(fix.description, "AI補正");
  EXPECT_EQ(fix.effective_converted_segment_count(), 2);
  EXPECT_TRUE(fix.attributes & converter::Attribute::NO_HISTORY_LEARNING);
  EXPECT_TRUE(fix.attributes & converter::Attribute::NO_SUGGEST_LEARNING);
  EXPECT_TRUE(fix.attributes & converter::Attribute::TYPING_CORRECTION);
  converter.CandidateNext(*composer_);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 1);
  EXPECT_EQ(output.preedit().segment(0).value(), "卵の陰謀");
  EXPECT_FALSE(converter.InsertAiReadingCorrection("たまご", "卵"));
}

TEST_F(EngineConverterTest, InsertExternalSegmentCandidates) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    composer_->InsertCharacterPreedit("かまぼこのいんぼう");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  ASSERT_TRUE(converter.Convert(*composer_));

  const std::vector<ExternalSegmentCandidate> candidates = {
      {0, "かまぼこの", "蒲鉾の"},  // New candidate.
      {1, "いんぼう", "印房"},      // Already the second candidate.
      {1, "いんぼ", "印"},          // Key mismatch: ignored.
      {5, "いんぼう", "陰謀"},      // Out of range: ignored.
  };
  EXPECT_EQ(converter.InsertExternalSegmentCandidates(candidates, "AI", 1),
            2u);

  // The visible conversion is unchanged.
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    ASSERT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "かまぼこの");
    EXPECT_EQ(output.preedit().segment(1).value(), "陰謀");
  }

  // The AI candidate is the second candidate of the focused segment.
  converter.CandidateNext(*composer_);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_EQ(output.preedit().segment(0).value(), "蒲鉾の");
    ASSERT_TRUE(output.has_candidate_window());
    ASSERT_GE(output.candidate_window().candidate_size(), 3);
    EXPECT_EQ(output.candidate_window().candidate(1).value(), "蒲鉾の");
    EXPECT_EQ(output.candidate_window().candidate(1).annotation().description(),
              "AI");
    EXPECT_EQ(output.candidate_window().candidate(2).value(), "カマボコの");
  }
}

TEST_F(EngineConverterTest, InsertExternalSegmentCandidatesLabelsAgreement) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    composer_->InsertCharacterPreedit("かまぼこのいんぼう");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  ASSERT_TRUE(converter.Convert(*composer_));

  // Same answer as the top candidate: no new candidate, only a label.
  const std::vector<ExternalSegmentCandidate> candidates = {
      {0, "かまぼこの", "かまぼこの"}};
  EXPECT_EQ(converter.InsertExternalSegmentCandidates(candidates, "AI", 1),
            1u);
  // Labeling twice does not duplicate the label.
  EXPECT_EQ(converter.InsertExternalSegmentCandidates(candidates, "AI", 1),
            1u);

  converter.CandidateNext(*composer_);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment(0).value(), "カマボコの");
  ASSERT_TRUE(output.has_candidate_window());
  EXPECT_EQ(output.candidate_window().candidate(0).value(), "かまぼこの");
  EXPECT_EQ(output.candidate_window().candidate(0).annotation().description(),
            "AI");
  EXPECT_EQ(output.candidate_window().candidate(1).value(), "カマボコの");
}

// Mozlumi (Build 98): an AI word over two segments ("かまぼこの｜いんぼう").
TEST_F(EngineConverterTest, ResizeConversionSegmentsForExternal) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    composer_->InsertCharacterPreedit("かまぼこのいんぼう");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  ASSERT_TRUE(converter.Convert(*composer_));

  // Not fewer segments, or not the whole reading: the converter is not asked.
  static constexpr std::array<const uint8_t, 2> same_array = {5, 4};
  EXPECT_FALSE(
      converter.ResizeConversionSegmentsForExternal(*composer_, same_array));
  static constexpr std::array<const uint8_t, 1> short_array = {8};
  EXPECT_FALSE(
      converter.ResizeConversionSegmentsForExternal(*composer_, short_array));

  Segments merged;
  {
    Segment* segment = merged.add_segment();
    segment->set_key("かまぼこのいんぼう");
    for (const char* value : {"かまぼこの陰謀", "蒲鉾の陰謀"}) {
      converter::Candidate* candidate = segment->add_candidate();
      candidate->key = "かまぼこのいんぼう";
      candidate->content_key = candidate->key;
      candidate->value = value;
      candidate->content_value = candidate->value;
    }
    FillT13Ns(&merged, composer_.get());
  }
  static constexpr std::array<const uint8_t, 1> whole_array = {9};
  static constexpr absl::Span<const uint8_t> whole = whole_array;
  EXPECT_CALL(*mock_converter, ResizeSegments(_, _, 0, whole))
      .WillOnce(DoAll(SetArgPointee<0>(merged), Return(true)));
  ASSERT_TRUE(converter.ResizeConversionSegmentsForExternal(*composer_, whole));
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    ASSERT_EQ(output.preedit().segment_size(), 1);
    EXPECT_EQ(output.preedit().segment(0).value(), "かまぼこの陰謀");
  }

  // The AI word goes first in the one segment.
  const std::vector<ExternalSegmentCandidate> ai = {
      {0, "かまぼこのいんぼう", "蒲鉾の陰謀"}};
  EXPECT_EQ(converter.InsertExternalSegmentCandidates(ai, "AI", 0), 1u);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    ASSERT_EQ(output.preedit().segment_size(), 1);
    EXPECT_EQ(output.preedit().segment(0).value(), "蒲鉾の陰謀");
  }
}

// Mozlumi (Build 98): once the user has moved a candidate, the segments stay.
TEST_F(EngineConverterTest, ResizeConversionSegmentsForExternalAfterMove) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    composer_->InsertCharacterPreedit("かまぼこのいんぼう");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.CandidateNext(*composer_);

  static constexpr std::array<const uint8_t, 1> whole_array = {9};
  EXPECT_CALL(*mock_converter, ResizeSegments(_, _, _, _)).Times(0);
  EXPECT_FALSE(
      converter.ResizeConversionSegmentsForExternal(*composer_, whole_array));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment_size(), 2);
}

TEST_F(EngineConverterTest, InsertExternalSegmentCandidatesAtTop) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    composer_->InsertCharacterPreedit("かまぼこのいんぼう");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  ASSERT_TRUE(converter.Convert(*composer_));

  const std::vector<ExternalSegmentCandidate> candidates = {
      {0, "かまぼこの", "蒲鉾の"},  // New candidate.
      {1, "いんぼう", "印房"},      // Moved from the second position.
  };
  EXPECT_EQ(converter.InsertExternalSegmentCandidates(candidates, "AI", 0),
            2u);

  // The AI candidates are now visible in both segments.
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 2);
  EXPECT_EQ(output.preedit().segment(0).value(), "蒲鉾の");
  EXPECT_EQ(output.preedit().segment(1).value(), "印房");

  // The original top candidate is next.
  converter.CandidateNext(*composer_);
  output.Clear();
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment(0).value(), "かまぼこの");
}

// Mozlumi (Build 76): a new AI value inserted at rank zero is not marked as
// the user's choice, so Enter alone does not teach it.
TEST_F(EngineConverterTest, MozlumiLearningNewExternalTopIsNotReranked) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacterPreedit("かまぼこのいんぼう");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));

  const std::vector<ExternalSegmentCandidate> candidates = {
      {0, "かまぼこの", "蒲鉾の"}};
  ASSERT_EQ(converter.InsertExternalSegmentCandidates(candidates, "AI", 0), 1u);

  const Segment& segment = GetSegments(converter).conversion_segment(0);
  EXPECT_EQ(segment.candidates_size(), 3);
  EXPECT_EQ(segment.candidate(0).value, "蒲鉾の");
  EXPECT_FALSE(segment.candidate(0).attributes &
               converter::Attribute::RERANKED);
}

// Moving an existing AI match to rank zero does not add the learning flag.
TEST_F(EngineConverterTest, MozlumiLearningExistingExternalTopIsNotReranked) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacterPreedit("かまぼこのいんぼう");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  ASSERT_EQ(GetSegments(converter).conversion_segment(1).candidate(1).value,
            "印房");

  const std::vector<ExternalSegmentCandidate> candidates = {
      {1, "いんぼう", "印房"}};
  ASSERT_EQ(converter.InsertExternalSegmentCandidates(candidates, "AI", 0), 1u);

  const Segment& segment = GetSegments(converter).conversion_segment(1);
  EXPECT_EQ(segment.candidates_size(), 2);
  EXPECT_EQ(segment.candidate(0).value, "印房");
  EXPECT_FALSE(segment.candidate(0).attributes & converter::Attribute::RERANKED);
}

TEST_F(EngineConverterTest, InsertExternalSegmentCandidatesKeepsFocus) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    composer_->InsertCharacterPreedit("かまぼこのいんぼう");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.CandidateNext(*composer_);  // Select "カマボコの".

  const std::vector<ExternalSegmentCandidate> candidates = {
      {0, "かまぼこの", "蒲鉾の"}};
  EXPECT_EQ(converter.InsertExternalSegmentCandidates(candidates, "AI", 1),
            1u);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment(0).value(), "カマボコの");
}

TEST_F(EngineConverterTest, AiProtectionOnlyMatchesTheLearnedTopValue) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacterPreedit("かまぼこのいんぼう");
  FillT13Ns(&segments, composer_.get());
  segments.mutable_segment(0)->set_learned_top_for_ai("かまぼこの");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  const std::vector<ExternalSegmentCandidate> ai = {
      {0, "かまぼこの", "蒲鉾の"}};
  EXPECT_EQ(converter.CountUserChosenTopSegments(ai), 1u);
  // A copied candidate with another spelling must not inherit protection.
  ASSERT_EQ(converter.InsertExternalSegmentCandidates(ai, "AI", 0), 1u);
  EXPECT_EQ(converter.CountUserChosenTopSegments(ai), 0u);
}

TEST_F(EngineConverterTest, CountUserChosenTopSegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    // "かまぼこの" was moved up by the user's learning, and "陰謀" is a user
    // dictionary word.
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::USER_SEGMENT_HISTORY_REWRITER;
    segments.mutable_segment(1)->mutable_candidate(0)->attributes |=
        converter::Attribute::USER_DICTIONARY;
    composer_->InsertCharacterPreedit("かまぼこのいんぼう");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  ASSERT_TRUE(converter.Convert(*composer_));

  const std::vector<ExternalSegmentCandidate> learned = {
      {0, "かまぼこの", "蒲鉾の"}};
  const std::vector<ExternalSegmentCandidate> user_dictionary = {
      {1, "いんぼう", "印房"}};
  const std::vector<ExternalSegmentCandidate> both = {
      {0, "かまぼこの", "蒲鉾の"}, {1, "いんぼう", "印房"}};
  const std::vector<ExternalSegmentCandidate> ignored = {
      {0, "かまぼこ", "蒲鉾"},   // Key mismatch.
      {5, "いんぼう", "印房"}};  // Out of range.
  EXPECT_EQ(converter.CountUserChosenTopSegments(learned), 1u);
  EXPECT_EQ(converter.CountUserChosenTopSegments(user_dictionary), 1u);
  EXPECT_EQ(converter.CountUserChosenTopSegments(both), 2u);
  EXPECT_EQ(converter.CountUserChosenTopSegments(ignored), 0u);

  // With the AI candidates on top, nothing is the user's own: the new AI
  // candidate "蒲鉾の" does not take over the marks of the old top candidate.
  EXPECT_EQ(converter.InsertExternalSegmentCandidates(both, "AI", 0), 2u);
  EXPECT_EQ(converter.CountUserChosenTopSegments(both), 0u);
}

// Mozlumi (Build 80): a もしかして (reading correction) candidate on top is kept
// from the AI like the user's own word, and an AI candidate copied from it does
// not take over its mark, "→ " or the misreading badge.
TEST_F(EngineConverterTest, CountUserChosenTopSegmentsKeepsMoshikashite) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    converter::Candidate* top =
        segments.mutable_segment(0)->mutable_candidate(0);
    top->attributes |= converter::Attribute::SPELLING_CORRECTION;
    top->prefix = "→ ";
    top->mozlumi_misreading_correction = "かまぼこの";
    composer_->InsertCharacterPreedit("かまぼこのいんぼう");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  ASSERT_TRUE(converter.Convert(*composer_));

  const std::vector<ExternalSegmentCandidate> ai = {
      {0, "かまぼこの", "蒲鉾の"}};
  EXPECT_EQ(converter.CountUserChosenTopSegments(ai), 1u);

  ASSERT_EQ(converter.InsertExternalSegmentCandidates(ai, "AI", 0), 1u);
  const converter::Candidate& inserted =
      GetSegments(converter).conversion_segment(0).candidate(0);
  EXPECT_EQ(inserted.value, "蒲鉾の");
  EXPECT_TRUE(inserted.prefix.empty());
  EXPECT_FALSE(inserted.attributes &
               converter::Attribute::SPELLING_CORRECTION);
  EXPECT_TRUE(inserted.mozlumi_misreading_correction.empty());
  EXPECT_EQ(converter.CountUserChosenTopSegments(ai), 0u);
}

TEST_F(EngineConverterTest, MultiSegmentsConversion) {
  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";

  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    composer_->InsertCharacterPreedit(kKamabokono + kInbou);
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices = {0, 0};
  {
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    ASSERT_EQ(conversion.segment_size(), 2);
    EXPECT_EQ(conversion.segment(0).annotation(),
              commands::Preedit::Segment::HIGHLIGHT);
    EXPECT_EQ(conversion.segment(0).key(), kKamabokono);
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);

    EXPECT_EQ(conversion.segment(1).annotation(),
              commands::Preedit::Segment::UNDERLINE);
    EXPECT_EQ(conversion.segment(1).key(), kInbou);
    EXPECT_EQ(conversion.segment(1).value(), "陰謀");
  }

  // Test for candidates [CandidateNext]
  EXPECT_FALSE(IsCandidateListVisible(converter));
  converter.CandidateNext(*composer_);
  expected_indices[0] += 1;
  {
    EXPECT_TRUE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  // Test for candidates [CandidatePrev]
  converter.CandidatePrev();
  expected_indices[0] -= 1;
  {
    EXPECT_TRUE(IsCandidateListVisible(converter));
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 0);
    EXPECT_EQ(candidate_window.candidate(0).value(), kKamabokono);
    EXPECT_EQ(candidate_window.candidate(1).value(), "カマボコの");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusRight]
  converter.SegmentFocusRight();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 1);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "陰謀");
    EXPECT_EQ(candidate_window.candidate(1).value(), "印房");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusLeft]
  converter.SegmentFocusLeft();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 0);
    EXPECT_EQ(candidate_window.candidate(0).value(), kKamabokono);
    EXPECT_EQ(candidate_window.candidate(1).value(), "カマボコの");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusLeft] at the head of segments.
  // http://b/2990134
  // Focus changing at the tail of segments to right,
  // and at the head of segments to left, should work.
  converter.SegmentFocusLeft();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 1);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "陰謀");
    EXPECT_EQ(candidate_window.candidate(1).value(), "印房");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusRight] at the tail of segments.
  // http://b/2990134
  // Focus changing at the tail of segments to right,
  // and at the head of segments to left, should work.
  converter.SegmentFocusRight();
  {
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 0);
    EXPECT_EQ(candidate_window.candidate(0).value(), kKamabokono);
    EXPECT_EQ(candidate_window.candidate(1).value(), "カマボコの");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for candidate motion. [CandidateNext]
  converter.SegmentFocusRight();  // Focus to the last segment.
  EXPECT_EQ(GetSegmentIndex(converter), 1);
  converter.CandidateNext(*composer_);
  expected_indices[1] += 1;
  {
    EXPECT_TRUE(IsCandidateListVisible(converter));
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 1);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "陰謀");
    EXPECT_EQ(candidate_window.candidate(1).value(), "印房");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);
    EXPECT_EQ(conversion.segment(1).value(), "印房");
  }

  // Test for segment motion again [SegmentFocusLeftEdge] [SegmentFocusLast]
  // The positions of "陰謀" and "印房" should be swapped.
  {
    Segments fixed_segments;
    SetKamaboko(&fixed_segments);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    ASSERT_EQ(fixed_segments.segment(1).candidate(0).value, "陰謀");
    ASSERT_EQ(fixed_segments.segment(1).candidate(1).value, "印房");
    // swap the values.
    fixed_segments.mutable_segment(1)->mutable_candidate(0)->value.swap(
        fixed_segments.mutable_segment(1)->mutable_candidate(1)->value);
    ASSERT_EQ(fixed_segments.segment(1).candidate(0).value, "印房");
    ASSERT_EQ(fixed_segments.segment(1).candidate(1).value, "陰謀");
    EXPECT_CALL(*mock_converter, CommitSegmentValue(_, _, _))
        .WillRepeatedly(DoAll(SetArgPointee<0>(fixed_segments), Return(true)));
  }
  converter.SegmentFocusLeftEdge();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SegmentFocusLast();
    EXPECT_EQ(GetSegmentIndex(converter), 1);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "印房");

    EXPECT_EQ(candidate_window.candidate(1).value(), "陰謀");

    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);
    EXPECT_EQ(conversion.segment(1).value(), "印房");
  }

  converter.Commit(*composer_, Context::default_instance());
  expected_indices.clear();
  {
    composer_->Reset();
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "かまぼこの印房");
    EXPECT_EQ(result.key(), "かまぼこのいんぼう");
    EXPECT_FALSE(converter.IsActive());
  }
}

TEST_F(EngineConverterTest, Transliterations) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterKeyAndPreedit("h", "く");
  composer_->InsertCharacterKeyAndPreedit("J", "ま");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("くま");
    segment->add_candidate()->value = "クマー";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices;
  expected_indices.push_back(0);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Move to the t13n list.
  converter.CandidateNext(*composer_);
  expected_indices[0] = -1;
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
  EXPECT_TRUE(output.has_preedit());
  EXPECT_TRUE(output.has_candidate_window());

  const commands::CandidateWindow& candidate_window = output.candidate_window();
  EXPECT_EQ(candidate_window.size(), 2);  // one candidate + one t13n sub list.
  EXPECT_EQ(candidate_window.focused_index(), 1);
  EXPECT_EQ(candidate_window.candidate(1).value(), "そのほかの文字種");

  std::vector<std::string> t13ns;
  composer_->GetTransliterations(&t13ns);

  EXPECT_TRUE(candidate_window.has_sub_candidate_window());
  EXPECT_EQ(candidate_window.sub_candidate_window().size(), t13ns.size());
  EXPECT_EQ(candidate_window.sub_candidate_window().candidate_size(), 9);

  for (size_t i = 0;
       i < candidate_window.sub_candidate_window().candidate_size(); ++i) {
    EXPECT_EQ(candidate_window.sub_candidate_window().candidate(i).value(),
              t13ns[i]);
  }
}

TEST_F(EngineConverterTest, T13NWithResegmentation) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    CHECK(segment);
    segment->set_key("かまぼこの");
    candidate = segment->add_candidate();
    CHECK(candidate);
    candidate->value = "かまぼこの";

    segment = segments.add_segment();
    CHECK(segment);
    segment->set_key("いんぼう");
    candidate = segment->add_candidate();
    CHECK(candidate);
    candidate->value = "いんぼう";

    InsertASCIISequence("kamabokonoinbou", composer_.get());
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  std::vector<int> expected_indices = {0, 0};
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Test for segment motion. [SegmentFocusRight]
  converter.SegmentFocusRight();
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  // Shrink segment
  {
    Segments segments;
    Segment* segment;
    converter::Candidate* candidate;

    segments.Clear();
    segment = segments.add_segment();

    segment->set_key("かまぼこの");
    candidate = segment->add_candidate();
    candidate->value = "かまぼこの";
    candidate = segment->add_candidate();
    candidate->value = "カマボコの";

    segment = segments.add_segment();
    segment->set_key("いんぼ");
    candidate = segment->add_candidate();
    candidate->value = "インボ";

    segment = segments.add_segment();
    segment->set_key("う");
    candidate = segment->add_candidate();
    candidate->value = "ウ";

    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, ResizeSegment(_, _, _, _))
        .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  }
  converter.SegmentWidthShrink(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices.push_back(0);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Convert to half katakana. Expected index should be 0.
  converter.ConvertToTransliteration(*composer_,
                                     transliteration::HALF_KATAKANA);
  expected_indices[0] = 0;
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    const commands::Preedit& preedit = output.preedit();
    EXPECT_EQ(preedit.segment_size(), 3);
    EXPECT_EQ(preedit.segment(1).value(), "ｲﾝﾎﾞ");
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, ConvertToHalfWidth) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  std::vector<int> expected_indices;
  composer_->InsertCharacterKeyAndPreedit("a", "あ");
  composer_->InsertCharacterKeyAndPreedit("b", "ｂ");
  composer_->InsertCharacterKeyAndPreedit("c", "ｃ");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("あｂｃ");
    segment->add_candidate()->value = "あべし";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  expected_indices.push_back(0);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｱbc");
  }

  // Composition will be transliterated to "ａｂｃ".
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ａｂｃ");
  }

  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "abc");
  }

  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ABC");
  }
}

TEST_F(EngineConverterTest, ConvertToHalfWidth2) {
  // http://b/2517514
  // ConvertToHalfWidth converts punctuations differently w/ or w/o kana.
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterKeyAndPreedit("q", "ｑ");
  composer_->InsertCharacterKeyAndPreedit(",", "、");
  composer_->InsertCharacterKeyAndPreedit(".", "。");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("ｑ、。");
    segment->add_candidate()->value = "q,.";
    segment->add_candidate()->value = "q､｡";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  std::vector<int> expected_indices;
  expected_indices.push_back(0);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "q､｡");
  }
}

TEST_F(EngineConverterTest, SwitchKanaTypeFromCompositionMode) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterKeyAndPreedit("a", "あ");
  composer_->InsertCharacterKeyAndPreedit("b", "ｂ");
  composer_->InsertCharacterKeyAndPreedit("c", "ｃ");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("あｂｃ");
    segment->add_candidate()->value = "あべし";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  std::vector<int> expected_indices = {0};
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "アｂｃ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｱbc");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "あｂｃ");
  }
}

TEST_F(EngineConverterTest, SwitchKanaTypeFromConversionMode) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->EditErase();
  composer_->InsertCharacterKeyAndPreedit("ka", "か");
  composer_->InsertCharacterKeyAndPreedit("n", "ん");
  composer_->InsertCharacterKeyAndPreedit("ji", "じ");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("かんじ");
    segment->add_candidate()->value = "漢字";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices = {0};
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "漢字");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "かんじ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "カンジ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｶﾝｼﾞ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "かんじ");
  }
}

TEST_F(EngineConverterTest, ResizeSegmentsFailedInSwitchKanaType) {
  const auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // ResizeSegments() is called when the conversion result has multiple
  // segments. Let the underlying converter return the result with two segments.
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "かな", "カナ");
  AddSegmentWithSingleCandidate(&segments, "たいぷ", "タイプ");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  // Suppose that ResizeSegments() fails for "かな|たいぷ" (UTF8-length is 5).
  static constexpr std::array<const uint8_t, 1> new_sizes_array = {5};
  static constexpr absl::Span<const uint8_t> new_sizes = new_sizes_array;
  EXPECT_CALL(*mock_converter, ResizeSegments(_, _, 0, new_sizes))
      .WillOnce(Return(false));

  // FocusSegmentValue() is called in the last step.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 0))
      .WillOnce(Return(true));

  // Calling SwitchKanaType() with the above set up doesn't crash.
  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
}

TEST_F(EngineConverterTest, CommitFirstSegment) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacterPreedit("かまぼこ");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";

  composer_->InsertCharacterPreedit(kKamabokono + kInbou);
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  std::vector<int> expected_indices = {0, 0};
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);
    EXPECT_EQ(conversion.segment(1).value(), "陰謀");
  }

  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices[0] += 1;
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), "カマボコの");
    EXPECT_EQ(conversion.segment(1).value(), "陰謀");
  }

  {  // Initialization of CommitSegments.
    Segments segments_after_submit;
    Segment* segment = segments_after_submit.add_segment();
    segment->set_key("いんぼう");
    segment->add_candidate()->value = "陰謀";
    segment->add_candidate()->value = "印房";
    EXPECT_CALL(*mock_converter, CommitSegments(_, _))
        .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  }
  size_t size;
  converter.CommitFirstSegment(*composer_, Context::default_instance(), &size);
  expected_indices.erase(expected_indices.begin(),
                         expected_indices.begin() + 1);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(size, Util::CharsLen(kKamabokono));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
}

TEST_F(EngineConverterTest, CommitHeadToFocusedSegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  const std::string kIberiko = "いべりこ";
  const std::string kNekowo = "ねこを";
  const std::string kItadaita = "いただいた";
  {  // Three segments as the result of conversion.
    Segments segments;
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments.add_segment();
    segment->set_key(kIberiko);
    candidate = segment->add_candidate();
    candidate->value = "イベリコ";

    segment = segments.add_segment();
    segment->set_key(kNekowo);
    candidate = segment->add_candidate();
    candidate->value = "猫を";

    segment = segments.add_segment();
    segment->set_key(kItadaita);
    candidate = segment->add_candidate();
    candidate->value = "頂いた";

    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  composer_->InsertCharacterPreedit(kIberiko + kNekowo + kItadaita);
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  // Here [イベリコ]|猫を|頂いた

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  // Here イベリコ|[猫を]|頂いた

  {  // Initialization of CommitSegments.
    Segments segments;
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments.add_segment();
    segment->set_key(kItadaita);
    candidate = segment->add_candidate();
    candidate->value = "頂いた";
    EXPECT_CALL(*mock_converter, CommitSegments(_, _))
        .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  }
  size_t size;
  converter.CommitHeadToFocusedSegments(*composer_, Context::default_instance(),
                                        &size);
  // Here 頂いた
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(size, Util::CharsLen(kIberiko + kNekowo));
  EXPECT_TRUE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitHeadToFocusedSegmentsAtLastSegment) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  SetKamaboko(&segments);
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";

  composer_->InsertCharacterPreedit(kKamabokono + kInbou);
  EXPECT_TRUE(converter.Convert(*composer_));
  // Here [かまぼこの]|陰謀

  converter.SegmentFocusRight();
  // Here かまぼこの|[陰謀]

  size_t size;
  // All the segments should be committed.
  converter.CommitHeadToFocusedSegments(*composer_, Context::default_instance(),
                                        &size);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(size, 0);
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitConvertedBracketPairText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  const std::string kKakko = "かっこ";

  {  // Initialize segments.
    segments.Clear();
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kKakko);
    candidate = segment->add_candidate();
    candidate->value = "（）";
    candidate->key = kKakko;
    candidate->content_key = kKakko;
    candidate = segment->add_candidate();
    candidate->value = "「」";
    candidate->key = kKakko;
    candidate->content_key = kKakko;
  }

  composer_->InsertCharacterPreedit(kKakko);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& preedit = output.preedit();
    EXPECT_EQ(preedit.segment_size(), 1);
    EXPECT_EQ(preedit.segment(0).value(), kKakko);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), "（）");
    EXPECT_FALSE(candidate_window.has_focused_index());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  // FinishConversion is expected to return empty Segments.
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(Segments()));

  size_t committed_key_size = 0;
  converter.CommitSuggestionByIndex(1, *composer_, Context::default_instance(),
                                    &committed_key_size);
  expected_indices.clear();
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(committed_key_size, EngineConverter::kConsumedAllCharacters);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "「」");
    EXPECT_EQ(result.key(), kKakko);
    EXPECT_EQ(result.cursor_offset(), -1);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::COMPOSITION);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitPreedit) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  std::vector<int> expected_indices;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  converter.CommitPreedit(*composer_, Context::default_instance());
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), kChars_Aiueo);
    EXPECT_EQ(result.key(), kChars_Aiueo);

    EXPECT_EQ(result.tokens_size(), 1);
    EXPECT_EQ(result.tokens(0).key(), kChars_Aiueo);
    EXPECT_EQ(result.tokens(0).value(), kChars_Aiueo);
    EXPECT_EQ(result.tokens(0).lid(), -1);
    EXPECT_EQ(result.tokens(0).rid(), -1);
  }
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitPreeditBracketPairText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  std::vector<int> expected_indices;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  composer_->InsertCharacterPreedit("（）");
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  converter.CommitPreedit(*composer_, Context::default_instance());
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "（）");
    EXPECT_EQ(result.key(), "（）");
    EXPECT_EQ(result.cursor_offset(), -1);
  }

  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, ClearSegmentsBeforeSuggest) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Call Suggest() and sets the segments of converter to the following one.
  const Segments& segments = GetSegmentsTest();
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("てすと");
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);

  // Then, call Suggest() again. It should be called with brand new segments.
  Segments empty;
  EXPECT_CALL(*mock_converter,
              StartPrediction(_, Pointee(EqualsSegments(empty))))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
}

TEST_F(EngineConverterTest, PredictIsNotCalledInPredictionState) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Call Predict() and sets the segments of converter to the following one. By
  // calling Predict(), converter enters PREDICTION state.
  const Segments& segments = GetSegmentsTest();
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
  composer_->InsertCharacterPreedit("てすと");
  EXPECT_TRUE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);

  // Then, call Predict() again. PredictForRequest() is not called.
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .Times(0);
  EXPECT_CALL(*mock_converter, PrependCandidates(_, _, _))
      .WillOnce(SetArgPointee<2>(segments));
  EXPECT_TRUE(converter.Predict(*composer_));
}

TEST_F(EngineConverterTest, CommitSuggestionByIndex) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->key = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->key = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& preedit = output.preedit();
    EXPECT_EQ(preedit.segment_size(), 1);
    EXPECT_EQ(preedit.segment(0).value(), kChars_Mo);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_FALSE(candidate_window.has_focused_index());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  // FinishConversion is expected to return empty Segments.
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(Segments()));

  size_t committed_key_size = 0;
  converter.CommitSuggestionByIndex(1, *composer_, Context::default_instance(),
                                    &committed_key_size);
  expected_indices.clear();
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(committed_key_size, EngineConverter::kConsumedAllCharacters);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), kChars_Momonga);
    EXPECT_EQ(result.key(), kChars_Momonga);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::COMPOSITION);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, CommitSuggestionById) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->key = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->key = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);

  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // FinishConversion is expected to return empty Segments.
  constexpr int kCandidateIndex = 1;
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(Segments()));
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, kCandidateIndex))
      .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  size_t committed_key_size = 0;
  converter.CommitSuggestionById(kCandidateIndex, *composer_,
                                 Context::default_instance(),
                                 &committed_key_size);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices.clear();
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(committed_key_size, EngineConverter::kConsumedAllCharacters);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), kChars_Momonga);
    EXPECT_EQ(result.key(), kChars_Momonga);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::COMPOSITION);
  }
}

TEST_F(EngineConverterTest, PartialPrediction) {
  request_test_util::FillMobileRequest(request_.get());
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments1, segments2;
  Segments suggestion_segments;
  const std::string kChars_Kokode = "ここで";
  const std::string kChars_Hakimonowo = "はきものを";

  {  // Initialize mock segments for partial prediction
    Segment* segment = segments1.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Kokode);
    candidate = segment->add_candidate();
    candidate->value = "此処では";
    candidate->key = kChars_Kokode;
    candidate->content_key = kChars_Kokode;
    candidate->attributes = converter::Attribute::PARTIALLY_KEY_CONSUMED;
    candidate->consumed_key_size = Util::CharsLen(kChars_Kokode);
  }

  // Suggestion that matches to the same key by its prefix.
  // Should not be used by partial prediction.
  {
    Segment* segment = suggestion_segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Kokode);
    candidate = segment->add_candidate();
    candidate->value = "ここでは着物を";
    candidate->key = "ここではきものを";
    candidate->content_key = candidate->key;
    candidate = segment->add_candidate();
  }

  {  // Initialize mock segments for prediction
    Segment* segment = segments2.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Hakimonowo);
    candidate = segment->add_candidate();
    candidate->value = "此処では";
    candidate->key = kChars_Hakimonowo;
    candidate->content_key = kChars_Hakimonowo;
  }

  // "ここではきものを|"    ("|" is cursor position)
  composer_->InsertCharacterPreedit(kChars_Kokode + kChars_Hakimonowo);
  composer_->MoveCursorToEnd();
  // Prediction for "ここではきものを".
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(suggestion_segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // "|ここではきものを"    ("|" is cursor position)
  composer_->MoveCursorTo(0);

  // Prediction for "ここではきものを".
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(suggestion_segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // "ここで|はきものを"    ("|" is cursor position)
  composer_->MoveCursorTo(3);

  // Partial prediction for "ここで"
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments1), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // commit partial suggestion
  size_t committed_key_size = 0;
  EXPECT_CALL(*mock_converter,
              CommitPartialSuggestionSegmentValue(_, _, _, _, _))
      .WillOnce(DoAll(SetArgPointee<0>(segments2), Return(true)));
  converter.CommitSuggestionById(0, *composer_, Context::default_instance(),
                                 &committed_key_size);
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_EQ(committed_key_size, Util::CharsLen(kChars_Kokode));
  // Indices should be {0} since there is another segment.
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "此処では");
    EXPECT_EQ(result.key(), kChars_Kokode);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::SUGGESTION);
  }
}

TEST_F(EngineConverterTest, SuggestAndPredict) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  const Segments suggest_segments = []() {
    // Initialize mock segments for suggestion
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    return segments;
  }();
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Action 1. Suggest()
  // ["もずくす", "ももんが"] will be suggested.
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(suggest_segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));

  Mock::VerifyAndClearExpectations(&mock_converter);

  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_TRUE(output.candidate_window().has_footer());
#if defined(CHANNEL_DEV) && defined(GOOGLE_JAPANESE_INPUT_BUILD)
    EXPECT_FALSE(output.candidate_window().footer().has_label());
    EXPECT_TRUE(output.candidate_window().footer().has_sub_label());
#else   // CHANNEL_DEV && GOOGLE_JAPANESE_INPUT_BUILD
    EXPECT_TRUE(output.candidate_window().footer().has_label());
    EXPECT_FALSE(output.candidate_window().footer().has_sub_label());
#endif  // CHANNEL_DEV && GOOGLE_JAPANESE_INPUT_BUILD
    EXPECT_FALSE(output.candidate_window().footer().index_visible());
    EXPECT_FALSE(output.candidate_window().footer().logo_visible());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_FALSE(candidate_window.has_focused_index());
  }

  // Action 2. Predict()
  // ["もずくす", "ももんが"] will be shown as prediction.
  // "もずくす" is focused.
  //
  // Since Suggest() was called, the converter stores its results internally. In
  // this case, the prediction is not triggered.
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .Times(0);
  // b/417900855: Post processing should be called for the previous segments.
  // We have different rewriter set for prediction and suggestion.
  EXPECT_CALL(*mock_converter,
              PrependCandidates(
                  _, EqualsSegment(suggest_segments.conversion_segment(0)), _))
      .WillOnce(SetArgPointee<2>(suggest_segments));
  EXPECT_TRUE(converter.Predict(*composer_));

  Mock::VerifyAndClearExpectations(&mock_converter);

  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_FALSE(output.candidate_window().footer().has_label());
    EXPECT_TRUE(output.candidate_window().footer().index_visible());
    EXPECT_FALSE(output.candidate_window().footer().logo_visible());

    // Check the conversion
    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), kChars_Mozukusu);

    // Check the candidate list
    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should be the same as suggestion
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_EQ(candidate_window.candidate(1).value(), kChars_Momonga);
    EXPECT_TRUE(candidate_window.has_focused_index());
    EXPECT_EQ(candidate_window.focused_index(), 0);
  }

  // Action 3. CandidateNext()
  // "ももんが" is focused.

  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  Mock::VerifyAndClearExpectations(&mock_converter);

  // Action 4. CandidateNext()
  // Prediction is expanded.
  // converter returns:
  // ["もずくす", "ももんが", "もずく", "ももんが", "モンドリアン"]
  // output is deduped:
  // ["もずくす", "ももんが", "もずく", "モンドリアン"]
  // "もずく" is focused.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 2))
      .WillOnce(Return(true));
  const Segments expanded_segments = []() {
    Segments segments;
    // Initialize mock segments for prediction
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    // From previous suggestion
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    // From prediction
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozuku;
    candidate->content_key = kChars_Mozuku;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    candidate = segment->add_candidate();
    candidate->value = "モンドリアン";
    candidate->content_key = "もんどりあん";
    return segments;
  }();
  EXPECT_CALL(*mock_converter,
              StartPredictionWithPreviousSuggestion(
                  _, EqualsSegment(suggest_segments.conversion_segment(0)), _))
      .WillRepeatedly(DoAll(SetArgPointee<2>(expanded_segments), Return(true)));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices[0] += 2;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {
    // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should be merged with the previous suggestions.
    EXPECT_EQ(candidate_window.size(), 4);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_EQ(candidate_window.candidate(1).value(), kChars_Momonga);
    EXPECT_EQ(candidate_window.candidate(2).value(), kChars_Mozuku);
    EXPECT_EQ(candidate_window.candidate(3).value(), "モンドリアン");
    EXPECT_TRUE(candidate_window.has_focused_index());
  }

  // Action 5. CandidateNext()
  // "モンドリアン" is focused.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 4))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices[0] += 1;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Action 6. Commit()
  // Commit "モンドリアン".
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 4))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _));
  converter.Commit(*composer_, Context::default_instance());
  Mock::VerifyAndClearExpectations(&mock_converter);
  composer_->Reset();
  expected_indices.clear();
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {  // Check the submitted value
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "モンドリアン");
    EXPECT_EQ(result.key(), "もんどりあん");
  }

  // Action 7. Predict() (Next Word Prediction)
  // After commit, the state should be reset. Thus, calling prediction before
  // suggestion should trigger StartPrediction().
  const Segment kEmptySegment;
  const Segments nwp_segments = []() {
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    candidate = segment->add_candidate();
    candidate->value = "が";
    candidate->content_key = "が";
    candidate = segment->add_candidate();
    candidate->value = "の";
    candidate->content_key = "の";
    return segments;
  }();
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(
                                   _, EqualsSegment(kEmptySegment), _))
      .WillOnce(DoAll(SetArgPointee<2>(nwp_segments), Return(true)));
  expected_indices.push_back(0);
  EXPECT_TRUE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    // Check the composition
    const commands::Preedit& composition = output.preedit();
    EXPECT_EQ(composition.segment_size(), 1);
    EXPECT_EQ(composition.segment(0).value(), "が");

    // Check the candidate list
    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should NOT be merged with the previous suggestions.
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), "が");
    EXPECT_EQ(candidate_window.candidate(1).value(), "の");
    EXPECT_TRUE(candidate_window.has_focused_index());
  }
}

TEST_F(EngineConverterTest, SuggestFillIncognitoCandidateWords) {
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // A matcher to test if the given conversion request sets incognito_mode().
  constexpr auto IsIncognitoConversionRequest = [](bool is_incognito) {
    return Property(&ConversionRequest::incognito_mode, Eq(is_incognito));
  };
  {
    request_->set_fill_incognito_candidate_words(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter,
                StartPrediction(IsIncognitoConversionRequest(false), _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_FALSE(output.has_incognito_candidate_words());
  }
  {
    request_->set_fill_incognito_candidate_words(true);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter,
                StartPrediction(IsIncognitoConversionRequest(false), _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_CALL(*mock_converter,
                StartPrediction(IsIncognitoConversionRequest(true), _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_TRUE(output.has_incognito_candidate_words());
  }
}

TEST_F(EngineConverterTest, SuggestFillIncognitoCandidateWordsEmptySegments) {
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // A matcher to test if the given conversion request sets incognito_mode().
  constexpr auto IsIncognitoConversionRequest = [](bool is_incognito) {
    return Property(&ConversionRequest::incognito_mode, Eq(is_incognito));
  };
  request_->set_fill_incognito_candidate_words(true);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Normal suggestion succeeds, but the incognito suggestion fails to produce
  // any candidates.  In this case |incognito_segments_| is left empty even
  // though the request asks to fill incognito candidate words.
  // FillOutput must not access out-of-bounds segments, and must not materialize
  // the field either, so has_incognito_candidate_words() stays false.
  EXPECT_CALL(*mock_converter,
              StartPrediction(IsIncognitoConversionRequest(false), _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_CALL(*mock_converter,
              StartPrediction(IsIncognitoConversionRequest(true), _))
      .WillOnce(Return(false));

  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_incognito_candidate_words());
}

TEST_F(EngineConverterTest, OnePhaseSuggestion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  request_->set_mixed_conversion(true);
  Segments segments;
  {  // Initialize mock segments for suggestion (internally prediction)
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozuku;
    candidate->content_key = kChars_Mozuku;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    candidate = segment->add_candidate();
    candidate->value = "モンドリアン";
    candidate->content_key = "もんどりあん";
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion (internally prediction)
  // Use "prediction" mock as this suggestion uses prediction internally.
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 3);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozuku);
    EXPECT_EQ(candidate_window.candidate(1).value(), kChars_Momonga);
    EXPECT_EQ(candidate_window.candidate(2).value(), "モンドリアン");
    EXPECT_FALSE(candidate_window.has_focused_index());
  }
}

TEST_F(EngineConverterTest, SuppressSuggestionWhenNotRequested) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _)).Times(0);
  // No candidates should be visible because we are on password field.

  ConversionPreferences conversion_preferences =
      converter.conversion_preferences();
  conversion_preferences.request_suggestion = false;
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance(),
                                 conversion_preferences));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, SuppressSuggestionOnPasswordField) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  composer_->SetInputFieldType(Context::PASSWORD);
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _)).Times(0);

  // No candidates should be visible because we are on password field.
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, AppendCandidateList) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  SetState(EngineConverterInterface::CONVERSION, &converter);
  converter.set_use_cascading_window(true);
  Segments segments;

  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());

    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::CONVERSION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    // 3 == hiragana cand, katakana cand and sub candidate list.
    EXPECT_EQ(candidate_list.size(), 3);
    EXPECT_TRUE(candidate_list.focused());
    size_t sub_cand_list_count = 0;
    for (size_t i = 0; i < candidate_list.size(); ++i) {
      if (candidate_list.candidate(i).HasSubcandidateList()) {
        ++sub_cand_list_count;
      }
    }
    // Sub candidate list for T13N.
    EXPECT_EQ(sub_cand_list_count, 1);
  }
  {
    Segment* segment = segments.mutable_conversion_segment(0);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->value = "あいうえお_2";
    // New meta candidates.
    // They should be ignored.
    std::vector<converter::Candidate>* meta_candidates =
        segment->mutable_meta_candidates();
    meta_candidates->clear();
    meta_candidates->resize(1);
    meta_candidates->at(0).value = "t13nValue";
    meta_candidates->at(0).content_value = "t13nValue";
    meta_candidates->at(0).content_key = segment->key();

    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::CONVERSION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    // 4 == hiragana cand, katakana cand, hiragana cand2
    // and sub candidate list.
    EXPECT_EQ(candidate_list.size(), 4);
    EXPECT_TRUE(candidate_list.focused());
    size_t sub_cand_list_count = 0;
    std::set<int> id_set;
    for (size_t i = 0; i < candidate_list.size(); ++i) {
      if (candidate_list.candidate(i).HasSubcandidateList()) {
        ++sub_cand_list_count;
      } else {
        // No duplicate ids are expected.
        int id = candidate_list.candidate(i).id();
        // EXPECT_EQ(iterator, iterator) might cause compile error in specific
        // environment.
        EXPECT_TRUE(id_set.end() == id_set.find(id));
        id_set.insert(id);
      }
    }
    // Sub candidate list shouldn't be duplicated.
    EXPECT_EQ(sub_cand_list_count, 1);
  }
}

TEST_F(EngineConverterTest, AppendCandidateListForRequestTypes) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  SetState(EngineConverterInterface::SUGGESTION, &converter);
  Segments segments;

  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::SUGGESTION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    EXPECT_FALSE(candidate_list.focused());
  }

  segments.Clear();
  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::PARTIAL_SUGGESTION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    EXPECT_FALSE(candidate_list.focused());
  }

  segments.Clear();
  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::PARTIAL_PREDICTION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    EXPECT_FALSE(candidate_list.focused());
  }
}

TEST_F(EngineConverterTest, ReloadConfig) {
  // Mozlumi (Build 92): the shortcut labels are shown right after a
  // conversion only without candidate_shortcut_only_after_move.
  config_->set_candidate_shortcut_only_after_move(false);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetAiueo(&segments);
  composer_->InsertCharacterPreedit("あいうえお");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("aiueo");
  EXPECT_TRUE(converter.Convert(*composer_));
  converter.SetCandidateListVisible(true);

  {  // Set OperationPreferences
    converter.set_use_cascading_window(false);
    converter.set_selection_shortcut(config::Config::SHORTCUT_123456789);
    EXPECT_TRUE(IsCandidateListVisible(converter));
  }
  {  // Check the config update
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.candidate(0).annotation().shortcut(), "1");
    EXPECT_EQ(candidate_window.candidate(1).annotation().shortcut(), "2");
  }

  {  // Set OperationPreferences #2
    converter.set_use_cascading_window(false);
    converter.set_selection_shortcut(config::Config::NO_SHORTCUT);
  }
  {  // Check the config update
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_TRUE(candidate_window.candidate(0).annotation().shortcut().empty());
    EXPECT_TRUE(candidate_window.candidate(1).annotation().shortcut().empty());
  }
}

TEST_F(EngineConverterTest, OutputAllCandidateWords) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";
  composer_->InsertCharacterPreedit(kKamabokono + kInbou);
  FillT13Ns(&segments, composer_.get());

  commands::Output output;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  {
    ASSERT_TRUE(converter.IsActive());
    EXPECT_FALSE(IsCandidateListVisible(converter));

    output.Clear();
    converter.PopOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
    EXPECT_TRUE(output.has_all_candidate_words());

    EXPECT_EQ(output.all_candidate_words().focused_index(), 0);
    EXPECT_EQ(output.all_candidate_words().category(), commands::CONVERSION);
    // [ "かまぼこの", "カマボコの", "カマボコノ" (t13n), "かまぼこの" (t13n),
    //   "ｶﾏﾎﾞｺﾉ" (t13n) ]
    EXPECT_EQ(output.all_candidate_words().candidates_size(), 5);
  }

  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  {
    ASSERT_TRUE(converter.IsActive());
    EXPECT_TRUE(IsCandidateListVisible(converter));

    output.Clear();
    converter.PopOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_TRUE(output.has_all_candidate_words());

    EXPECT_EQ(output.all_candidate_words().focused_index(), 1);
    EXPECT_EQ(output.all_candidate_words().category(), commands::CONVERSION);
    // [ "かまぼこの", "カマボコの", "カマボコノ" (t13n), "かまぼこの" (t13n),
    //   "ｶﾏﾎﾞｺﾉ" (t13n) ]
    EXPECT_EQ(output.all_candidate_words().candidates_size(), 5);
  }

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  Mock::VerifyAndClearExpectations(&mock_converter);
  {
    ASSERT_TRUE(converter.IsActive());
    EXPECT_FALSE(IsCandidateListVisible(converter));

    output.Clear();
    converter.PopOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
    EXPECT_TRUE(output.has_all_candidate_words());

    EXPECT_EQ(output.all_candidate_words().focused_index(), 0);
    EXPECT_EQ(output.all_candidate_words().category(), commands::CONVERSION);
    // [ "陰謀", "印房", "インボウ" (t13n), "いんぼう" (t13n), "ｲﾝﾎﾞｳ" (t13n) ]
    EXPECT_EQ(output.all_candidate_words().candidates_size(), 5);
  }
}

TEST_F(EngineConverterTest, GetPreeditAndGetConversion) {
  Segments segments;

  Segment* segment;
  converter::Candidate* candidate;

  segment = segments.add_segment();
  segment->set_segment_type(Segment::HISTORY);
  segment->set_key("[key:history1]");
  candidate = segment->add_candidate();
  candidate->content_key = "[content_key:history1-1]";
  candidate = segment->add_candidate();
  candidate->content_key = "[content_key:history1-2]";

  segment = segments.add_segment();
  segment->set_segment_type(Segment::FREE);
  segment->set_key("[key:conversion1]");
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion1-1]";
  candidate->content_key = "[content_key:conversion1-1]";
  candidate->value = "[value:conversion1-1]";
  candidate->content_value = "[content_value:conversion1-1]";
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion1-2]";
  candidate->content_key = "[content_key:conversion1-2]";
  candidate->value = "[value:conversion1-2]";
  candidate->content_value = "[content_value:conversion1-2]";
  {
    // PREDICTION
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
    EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
        .WillOnce(Return(true));
    converter.Predict(*composer_);
    converter.CandidateNext(*composer_);
    std::string preedit;
    GetPreedit(converter, 0, 1, &preedit);
    EXPECT_EQ(preedit, "[content_key:conversion1-2]");
    std::string conversion;
    GetConversion(converter, 0, 1, &conversion);
    EXPECT_EQ(conversion, "[value:conversion1-2]");
  }
  {
    // SUGGESTION
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Suggest(*composer_, Context::default_instance());
    std::string preedit;
    GetPreedit(converter, 0, 1, &preedit);
    EXPECT_EQ(preedit, "[content_key:conversion1-1]");
    std::string conversion;
    GetConversion(converter, 0, 1, &conversion);
    EXPECT_EQ(conversion, "[value:conversion1-1]");
  }
  segment = segments.add_segment();
  segment->set_segment_type(Segment::FREE);
  segment->set_key("[key:conversion2]");
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion2-1]";
  candidate->content_key = "[content_key:conversion2-1]";
  candidate->value = "[value:conversion2-1]";
  candidate->content_value = "[content_value:conversion2-1]";
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion2-2]";
  candidate->content_key = "[content_key:conversion2-2]";
  candidate->value = "[value:conversion2-2]";
  candidate->content_value = "[content_value:conversion2-2]";
  {
    // CONVERSION
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
        .WillOnce(Return(true));
    converter.Convert(*composer_);
    converter.CandidateNext(*composer_);
    std::string preedit;
    GetPreedit(converter, 0, 2, &preedit);
    EXPECT_EQ(preedit, "[key:conversion1][key:conversion2]");
    std::string conversion;
    GetConversion(converter, 0, 2, &conversion);
    EXPECT_EQ(conversion, "[value:conversion1-2][value:conversion2-1]");
  }
}

TEST_F(EngineConverterTest, GetAndSetSegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;

  // Set history segments.
  const std::string kHistoryInput[] = {"車で", "行く"};
  for (size_t i = 0; i < std::size(kHistoryInput); ++i) {
    Segment* segment = segments.add_segment();
    segment->set_segment_type(Segment::HISTORY);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->value = kHistoryInput[i];
  }
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(segments));
  converter.CommitPreedit(*composer_, Context::default_instance());

  Segments src;
  GetSegments(converter, &src);
  ASSERT_EQ(src.history_segments_size(), 2);
  EXPECT_EQ(src.history_segment(0).candidate(0).value, "車で");
  EXPECT_EQ(src.history_segment(1).candidate(0).value, "行く");

  src.mutable_history_segment(0)->mutable_candidate(0)->value = "歩いて";
  Segment* segment = src.add_segment();
  segment->set_segment_type(Segment::FREE);
  converter::Candidate* candidate = segment->add_candidate();
  candidate->value = "?";

  SetSegments(src, &converter);

  Segments dest;
  GetSegments(converter, &dest);

  ASSERT_EQ(dest.history_segments_size(), 2);
  ASSERT_EQ(dest.conversion_segments_size(), 1);
  EXPECT_EQ(dest.history_segment(0).candidate(0).value,
            src.history_segment(0).candidate(0).value);
  EXPECT_EQ(dest.history_segment(1).candidate(0).value,
            src.history_segment(1).candidate(0).value);
  EXPECT_EQ(dest.history_segment(2).candidate(0).value,
            src.history_segment(2).candidate(0).value);
}

TEST_F(EngineConverterTest, Clone) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter src(mock_converter, request_, config_);

  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";
  const std::string kInbouKanji = "陰謀";

  {  // create source converter
    Segments segments;
    SetKamaboko(&segments);

    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));

    src.set_use_cascading_window(false);
    src.set_selection_shortcut(config::Config::SHORTCUT_123456789);
  }

  {  // validation
    // Copy and validate
    std::unique_ptr<EngineConverter> dest(src.Clone());
    ASSERT_TRUE(dest.get() != nullptr);
    ExpectSameEngineConverter(src, *dest);

    // Convert source
    EXPECT_TRUE(src.Convert(*composer_));
    EXPECT_TRUE(src.IsActive());

    // Convert destination and validate
    EXPECT_TRUE(dest->Convert(*composer_));
    ExpectSameEngineConverter(src, *dest);

    // Copy converted and validate
    dest.reset(src.Clone());
    ASSERT_TRUE(dest.get() != nullptr);
    ExpectSameEngineConverter(src, *dest);
  }
}

// Suggest() in the suggestion state was not accepted.  (http://b/1948334)
TEST_F(EngineConverterTest, Issue1948334) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  {  // Initialize mock segments for the first suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  segments.Clear();
  {  // Initialize mock segments for the second suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("もず");
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
  }
  composer_->InsertCharacterPreedit("もず");

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should be merged with the previous suggestions.
    EXPECT_EQ(candidate_window.size(), 1);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_FALSE(candidate_window.has_focused_index());
  }
}

TEST_F(EngineConverterTest, Issue1960362) {
  // Testcase against http://b/1960362, a candidate list was not
  // updated when ConvertToTransliteration changed the size of segments.

  table_->AddRule("zyu", "ZYU", "");
  table_->AddRule("jyu", "ZYU", "");
  table_->AddRule("tt", "XTU", "t");
  table_->AddRule("ta", "TA", "");

  composer_->InsertCharacter("j");
  composer_->InsertCharacter("y");
  composer_->InsertCharacter("u");
  composer_->InsertCharacter("t");

  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments.add_segment();
    segment->set_key("ZYU");
    candidate = segment->add_candidate();
    candidate->value = "[ZYU]";
    candidate->content_key = "[ZYU]";

    segment = segments.add_segment();
    segment->set_key("t");
    candidate = segment->add_candidate();
    candidate->value = "[t]";
    candidate->content_key = "[t]";
  }

  Segments resized_segments;
  {
    Segment* segment = resized_segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("ZYUt");
    candidate = segment->add_candidate();
    candidate->value = "[ZYUt]";
    candidate->content_key = "[ZYUt]";
  }
  FillT13Ns(&segments, composer_.get());
  FillT13Ns(&resized_segments, composer_.get());

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_CALL(*mock_converter, ResizeSegment(_, _, _, _))
      .WillRepeatedly(DoAll(SetArgPointee<0>(resized_segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  EXPECT_FALSE(IsCandidateListVisible(converter));

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
  EXPECT_TRUE(output.has_preedit());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Preedit& conversion = output.preedit();
  EXPECT_EQ(conversion.segment(0).value(), "jyut");
}

TEST_F(EngineConverterTest, Issue1978201) {
  // This is a unittest against http://b/1978201
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  composer_->InsertCharacterPreedit(kChars_Mo);

  {  // Initialize mock segments for prediction
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozuku;
    candidate->content_key = kChars_Mozuku;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }

  // Prediction
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillRepeatedly(DoAll(SetArgPointee<2>(segments), Return(true)));

  EXPECT_TRUE(converter.Predict(*composer_));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the conversion
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), kChars_Mozuku);
  }

  // Meaningless segment manipulations.
  converter.SegmentWidthShrink(*composer_);
  converter.SegmentFocusLeft();
  converter.SegmentFocusLast();

  {  // Check the conversion again
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), kChars_Mozuku);
  }
}

TEST_F(EngineConverterTest, Issue1981020) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  // "〜〜〜〜" U+301C * 4
  const std::string wave_dash_301c = "〜〜〜〜";
  composer_->InsertCharacterPreedit(wave_dash_301c);
  Segments segments;
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SaveArgPointee<1>(&segments));
  converter.CommitPreedit(*composer_, Context::default_instance());

#ifdef _WIN32
  // "～～～～" U+FF5E * 4
  const std::string fullwidth_tilde_ff5e = "～～～～";
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).value,
            fullwidth_tilde_ff5e);
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).content_value,
            fullwidth_tilde_ff5e);
#else   // _WIN32
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).value, wave_dash_301c);
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).content_value,
            wave_dash_301c);
#endif  // _WIN32
}

TEST_F(EngineConverterTest, Issue2029557) {
  // Unittest against http://b/2029557
  // a<tab><F6> raised a DCHECK error.
  auto mock_converter = std::make_shared<MockConverter>();

  EngineConverter converter(mock_converter, request_, config_);
  // Composition (as "a")
  composer_->InsertCharacterPreedit("a");

  // Prediction (as <tab>)
  Segments segments;
  SetAiueo(&segments);
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
  EXPECT_TRUE(converter.Predict(*composer_));
  EXPECT_TRUE(converter.IsActive());

  // Transliteration (as <F6>)
  segments.Clear();
  Segment* segment = segments.add_segment();
  segment->set_key("a");
  converter::Candidate* candidate = segment->add_candidate();
  candidate->value = "a";

  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HIRAGANA));
  EXPECT_TRUE(converter.IsActive());
}

TEST_F(EngineConverterTest, Issue2031986) {
  // Unittest against http://b/2031986
  // aaaaa<Shift+Enter> raised a CRT error.
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  {  // Initialize a suggest result triggered by "aaaa".
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("aaaa");
    converter::Candidate* candidate;
    candidate = segment->add_candidate();
    candidate->value = "AAAA";
    candidate = segment->add_candidate();
    candidate->value = "Aaaa";
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  // Get suggestion
  composer_->InsertCharacterPreedit("aaaa");
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_TRUE(converter.IsActive());

  {  // Initialize no suggest result triggered by "aaaaa".
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("aaaaa");
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(false)));
  }
  // Hide suggestion
  composer_->InsertCharacterPreedit("a");
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, Issue2040116) {
  // Unittest against http://b/2040116
  //
  // It happens when the first Predict returns results but the next
  // MaybeExpandPrediction does not return any results.  That's a
  // trick by GoogleSuggest.
  auto mock_converter = std::make_shared<MockConverter>();

  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterPreedit("G");

  {
    // Initialize no predict result.
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("G");
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillOnce(DoAll(SetArgPointee<2>(segments), Return(false)));
  }
  // Get prediction
  EXPECT_FALSE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_FALSE(converter.IsActive());

  {
    // Initialize a suggest result triggered by "G".
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("G");
    converter::Candidate* candidate;
    candidate = segment->add_candidate();
    candidate->value = "GoogleSuggest";
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
  }
  // Get prediction again
  EXPECT_TRUE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "GoogleSuggest");
  }

  {
    // Initialize no predict result triggered by "G".  It's possible
    // by Google Suggest.
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("G");
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .Times(0);
  }
  // Hide prediction
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 0));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "GoogleSuggest");

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.candidate_size(), 1);
  }
}

TEST_F(EngineConverterTest, GetReadingText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  const char* kKanjiAiueo = "阿伊宇江於";
  // Set up Segments for reverse conversion.
  Segments reverse_segments;
  Segment* segment;
  segment = reverse_segments.add_segment();
  segment->set_key(kKanjiAiueo);
  converter::Candidate* candidate;
  candidate = segment->add_candidate();
  // For reverse conversion, key is the original kanji string.
  candidate->key = kKanjiAiueo;
  candidate->value = kChars_Aiueo;
  EXPECT_CALL(*mock_converter,
              StartReverseConversion(_, absl::string_view(kKanjiAiueo)))
      .WillOnce(DoAll(SetArgPointee<0>(reverse_segments), Return(true)));
  std::string reading;
  EXPECT_TRUE(converter.GetReadingText(kKanjiAiueo, &reading));
  EXPECT_EQ(reading, kChars_Aiueo);
}

TEST_F(EngineConverterTest, ZeroQuerySuggestion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Set up a mock suggestion result.
  Segments segments;
  Segment* segment;
  segment = segments.add_segment();
  segment->set_key("");
  segment->add_candidate()->value = "search";
  segment->add_candidate()->value = "input";
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(composer_->Empty());
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), "search");
    EXPECT_EQ(candidate_window.candidate(1).value(), "input");
  }
}

TEST(EngineConverterResetTest, Reset) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter);
  EXPECT_CALL(*mock_converter, ResetConversion(_));
  converter.Reset();
}

TEST(EngineConverterRevertTest, Revert) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter);
  EXPECT_CALL(*mock_converter, RevertConversion(_));
  converter.Revert();
}

TEST_F(EngineConverterTest, DeleteCandidateFromHistory) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, _, _))
      .WillRepeatedly(Return(true));

  // No valid segments / focused candidate list
  EXPECT_FALSE(converter.DeleteCandidateFromHistory(std::nullopt));
  EXPECT_FALSE(converter.DeleteCandidateFromHistory(1));

  {
    // Set segments
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit(kChars_Aiueo);
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    converter.Convert(*composer_);
  }
  EXPECT_TRUE(converter.DeleteCandidateFromHistory(std::nullopt));
  EXPECT_TRUE(converter.DeleteCandidateFromHistory(1));
  // Invalid candidate id
  EXPECT_FALSE(converter.DeleteCandidateFromHistory(-100));
  // Invalid candidate id (including INT_MIN which must not trigger UB).
  EXPECT_FALSE(
      converter.DeleteCandidateFromHistory(std::numeric_limits<int>::min()));
}

TEST_F(EngineConverterTest,
       DeleteCandidateFromHistoryMetaOnlyAndEmptySegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Focused subcandidate in a segment that has meta candidates only
  // (candidates_size() == 0) passes the negative meta candidate ID rather than
  // placeholder ID 0.
  Segments meta_only_segments;
  Segment* seg = meta_only_segments.add_segment();
  seg->set_key(kChars_Aiueo);
  composer_->InsertCharacterPreedit(kChars_Aiueo);
  FillT13Ns(&meta_only_segments, composer_.get());
  ASSERT_EQ(seg->candidates_size(), 0);
  ASSERT_GT(seg->meta_candidates_size(), 0);

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(meta_only_segments), Return(true)));
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, _, _))
      .WillRepeatedly(Return(true));
  ASSERT_TRUE(converter.Convert(*composer_));

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, -1))
      .WillOnce(Return(true));
  EXPECT_TRUE(converter.DeleteCandidateFromHistory(std::nullopt));

  converter.CandidateNext(*composer_);
  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, -2))
      .WillOnce(Return(true));
  EXPECT_TRUE(converter.DeleteCandidateFromHistory(std::nullopt));

  // If conversion segments become empty while active and candidate_list_ is
  // still focused, DeleteCandidateFromHistory(std::nullopt) hits DFATAL in
  // debug builds and safely returns false in release builds.
  SetSegments(Segments(), &converter);
  EXPECT_DEBUG_DEATH(
      EXPECT_FALSE(converter.DeleteCandidateFromHistory(std::nullopt)),
      "Invalid segment_index_");
}

TEST_F(EngineConverterTest, CommitHead) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterPreedit(kChars_Aiueo);

  size_t committed_size;
  converter.CommitHead(1, *composer_, &committed_size);
  EXPECT_EQ(committed_size, 1);
  composer_->DeleteAt(0);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Result& result = output.result();
  EXPECT_EQ(result.value(), "あ");
  EXPECT_EQ(result.key(), "あ");
  std::string preedit = composer_->GetStringForPreedit();
  EXPECT_EQ(preedit, "いうえお");

  converter.CommitHead(3, *composer_, &committed_size);
  EXPECT_EQ(committed_size, 3);
  composer_->DeleteAt(0);
  composer_->DeleteAt(0);
  composer_->DeleteAt(0);
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Result& result2 = output.result();
  EXPECT_EQ(result2.value(), "いうえ");
  EXPECT_EQ(result2.key(), "いうえ");
  preedit = composer_->GetStringForPreedit();
  EXPECT_EQ(preedit, "お");
}

TEST_F(EngineConverterTest, CommandCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetAiueo(&segments);
  composer_->InsertCharacterPreedit("あいうえお");
  FillT13Ns(&segments, composer_.get());
  // set COMMAND_CANDIDATE.
  SetCommandCandidate(&segments, 0, 0, converter::Candidate::DEFAULT_COMMAND);
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));

  converter.Commit(*composer_, Context::default_instance());
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
}

TEST_F(EngineConverterTest, CommandCandidateWithCommitCommands) {
  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";
  composer_->InsertCharacterPreedit(kKamabokono + kInbou);

  {
    // The first candidate is a command candidate, so
    // CommitFirstSegment resets all conversion.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetKamaboko(&segments);
    SetCommandCandidate(&segments, 0, 0, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Convert(*composer_);

    size_t committed_size = 0;
    converter.CommitFirstSegment(*composer_, Context::default_instance(),
                                 &committed_size);
    EXPECT_EQ(committed_size, 0);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(converter.IsActive());
    EXPECT_FALSE(output.has_result());
  }

  {
    // The second candidate is a command candidate, so
    // CommitFirstSegment commits all conversion.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetKamaboko(&segments);
    SetCommandCandidate(&segments, 1, 0, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Convert(*composer_);

    size_t committed_size = 0;
    converter.CommitFirstSegment(*composer_, Context::default_instance(),
                                 &committed_size);
    EXPECT_EQ(committed_size, Util::CharsLen(kKamabokono));

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(converter.IsActive());
    EXPECT_TRUE(output.has_result());
  }

  {
    // The selected suggestion with Id is a command candidate.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Suggest(*composer_, Context::default_instance());

    size_t committed_size = 0;
    EXPECT_FALSE(converter.CommitSuggestionById(
        0, *composer_, Context::default_instance(), &committed_size));
    EXPECT_EQ(committed_size, 0);
  }

  {
    // The selected suggestion with Index is a command candidate.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 1, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Suggest(*composer_, Context::default_instance());

    size_t committed_size = 0;
    EXPECT_FALSE(converter.CommitSuggestionByIndex(
        1, *composer_, Context::default_instance(), &committed_size));
    EXPECT_EQ(committed_size, 0);
  }
}

TEST_F(EngineConverterTest, ExecuteCommandCandidate) {
  // Enable Incognito mode
  {
    config_->set_incognito_mode(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::ENABLE_INCOGNITO_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_TRUE(output.config().incognito_mode());
    EXPECT_FALSE(config_->incognito_mode());
  }

  // Disable Incognito mode
  {
    config_->set_incognito_mode(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::DISABLE_INCOGNITO_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_FALSE(output.config().incognito_mode());
    EXPECT_FALSE(config_->incognito_mode());
  }

  // Enable Presentation mode
  {
    config_->set_presentation_mode(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::ENABLE_PRESENTATION_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_TRUE(output.config().presentation_mode());
    EXPECT_FALSE(config_->presentation_mode());
  }

  // Disable Presentation mode
  {
    config_->set_incognito_mode(true);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::DISABLE_PRESENTATION_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_FALSE(output.config().presentation_mode());
    EXPECT_FALSE(config_->presentation_mode());
  }
}

TEST_F(EngineConverterTest, PropagateConfigToRenderer) {
  // Disable information_list_config()
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    commands::Output output;
    composer_->InsertCharacterPreedit(kChars_Aiueo);
    converter.Convert(*composer_);

    EXPECT_FALSE(IsCandidateListVisible(converter));
    output.Clear();
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_config());

    converter.CandidateNext(*composer_);
    EXPECT_TRUE(IsCandidateListVisible(converter));
    output.Clear();
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_config());
  }
}

TEST_F(EngineConverterTest, ConversionFail) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Conversion fails.
  {
    // segments doesn't have any candidates.
    Segments segments;
    segments.add_segment()->set_key(kChars_Aiueo);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(false)));
    composer_->InsertCharacterPreedit(kChars_Aiueo);

    // Falls back to composition state.
    EXPECT_FALSE(converter.Convert(*composer_));
    Mock::VerifyAndClearExpectations(&mock_converter);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_TRUE(converter.CheckState(EngineConverterInterface::COMPOSITION));

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
    EXPECT_FALSE(IsCandidateListVisible(converter));
  }

  composer_->Reset();

  // Suggestion succeeds and conversion fails.
  {
    Segments segments;
    SetAiueo(&segments);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    composer_->InsertCharacterPreedit(kChars_Aiueo);

    EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
    Mock::VerifyAndClearExpectations(&mock_converter);
    EXPECT_TRUE(IsCandidateListVisible(converter));
    EXPECT_TRUE(converter.CheckState(EngineConverterInterface::SUGGESTION));

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    segments.Clear();
    output.Clear();

    // segments doesn't have any candidates.
    segments.add_segment()->set_key(kChars_Aiueo);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(false)));

    // Falls back to composition state.
    EXPECT_FALSE(converter.Convert(*composer_));
    Mock::VerifyAndClearExpectations(&mock_converter);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_TRUE(converter.CheckState(EngineConverterInterface::COMPOSITION));

    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
  }
}

TEST_F(EngineConverterTest, ResetByClientRevision) {
  const int32_t kRevision = 0x1234;

  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Context context;

  // Initialize the session converter with given context age.
  EXPECT_CALL(*mock_converter, ResetConversion(_));
  context.set_revision(kRevision);
  converter.OnStartComposition(context);
  EXPECT_CALL(*mock_converter, RevertConversion(_));
  converter.Revert();

  // OnStartComposition with different context age causes Reset()
  EXPECT_CALL(*mock_converter, ResetConversion(_));
  context.set_revision(kRevision + 1);
  converter.OnStartComposition(context);
}

TEST_F(EngineConverterTest, ResetByPrecedingText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // no preceding_text -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    converter.OnStartComposition(Context::default_instance());
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }

  // preceding_text == history_segments -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text(kChars_Aiueo);
    converter.OnStartComposition(context);
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }

  // preceding_text == "" && history_segments != "" -> Reset should be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text("");
    EXPECT_CALL(*mock_converter, ResetConversion(_));
    converter.OnStartComposition(context);
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }

  // preceding_text != "" && preceding_text.EndsWith(history_segments).
  //    -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text(kChars_Aiueo);
    converter.OnStartComposition(context);
  }

  // preceding_text != "" && history_segments.EndsWith(preceding_text).
  //    -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text(kChars_Aiueo);
    converter.OnStartComposition(context);
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }
}

TEST_F(EngineConverterTest, ReconstructHistoryByPrecedingText) {
  constexpr uint16_t kId = 1234;
  constexpr char kKey[] = "1";
  constexpr char kValue[] = "1";

  // Set up the result which mock_converter.ReconstructHistory() returns.
  Segments mock_result;
  {
    Segment* segment = mock_result.add_segment();
    segment->set_key(kKey);
    segment->set_segment_type(Segment::HISTORY);
    converter::Candidate* candidate = segment->push_back_candidate();
    candidate->rid = kId;
    candidate->lid = kId;
    candidate->content_key = kKey;
    candidate->key = kKey;
    candidate->content_value = kValue;
    candidate->value = kValue;
    candidate->attributes = converter::Attribute::NO_LEARNING;
  }

  // With revision
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    EXPECT_CALL(*mock_converter, ReconstructHistory(_, absl::string_view(kKey)))
        .WillOnce(DoAll(SetArgPointee<0>(mock_result), Return(true)));

    Context context;
    context.set_revision(0);
    context.set_preceding_text(kKey);
    // History segments should be reconstructed by this call.
    converter.OnStartComposition(context);
    EXPECT_THAT(GetSegments(converter), EqualsSegments(mock_result));

    // Increment the revision. Since the history segments for kKey was already
    // constructed, ReconstructHistory should not be called.
    context.set_revision(1);
    context.set_preceding_text(kKey);
    converter.OnStartComposition(context);
  }

  // Without revision
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    EXPECT_CALL(*mock_converter, ReconstructHistory(_, absl::string_view(kKey)))
        .WillOnce(DoAll(SetArgPointee<0>(mock_result), Return(true)));

    Context context;
    context.set_preceding_text(kKey);
    converter.OnStartComposition(context);
    // History segments should be reconstructed by this call.
    converter.OnStartComposition(context);
    EXPECT_THAT(GetSegments(converter), EqualsSegments(mock_result));

    // Revision is not present but, since the history segments for kKey was
    // already constructed, ReconstructHistory should not be called.
    context.set_preceding_text(kKey);
    converter.OnStartComposition(context);
  }
}

// Test whether Request::candidate_page_size is correctly propagated to
// CandidateList.page_size in EngineConverter.  The tests for the behavior
// of CandidateList.page_size is in session/internal/candidate_list_test.cc
TEST_F(EngineConverterTest, CandidatePageSize) {
  constexpr size_t kPageSize = 3;
  request_->set_candidate_page_size(kPageSize);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  EXPECT_EQ(GetCandidateList(converter).page_size(), kPageSize);
}

// Test output.result.tokens is filled on commit.
TEST_F(EngineConverterTest, ResultTokens) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("きょうは");
    candidate = segment->add_candidate();
    candidate->key = "きょうは";
    candidate->value = "今日は";
    candidate->content_key = "きょう";
    candidate->content_value = "今日";
    candidate->lid = 100;
    candidate->rid = 101;
  }
  {
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("はれ");
    candidate = segment->add_candidate();
    candidate->key = "はれ";
    candidate->value = "晴れ";
    candidate->content_key = candidate->key;
    candidate->content_value = candidate->value;
    candidate->lid = 200;
    candidate->rid = 201;
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうははれ");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  commands::Output output;
  converter.Commit(*composer_, Context::default_instance());
  converter.FillOutput(*composer_, &output);

  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().tokens_size(), 3);
  EXPECT_EQ(output.result().tokens(0).key(), "きょう");
  EXPECT_EQ(output.result().tokens(0).value(), "今日");
  EXPECT_EQ(output.result().tokens(0).lid(), 100);
  EXPECT_EQ(output.result().tokens(0).rid(), -1);

  EXPECT_EQ(output.result().tokens(1).key(), "は");
  EXPECT_EQ(output.result().tokens(1).value(), "は");
  EXPECT_EQ(output.result().tokens(1).lid(), -1);
  EXPECT_EQ(output.result().tokens(1).rid(), 101);

  EXPECT_EQ(output.result().tokens(2).key(), "はれ");
  EXPECT_EQ(output.result().tokens(2).value(), "晴れ");
  EXPECT_EQ(output.result().tokens(2).lid(), 200);
  EXPECT_EQ(output.result().tokens(2).rid(), 201);
}

TEST_F(EngineConverterTest, ResultTokensWithInnerSegements) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("きょうははれ");
    candidate = segment->add_candidate();
    candidate->key = "きょうははれ";
    candidate->value = "今日は晴れ";
    candidate->content_key = "きょうははれ";
    candidate->content_value = "今日は晴れ";
    candidate->lid = 100;
    candidate->rid = 201;
    candidate->inner_segment_boundary = converter::BuildInnerSegmentBoundary(
        {// len("きょうは"), len("今日"), len("きょう"), len("今日")
         {12, 9, 9, 6},
         // len("はれ"), len("晴れ"), len("はれ"), len("晴れ")
         {6, 6, 6, 6}},
        candidate->key, candidate->value);
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうははれ");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  commands::Output output;
  converter.Commit(*composer_, Context::default_instance());
  converter.FillOutput(*composer_, &output);

  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().tokens_size(), 3);
  EXPECT_EQ(output.result().tokens(0).key(), "きょう");
  EXPECT_EQ(output.result().tokens(0).value(), "今日");
  EXPECT_EQ(output.result().tokens(0).lid(), 100);
  EXPECT_EQ(output.result().tokens(0).rid(), -1);

  EXPECT_EQ(output.result().tokens(1).key(), "は");
  EXPECT_EQ(output.result().tokens(1).value(), "は");
  EXPECT_EQ(output.result().tokens(1).lid(), -1);
  EXPECT_EQ(output.result().tokens(1).rid(), -1);

  EXPECT_EQ(output.result().tokens(2).key(), "はれ");
  EXPECT_EQ(output.result().tokens(2).value(), "晴れ");
  EXPECT_EQ(output.result().tokens(2).lid(), -1);
  EXPECT_EQ(output.result().tokens(2).rid(), 201);
}

TEST_F(EngineConverterTest, CommitContext) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  EXPECT_CALL(*mock_converter, CommitContext(_)).WillOnce(Return());
  converter.CommitContext(*composer_, Context::default_instance());
}

TEST_F(EngineConverterTest, FullSentenceCandidateInConversion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしは");
    converter::Candidate* cand0 = seg0->add_candidate();
    cand0->value = "私";
    cand0->key = "わたし";
    cand0->content_key = "わたし";

    converter::Candidate* cand1 = seg0->add_candidate();
    cand1->value = "私は";
    cand1->key = "わたしは";
    cand1->content_key = "わたしは";
    cand1->converted_segment_count = 2;
    cand1->lid = 10;
    cand1->rid = 20;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("は");
    converter::Candidate* cand2 = seg1->add_candidate();
    cand2->value = "は";
    cand2->key = "は";
    cand2->content_key = "は";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしは");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Default: candidate 0 is focused -> 2 segments rendered
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "私");
    EXPECT_EQ(output.preedit().segment(1).value(), "は");
  }

  // Move candidate to candidate 1 (FULL_SENTENCE)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Now candidate 1 is focused -> 1 segment rendered for the full sentence
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 1);
    EXPECT_EQ(output.preedit().segment(0).value(), "私は");
  }

  // Commit the conversion with candidate 1 (FULL_SENTENCE)
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _)).WillOnce(Return());

  commands::Output output;
  converter.Commit(*composer_, Context::default_instance());
  converter.FillOutput(*composer_, &output);

  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().value(), "私は");
  EXPECT_EQ(output.result().key(), "わたしは");
}

TEST_F(EngineConverterTest, MultiSegmentCandidateAtNonZeroIndex) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("きょう");
    converter::Candidate* cand0 = seg0->add_candidate();
    cand0->value = "今日";
    cand0->key = "きょう";
    cand0->content_key = "きょう";

    Segment* seg1 = segments.add_segment();
    seg1->set_key("はいい");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "は";
    cand1_0->key = "は";
    cand1_0->content_key = "は";

    converter::Candidate* cand1_1 = seg1->add_candidate();
    cand1_1->value = "は良い";
    cand1_1->key = "はいい";
    cand1_1->content_key = "はいい";
    cand1_1->converted_segment_count = 2;

    Segment* seg2 = segments.add_segment();
    seg2->set_key("いい");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "良い";
    cand2_0->key = "いい";
    cand2_0->content_key = "いい";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいい");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Focus segment 1
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();

  // Select candidate 1 on segment 1 (converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 1, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should show 2 segments: seg 0 ("今日", unfocused) and seg 1
  // ("は良い", focused)
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "今日");
    EXPECT_EQ(output.preedit().segment(1).value(), "は良い");
  }
}

TEST_F(EngineConverterTest, ResizeMultiSegmentCandidateWidth) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしの");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "私の";
    cand0_0->key = "わたしの";
    cand0_0->content_key = "わたしの";

    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "私の名前は";
    cand0_1->key = "わたしのなまえは";
    cand0_1->content_key = "わたしのなまえは";
    cand0_1->converted_segment_count = 2;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("なまえは");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "名前は";
    cand1_0->key = "なまえは";
    cand1_0->content_key = "なまえは";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("なかのです");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "中野です";
    cand2_0->key = "なかのです";
    cand2_0->content_key = "なかのです";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("私の名前は", key length = 8)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Shrink segment width by 1.
  // Original segment 0 has key_len = 4, but selected candidate has key_len = 8.
  // Target key length is 8 - 1 = 7, so offset_length should be 7 - 4 = 3.
  EXPECT_CALL(*mock_converter, ResizeSegment(_, _, 0, 3))
      .WillOnce(Return(true));
  converter.SegmentWidthShrink(*composer_);
}

TEST_F(EngineConverterTest, FocusRightAfterMultiSegmentCandidateSelection) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしの");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "私の";
    cand0_0->key = "わたしの";
    cand0_0->content_key = "わたしの";

    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "私の名前は";
    cand0_1->key = "わたしのなまえは";
    cand0_1->content_key = "わたしのなまえは";
    cand0_1->converted_segment_count = 2;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("なまえは");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "名前は";
    cand1_0->key = "なまえは";
    cand1_0->content_key = "なまえは";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("なかのです");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "中野です";
    cand2_0->key = "なかのです";
    cand2_0->content_key = "なかのです";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("私の名前は", converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right. SegmentFix commits segment 0 candidate 1.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();

  // The focused segment should now be "なかのです" (index 2 in the 3-segment
  // list when converter mock does not resize segments). Shrinking this segment
  // should invoke ResizeSegment on index 2 with offset -1.
  EXPECT_CALL(*mock_converter, ResizeSegment(_, _, 2, -1))
      .WillOnce(Return(true));
  converter.SegmentWidthShrink(*composer_);
}

TEST_F(EngineConverterTest, FocusLeftAfterMultiSegmentCandidateSelection) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしの");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "私の";
    cand0_0->key = "わたしの";
    cand0_0->content_key = "わたしの";
    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "私の名前は";
    cand0_1->key = "わたしのなまえは";
    cand0_1->content_key = "わたしのなまえは";
    cand0_1->converted_segment_count = 2;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("なまえは");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "名前は";
    cand1_0->key = "なまえは";
    cand1_0->content_key = "なまえは";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("なかのです");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "中野です";
    cand2_0->key = "なかのです";
    cand2_0->content_key = "なかのです";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("私の名前は", converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right -> moves to "中野です" (index 2).
  // CommitSegmentValue moves candidate to position 0 without erasing segments.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::FIXED_VALUE);
        segs->mutable_conversion_segment(0)->move_candidate(cand_idx, 0);
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 2);

  // Focus left -> moves back to "私の名前は" (index 0) because
  // GetSegmentSpan(0) == 2.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 2, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusLeft();
  EXPECT_EQ(GetSegmentIndex(converter), 0);

  // Check preedit with "私の名前は" selected: [私の名前は] 中野です
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "私の名前は");
    EXPECT_EQ(output.preedit().segment(1).value(), "中野です");
  }

  // Change candidate on segment 0 back to single-segment candidate "私の"
  // (index 1 after move).
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should now restore "名前は": [私の] 名前は 中野です
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 3);
    EXPECT_EQ(output.preedit().segment(0).value(), "私の");
    EXPECT_EQ(output.preedit().segment(1).value(), "名前は");
    EXPECT_EQ(output.preedit().segment(2).value(), "中野です");
  }
}

TEST_F(EngineConverterTest, FocusNavigationWithSpan3Candidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("とうきょう");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "東京";
    cand0_0->key = "とうきょう";
    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "東京都渋谷区";
    cand0_1->key = "とうきょうとしぶやく";
    cand0_1->converted_segment_count = 3;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("と");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "都";
    cand1_0->key = "と";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("しぶやく");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "渋谷区";
    cand2_0->key = "しぶやく";

    Segment* seg3 = segments.add_segment();
    seg3->set_key("に");
    converter::Candidate* cand3_0 = seg3->add_candidate();
    cand3_0->value = "に";
    cand3_0->key = "に";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("とうきょうとしぶやくに");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("東京都渋谷区", converted_segment_count =
  // 3)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right -> moves to "に" (index 3).
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::FIXED_VALUE);
        segs->mutable_conversion_segment(0)->move_candidate(cand_idx, 0);
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 3);

  // Focus left -> moves back to "東京都渋谷区" (index 0) because
  // GetSegmentSpan(0) == 3.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 3, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusLeft();
  EXPECT_EQ(GetSegmentIndex(converter), 0);

  // Check preedit: [東京都渋谷区] に
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "東京都渋谷区");
    EXPECT_EQ(output.preedit().segment(1).value(), "に");
  }

  // Change back to single-segment candidate "東京" (index 1 after move).
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should restore all segments: [東京] 都 渋谷区 に
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 4);
    EXPECT_EQ(output.preedit().segment(0).value(), "東京");
    EXPECT_EQ(output.preedit().segment(1).value(), "都");
    EXPECT_EQ(output.preedit().segment(2).value(), "渋谷区");
    EXPECT_EQ(output.preedit().segment(3).value(), "に");
  }
}

TEST_F(EngineConverterTest,
       FocusNavigationWithMiddleSegmentMultiSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("きょうは");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "今日は";
    cand0_0->key = "きょうは";

    Segment* seg1 = segments.add_segment();
    seg1->set_key("いい");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "良い";
    cand1_0->key = "いい";
    converter::Candidate* cand1_1 = seg1->add_candidate();
    cand1_1->value = "いい天気";
    cand1_1->key = "いいてんき";
    cand1_1->converted_segment_count = 2;

    Segment* seg2 = segments.add_segment();
    seg2->set_key("てんき");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "天気";
    cand2_0->key = "てんき";

    Segment* seg3 = segments.add_segment();
    seg3->set_key("ですね");
    converter::Candidate* cand3_0 = seg3->add_candidate();
    cand3_0->value = "ですね";
    cand3_0->key = "ですね";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Focus right from seg 0 to seg 1.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 1);

  // Select candidate 1 on segment 1 ("いい天気", converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 1, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right -> moves to "ですね" (index 3).
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 1, 1))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(1)->set_segment_type(
            Segment::FIXED_VALUE);
        segs->mutable_conversion_segment(1)->move_candidate(cand_idx, 0);
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 3);

  // Focus left -> moves back to "いい天気" (index 1) because GetSegmentSpan(1)
  // == 2.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 3, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusLeft();
  EXPECT_EQ(GetSegmentIndex(converter), 1);

  // Check preedit: 今日は [いい天気] ですね
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 3);
    EXPECT_EQ(output.preedit().segment(0).value(), "今日は");
    EXPECT_EQ(output.preedit().segment(1).value(), "いい天気");
    EXPECT_EQ(output.preedit().segment(2).value(), "ですね");
  }

  // Change back to single-segment candidate "良い" (index 1 after move).
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 1, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should restore segment 2: 今日は [良い] 天気 ですね
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 4);
    EXPECT_EQ(output.preedit().segment(0).value(), "今日は");
    EXPECT_EQ(output.preedit().segment(1).value(), "良い");
    EXPECT_EQ(output.preedit().segment(2).value(), "天気");
    EXPECT_EQ(output.preedit().segment(3).value(), "ですね");
  }
}

TEST_F(EngineConverterTest, Commit_FullSentenceCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたしは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私は中野です";
  cand0->key = "わたしはなかのです";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("なかのです");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "中野です";
  cand1->key = "なかのです";

  composer_->InsertCharacterPreedit("わたしはなかのです");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));

  // Commit with full-sentence candidate selected on segment 0 (L1441).
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _));
  converter.Commit(*composer_, commands::Context::default_instance());
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().value(), "私は中野です");
}

TEST_F(EngineConverterTest, GetSegmentSpan_TruncatedWhenFocusIsInsideSpan) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("きょうは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "今日は";
  cand0->key = "きょうは";
  cand0->converted_segment_count = 1;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("いいてんき");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "いい天気";
  cand1->key = "いいてんき";
  cand1->converted_segment_count = 2;

  Segment* seg2 = segments.add_segment();
  seg2->set_key("ですね");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "ですね";
  cand2->key = "ですね";
  cand2->converted_segment_count = 1;

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));

  // Initially focus is at seg0.
  EXPECT_EQ(GetSegmentIndex(converter), 0);
  EXPECT_EQ(GetSegmentSpan(converter, 0), 1);
  EXPECT_EQ(GetSegmentSpan(converter, 1), 2);
  EXPECT_EQ(GetSegmentSpan(converter, 2), 1);

  // Focus right from seg0 to seg1, modifying seg0's candidate count to 2.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(0)
            ->mutable_candidate(0)
            ->converted_segment_count = 2;
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 1);

  // When segment_index_ is 1, GetSegmentSpan(0) has current_index(0) <
  // focused_index(1) and 0 + 2 > 1, so span is truncated to 1 - 0 = 1 (L1633).
  EXPECT_EQ(GetSegmentSpan(converter, 0), 1);
  // GetSegmentSpan for current and later segments should return their normal
  // counts.
  EXPECT_EQ(GetSegmentSpan(converter, 1), 2);
  EXPECT_EQ(GetSegmentSpan(converter, 2), 1);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_preedit());
  ASSERT_EQ(output.preedit().segment_size(), 2);
  EXPECT_EQ(output.preedit().segment(0).value(), "今日は");
  EXPECT_EQ(output.preedit().segment(1).value(), "いい天気");
  EXPECT_EQ(output.preedit().segment(1).annotation(),
            commands::Preedit::Segment::HIGHLIGHT);
}

TEST_F(EngineConverterTest, GetPreeditWithMultiSegmentCandidateKey) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたし");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私の名前は";
  cand0->key = "わたしのなまえは";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("のなまえは");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "の名前は";
  cand1->key = "のなまえは";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("なかのです");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "中野です";
  cand2->key = "なかのです";
  cand2->converted_segment_count = 1;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));

  // Multi-segment candidate on segment 0 (span = 2) + single segment 2:
  std::string preedit;
  GetPreedit(converter, 0, 3, &preedit);
  EXPECT_EQ(preedit, "わたしのなまえはなかのです");

  // Partial ranges:
  preedit.clear();
  GetPreedit(converter, 0, 2, &preedit);
  EXPECT_EQ(preedit, "わたしのなまえは");

  preedit.clear();
  GetPreedit(converter, 2, 1, &preedit);
  EXPECT_EQ(preedit, "なかのです");
}

TEST_F(EngineConverterTest, GetPreedit_FallbackWhenCandidateKeyIsEmpty) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたしは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私は";
  cand0->key = "";  // Empty candidate key with converted_segment_count = 2.
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("なかのです");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "中野です";
  cand1->key = "なかのです";
  cand1->converted_segment_count = 1;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));

  // When cand0->key is empty on a 2-span candidate, it falls back to
  // segment(0).key() ("わたしは") and advances span (2), so only "わたしは"
  // is returned for range [0, 2).
  std::string preedit;
  GetPreedit(converter, 0, 2, &preedit);
  EXPECT_EQ(preedit, "わたしは");
}

TEST_F(EngineConverterTest, IsFullSentenceCandidateSelected) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたしは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私は中野です";
  cand0->key = "わたしはなかのです";
  cand0->converted_segment_count = 3;

  converter::Candidate* cand1 = seg0->push_back_candidate();
  cand1->value = "私の名前は";
  cand1->key = "わたしのなまえは";
  cand1->converted_segment_count = 2;

  converter::Candidate* cand2 = seg0->push_back_candidate();
  cand2->value = "私は";
  cand2->key = "わたしは";
  cand2->converted_segment_count = 1;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("なか");
  converter::Candidate* cand1_0 = seg1->push_back_candidate();
  cand1_0->value = "中";
  cand1_0->key = "なか";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("のです");
  converter::Candidate* cand2_0 = seg2->push_back_candidate();
  cand2_0->value = "野です";
  cand2_0->key = "のです";

  composer_->InsertCharacterPreedit("わたしはなかのです");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));

  // 1. Full-sentence candidate covering all 3 segments (cand0, count = 3 >= 3).
  EXPECT_TRUE(IsFullSentenceCandidateSelected(converter));

  // 2. Partial multi-segment candidate (cand1, count = 2 < 3): returns false.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  EXPECT_FALSE(IsFullSentenceCandidateSelected(converter));

  // 3. Single-segment candidate (cand2, count = 1 < 3): returns false.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 2))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  EXPECT_FALSE(IsFullSentenceCandidateSelected(converter));

  // 4. Focus right to segment 1. Now segment_index_ != 0, so returns false.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 2))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 1);
  EXPECT_FALSE(IsFullSentenceCandidateSelected(converter));
}

TEST_F(EngineConverterTest, CommitFirstSegmentFullSentenceCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("きょうは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "今日は良い天気ですね";
  cand0->key = "きょうはいいてんきですね";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("いいてんきですね");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "良い天気ですね";
  cand1->key = "いいてんきですね";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_TRUE(converter.Convert(*composer_));

  // When full-sentence candidate is selected at segment 0, CommitFirstSegment
  // should commit all segments at once via Commit().
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _));

  commands::Context context;
  size_t consumed_key_size = 12345;
  converter.CommitFirstSegment(*composer_, context, &consumed_key_size);
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, 0);
}

TEST_F(EngineConverterTest, CommitFirstSegmentSingleSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("きょうは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "今日は";
  cand0->key = "きょうは";
  cand0->converted_segment_count = 1;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("いいてんきですね");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "良い天気ですね";
  cand1->key = "いいてんきですね";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_TRUE(converter.Convert(*composer_));

  // Single-segment candidate at segment 0 commits only the first segment.
  EXPECT_CALL(*mock_converter, CommitSegments(_, _)).WillOnce(Return(true));

  commands::Context context;
  size_t consumed_key_size = 0;
  converter.CommitFirstSegment(*composer_, context, &consumed_key_size);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, Util::CharsLen("きょうは"));
}


TEST_F(EngineConverterTest, CommitFirstSegmentPartialMultiSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("ここでは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "ここで履物を";
  cand0->key = "ここではきものを";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("きものを");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "着物を";
  cand1->key = "きものを";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("ぬぐ");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "脱ぐ";
  cand2->key = "ぬぐ";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("ここではきものをぬぐ");
  EXPECT_TRUE(converter.Convert(*composer_));

  EXPECT_CALL(*mock_converter, CommitSegments(_, ::testing::ElementsAre(0)))
      .WillOnce([](Segments* segs, absl::Span<const size_t> ids) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::SUBMITTED);
        segs->erase_segments(segs->history_segments_size(), 1);
        return true;
      });

  commands::Context context;
  size_t consumed_key_size = 0;
  converter.CommitFirstSegment(*composer_, context, &consumed_key_size);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, Util::CharsLen("ここではきものを"));

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.result().value(), "ここで履物を");
  EXPECT_EQ(output.result().key(), "ここではきものを");
}

TEST_F(EngineConverterTest, CommitHeadToFocusedSegmentsMultiSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("ここでは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "ここでは";
  cand0->key = "ここでは";
  converter::Candidate* cand0_multi = seg0->push_back_candidate();
  cand0_multi->value = "ここで履物を";
  cand0_multi->key = "ここではきものを";
  cand0_multi->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("きものを");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "着物を";
  cand1->key = "きものを";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("ぬぐ");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "脱ぐ";
  cand2->key = "ぬぐ";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("ここではきものをぬぐ");
  EXPECT_TRUE(converter.Convert(*composer_));
  converter.CandidateMoveToId(1, *composer_);

  EXPECT_CALL(*mock_converter, CommitSegments(_, ::testing::ElementsAre(1)))
      .WillOnce([](Segments* segs, absl::Span<const size_t> ids) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::SUBMITTED);
        segs->erase_segments(segs->history_segments_size(), 1);
        return true;
      });

  commands::Context context;
  size_t consumed_key_size = 0;
  converter.CommitHeadToFocusedSegments(*composer_, context,
                                        &consumed_key_size);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, Util::CharsLen("ここではきものを"));

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.result().value(), "ここで履物を");
  EXPECT_EQ(output.result().key(), "ここではきものを");
}

TEST_F(EngineConverterTest, ConvertWithContext) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  commands::Context context;
  context.set_preceding_text("left_context");
  context.set_following_text("right_context");

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce([&](const ConversionRequest& req, Segments* segments) {
        EXPECT_EQ(req.context().preceding_text(), "left_context");
        EXPECT_EQ(req.context().following_text(), "right_context");
        SetAiueo(segments);
        return true;
      });

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_, context));
}

TEST_F(EngineConverterTest, PredictWithContext) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  commands::Context context;
  context.set_preceding_text("left_context");
  context.set_following_text("right_context");

  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce([&](const ConversionRequest& req,
                    const Segment& previous_suggestions, Segments* segments) {
        EXPECT_EQ(req.context().preceding_text(), "left_context");
        EXPECT_EQ(req.context().following_text(), "right_context");
        SetAiueo(segments);
        return true;
      });

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Predict(*composer_, context));
}

// Mozlumi (Build 89): the fixes of a conversion can be turned off apart from
// the other typo fixes (use_typo_correction_conversion).
TEST_F(EngineConverterTest, NoTypoFixesOnConversionWhenTurnedOff) {
  config_->set_use_typo_correction_conversion(false);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacter("sakanaeotaberu");
  const std::string key = composer_->GetQueryForConversion();
  Segments segments;
  {
    Segment* segment = segments.add_segment();
    segment->set_key(key);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = key;
    candidate->content_key = key;
    candidate->value = key;
    candidate->content_value = key;
    candidate->cost = 20000;
  }
  // Only the conversion itself: no fix is converted or predicted.
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_CALL(*mock_converter, StartPrediction(_, _)).Times(0);
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_,
                                          commands::Context::default_instance());
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment(0).value(), key);
  EXPECT_FALSE(output.typing_correction_available());
}

// Mozlumi (Build 89): the corrected words of a conversion follow the setting
// of conversions, also when the corrected suggestions are turned off.
TEST_F(EngineConverterTest, WordFixesOfConversionIgnoreSuggestionSetting) {
  config_->set_use_typo_correction_suggestion(false);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacter("sunkai");
  const std::string key = composer_->GetQueryForConversion();
  Segments segments;
  {
    Segment* segment = segments.add_segment();
    segment->set_key(key);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = key;
    candidate->content_key = key;
    candidate->value = "寸会";
    candidate->content_value = candidate->value;
  }
  Segments predicted;
  {
    Segment* segment = predicted.add_segment();
    segment->set_key(key);
    converter::Candidate* c = segment->add_candidate();
    c->key = "しんかい";
    c->content_key = c->key;
    c->value = "深海";
    c->content_value = c->value;
    c->attributes |= converter::Attribute::TYPING_CORRECTION;
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(Invoke([&predicted](const ConversionRequest& request,
                                    Segments* result) {
        EXPECT_TRUE(request.config().use_typo_correction_suggestion());
        *result = predicted;
        return true;
      }));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.AddTypingCorrectionCandidates(*composer_,
                                          commands::Context::default_instance());
  converter.CandidateNext(*composer_);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.preedit().segment(0).value(), "深海");
}

// Mozlumi (Build 89): the strength of the typo correction changes how much
// more natural a fix of the sentence has to be (typo_correction_strength;
// margin 5000 / 3000 / 2000 for weak / normal / strong).
TEST_F(EngineConverterTest, TypoCorrectionStrengthChangesSentenceFixes) {
  struct TestCase {
    config::Config::TypoCorrectionStrength strength;
    bool offered;
  };
  constexpr TestCase kTestCases[] = {
      {config::Config::TYPO_CORRECTION_WEAK, false},
      {config::Config::TYPO_CORRECTION_NORMAL, true},
      {config::Config::TYPO_CORRECTION_STRONG, true},
  };
  for (const TestCase& test_case : kTestCases) {
    SCOPED_TRACE(test_case.strength);
    // No learned habits or fixes: only the strength matters.
    config_->set_use_typo_correction_learning(false);
    config_->set_typo_correction_strength(test_case.strength);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    composer::Composer composer(table_, *request_, *config_);
    // "さかなをたべる" with "w" typed as the neighbor "e" (one key, 3000).
    composer.InsertCharacter("sakanaeotaberu");
    // The typed text costs 16000 (2000 per character, just bad enough to be
    // checked). The fix costs 9000 + 3000 = 12000, 4000 less.
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillRepeatedly(
            Invoke([](const ConversionRequest& request, Segments* segments) {
              const std::string key =
                  request.composer().GetQueryForConversion();
              segments->Clear();
              Segment* segment = segments->add_segment();
              segment->set_key(key);
              converter::Candidate* candidate = segment->add_candidate();
              candidate->key = key;
              candidate->content_key = key;
              candidate->value = key == "さかなをたべる" ? "魚を食べる" : key;
              candidate->content_value = candidate->value;
              candidate->cost = key == "さかなをたべる"     ? 9000
                                : key == "さかなえおたべる" ? 16000
                                                            : 20000;
              return true;
            }));
    ASSERT_TRUE(converter.Convert(composer));
    converter.AddTypingCorrectionCandidates(
        composer, commands::Context::default_instance());
    commands::Output output;
    converter.FillOutput(composer, &output);
    EXPECT_EQ(output.typing_correction_available(), test_case.offered);
  }
}

// Mozlumi (Build 89): the Enter fixes can be turned off
// (use_typo_correction_enter).
TEST_F(EngineConverterTest, NoEnterFixesWhenTurnedOff) {
  config_->set_use_typo_correction_enter(false);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacter("dakra");
  const std::string key = composer_->GetQueryForConversion();
  Segments segments;
  {
    Segment* segment = segments.add_segment();
    segment->set_key(key);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = key;
    candidate->content_key = key;
    candidate->value = key;
    candidate->content_value = key;
  }
  // Only the conversion itself: no fix is converted.
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  EXPECT_FALSE(converter.AddStrayRomajiFixes(
      *composer_, commands::Context::default_instance()));
}

// Mozlumi (Build 92): no typo fixes in kana input. Its raw string is the
// keys of the kana layout ("q" for た), not romaji.
TEST_F(EngineConverterTest, NoTypoFixesInKanaInput) {
  config_->set_preedit_method(config::Config::KANA);
  const auto make_segments = [](absl::string_view key, int cost) {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key(key);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = std::string(key);
    candidate->content_key = std::string(key);
    candidate->value = std::string(key);
    candidate->content_value = std::string(key);
    candidate->cost = cost;
    return segments;
  };
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    composer::Composer composer(table_, *request_, *config_);
    composer.InsertCharacter("sakanaeotaberu");
    // Only the conversion itself: no fix is converted or predicted.
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(make_segments(
                            composer.GetQueryForConversion(), 16000)),
                        Return(true)));
    EXPECT_CALL(*mock_converter, StartPrediction(_, _)).Times(0);
    ASSERT_TRUE(converter.Convert(composer));
    converter.AddTypingCorrectionCandidates(
        composer, commands::Context::default_instance());
    commands::Output output;
    converter.FillOutput(composer, &output);
    EXPECT_FALSE(output.typing_correction_available());
  }
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    composer::Composer composer(table_, *request_, *config_);
    composer.InsertCharacter("dakra");
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(make_segments(
                            composer.GetQueryForConversion(), 0)),
                        Return(true)));
    ASSERT_TRUE(converter.Convert(composer));
    EXPECT_FALSE(converter.AddStrayRomajiFixes(
        composer, commands::Context::default_instance()));
  }
}

// Mozlumi (Build 89): right after a conversion, the selection shortcuts are
// not used until the candidate is moved (candidate_shortcut_only_after_move).
// Mozlumi shows the candidate list on the first conversion.
TEST_F(EngineConverterTest, CandidateShortcutOnlyAfterMove) {
  for (const bool only_after_move : {true, false}) {
    SCOPED_TRACE(only_after_move);
    config_->set_candidate_shortcut_only_after_move(only_after_move);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    converter.set_selection_shortcut(config::Config::SHORTCUT_123456789);
    composer::Composer composer(table_, *request_, *config_);
    composer.InsertCharacterPreedit("あいうえお");
    Segments segments;
    SetAiueo(&segments);
    FillT13Ns(&segments, &composer);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    ASSERT_TRUE(converter.Convert(composer));
    converter.SetCandidateListVisible(true);
    // Build 92: the shortcut labels are shown only when they are used.
    const auto has_shortcut_labels = [&] {
      commands::Output output;
      converter.FillOutput(composer, &output);
      return output.has_candidate_window() &&
             output.candidate_window().candidate_size() > 0 &&
             output.candidate_window().candidate(0).annotation().has_shortcut();
    };
    EXPECT_EQ(has_shortcut_labels(), !only_after_move);
    EXPECT_EQ(converter.CandidateMoveToShortcut('2'), !only_after_move);
    if (only_after_move) {
      // Moved, and back to the first candidate: the shortcut selects.
      converter.CandidateNext(composer);
      converter.CandidatePrev();
      EXPECT_TRUE(has_shortcut_labels());
      EXPECT_TRUE(converter.CandidateMoveToShortcut('2'));
    }
    commands::Output output;
    converter.FillOutput(composer, &output);
    EXPECT_EQ(output.preedit().segment(0).value(), "アイウエオ");
  }
}

// Mozlumi (Build 92): after a partial commit, the next segment is not moved
// yet.
TEST_F(EngineConverterTest, CandidateShortcutNotMovedAfterPartialCommit) {
  config_->set_candidate_shortcut_only_after_move(true);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  converter.set_selection_shortcut(config::Config::SHORTCUT_123456789);
  composer_->InsertCharacterPreedit("かまぼこのいんぼう");
  Segments segments;
  SetKamaboko(&segments);
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));

  // Moved in the first segment.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  EXPECT_CALL(*mock_converter, CommitSegments(_, _))
      .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  size_t size = 0;
  converter.CommitFirstSegment(*composer_, Context::default_instance(), &size);
  ASSERT_TRUE(converter.IsActive());
  converter.SetCandidateListVisible(true);
  EXPECT_FALSE(converter.CandidateMoveToShortcut('2'));
}

}  // namespace engine
}  // namespace mozc
