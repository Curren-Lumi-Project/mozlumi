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

#ifndef MOZC_SESSION_ZENZ_SEGMENT_PROJECTION_H_
#define MOZC_SESSION_ZENZ_SEGMENT_PROJECTION_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"

namespace mozc::session {

// Normal-Mozc segment snapshot taken at the time a Zenz request is made.
// `value` is the orthographic baseline selected by normal Mozc.
struct ZenzBaselineSegment {
  std::string key;
  std::string value;
};

// A conservative projection unit of one full Zenz value.  When
// `boundary_known` is true, the unit corresponds to one original Mozc segment.
// When it is false, the unit is an exact aggregate of multiple consecutive
// baseline segments whose internal mapping is ambiguous.  Such an aggregate
// may later be passed to Mozc's native resegmentation resolver, but this layer
// never guesses its internal boundary.
struct ZenzProjectedSegment {
  std::string key;
  std::string mozc_value;
  std::string zenz_value;
  bool changed = false;
  bool boundary_known = true;

  // Populated only for an aggregate with unknown internal boundaries.
  std::vector<std::string> baseline_keys;
};

struct ZenzSegmentProjection {
  bool success = false;
  std::vector<ZenzProjectedSegment> segments;
};


// Reconciles display-only punctuation-width differences between live preedit
// segment keys and the canonical Zenz request key.  This is deliberately
// narrower than NFKC: only full-width ASCII punctuation and WAVE DASH are
// mapped to the ASCII key form used by the composer.  Returns false unless the
// reconciled concatenated key matches `full_key` byte-for-byte.
bool ReconcileZenzBaselineKeysForRequest(
    const std::vector<ZenzBaselineSegment>& baseline_segments,
    absl::string_view full_key,
    std::vector<ZenzBaselineSegment>* reconciled_segments);

// Learning can separate punctuation from a changed word. Space conversion
// needs the original segment indices and keys for candidate insertion.
enum class ZenzProjectionMode { kLearning, kSpaceConversion };

// Projects `full_value` onto `baseline_segments` without guessing ambiguous
// boundaries. Unchanged normal-Mozc surfaces that occur exactly once are used
// as anchors. A one-segment gap can absorb a changed surface. A changed
// multi-segment gap is retained as one aggregate with `boundary_known=false`
// instead of invalidating the safe projection before and after that gap.
// Space conversion can keep a final changed pair together when the last
// kanji is followed by an inflection already present in the reading.
ZenzSegmentProjection ProjectZenzValueToMozcSegments(
    const std::vector<ZenzBaselineSegment>& baseline_segments,
    absl::string_view full_key, absl::string_view full_value,
    ZenzProjectionMode mode = ZenzProjectionMode::kLearning);

// Mozlumi (Build 98): an AI word whose reading spans several consecutive
// conversion segments (an aggregate of ProjectZenzValueToMozcSegments()).
struct ZenzAggregateSpan {
  // The first spanned segment.
  size_t segment_index = 0;
  // The keys of the spanned segments, in order (at least two).
  std::vector<std::string> segment_keys;
};

// Mozlumi (Build 98): plans the sizes of the conversion segments (in
// characters of the reading) that make each span one segment and keep the
// other segments as they are. `new_index` gets, for each current segment, its
// index after the change. Returns false when a span does not match
// `current_keys`, has fewer than two segments, overlaps another or is out of
// order, or when a size does not fit in uint8_t.
bool PlanZenzAggregateMerge(const std::vector<std::string>& current_keys,
                            const std::vector<ZenzAggregateSpan>& spans,
                            std::vector<uint8_t>* new_sizes,
                            std::vector<size_t>* new_index);

}  // namespace mozc::session

#endif  // MOZC_SESSION_ZENZ_SEGMENT_PROJECTION_H_
