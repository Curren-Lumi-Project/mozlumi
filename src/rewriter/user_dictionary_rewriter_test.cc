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

#include "rewriter/user_dictionary_rewriter.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_mock.h"
#include "dictionary/dictionary_token.h"
#include "engine/engine.h"
#include "engine/mock_data_engine_factory.h"
#include "engine/modules.h"
#include "protocol/commands.pb.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "request/conversion_request.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace {

void AddCandidate(std::string value, const bool is_user_dictionary,
                  Segments* segments) {
  Segment* seg = nullptr;
  if (segments->segments_size() == 0) {
    seg = segments->push_back_segment();
    seg->set_key("test");
  } else {
    seg = segments->mutable_segment(0);
  }
  converter::Candidate* candidate = seg->add_candidate();
  candidate->key = value;
  candidate->content_key = value;
  candidate->value = value;
  candidate->content_value = std::move(value);
  if (is_user_dictionary) {
    candidate->attributes |= converter::Attribute::USER_DICTIONARY;
  }
}

std::string GetCandidates(const Segments& segments) {
  CHECK_EQ(1, segments.segments_size());
  const Segment& seg = segments.segment(0);
  std::vector<std::string> results;
  for (size_t i = 0; i < seg.candidates_size(); ++i) {
    results.push_back(seg.candidate(i).value);
  }
  return absl::StrJoin(results, " ");
}

class UserDictionaryRewriterTest : public testing::TestWithTempUserProfile {};

class ExactUserDictionaryTest : public UserDictionaryRewriterTest {
 protected:
  ExactUserDictionaryTest() { AddCandidate("0", false, &segments_); }

  bool Rewrite(
      ConversionRequest::RequestType type = ConversionRequest::CONVERSION) {
    const ConversionRequest request = ConversionRequestBuilder()
                                          .SetRequest(request_)
                                          .SetContext(context_)
                                          .SetOptions(options_)
                                          .SetRequestType(type)
                                          .SetKey("test")
                                          .Build();
    EXPECT_FALSE(request.request().mixed_conversion());
    return UserDictionaryRewriter(dictionary_).Rewrite(request, &segments_);
  }

  void ReturnEntries(int count) {
    EXPECT_CALL(dictionary_, LookupExact(::testing::_, ::testing::_))
        .WillOnce([count](absl::string_view key,
                          dictionary::DictionaryInterface::Callback* cb) {
          using Callback = dictionary::DictionaryInterface::Callback;
          for (int i = 1; i <= count; ++i) {
            dictionary::Token token(key, std::to_string(i), 8123, 17, 17,
                                    dictionary::Token::USER_DICTIONARY);
            if (cb->OnToken(key, key, token) == Callback::TRAVERSE_DONE) break;
          }
        });
  }

  ConversionRequest::Options options_;
  commands::Request request_;
  commands::Context context_;
  ::testing::NiceMock<dictionary::MockUserDictionary> dictionary_;
  Segments segments_;
};

TEST_F(ExactUserDictionaryTest, RestoresMissingEntryAfterEnumerationCutoff) {
  for (int i = 0; i < 34; ++i) {
    AddCandidate(std::to_string(100 + i), false, &segments_);
  }
  ReturnEntries(1);
  ASSERT_TRUE(Rewrite());
  const Segment& first = segments_.conversion_segment(0);
  ASSERT_EQ(first.candidates_size(), 36);
  EXPECT_TRUE(first.candidate(0).value == "0");
  EXPECT_TRUE(first.candidate(1).value == "1");
  EXPECT_TRUE(first.candidate(1).attributes & converter::Attribute::USER_DICTIONARY);
  EXPECT_EQ(first.candidate(1).cost, 8123);
  for (int i = 0; i < 34; ++i) {
    EXPECT_TRUE(first.candidate(i + 2).value == std::to_string(100 + i));
  }
}

TEST_F(ExactUserDictionaryTest, CapCountsOnlyMissingEntries) {
  AddCandidate("2", true, &segments_);
  AddCandidate("1", true, &segments_);
  AddCandidate("99", false, &segments_);
  ReturnEntries(300);
  ASSERT_TRUE(Rewrite());
  const Segment& first = segments_.conversion_segment(0);
  ASSERT_EQ(first.candidates_size(), 14);
  EXPECT_TRUE(first.candidate(1).value == "2");
  EXPECT_TRUE(first.candidate(2).value == "1");
  for (int i = 3; i <= 12; ++i) {
    EXPECT_TRUE(first.candidate(i).value == std::to_string(i));
  }
  EXPECT_TRUE(first.candidate(13).value == "99");
}

TEST_F(ExactUserDictionaryTest, EmptyOrUnmatchedDictionaryLeavesListIntact) {
  AddCandidate("2", false, &segments_);
  ReturnEntries(0);
  EXPECT_FALSE(Rewrite());
  EXPECT_EQ(segments_.conversion_segment(0).candidates_size(), 2);
}

TEST_F(ExactUserDictionaryTest, SuppressedEntryDoesNotReturn) {
  ReturnEntries(1);
  EXPECT_CALL(dictionary_, IsSuppressedEntry(::testing::_, ::testing::_))
      .WillOnce(::testing::Return(true));
  EXPECT_FALSE(Rewrite());
  EXPECT_EQ(segments_.conversion_segment(0).candidates_size(), 1);
}

TEST_F(ExactUserDictionaryTest, WholeReadingCoversAllSegments) {
  segments_.mutable_conversion_segment(0)->set_key("te");
  Segment* last = segments_.push_back_segment();
  last->set_key("st");
  last->add_candidate()->value = "9";
  ReturnEntries(1);
  ASSERT_TRUE(Rewrite());
  const Segment& first = segments_.conversion_segment(0);
  ASSERT_EQ(first.candidates_size(), 2);
  EXPECT_EQ(first.candidate(1).effective_converted_segment_count(), 2);
  EXPECT_EQ(last->candidates_size(), 1);
}

TEST_F(ExactUserDictionaryTest, NoLookupForPredictionPasswordOrPartialInput) {
  EXPECT_CALL(dictionary_, LookupExact(::testing::_, ::testing::_)).Times(0);
  EXPECT_FALSE(Rewrite(ConversionRequest::PREDICTION));
  context_.set_input_field_type(commands::Context::PASSWORD);
  EXPECT_FALSE(Rewrite());
  context_.Clear();
  segments_.mutable_conversion_segment(0)->set_key("te");
  EXPECT_FALSE(Rewrite());
}

TEST_F(ExactUserDictionaryTest, NoLookupInPrivateOrResizedConversion) {
  EXPECT_CALL(dictionary_, LookupExact(::testing::_, ::testing::_)).Times(0);
  request_.set_is_incognito_mode(true);
  EXPECT_FALSE(Rewrite());
  request_.Clear();
  options_.used_in_predictor_realtime_conversion = true;
  EXPECT_FALSE(Rewrite());
  options_.used_in_predictor_realtime_conversion = false;
  segments_.set_resized(true);
  EXPECT_FALSE(Rewrite());
  EXPECT_EQ(GetCandidates(segments_), "0");
}

TEST_F(ExactUserDictionaryTest, WorksWithoutConversionHistory) {
  options_.enable_user_history_for_conversion = false;
  ReturnEntries(1);
  EXPECT_TRUE(Rewrite());
  EXPECT_EQ(GetCandidates(segments_), "0 1");
}

TEST_F(UserDictionaryRewriterTest, CommitOnlyEligibleWholeReading) {
  using Dictionary = user_dictionary::UserDictionary;
  auto engine = MockDataEngineFactory::Create().value();
  auto& dictionary = engine->GetModulesForTesting().GetUserDictionary();
  dictionary.WaitForReloader();
  UserDictionaryRewriter rewriter(dictionary);
  const ConversionRequest request = ConversionRequestBuilder()
                                        .SetRequestType(ConversionRequest::CONVERSION)
                                        .SetKey("ぬぽらむ")
                                        .Build();
  Segments segments;
  AddCandidate("星綿", false, &segments);
  AddCandidate("星雫", false, &segments);
  segments.mutable_segment(0)->set_key("ぬぽ");
  Segment* last = segments.push_back_segment();
  last->set_key("らむ");
  last->add_candidate()->value = "澄羽";

  user_dictionary::UserDictionaryStorage storage;
  auto* words = storage.add_dictionaries();
  words->set_name("星綿帳");
  ASSERT_TRUE(dictionary.Load(storage));
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  ASSERT_EQ(segments.segment(0).candidates_size(), 2);
  EXPECT_EQ(segments.segment(0).candidate(0).value, "星綿");
  EXPECT_EQ(segments.segment(0).candidate(1).value, "星雫");

  auto add = [&](const char* key, const char* value, Dictionary::PosType pos) {
    auto* entry = words->add_entries();
    entry->set_key(key);
    entry->set_value(value);
    entry->set_pos(pos);
  };
  add("ぬぽらむる", "星綿灯", Dictionary::NOUN);
  add("ぬぽらむ", "星綿晶", Dictionary::SUGGESTION_ONLY);
  add("ぬぽらむ", "星綿雲", Dictionary::NOUN);
  add("ぬぽらむ", "星綿雲", Dictionary::SUPPRESSION_WORD);
  ASSERT_TRUE(dictionary.Load(storage));
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  ASSERT_EQ(segments.segment(0).candidates_size(), 2);

  add("ぬぽらむ", "星綿澄羽", Dictionary::NOUN);
  ASSERT_TRUE(dictionary.Load(storage));
  ASSERT_TRUE(rewriter.Rewrite(request, &segments));
  ASSERT_EQ(segments.segment(0).candidates_size(), 3);
  EXPECT_EQ(segments.segment(0).candidate(0).value, "星綿");
  EXPECT_EQ(segments.segment(0).candidate(1).value, "星綿澄羽");
  EXPECT_EQ(segments.segment(0).candidate(2).value, "星雫");
  ASSERT_TRUE(engine->GetConverter()->CommitSegments(&segments, {1}));
  ASSERT_EQ(segments.segments_size(), 1);
  EXPECT_EQ(segments.segment(0).key(), "ぬぽらむ");
  EXPECT_EQ(segments.segment(0).candidate(0).value, "星綿澄羽");
}

TEST_F(UserDictionaryRewriterTest, RewriteTest) {
  dictionary::MockUserDictionary dictionary;
  UserDictionaryRewriter rewriter(dictionary);
  const ConversionRequest request;

  {
    Segments segments;
    AddCandidate("1", false, &segments);
    AddCandidate("2", false, &segments);
    AddCandidate("3", false, &segments);
    AddCandidate("4", false, &segments);
    AddCandidate("5", false, &segments);
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(GetCandidates(segments), "1 2 3 4 5");
  }

  {
    Segments segments;
    AddCandidate("1", true, &segments);
    AddCandidate("2", false, &segments);
    AddCandidate("3", false, &segments);
    AddCandidate("4", false, &segments);
    AddCandidate("5", false, &segments);
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(GetCandidates(segments), "1 2 3 4 5");
  }

  {
    Segments segments;
    AddCandidate("1", false, &segments);
    AddCandidate("2", true, &segments);
    AddCandidate("3", false, &segments);
    AddCandidate("4", false, &segments);
    AddCandidate("5", false, &segments);
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(GetCandidates(segments), "1 2 3 4 5");
  }

  {
    Segments segments;
    AddCandidate("1", false, &segments);
    AddCandidate("2", false, &segments);
    AddCandidate("3", true, &segments);
    AddCandidate("4", false, &segments);
    AddCandidate("5", false, &segments);
    EXPECT_TRUE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(GetCandidates(segments), "1 3 2 4 5");
  }
  {
    Segments segments;
    AddCandidate("1", false, &segments);
    AddCandidate("2", false, &segments);
    AddCandidate("3", true, &segments);
    AddCandidate("4", true, &segments);
    AddCandidate("5", false, &segments);
    EXPECT_TRUE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(GetCandidates(segments), "1 3 4 2 5");
  }
  {
    Segments segments;
    AddCandidate("1", false, &segments);
    AddCandidate("2", true, &segments);
    AddCandidate("3", true, &segments);
    AddCandidate("4", true, &segments);
    AddCandidate("5", false, &segments);
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(GetCandidates(segments), "1 2 3 4 5");
  }
  {
    Segments segments;
    AddCandidate("1", true, &segments);
    AddCandidate("2", true, &segments);
    AddCandidate("3", true, &segments);
    AddCandidate("4", true, &segments);
    AddCandidate("5", true, &segments);
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(GetCandidates(segments), "1 2 3 4 5");
  }
  {
    Segments segments;
    AddCandidate("1", true, &segments);
    AddCandidate("2", false, &segments);
    AddCandidate("3", false, &segments);
    AddCandidate("4", true, &segments);
    AddCandidate("5", false, &segments);
    EXPECT_TRUE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(GetCandidates(segments), "1 4 2 3 5");
  }
}

}  // namespace
}  // namespace mozc
