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

#include "session/zenz_segment_projection.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "testing/gunit.h"

namespace mozc::session {
namespace {

TEST(ZenzSegmentProjectionTest, SpaceKeepsSeparatorsWithTheirSegments) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"(はんえい)", "（反映）"}, {"の", "の"}, {"しちょう?", "視聴？"}};
  const auto projection = ProjectZenzValueToMozcSegments(
      baseline, "(はんえい)のしちょう?", "（繁栄）の試聴？",
      ZenzProjectionMode::kSpaceConversion);
  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 3);
  EXPECT_EQ(projection.segments[0].key, "(はんえい)");
  EXPECT_EQ(projection.segments[0].zenz_value, "（繁栄）");
  EXPECT_FALSE(projection.segments[1].changed);
  EXPECT_EQ(projection.segments[2].key, "しちょう?");
  EXPECT_EQ(projection.segments[2].zenz_value, "試聴？");

  // Learning still treats these three separators as standalone units.
  const auto learning = ProjectZenzValueToMozcSegments(
      baseline, "(はんえい)のしちょう?", "（繁栄）の試聴？");
  ASSERT_TRUE(learning.success);
  ASSERT_EQ(learning.segments.size(), 6);
  EXPECT_EQ(learning.segments[1].key, "はんえい");
  EXPECT_EQ(learning.segments[4].key, "しちょう");
}

TEST(ZenzSegmentProjectionTest, ProjectsSingleChangedSegmentBetweenAnchors) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"とうきょう", "東京"}, {"に", "に"}, {"いく", "行く"}};

  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline, "とうきょうにいく", "Tokyoに行く");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 3);
  EXPECT_EQ(projection.segments[0].zenz_value, "Tokyo");
  EXPECT_TRUE(projection.segments[0].changed);
  EXPECT_TRUE(projection.segments[0].boundary_known);
  EXPECT_EQ(projection.segments[1].zenz_value, "に");
  EXPECT_FALSE(projection.segments[1].changed);
  EXPECT_EQ(projection.segments[2].zenz_value, "行く");
  EXPECT_FALSE(projection.segments[2].changed);
}

TEST(ZenzSegmentProjectionTest, ProjectsSingleSegmentRewrite) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"とうきょうにいく", "東京にいく"}};

  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline, "とうきょうにいく", "Tokyoに行く");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 1);
  EXPECT_EQ(projection.segments[0].zenz_value, "Tokyoに行く");
  EXPECT_TRUE(projection.segments[0].changed);
  EXPECT_TRUE(projection.segments[0].boundary_known);
}

TEST(ZenzSegmentProjectionTest, SplitsAdjacentChangedSegmentsAtKanaEndings) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"ふぁいるを", "ファイルを"},
      {"どうきしてたら", "動悸してたら"},
      {"どうきがしてきた", "動機がしてきた"}};

  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline, "ふぁいるをどうきしてたらどうきがしてきた",
      "ファイルを同期してたら動悸がしてきた");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 3);
  EXPECT_FALSE(projection.segments[0].changed);
  EXPECT_EQ(projection.segments[1].key, "どうきしてたら");
  EXPECT_EQ(projection.segments[1].zenz_value, "同期してたら");
  EXPECT_TRUE(projection.segments[1].changed);
  EXPECT_TRUE(projection.segments[1].boundary_known);
  EXPECT_EQ(projection.segments[2].key, "どうきがしてきた");
  EXPECT_EQ(projection.segments[2].zenz_value, "動悸がしてきた");
  EXPECT_TRUE(projection.segments[2].changed);
  EXPECT_TRUE(projection.segments[2].boundary_known);
}

TEST(ZenzSegmentProjectionTest, KeepsAggregateWhenTheKanaEndingIsAmbiguous) {
  // "を" is found twice in the Zenz value: the boundary is not guessed.
  const std::vector<ZenzBaselineSegment> baseline = {
      {"きかいを", "機会を"}, {"きかいをつかう", "奇怪を使う"}};

  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline, "きかいをきかいをつかう", "機械を機械を使う");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 1);
  EXPECT_FALSE(projection.segments[0].boundary_known);
}

TEST(ZenzSegmentProjectionTest,
     PreservesAmbiguousAdjacentChangedSegmentsAsUnresolvedAggregate) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"とうきょう", "東京"}, {"おおさか", "大阪"}};

  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline, "とうきょうおおさか", "TokyoOsaka");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 1);
  EXPECT_EQ(projection.segments[0].key, "とうきょうおおさか");
  EXPECT_EQ(projection.segments[0].mozc_value, "東京大阪");
  EXPECT_EQ(projection.segments[0].zenz_value, "TokyoOsaka");
  EXPECT_TRUE(projection.segments[0].changed);
  EXPECT_FALSE(projection.segments[0].boundary_known);
  EXPECT_EQ(projection.segments[0].baseline_keys,
            std::vector<std::string>({"とうきょう", "おおさか"}));
}

TEST(ZenzSegmentProjectionTest,
     KeepsSafeSymbolAnchorsAroundAmbiguousChangedSpan) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"ほんむ", "本務"}, {"りょう", "量"}, {"(", "（"},
      {"げんかく", "幻覚"}, {")", "）"}, {"のことです", "のことです"},
      {".", "。"}};

  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline, "ほんむりょう(げんかく)のことです.",
      "本無料（幻覚）のことです。");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 6);

  EXPECT_EQ(projection.segments[0].key, "ほんむりょう");
  EXPECT_EQ(projection.segments[0].zenz_value, "本無料");
  EXPECT_TRUE(projection.segments[0].changed);
  EXPECT_FALSE(projection.segments[0].boundary_known);
  EXPECT_EQ(projection.segments[0].baseline_keys,
            std::vector<std::string>({"ほんむ", "りょう"}));

  EXPECT_EQ(projection.segments[1].key, "(");
  EXPECT_EQ(projection.segments[1].zenz_value, "（");
  EXPECT_TRUE(projection.segments[1].boundary_known);
  EXPECT_EQ(projection.segments[2].key, "げんかく");
  EXPECT_EQ(projection.segments[2].zenz_value, "幻覚");
  EXPECT_EQ(projection.segments[3].key, ")");
  EXPECT_EQ(projection.segments[3].zenz_value, "）");
  EXPECT_EQ(projection.segments[4].key, "のことです");
  EXPECT_EQ(projection.segments[4].zenz_value, "のことです");
  EXPECT_EQ(projection.segments[5].key, ".");
  EXPECT_EQ(projection.segments[5].zenz_value, "。");
}

TEST(ZenzSegmentProjectionTest,
     PeelsUnchangedAttachedPunctuationFromChangedLexicalSegment) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"げんしょう(", "減少（"},
      {"げんかく", "幻覚"},
      {")", "）"},
      {"のことです.", "のことです。"},
  };

  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline, "げんしょう(げんかく)のことです.",
      "現象（幻覚）のことです。");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 5);

  EXPECT_EQ(projection.segments[0].key, "げんしょう");
  EXPECT_EQ(projection.segments[0].mozc_value, "減少");
  EXPECT_EQ(projection.segments[0].zenz_value, "現象");
  EXPECT_TRUE(projection.segments[0].changed);
  EXPECT_TRUE(projection.segments[0].boundary_known);

  EXPECT_EQ(projection.segments[1].key, "(");
  EXPECT_EQ(projection.segments[1].mozc_value, "（");
  EXPECT_EQ(projection.segments[1].zenz_value, "（");
  EXPECT_FALSE(projection.segments[1].changed);

  EXPECT_EQ(projection.segments[2].key, "げんかく");
  EXPECT_EQ(projection.segments[2].zenz_value, "幻覚");
  EXPECT_EQ(projection.segments[3].key, ")");
  EXPECT_EQ(projection.segments[3].zenz_value, "）");
  EXPECT_EQ(projection.segments[4].key, "のことです.");
  EXPECT_EQ(projection.segments[4].zenz_value, "のことです。");
}

TEST(ZenzSegmentProjectionTest,
     PeelsUnchangedLeadingPunctuationFromChangedLexicalSegment) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {")げんしょう", "）減少"}, {"です", "です"}};

  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline, ")げんしょうです", "）現象です");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 3);
  EXPECT_EQ(projection.segments[0].key, ")");
  EXPECT_EQ(projection.segments[0].zenz_value, "）");
  EXPECT_FALSE(projection.segments[0].changed);
  EXPECT_EQ(projection.segments[1].key, "げんしょう");
  EXPECT_EQ(projection.segments[1].mozc_value, "減少");
  EXPECT_EQ(projection.segments[1].zenz_value, "現象");
  EXPECT_TRUE(projection.segments[1].changed);
  EXPECT_EQ(projection.segments[2].key, "です");
}

TEST(ZenzSegmentProjectionTest, DoesNotPeelAttachedAsciiLettersOrNumbers) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"げんしょう1", "減少１"}, {"です", "です"}};

  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline, "げんしょう1です", "現象１です");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 2);
  EXPECT_EQ(projection.segments[0].key, "げんしょう1");
  EXPECT_EQ(projection.segments[0].zenz_value, "現象１");
  EXPECT_TRUE(projection.segments[0].changed);
  EXPECT_EQ(projection.segments[1].key, "です");
}

TEST(ZenzSegmentProjectionTest,
     ReconcilesFullWidthAsciiPunctuationKeysWithAsciiRequestKey) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"じっさいには", "実際には"},
      {"そんざいしないものを", "存在しないものを"},
      {"みたり", "見たり"},
      {"きいたり", "聞いたり"},
      {"する", "する"},
      {"げんしょう", "減少"},
      {"（", "（"},
      {"げんかく", "幻覚"},
      {"）", "）"},
      {"のことです", "のことです"},
  };

  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline,
      "じっさいにはそんざいしないものをみたりきいたりするげんしょう(げんかく)のことです",
      "実際には存在しないものを見たり聞いたりする現象（幻覚）のことです");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 10);

  EXPECT_EQ(projection.segments[5].key, "げんしょう");
  EXPECT_EQ(projection.segments[5].mozc_value, "減少");
  EXPECT_EQ(projection.segments[5].zenz_value, "現象");
  EXPECT_TRUE(projection.segments[5].changed);

  EXPECT_EQ(projection.segments[6].key, "(");
  EXPECT_EQ(projection.segments[6].mozc_value, "（");
  EXPECT_EQ(projection.segments[6].zenz_value, "（");
  EXPECT_FALSE(projection.segments[6].changed);

  EXPECT_EQ(projection.segments[8].key, ")");
  EXPECT_EQ(projection.segments[8].mozc_value, "）");
  EXPECT_EQ(projection.segments[8].zenz_value, "）");
  EXPECT_FALSE(projection.segments[8].changed);
}

TEST(ZenzSegmentProjectionTest,
     ReconcilesWaveDashDisplayKeyWithAsciiTildeRequestKey) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"〜", "〜"}, {"です", "です"}};

  const ZenzSegmentProjection projection =
      ProjectZenzValueToMozcSegments(baseline, "~です", "〜です");

  ASSERT_TRUE(projection.success);
  ASSERT_EQ(projection.segments.size(), 2);
  EXPECT_EQ(projection.segments[0].key, "~");
  EXPECT_EQ(projection.segments[0].zenz_value, "〜");
  EXPECT_FALSE(projection.segments[0].changed);
}

TEST(ZenzSegmentProjectionTest,
     ReconcileBaselineKeysReturnsCanonicalRequestKeys) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"（", "（"}, {"〜", "〜"}, {"）", "）"}};

  std::vector<ZenzBaselineSegment> reconciled;
  ASSERT_TRUE(ReconcileZenzBaselineKeysForRequest(
      baseline, "(~)", &reconciled));
  ASSERT_EQ(reconciled.size(), 3);
  EXPECT_EQ(reconciled[0].key, "(");
  EXPECT_EQ(reconciled[1].key, "~");
  EXPECT_EQ(reconciled[2].key, ")");
}

TEST(ZenzSegmentProjectionTest,
     DoesNotNormalizeFullWidthLettersForRequestIdentity) {
  const std::vector<ZenzBaselineSegment> baseline = {{"Ａ", "Ａ"}};

  const ZenzSegmentProjection projection =
      ProjectZenzValueToMozcSegments(baseline, "A", "Ａ");

  EXPECT_FALSE(projection.success);
  EXPECT_TRUE(projection.segments.empty());
}

TEST(ZenzSegmentProjectionTest,
     DoesNotAcceptDifferentAsciiPunctuationAfterWidthReconciliation) {
  const std::vector<ZenzBaselineSegment> baseline = {{"（", "（"}};

  const ZenzSegmentProjection projection =
      ProjectZenzValueToMozcSegments(baseline, "[", "（");

  EXPECT_FALSE(projection.success);
  EXPECT_TRUE(projection.segments.empty());
}

TEST(ZenzSegmentProjectionTest, SpaceKeepsReadingBackedInflectionTogether) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"ゆくゆくは", "ゆくゆくは"}, {"せいかいしんしゅつを", "政界進出を"},
      {"もく", "木"}, {"ろん", "論"}};
  const auto project = [&](absl::string_view value) {
    return ProjectZenzValueToMozcSegments(
        baseline, "ゆくゆくはせいかいしんしゅつをもくろん", value,
        ZenzProjectionMode::kSpaceConversion);
  };
  const auto result = project("ゆくゆくは政界進出を目論ん");
  ASSERT_TRUE(result.success);
  ASSERT_EQ(result.segments.size(), 3);
  const auto& tail = result.segments.back();
  EXPECT_FALSE(tail.boundary_known);
  EXPECT_EQ(tail.key, "もくろん");
  EXPECT_EQ(tail.zenz_value, "目論ん");
  EXPECT_EQ(tail.baseline_keys, (std::vector<std::string>{"もく", "ろん"}));
  EXPECT_FALSE(project("ゆくゆくは政界進出を目論む").success);
  EXPECT_FALSE(project("ゆくゆくは政界進出を目論んだ").success);
}

TEST(ZenzSegmentProjectionTest, SpacePreservesNumbersAcrossBoundaries) {
  const auto day = ProjectZenzValueToMozcSegments(
      {{"、", "、"}, {"いち", "一"}, {"にちの", "日の"}},
      "、いちにちの", "、1日の", ZenzProjectionMode::kSpaceConversion);
  ASSERT_TRUE(day.success);
  ASSERT_EQ(day.segments.size(), 3);
  EXPECT_EQ(day.segments[1].zenz_value, "1");
  const auto date = ProjectZenzValueToMozcSegments(
      {{"にせん", "二千"}, {"ご", "五"}, {"ねん", "年"},
       {"くがつに", "９月に"}, {"じゅうろくにちの", "十六日の"}},
      "にせんごねんくがつにじゅうろくにちの", "2005年9月26日の",
      ZenzProjectionMode::kSpaceConversion);
  ASSERT_TRUE(date.success);
  ASSERT_EQ(date.segments.size(), 3);
  EXPECT_FALSE(date.segments[0].boundary_known);
  EXPECT_EQ(date.segments[0].zenz_value, "2005");
  EXPECT_EQ(date.segments[2].zenz_value, "9月26日の");
}

TEST(ZenzSegmentProjectionTest, RejectsMismatchedFullKey) {
  const std::vector<ZenzBaselineSegment> baseline = {
      {"とうきょう", "東京"}};

  const ZenzSegmentProjection projection =
      ProjectZenzValueToMozcSegments(baseline, "おおさか", "Tokyo");

  EXPECT_FALSE(projection.success);
}

// Mozlumi (Build 98): "ここまで｜つく｜りこんで｜みた" with the AI word
// "作り込んで" over "つく｜りこんで".
TEST(PlanZenzAggregateMergeTest, MergesOneSpan) {
  const std::vector<std::string> keys = {"ここまで", "つく", "りこんで",
                                         "みた"};
  const std::vector<ZenzAggregateSpan> spans = {{1, {"つく", "りこんで"}}};
  std::vector<uint8_t> sizes;
  std::vector<size_t> index;
  ASSERT_TRUE(PlanZenzAggregateMerge(keys, spans, &sizes, &index));
  EXPECT_EQ(sizes, (std::vector<uint8_t>{4, 6, 2}));
  EXPECT_EQ(index, (std::vector<size_t>{0, 1, 1, 2}));
}

TEST(PlanZenzAggregateMergeTest, MergesTwoSpansAndTheWhole) {
  const std::vector<std::string> keys = {"か", "わるのが", "い", "るか"};
  std::vector<uint8_t> sizes;
  std::vector<size_t> index;
  ASSERT_TRUE(PlanZenzAggregateMerge(
      keys, {{0, {"か", "わるのが"}}, {2, {"い", "るか"}}}, &sizes, &index));
  EXPECT_EQ(sizes, (std::vector<uint8_t>{5, 3}));
  EXPECT_EQ(index, (std::vector<size_t>{0, 0, 1, 1}));

  ASSERT_TRUE(PlanZenzAggregateMerge(
      keys, {{0, {"か", "わるのが", "い", "るか"}}}, &sizes, &index));
  EXPECT_EQ(sizes, (std::vector<uint8_t>{8}));
  EXPECT_EQ(index, (std::vector<size_t>{0, 0, 0, 0}));
}

TEST(PlanZenzAggregateMergeTest, RefusesWhatDoesNotMatch) {
  const std::vector<std::string> keys = {"ここまで", "つく", "りこんで",
                                         "みた"};
  std::vector<uint8_t> sizes;
  std::vector<size_t> index;
  // The segments changed.
  EXPECT_FALSE(PlanZenzAggregateMerge(keys, {{1, {"つくり", "こんで"}}},
                                      &sizes, &index));
  // One segment only.
  EXPECT_FALSE(
      PlanZenzAggregateMerge(keys, {{1, {"つく"}}}, &sizes, &index));
  // Past the end.
  EXPECT_FALSE(PlanZenzAggregateMerge(keys, {{3, {"みた", "よ"}}}, &sizes,
                                      &index));
  // Overlapping.
  EXPECT_FALSE(PlanZenzAggregateMerge(
      keys, {{0, {"ここまで", "つく"}}, {1, {"つく", "りこんで"}}}, &sizes,
      &index));
  // Out of order.
  EXPECT_FALSE(PlanZenzAggregateMerge(
      keys, {{2, {"りこんで", "みた"}}, {0, {"ここまで", "つく"}}}, &sizes,
      &index));
  // Nothing to merge.
  EXPECT_FALSE(PlanZenzAggregateMerge(keys, {}, &sizes, &index));
}

}  // namespace
}  // namespace mozc::session
