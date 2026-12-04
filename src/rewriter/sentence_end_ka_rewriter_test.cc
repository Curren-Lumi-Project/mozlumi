// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.

#include "rewriter/sentence_end_ka_rewriter.h"

#include <string>

#include "absl/strings/string_view.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "request/conversion_request.h"
#include "testing/gunit.h"

namespace mozc {
namespace {

Segment* AddSegment(absl::string_view key, Segments* segments) {
  Segment* segment = segments->push_back_segment();
  segment->set_key(key);
  return segment;
}

void AddCandidate(absl::string_view key, absl::string_view value,
                  Segment* segment) {
  converter::Candidate* candidate = segment->add_candidate();
  candidate->key = std::string(key);
  candidate->content_key = std::string(key);
  candidate->value = std::string(value);
  candidate->content_value = std::string(value);
}

// "こうかいか" -> 公開|化
void MakeKoukaiKa(Segments* segments) {
  segments->Clear();
  Segment* segment = AddSegment("こうかい", segments);
  AddCandidate("こうかい", "公開", segment);
  AddCandidate("こうかい", "後悔", segment);
  segment = AddSegment("か", segments);
  AddCandidate("か", "化", segment);
  AddCandidate("か", "家", segment);
  AddCandidate("か", "科", segment);
}

TEST(SentenceEndKaRewriterTest, PutsKaFirstAndKeepsSuffixSecond) {
  const SentenceEndKaRewriter rewriter;
  const ConversionRequest request;
  Segments segments;
  MakeKoukaiKa(&segments);
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));
  const Segment& segment = segments.conversion_segment(1);
  ASSERT_EQ(segment.candidates_size(), 4);
  EXPECT_EQ(segment.candidate(0).value, "か");
  EXPECT_EQ(segment.candidate(0).content_value, "か");
  EXPECT_EQ(segment.candidate(0).key, "か");
  EXPECT_EQ(segment.candidate(1).value, "化");
  EXPECT_EQ(segment.candidate(2).value, "家");
  // The first segment is not changed.
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).value, "公開");
}

// Build 92: 化 chosen after one noun is not learned for every "か".
TEST(SentenceEndKaRewriterTest, MakesKaContextSensitive) {
  const SentenceEndKaRewriter rewriter;
  const ConversionRequest request;
  Segments segments;
  MakeKoukaiKa(&segments);
  converter::Candidate* suffix =
      segments.mutable_conversion_segment(1)->mutable_candidate(0);
  suffix->attributes = converter::Attribute::BEST_CANDIDATE;
  suffix->inner_segment_boundary.push_back(1);
  suffix->mozlumi_misreading_correction = "x";
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));
  const Segment& segment = segments.conversion_segment(1);
  const converter::Candidate& ka = segment.candidate(0);
  EXPECT_EQ(ka.value, "か");
  EXPECT_TRUE(ka.attributes & converter::Attribute::CONTEXT_SENSITIVE);
  EXPECT_FALSE(ka.attributes & converter::Attribute::BEST_CANDIDATE);
  EXPECT_TRUE(ka.inner_segment_boundary.empty());
  EXPECT_TRUE(ka.mozlumi_misreading_correction.empty());
  // 化 is kept as it was.
  const converter::Candidate& kept = segment.candidate(1);
  EXPECT_EQ(kept.value, "化");
  EXPECT_TRUE(kept.attributes & converter::Attribute::BEST_CANDIDATE);
  EXPECT_FALSE(kept.attributes & converter::Attribute::CONTEXT_SENSITIVE);

  // An existing "か" moved first is also CONTEXT_SENSITIVE.
  MakeKoukaiKa(&segments);
  AddCandidate("か", "か", segments.mutable_conversion_segment(1));
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));
  EXPECT_EQ(segments.conversion_segment(1).candidate(0).value, "か");
  EXPECT_TRUE(segments.conversion_segment(1).candidate(0).attributes &
              converter::Attribute::CONTEXT_SENSITIVE);
}

TEST(SentenceEndKaRewriterTest, MovesExistingKa) {
  const SentenceEndKaRewriter rewriter;
  const ConversionRequest request;
  Segments segments;
  MakeKoukaiKa(&segments);
  AddCandidate("か", "か", segments.mutable_conversion_segment(1));
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));
  const Segment& segment = segments.conversion_segment(1);
  ASSERT_EQ(segment.candidates_size(), 4);
  EXPECT_EQ(segment.candidate(0).value, "か");
  EXPECT_EQ(segment.candidate(1).value, "化");
}

TEST(SentenceEndKaRewriterTest, KeepsOtherConversions) {
  const SentenceEndKaRewriter rewriter;
  const ConversionRequest request;
  Segments segments;
  {
    // "か" alone.
    segments.Clear();
    Segment* segment = AddSegment("か", &segments);
    AddCandidate("か", "化", segment);
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(segments.conversion_segment(0).candidate(0).value, "化");
  }
  {
    // A word with 化 in the dictionary: one segment.
    segments.Clear();
    Segment* segment = AddSegment("ぎょうむの", &segments);
    AddCandidate("ぎょうむの", "業務の", segment);
    segment = AddSegment("じどうか", &segments);
    AddCandidate("じどうか", "自動化", segment);
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(segments.conversion_segment(1).candidate(0).value, "自動化");
  }
  {
    // The first candidate of the last "か" is not 化.
    MakeKoukaiKa(&segments);
    segments.mutable_conversion_segment(1)->move_candidate(1, 0);
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(segments.conversion_segment(1).candidate(0).value, "家");
  }
  {
    // Not the last segment.
    MakeKoukaiKa(&segments);
    Segment* segment = AddSegment("ひこうかい", &segments);
    AddCandidate("ひこうかい", "非公開", segment);
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(segments.conversion_segment(1).candidate(0).value, "化");
  }
  {
    // A segment fixed by the user.
    MakeKoukaiKa(&segments);
    segments.mutable_conversion_segment(1)->set_segment_type(
        Segment::FIXED_VALUE);
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(segments.conversion_segment(1).candidate(0).value, "化");
  }
}

}  // namespace
}  // namespace mozc
