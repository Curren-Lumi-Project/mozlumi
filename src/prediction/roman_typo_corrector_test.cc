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

#include "prediction/roman_typo_corrector.h"

#include <memory>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "composer/composer.h"
#include "composer/query.h"
#include "composer/table.h"
#include "config/config_handler.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_mock.h"
#include "dictionary/dictionary_token.h"
#include "prediction/typo_habit_store.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "request/options.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace prediction {
namespace {

using ::mozc::dictionary::MockDictionary;
using ::testing::_;
using ::testing::Return;

class RomanTypoCorrectorTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    config::ConfigHandler::GetDefaultConfig(&config_);
    config_.set_use_typing_correction(true);
    table_ = std::make_shared<composer::Table>();
    table_->InitializeWithRequestAndConfig(request_, config_);
    ON_CALL(dictionary_, HasKey(_)).WillByDefault(Return(false));
  }

  ConversionRequest MakeRequest(absl::string_view romaji,
                                ConversionRequest::RequestType type =
                                    ConversionRequest::PREDICTION) {
    composer_ = std::make_unique<composer::Composer>(table_, request_, config_);
    composer_->InsertCharacter(std::string(romaji));
    return ConversionRequestBuilder()
        .SetComposer(*composer_)
        .SetRequest(request_)
        .SetContext(context_)
        .SetConfig(config_)
        .SetRequestType(type)
        .SetKey(composer_->GetQueryForPrediction())
        .Build();
  }

  commands::Request request_;
  commands::Context context_;
  config::Config config_;
  std::shared_ptr<composer::Table> table_;
  std::unique_ptr<composer::Composer> composer_;
  ::testing::NiceMock<MockDictionary> dictionary_;
};

TEST_F(RomanTypoCorrectorTest, CorrectsSunkaiToShinkai) {
  ON_CALL(dictionary_, HasKey(absl::string_view("しんかい")))
      .WillByDefault(Return(true));
  RomanTypoCorrector corrector(dictionary_);
  const std::vector<composer::TypeCorrectedQuery> queries =
      corrector.Correct(MakeRequest("sunkai"));
  ASSERT_FALSE(queries.empty());
  EXPECT_EQ(queries[0].correction, "しんかい");
  EXPECT_EQ(queries[0].type, composer::TypeCorrectedQuery::CORRECTION);
  EXPECT_LT(queries[0].bias, 0.0f);
}

TEST_F(RomanTypoCorrectorTest, CorrectsInvalidRomaji) {
  // "kqisya" leaves "kq" unconverted ("kqいしゃ").
  ON_CALL(dictionary_, HasKey(absl::string_view("かいしゃ")))
      .WillByDefault(Return(true));
  RomanTypoCorrector corrector(dictionary_);
  const std::vector<composer::TypeCorrectedQuery> queries =
      corrector.Correct(MakeRequest("kqisya"));
  ASSERT_FALSE(queries.empty());
  EXPECT_EQ(queries[0].correction, "かいしゃ");
}

TEST_F(RomanTypoCorrectorTest, DoesNotCorrectPrefixOfValidWord) {
  // "すんか" is a prefix of a dictionary word: the user may still be typing.
  ON_CALL(dictionary_, HasKey(absl::string_view("しんか")))
      .WillByDefault(Return(true));
  ON_CALL(dictionary_, LookupPredictive(absl::string_view("すんか"), _, _))
      .WillByDefault([](absl::string_view key, const ConversionOptions&,
                        dictionary::DictionaryInterface::Callback* callback) {
        dictionary::Token token;
        token.key = std::string(key);
        token.value = "寸暇";
        callback->OnToken(key, key, token);
      });
  RomanTypoCorrector corrector(dictionary_);
  EXPECT_TRUE(corrector.Correct(MakeRequest("sunka")).empty());
}

TEST_F(RomanTypoCorrectorTest, CorrectsPrefixOfOnlyRareWords) {
  // "すんかい" is only a prefix of a rare word ("スンカイ駅").
  ON_CALL(dictionary_, HasKey(absl::string_view("しんかい")))
      .WillByDefault(Return(true));
  ON_CALL(dictionary_, LookupPredictive(absl::string_view("すんかい"), _, _))
      .WillByDefault([](absl::string_view key, const ConversionOptions&,
                        dictionary::DictionaryInterface::Callback* callback) {
        dictionary::Token token;
        token.key = "すんかいえき";
        token.value = "スンカイ駅";
        token.cost = 8449;
        callback->OnToken(token.key, token.key, token);
      });
  RomanTypoCorrector corrector(dictionary_);
  const std::vector<composer::TypeCorrectedQuery> queries =
      corrector.Correct(MakeRequest("sunkai"));
  ASSERT_FALSE(queries.empty());
  EXPECT_EQ(queries[0].correction, "しんかい");
}

TEST_F(RomanTypoCorrectorTest, DoesNotCorrectValidWord) {
  EXPECT_CALL(dictionary_, HasKey(absl::string_view("しんかい")))
      .WillOnce(Return(true));
  RomanTypoCorrector corrector(dictionary_);
  EXPECT_TRUE(corrector.Correct(MakeRequest("sinkai")).empty());
}

TEST_F(RomanTypoCorrectorTest, DisabledByConfig) {
  config_.set_use_typing_correction(false);
  EXPECT_CALL(dictionary_, HasKey(_)).Times(0);
  RomanTypoCorrector corrector(dictionary_);
  EXPECT_TRUE(corrector.Correct(MakeRequest("sunkai")).empty());
}

TEST_F(RomanTypoCorrectorTest, DisabledForConversion) {
  EXPECT_CALL(dictionary_, HasKey(_)).Times(0);
  RomanTypoCorrector corrector(dictionary_);
  EXPECT_TRUE(
      corrector.Correct(MakeRequest("sunkai", ConversionRequest::CONVERSION))
          .empty());
}

TEST_F(RomanTypoCorrectorTest, ReturnsAtMostMaxQueries) {
  ON_CALL(dictionary_, HasKey(_)).WillByDefault(Return(true));
  // The original key itself must not be a word.
  ON_CALL(dictionary_, HasKey(absl::string_view("すんかい")))
      .WillByDefault(Return(false));
  RomanTypoCorrector corrector(dictionary_);
  EXPECT_EQ(corrector.Correct(MakeRequest("sunkai")).size(),
            RomanTypoCorrector::kMaxQueries);
}

TEST_F(RomanTypoCorrectorTest, CorrectsTwoTyposOnlyOnPrediction) {
  // "kikqnsua": "a" -> "q" and "y" -> "u" (きかんしゃ).
  ON_CALL(dictionary_, HasKey(absl::string_view("きかんしゃ")))
      .WillByDefault(Return(true));
  TypoHabitStore store("");
  RomanTypoCorrector corrector(dictionary_, &store);
  EXPECT_TRUE(
      corrector.Correct(MakeRequest("kikqnsua", ConversionRequest::SUGGESTION))
          .empty());
  const std::vector<composer::TypeCorrectedQuery> queries =
      corrector.Correct(MakeRequest("kikqnsua"));
  ASSERT_FALSE(queries.empty());
  EXPECT_EQ(queries[0].correction, "きかんしゃ");
}

TEST_F(RomanTypoCorrectorTest, LearnedHabitRanksFirst) {
  // "sunkai" -> "sinkai" (しんかい, vowel typo) is more plausible than
  // "sunmai" (すんまい, "m" typed as "k") until the latter is learned.
  ON_CALL(dictionary_, HasKey(absl::string_view("しんかい")))
      .WillByDefault(Return(true));
  ON_CALL(dictionary_, HasKey(absl::string_view("すんまい")))
      .WillByDefault(Return(true));
  TypoHabitStore store("");
  RomanTypoCorrector corrector(dictionary_, &store);
  std::vector<composer::TypeCorrectedQuery> queries =
      corrector.Correct(MakeRequest("sunkai"));
  ASSERT_GE(queries.size(), 2);
  EXPECT_EQ(queries[0].correction, "しんかい");

  for (int i = 0; i < 3; ++i) {
    EXPECT_TRUE(store.LearnCommitted("sunkai", "すんまい"));
  }
  EXPECT_EQ(store.Count("s:mk"), 3);
  queries = corrector.Correct(MakeRequest("sunkai"));
  ASSERT_FALSE(queries.empty());
  EXPECT_EQ(queries[0].correction, "すんまい");
}

// Mozlumi (Build 69): the learned habits follow the rules of the user
// history. They are not used in incognito mode or when learning is off.
TEST_F(RomanTypoCorrectorTest, HabitsAreNotUsedInIncognitoOrNoHistory) {
  ON_CALL(dictionary_, HasKey(absl::string_view("しんかい")))
      .WillByDefault(Return(true));
  ON_CALL(dictionary_, HasKey(absl::string_view("すんまい")))
      .WillByDefault(Return(true));
  TypoHabitStore store("");
  RomanTypoCorrector corrector(dictionary_, &store);
  ASSERT_GE(corrector.Correct(MakeRequest("sunkai")).size(), 2);
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(store.LearnCommitted("sunkai", "すんまい"));
  }
  std::vector<composer::TypeCorrectedQuery> queries =
      corrector.Correct(MakeRequest("sunkai"));
  ASSERT_FALSE(queries.empty());
  EXPECT_EQ(queries[0].correction, "すんまい");

  config_.set_incognito_mode(true);
  queries = corrector.Correct(MakeRequest("sunkai"));
  ASSERT_FALSE(queries.empty());
  EXPECT_EQ(queries[0].correction, "しんかい");

  config_.set_incognito_mode(false);
  config_.set_history_learning_level(config::Config::NO_HISTORY);
  queries = corrector.Correct(MakeRequest("sunkai"));
  ASSERT_FALSE(queries.empty());
  EXPECT_EQ(queries[0].correction, "しんかい");

  // Read-only still uses what was learned.
  config_.set_history_learning_level(config::Config::READ_ONLY);
  queries = corrector.Correct(MakeRequest("sunkai"));
  ASSERT_FALSE(queries.empty());
  EXPECT_EQ(queries[0].correction, "すんまい");
}

// Mozlumi (Build 69): the habits are learned only at the default learning
// level, and not in incognito mode or private input.
TEST_F(RomanTypoCorrectorTest, HabitsAreLearnedOnlyByDefault) {
  ON_CALL(dictionary_, HasKey(absl::string_view("しんかい")))
      .WillByDefault(Return(true));
  ON_CALL(dictionary_, HasKey(absl::string_view("すんまい")))
      .WillByDefault(Return(true));
  {
    TypoHabitStore store("");
    RomanTypoCorrector corrector(dictionary_, &store);
    corrector.Correct(MakeRequest("sunkai"));
    EXPECT_TRUE(store.LearnCommitted("sunkai", "すんまい"));
  }
  {
    SCOPED_TRACE("incognito");
    config_.set_incognito_mode(true);
    TypoHabitStore store("");
    RomanTypoCorrector corrector(dictionary_, &store);
    corrector.Correct(MakeRequest("sunkai"));
    EXPECT_FALSE(store.LearnCommitted("sunkai", "すんまい"));
    config_.set_incognito_mode(false);
  }
  for (const config::Config::HistoryLearningLevel level :
       {config::Config::READ_ONLY, config::Config::NO_HISTORY}) {
    SCOPED_TRACE(level);
    config_.set_history_learning_level(level);
    TypoHabitStore store("");
    RomanTypoCorrector corrector(dictionary_, &store);
    corrector.Correct(MakeRequest("sunkai"));
    EXPECT_FALSE(store.LearnCommitted("sunkai", "すんまい"));
  }
  config_.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  {
    SCOPED_TRACE("private input");
    context_.set_is_private_input(true);
    TypoHabitStore store("");
    RomanTypoCorrector corrector(dictionary_, &store);
    corrector.Correct(MakeRequest("sunkai"));
    EXPECT_FALSE(store.LearnCommitted("sunkai", "すんまい"));
    context_.set_is_private_input(false);
  }
}

// Mozlumi (Build 89): the corrected suggestions can be turned off by
// themselves (use_typo_correction_suggestion).
TEST_F(RomanTypoCorrectorTest, DisabledBySuggestionSetting) {
  config_.set_use_typo_correction_suggestion(false);
  EXPECT_CALL(dictionary_, HasKey(_)).Times(0);
  RomanTypoCorrector corrector(dictionary_);
  EXPECT_TRUE(corrector.Correct(MakeRequest("sunkai")).empty());
}

// Mozlumi (Build 89): with the typo learning off
// (use_typo_correction_learning), the habits are neither used nor learned.
TEST_F(RomanTypoCorrectorTest, HabitsAreNotUsedOrLearnedWhenLearningIsOff) {
  ON_CALL(dictionary_, HasKey(absl::string_view("しんかい")))
      .WillByDefault(Return(true));
  ON_CALL(dictionary_, HasKey(absl::string_view("すんまい")))
      .WillByDefault(Return(true));
  {
    TypoHabitStore store("");
    RomanTypoCorrector corrector(dictionary_, &store);
    ASSERT_GE(corrector.Correct(MakeRequest("sunkai")).size(), 2);
    for (int i = 0; i < 3; ++i) {
      ASSERT_TRUE(store.LearnCommitted("sunkai", "すんまい"));
    }
    std::vector<composer::TypeCorrectedQuery> queries =
        corrector.Correct(MakeRequest("sunkai"));
    ASSERT_FALSE(queries.empty());
    EXPECT_EQ(queries[0].correction, "すんまい");

    config_.set_use_typo_correction_learning(false);
    queries = corrector.Correct(MakeRequest("sunkai"));
    ASSERT_FALSE(queries.empty());
    EXPECT_EQ(queries[0].correction, "しんかい");
  }
  {
    TypoHabitStore store("");
    RomanTypoCorrector corrector(dictionary_, &store);
    corrector.Correct(MakeRequest("sunkai"));
    EXPECT_FALSE(store.LearnCommitted("sunkai", "すんまい"));
  }
}

}  // namespace
}  // namespace prediction
}  // namespace mozc
