// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.

#include "rewriter/sentence_end_ka_rewriter.h"

#include <cstddef>
#include <memory>
#include <string>

#include "absl/strings/string_view.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "request/conversion_request.h"

namespace mozc {
namespace {

constexpr absl::string_view kKa = "か";
constexpr absl::string_view kKaSuffix = "化";

}  // namespace

bool SentenceEndKaRewriter::Rewrite(const ConversionRequest& request,
                                    Segments* segments) const {
  const size_t size = segments->conversion_segments_size();
  // Only a "か" after another segment; "か" typed alone is left as is.
  if (size < 2) {
    return false;
  }
  Segment* segment = segments->mutable_conversion_segment(size - 1);
  if (segment->key() != kKa ||
      segment->segment_type() == Segment::FIXED_VALUE ||
      segment->candidates_size() == 0 ||
      segment->candidate(0).value != kKaSuffix) {
    return false;
  }
  for (size_t i = 1; i < segment->candidates_size(); ++i) {
    if (segment->candidate(i).value == kKa) {
      segment->move_candidate(static_cast<int>(i), 0);
      return true;
    }
  }
  // A copy of 化 (the same key, costs and parts of speech) with the value か.
  auto candidate = std::make_unique<converter::Candidate>(segment->candidate(0));
  candidate->value = std::string(kKa);
  candidate->content_value = std::string(kKa);
  candidate->description.clear();
  candidate->a11y_description.clear();
  candidate->display_value.clear();
  candidate->prefix.clear();
  candidate->suffix.clear();
  segment->insert_candidate(0, std::move(candidate));
  return true;
}

}  // namespace mozc
