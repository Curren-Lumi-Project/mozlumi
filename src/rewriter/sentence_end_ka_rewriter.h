// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.

#ifndef MOZC_REWRITER_SENTENCE_END_KA_REWRITER_H_
#define MOZC_REWRITER_SENTENCE_END_KA_REWRITER_H_

#include "converter/segments.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"

namespace mozc {

// Mozlumi (1.3.6 Build 90): the question particle "か" at the end of a
// conversion.
//
// After a noun, the last "か" of the input is often split into a segment of
// its own and converted to the suffix 化 ("こうかいか" -> 公開|化,
// "れびゅあか" -> レビュア|化): the connection to the suffix is cheaper than
// to the particle (公開化 is 856 cheaper than 公開か). A segment cannot start
// with the particle か, so "か" is not even among the candidates of that
// segment. Words with 化 in the dictionary (自動化, デジタル化, 映画化) are
// converted as one segment and are not changed. In a check of 2026-12-04,
// 15 of 16 phrases meant as questions ended with such a lone 化, and none of
// the 10 phrases meant with 化.
//
// When the last conversion segment is "か" alone and its first candidate is
// 化, this rewriter puts "か" first and keeps 化 second. The "か" put first is
// CONTEXT_SENSITIVE (Build 92), so that 化 chosen after one noun is learned
// only next to that noun.
class SentenceEndKaRewriter : public RewriterInterface {
 public:
  bool Rewrite(const ConversionRequest& request,
               Segments* segments) const override;
};

}  // namespace mozc

#endif  // MOZC_REWRITER_SENTENCE_END_KA_REWRITER_H_
