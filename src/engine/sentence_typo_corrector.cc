// Copyright 2026 Curren Lumi Project.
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
//     * Neither the name of the copyright holder nor the names of its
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

#include "engine/sentence_typo_corrector.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/strings/japanese.h"
#include "base/util.h"
#include "composer/composer.h"
#include "converter/candidate.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "engine/stray_romaji_fix.h"
#include "prediction/roman_typo_candidates.h"
#include "prediction/typo_habit_store.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "transliteration/transliteration.h"

namespace mozc {
namespace engine {
namespace {

constexpr int64_t kAsciiBadness = 100000;

// The edits made by the long vowel spelling fixes of
// prediction::GenerateRomanTypoCandidates ("s:" + new + old). None of them is
// a QWERTY neighbor substitution.
bool IsLongVowelSpellingEdit(absl::string_view edit) {
  return edit == "s:uo" || edit == "s:ou" || edit == "s:ie" || edit == "s:ei";
}

// How unlikely the conversion of a segment looks: its cost per character,
// or a large value when romaji is left in it.
int64_t SegmentBadness(const Segment& segment) {
  // Mozlumi (Build 94): a word typed in the alphabet on purpose ("ChiFi") is
  // not romaji left.
  if (HasLatinAfterAlphabetWords(segment.key())) {
    return kAsciiBadness;
  }
  if (segment.candidates_size() == 0) {
    return 0;
  }
  const size_t len = std::max<size_t>(1, Util::CharsLen(segment.key()));
  return segment.candidate(0).cost / static_cast<int64_t>(len);
}

}  // namespace

int64_t SentenceCost(const Segments& segments) {
  int64_t cost = 0;
  for (const Segment& segment : segments.conversion_segments()) {
    if (segment.candidates_size() > 0) {
      cost += segment.candidate(0).cost;
    }
  }
  return cost;
}

std::string SentenceValue(const Segments& segments) {
  std::string value;
  for (const Segment& segment : segments.conversion_segments()) {
    if (segment.candidates_size() > 0) {
      value.append(segment.candidate(0).value);
    }
  }
  return value;
}

namespace {

bool Convert(const ConverterInterface& converter,
             const composer::Composer& composer,
             const commands::Request& request, const config::Config& config,
             const commands::Context& context, bool use_history,
             const SentenceTypoOptions& options, Segments* segments) {
  ConversionRequest::Options request_options;
  request_options.request_type = ConversionRequest::CONVERSION;
  request_options.enable_user_history_for_conversion = use_history;
  if (options.conversion_candidates > 0) {
    request_options.max_conversion_candidates_size =
        options.conversion_candidates;
  }
  request_options.skip_slow_rewriters = options.skip_slow_rewriters;
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(request)
          .SetContextView(context)
          .SetConfigView(config)
          .SetOptions(std::move(request_options))
          .Build();
  return converter.StartConversion(conversion_request, segments) &&
         segments->conversion_segments_size() > 0;
}

// One round: converts one-key fixes of the typed romaji. When `converted` is
// given, it receives the conversion of each candidate (same order), so that
// the second round does not convert the seeds again.
SentenceTypoAnalysis AnalyzeOneEdit(
    const ConverterInterface& converter, const composer::Composer& composer,
    const Segments& original, const commands::Request& request,
    const config::Config& config, const commands::Context& context,
    bool use_history, const SentenceTypoOptions& options,
    const prediction::TypoHabitStore* habits,
    std::vector<Segments>* converted = nullptr) {
  SentenceTypoAnalysis analysis;
  analysis.value = SentenceValue(original);
  analysis.sentence_cost = SentenceCost(original);

  const std::string raw = composer.GetRawString();
  if (raw.size() < options.min_raw_length ||
      raw.size() > options.max_raw_length ||
      original.conversion_segments_size() == 0) {
    return analysis;
  }

  // Rank the segments of the typed text by how suspicious they look, and
  // remember where each one starts in the reading.
  std::vector<std::pair<int64_t, size_t>> badness;  // (badness, index)
  std::vector<size_t> segment_end;                  // in characters
  std::u32string original_key;
  for (const Segment& segment : original.conversion_segments()) {
    badness.emplace_back(SegmentBadness(segment), segment_end.size());
    original_key += Util::Utf8ToUtf32(segment.key());
    segment_end.push_back(original_key.size());
  }
  std::stable_sort(badness.begin(), badness.end(),
                   [](const auto& a, const auto& b) { return a.first > b.first; });
  analysis.worst_badness = badness.front().first;
  if (analysis.worst_badness < options.min_worst_badness) {
    return analysis;
  }
  std::vector<size_t> rank_of(badness.size());
  for (size_t r = 0; r < badness.size(); ++r) {
    rank_of[badness[r].second] = r;
  }
  auto rank_at = [&](size_t pos) {
    for (size_t i = 0; i < segment_end.size(); ++i) {
      if (pos < segment_end[i]) {
        return rank_of[i];
      }
    }
    return rank_of.back();
  };

  // Mozlumi (Build 94): also with other keys in the input ("ChiFi", numbers,
  // "、"). Until Build 93 the session did not correct such input at all.
  std::vector<prediction::RomanTypoCandidate> generated =
      GenerateTypedRomajiTypos(raw, options.min_raw_length,
                               options.max_raw_length);
  analysis.generated = generated.size();
  if (habits != nullptr) {
    for (prediction::RomanTypoCandidate& c : generated) {
      c.cost = std::max(0.0f, c.cost + habits->CostAdjustment(c.edit));
    }
  }

  // Keep the fixes that become kana only, ordered by the suspiciousness of
  // the segment they change, then by how plausible the typo is.
  struct Pending {
    size_t rank;
    prediction::RomanTypoCandidate typo;
    composer::Composer composer;
    std::string key;
  };
  std::vector<Pending> pending;
  absl::flat_hash_set<std::u32string> seen = {original_key};
  for (const prediction::RomanTypoCandidate& typo : generated) {
    std::optional<composer::Composer> retyped =
        RetypeComposer(composer, typo.romaji);
    if (!retyped.has_value() || HasLatinInRetypedPart(composer, *retyped)) {
      continue;
    }
    composer::Composer fixed = std::move(*retyped);
    std::string key = fixed.GetQueryForConversion();
    std::u32string key32 = Util::Utf8ToUtf32(key);
    if (key32.empty() || !seen.insert(key32).second) {
      continue;
    }
    size_t prefix = 0;
    while (prefix < key32.size() && prefix < original_key.size() &&
           key32[prefix] == original_key[prefix]) {
      ++prefix;
    }
    pending.push_back({rank_at(prefix), typo, std::move(fixed), std::move(key)});
  }
  std::stable_sort(pending.begin(), pending.end(),
                   [](const Pending& a, const Pending& b) {
                     if (a.rank != b.rank) return a.rank < b.rank;
                     return a.typo.cost < b.typo.cost;
                   });
  if (pending.size() > options.max_conversions) {
    // Mozlumi: a long vowel spelled as it sounds ("oo" for "ou", "ee" for
    // "ei") is often in a segment that does not look the most suspicious
    // ("syooryuuken": 初お + リュウケン), so its fix fell outside the limit.
    // There are only a few such fixes; convert them as well.
    constexpr size_t kMaxExtraLongVowelFixes = 4;
    std::vector<Pending> extra;
    for (size_t i = options.max_conversions;
         i < pending.size() && extra.size() < kMaxExtraLongVowelFixes; ++i) {
      if (IsLongVowelSpellingEdit(pending[i].typo.edit)) {
        extra.push_back(std::move(pending[i]));
      }
    }
    pending.resize(options.max_conversions);
    for (Pending& p : extra) {
      pending.push_back(std::move(p));
    }
  }

  for (const Pending& p : pending) {
    Segments segments;
    if (!Convert(converter, p.composer, request, config, context, use_history,
                 options, &segments)) {
      continue;
    }
    SentenceTypoCandidate candidate;
    candidate.romaji = p.typo.romaji;
    candidate.key = p.key;
    candidate.value = SentenceValue(segments);
    candidate.edit = p.typo.edit;
    candidate.typo_cost = p.typo.cost;
    candidate.sentence_cost = SentenceCost(segments);
    candidate.segment_rank = p.rank;
    if (!candidate.value.empty()) {
      analysis.candidates.push_back(std::move(candidate));
      if (converted != nullptr) {
        converted->push_back(std::move(segments));
      }
    }
  }
  return analysis;
}

}  // namespace

std::optional<composer::Composer> RetypeComposer(
    const composer::Composer& composer, absl::string_view romaji) {
  const size_t kept = AlphabetWordPrefixLength(composer.GetStringForPreedit());
  if (kept == 0) {
    composer::Composer fixed = composer;
    fixed.EditErase();
    fixed.SetInputMode(composer.GetInputMode());
    fixed.InsertCharacter(std::string(romaji));
    return fixed;
  }
  // Mozlumi (Build 94): the part up to the last word typed in the alphabet
  // is kept; the romaji after it is typed again in hiragana.
  const size_t length = composer.GetLength();
  if (kept >= length || composer.GetInputMode() != transliteration::HIRAGANA) {
    return std::nullopt;
  }
  const std::string raw = composer.GetRawString();
  const std::string tail = composer.GetRawSubString(kept, length - kept);
  if (tail.empty() || !absl::EndsWith(raw, tail)) {
    return std::nullopt;
  }
  const absl::string_view prefix =
      absl::string_view(raw).substr(0, raw.size() - tail.size());
  if (!absl::StartsWith(romaji, prefix) || romaji.size() == prefix.size()) {
    return std::nullopt;
  }
  composer::Composer fixed = composer;
  fixed.DeleteRange(kept, length - kept);
  fixed.MoveCursorToEnd();
  fixed.SetInputMode(transliteration::HIRAGANA);
  fixed.InsertCharacter(std::string(romaji.substr(prefix.size())));
  return fixed;
}

bool HasLatinInRetypedPart(const composer::Composer& composer,
                           const composer::Composer& fixed) {
  return HasLatinFrom(fixed.GetStringForPreedit(),
                      AlphabetWordPrefixLength(composer.GetStringForPreedit()));
}

std::vector<prediction::RomanTypoCandidate> GenerateTypedRomajiTypos(
    absl::string_view raw, size_t min_length, size_t max_length) {
  auto is_romaji_letter = [](char c) {
    return (c >= 'a' && c <= 'z') || c == '-';
  };
  if (std::all_of(raw.begin(), raw.end(), is_romaji_letter)) {
    return prediction::GenerateRomanTypoCandidates(raw, min_length, max_length);
  }
  if (raw.size() < min_length || raw.size() > max_length ||
      std::any_of(raw.begin(), raw.end(),
                  [](char c) { return c < 0x21 || c > 0x7E; })) {
    return {};
  }
  std::vector<prediction::RomanTypoCandidate> result;
  absl::flat_hash_map<std::string, size_t> index;  // romaji -> in result
  size_t i = 0;
  while (i < raw.size()) {
    if (!is_romaji_letter(raw[i])) {
      ++i;
      continue;
    }
    size_t j = i;
    while (j < raw.size() && is_romaji_letter(raw[j])) {
      ++j;
    }
    for (prediction::RomanTypoCandidate& c :
         prediction::GenerateRomanTypoCandidates(raw.substr(i, j - i),
                                                 /*min_length=*/1,
                                                 max_length)) {
      c.romaji = absl::StrCat(raw.substr(0, i), c.romaji, raw.substr(j));
      const auto [it, inserted] = index.emplace(c.romaji, result.size());
      if (inserted) {
        result.push_back(std::move(c));
      } else if (c.cost < result[it->second].cost) {
        result[it->second] = std::move(c);
      }
    }
    i = j;
  }
  std::stable_sort(
      result.begin(), result.end(),
      [](const prediction::RomanTypoCandidate& a,
         const prediction::RomanTypoCandidate& b) { return a.cost < b.cost; });
  return result;
}

std::optional<SentenceTypoCandidate> ConvertSentenceTypoFix(
    const ConverterInterface& converter, const composer::Composer& composer,
    const std::string& romaji, const commands::Request& request,
    const config::Config& config, const commands::Context& context,
    bool use_history, const SentenceTypoOptions& options) {
  std::optional<composer::Composer> retyped = RetypeComposer(composer, romaji);
  if (!retyped.has_value() || HasLatinInRetypedPart(composer, *retyped)) {
    return std::nullopt;
  }
  const composer::Composer& fixed = *retyped;
  Segments segments;
  if (!Convert(converter, fixed, request, config, context, use_history,
               options, &segments)) {
    return std::nullopt;
  }
  SentenceTypoCandidate candidate;
  candidate.romaji = romaji;
  candidate.key = fixed.GetQueryForConversion();
  candidate.value = SentenceValue(segments);
  candidate.sentence_cost = SentenceCost(segments);
  if (candidate.key.empty() || candidate.value.empty()) {
    return std::nullopt;
  }
  return candidate;
}

SentenceTypoAnalysis AnalyzeSentenceTypos(
    const ConverterInterface& converter, const composer::Composer& composer,
    const Segments& original, const commands::Request& request,
    const config::Config& config, const commands::Context& context,
    bool use_history, const SentenceTypoOptions& options,
    const prediction::TypoHabitStore* habits) {
  const bool second_round = options.second_round_seeds > 0;
  std::vector<Segments> converted;
  SentenceTypoAnalysis analysis =
      AnalyzeOneEdit(converter, composer, original, request, config, context,
                     use_history, options, habits,
                     second_round ? &converted : nullptr);
  if (!second_round || analysis.candidates.empty()) {
    return analysis;
  }

  // Seeds: the most plausible one-key fixes that change the conversion.
  std::vector<std::pair<double, size_t>> seeds;
  for (size_t i = 0; i < analysis.candidates.size(); ++i) {
    const SentenceTypoCandidate& c = analysis.candidates[i];
    if (c.value == analysis.value) {
      continue;
    }
    seeds.emplace_back(static_cast<double>(c.sentence_cost) +
                           options.seed_cost_per_typo * c.typo_cost,
                       i);
  }
  std::stable_sort(seeds.begin(), seeds.end(),
                   [](const auto& a, const auto& b) { return a.first < b.first; });
  if (seeds.size() > options.second_round_seeds) {
    seeds.resize(options.second_round_seeds);
  }

  SentenceTypoOptions second = options;
  second.max_conversions = options.second_round_conversions;
  std::vector<std::string> values;
  for (const SentenceTypoCandidate& c : analysis.candidates) {
    values.push_back(c.value);
  }
  std::vector<SentenceTypoCandidate> added;
  for (const auto& [score, index] : seeds) {
    // Copy: analysis.candidates is not modified until the end.
    const SentenceTypoCandidate seed = analysis.candidates[index];
    std::optional<composer::Composer> retyped =
        RetypeComposer(composer, seed.romaji);
    if (!retyped.has_value()) {
      continue;
    }
    const composer::Composer& seed_composer = *retyped;
    // The seed was converted in the first round.
    const SentenceTypoAnalysis next =
        AnalyzeOneEdit(converter, seed_composer, converted[index], request,
                       config, context, use_history, second, habits);
    for (const SentenceTypoCandidate& c : next.candidates) {
      if (c.value == analysis.value ||
          std::find(values.begin(), values.end(), c.value) != values.end()) {
        continue;
      }
      SentenceTypoCandidate two = c;
      two.typo_cost = seed.typo_cost + c.typo_cost;
      two.edit = seed.edit + "|" + c.edit;
      two.segment_rank = seed.segment_rank;
      values.push_back(two.value);
      added.push_back(std::move(two));
    }
  }
  for (SentenceTypoCandidate& c : added) {
    analysis.candidates.push_back(std::move(c));
  }
  return analysis;
}

std::optional<size_t> ChooseSentenceTypoFix(
    const SentenceTypoAnalysis& analysis,
    const SentenceTypoDecision& decision) {
  if (analysis.worst_badness < decision.min_worst_badness) {
    return std::nullopt;
  }
  std::optional<size_t> best;
  double best_score = 0;
  for (size_t i = 0; i < analysis.candidates.size(); ++i) {
    const SentenceTypoCandidate& c = analysis.candidates[i];
    if (c.value == analysis.value) {
      continue;
    }
    const bool two_edits = c.edit.find('|') != std::string::npos;
    const double score = static_cast<double>(c.sentence_cost) +
                         decision.cost_per_typo * c.typo_cost +
                         (two_edits ? decision.two_edit_penalty : 0);
    if (!best.has_value() || score < best_score) {
      best = i;
      best_score = score;
    }
  }
  if (best.has_value() &&
      best_score + static_cast<double>(decision.margin) <
          static_cast<double>(analysis.sentence_cost)) {
    return best;
  }
  return std::nullopt;
}

std::vector<size_t> RankSentenceTypoOffers(
    const SentenceTypoAnalysis& analysis, const SentenceTypoDecision& decision,
    size_t max_offers) {
  std::vector<std::pair<double, size_t>> scored;
  if (analysis.worst_badness < decision.min_worst_badness) {
    return {};
  }
  for (size_t i = 0; i < analysis.candidates.size(); ++i) {
    const SentenceTypoCandidate& c = analysis.candidates[i];
    if (c.value == analysis.value) {
      continue;
    }
    const bool two_edits = c.edit.find('|') != std::string::npos;
    const double score = static_cast<double>(c.sentence_cost) +
                         decision.cost_per_typo * c.typo_cost +
                         (two_edits ? decision.two_edit_penalty : 0);
    if (score + static_cast<double>(decision.margin) <
        static_cast<double>(analysis.sentence_cost)) {
      scored.emplace_back(score, i);
    }
  }
  std::stable_sort(scored.begin(), scored.end(),
                   [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<size_t> result;
  std::vector<absl::string_view> values;
  for (const auto& [score, index] : scored) {
    const std::string& value = analysis.candidates[index].value;
    if (std::find(values.begin(), values.end(), value) != values.end()) {
      continue;
    }
    values.push_back(value);
    result.push_back(index);
    if (result.size() >= max_offers) {
      break;
    }
  }
  return result;
}

}  // namespace engine
}  // namespace mozc
