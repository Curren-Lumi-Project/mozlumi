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

// A class handling the converter on the session layer.

#include "engine/engine_converter.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/strings/japanese.h"
#include "base/text_normalizer.h"
#include "base/util.h"
#include "base/vlog.h"
#include "composer/composer.h"
#include "composer/table.h"
#include "config/config_handler.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "engine/candidate_list.h"
#include "engine/contextual_candidate_reranker.h"
#include "engine/curren_platform.h"
#include "engine/engine_converter_interface.h"
#include "engine/engine_output.h"
#include "engine/reading_clock.h"
#include "engine/sentence_typo_corrector.h"
#include "engine/stray_romaji_fix.h"
#include "engine/typing_correction_hint.h"
#include "protocol/candidate_window.pb.h"
#include "prediction/roman_typo_candidates.h"
#include "prediction/typo_habit_store.h"
#include "prediction/typo_self_fix_store.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "transliteration/transliteration.h"

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
#include <windows.h>
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

namespace mozc {
namespace engine {
namespace {

using ::mozc::commands::Request;
using ::mozc::config::Config;

bool IsAsciiDigit(char c) { return c >= '0' && c <= '9'; }

bool IsStandalonePostalCode(absl::string_view key) {
  if (key.size() == 7) {
    return std::all_of(key.begin(), key.end(), IsAsciiDigit);
  }
  if (key.size() != 8 || key[3] != '-') {
    return false;
  }
  for (size_t i = 0; i < key.size(); ++i) {
    if (i != 3 && !IsAsciiDigit(key[i])) {
      return false;
    }
  }
  return true;
}

// This runs after all converter and contextual reranking. Keep a literal
// numeral top-ranked within each postal-code segment, including in sentences.
// Never manufacture a candidate using an address candidate's POS IDs.
void PreferStandalonePostalLiteral(const composer::Composer& composer,
                                   Segments* segments) {
  const std::string full_query = composer.GetQueryForConversion();
  for (Segment& segment : segments->conversion_segments()) {
    const std::string key(segment.key());
    if (!IsStandalonePostalCode(key) || segment.candidates_size() == 0) {
      continue;
    }
    const bool whole_input =
        segments->conversion_segments_size() == 1 && key == full_query;
    const std::string preedit = whole_input ? composer.GetStringForPreedit()
                                           : std::string();
    const std::string fullwidth =
        japanese::HalfWidthAsciiToFullWidthAscii(key);
    bool promoted = false;
    for (const std::string& value : {preedit, key, fullwidth}) {
      if (value.empty()) {
        continue;
      }
      for (int i = 0; i < segment.candidates_size(); ++i) {
        if (segment.candidate(i).value == value) {
          segment.move_candidate(i, 0);
          promoted = true;
          break;
        }
      }
      if (promoted) {
        break;
      }
      for (size_t i = 0; i < segment.meta_candidates_size(); ++i) {
        if (segment.meta_candidate(i).value == value) {
          segment.move_candidate(-static_cast<int>(i) - 1, 0);
          promoted = true;
          break;
        }
      }
      if (promoted) {
        break;
      }
    }
  }
}

bool IsSuppressibleCandidate(const Segment& segment, int candidate_index) {
  // Desktop conversion requires at least one regular candidate per segment.
  // Hiding the last regular candidate would make the next conversion invalid.
  if (candidate_index < 0 || !segment.is_valid_index(candidate_index) ||
      segment.candidates_size() <= 1) {
    return false;
  }
  const converter::Candidate& candidate = segment.candidate(candidate_index);
  if (candidate.key.empty() || candidate.value.empty()) {
    return false;
  }
  if (candidate.attributes & converter::Attribute::COMMAND_CANDIDATE) {
    return false;
  }
  return true;
}

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
std::wstring Utf8ToWideForDebug(absl::string_view s) {
  if (s.empty()) {
    return std::wstring();
  }

  const int input_size = static_cast<int>(s.size());
  const int wide_size =
      ::MultiByteToWideChar(CP_UTF8, 0, s.data(), input_size, nullptr, 0);
  if (wide_size <= 0) {
    return L"<invalid utf8>";
  }

  std::wstring w(wide_size, L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), input_size, w.data(), wide_size);
  return w;
}

void MozcLeftContextDebugOutput(absl::string_view message) {
  std::wstring w = Utf8ToWideForDebug(message);
  w.push_back(L'\n');
  ::OutputDebugStringW(w.c_str());
}
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

absl::string_view GetCandidateShortcuts(
    config::Config::SelectionShortcut selection_shortcut) {
  // Keyboard shortcut for candidates.
  constexpr absl::string_view kShortcut123456789 = "123456789";
  constexpr absl::string_view kShortcutASDFGHJKL = "asdfghjkl";
  constexpr absl::string_view kNoShortcut = "";

  absl::string_view shortcut = kNoShortcut;
  switch (selection_shortcut) {
    case config::Config::SHORTCUT_123456789:
      shortcut = kShortcut123456789;
      break;
    case config::Config::SHORTCUT_ASDFGHJKL:
      shortcut = kShortcutASDFGHJKL;
      break;
    case config::Config::NO_SHORTCUT:
      break;
    default:
      LOG(WARNING) << "Unknown shortcuts type: " << selection_shortcut;
      break;
  }
  return shortcut;
}

// Calculate cursor offset for committed text.
int32_t CalculateCursorOffset(absl::string_view committed_text) {
  // If committed_text is a bracket pair, set the cursor in the middle.
  return Util::IsBracketPairText(committed_text) ? -1 : 0;
}

// Mozlumi (Build 92): the typo fixes are for romaji input only. In kana
// input, the raw string is the keys of the kana layout ("q" for た), not
// romaji.
bool IsRomajiInput(const config::Config& config) {
  return config.preedit_method() == config::Config::ROMAN;
}

}  // namespace

EngineConverter::EngineConverter(
    std::shared_ptr<const ConverterInterface> converter)
    : EngineConverter(std::move(converter), composer::GetSharedDefaultRequest(),
                      config::ConfigHandler::GetSharedDefaultConfig()) {}

EngineConverter::EngineConverter(
    std::shared_ptr<const ConverterInterface> converter,
    std::shared_ptr<const commands::Request> request,
    std::shared_ptr<const Config> config)
    : EngineConverterInterface(),
      converter_(std::move(converter)),
      segments_(),
      incognito_segments_(),
      segment_index_(0),
      result_(),
      candidate_list_(true),
      request_(std::move(request)),
      state_(COMPOSITION),
      request_type_(ConversionRequest::CONVERSION),
      client_revision_(0),
      candidate_list_visible_(false) {
  DCHECK(request_);
  DCHECK(converter_);
  DCHECK(config);
  conversion_preferences_.use_history = true;
  conversion_preferences_.request_suggestion = true;
  candidate_list_.set_page_size(request_->candidate_page_size());
  SetConfig(std::move(config));
}

bool EngineConverter::CheckState(
    EngineConverterInterface::States states) const {
  return ((state_ & states) != NO_STATE);
}

bool EngineConverter::IsActive() const {
  return CheckState(SUGGESTION | PREDICTION | CONVERSION);
}

const ConversionPreferences& EngineConverter::conversion_preferences() const {
  return conversion_preferences_;
}

namespace {
bool IsRecognizedLatinWord(const composer::Composer& composer,
                           const Segment& segment, size_t offset);

void MarkTypingCorrection(converter::Candidate* candidate) {
  using A = converter::Attribute;
  // Keep this out of reading-based history. Typo habits use their own store.
  candidate->attributes &= ~(A::BEST_CANDIDATE | A::SPELLING_CORRECTION |
                             A::RERANKED | A::USER_SEGMENT_HISTORY_REWRITER |
                             A::USER_HISTORY_PREDICTION | A::USER_DICTIONARY);
  candidate->attributes |= A::TYPING_CORRECTION | A::NO_LEARNING;
  candidate->mozlumi_ai_reading_fix = false;
  candidate->mozlumi_supplemental_fix = false;
}
}  // namespace

bool EngineConverter::Convert(const composer::Composer& composer,
                              const commands::Context& context,
                              const ConversionPreferences& preferences) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | CONVERSION));
  focused_suggestion_for_learning_ = false;
  typing_correction_offered_ = false;
  ClearSentenceTypoState();
  user_edited_conversion_ = false;
  recognized_latin_word_ = false;
  stray_fix_romaji_.clear();
  self_fix_offers_.clear();
  self_fix_offer_raw_.clear();

  DCHECK(request_);
  DCHECK(config_);
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = preferences.use_history;
  SetRequestType(ConversionRequest::CONVERSION, options);
  // Keep this override request-local. Do not mutate the shared config or
  // disable native Mozc user history while bypassing Zenz feedback.
  config::Config request_config;
  const config::Config* effective_config = config_.get();
  if (preferences.ignore_zenz_feedback) {
    request_config = *config_;
    request_config.set_use_zenz_feedback_reuse(false);
    effective_config = &request_config;
  }
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*effective_config)
          .SetOptions(std::move(options))
          .Build();

  if (!converter_->StartConversion(conversion_request, &segments_)) {
    LOG(WARNING) << "StartConversion() failed";
    ResetState();
    return false;
  }

  ContextualCandidateReranker contextual_candidate_reranker;
  contextual_candidate_reranker.Rerank(&segments_, context.preceding_text());
  // The numeric TOP1 override belongs to the ZIP feature. When that feature
  // is disabled, retain the converter's original ranking even in live mode.
  if (preferences.prefer_zipcode_literal_top &&
      conversion_request.options().use_zip_code_conversion) {
    PreferStandalonePostalLiteral(composer, &segments_);
  }

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
  MozcLeftContextDebugOutput(absl::StrCat(
      "[mozc-left-context] after contextual rerank segments=",
      segments_.DebugString()));
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

  segment_index_ = 0;
  state_ = CONVERSION;
  conversion_uses_history_ = preferences.use_history;
  // Capture the original even when conversion produces no typo pool.
  size_t offset = 0;
  for (const Segment& segment : segments_.conversion_segments()) {
    if (segment.candidates_size() &&
        IsRecognizedLatinWord(composer, segment, offset)) {
      recognized_latin_word_ = true;
      break;
    }
    offset += segment.key_len();
  }
  // If TalkBack is enabled, the candidate list should be always visible to
  // propagate the candidate words to TalkBack. Otherwise, the candidate list
  // is not visible on the first conversion.
  candidate_list_visible_ = request_->is_a11y_talkback_enabled();
  candidate_moved_ = false;
  UpdateCandidateList();
  InitializeSelectedCandidateIndices();
  return true;
}

bool EngineConverter::GetReadingText(absl::string_view source_text,
                                     std::string* reading) {
  DCHECK(reading);
  reading->clear();
  Segments reverse_segments;
  ConversionOptions options;
  options.enabled_dictionary_packs = config_->enabled_dictionary_packs();
  options.incognito_mode =
      config_->incognito_mode() || request_->is_incognito_mode();
  if (!converter_->StartReverseConversionWithOptions(&reverse_segments,
                                                   source_text, options)) {
    return false;
  }
  if (reverse_segments.segments_size() == 0) {
    LOG(WARNING) << "no segments from reverse conversion";
    return false;
  }
  for (const Segment& segment : reverse_segments) {
    if (segment.candidates_size() == 0) {
      LOG(WARNING) << "got an empty segment from reverse conversion";
      return false;
    }
    reading->append(segment.candidate(0).value);
  }
  return true;
}

namespace {
Attributes GetT13nAttributes(const transliteration::TransliterationType type) {
  Attributes attributes = NO_ATTRIBUTES;
  switch (type) {
    case transliteration::HIRAGANA:  // "ひらがな"
      attributes = HIRAGANA;
      break;
    case transliteration::FULL_KATAKANA:  // "カタカナ"
      attributes = (FULL_WIDTH | KATAKANA);
      break;
    case transliteration::HALF_ASCII:  // "ascII"
      attributes = (HALF_WIDTH | ASCII | ASIS);
      break;
    case transliteration::HALF_ASCII_UPPER:  // "ASCII"
      attributes = (HALF_WIDTH | ASCII | UPPER);
      break;
    case transliteration::HALF_ASCII_LOWER:  // "ascii"
      attributes = (HALF_WIDTH | ASCII | LOWER);
      break;
    case transliteration::HALF_ASCII_CAPITALIZED:  // "Ascii"
      attributes = (HALF_WIDTH | ASCII | CAPITALIZED);
      break;
    case transliteration::FULL_ASCII:  // "ａｓｃＩＩ"
      attributes = (FULL_WIDTH | ASCII | ASIS);
      break;
    case transliteration::FULL_ASCII_UPPER:  // "ＡＳＣＩＩ"
      attributes = (FULL_WIDTH | ASCII | UPPER);
      break;
    case transliteration::FULL_ASCII_LOWER:  // "ａｓｃｉｉ"
      attributes = (FULL_WIDTH | ASCII | LOWER);
      break;
    case transliteration::FULL_ASCII_CAPITALIZED:  // "Ａｓｃｉｉ"
      attributes = (FULL_WIDTH | ASCII | CAPITALIZED);
      break;
    case transliteration::HALF_KATAKANA:  // "ｶﾀｶﾅ"
      attributes = (HALF_WIDTH | KATAKANA);
      break;
    default:
      LOG(ERROR) << "Unknown type: " << type;
      break;
  }
  return attributes;
}

// Cycles ASCII (= Alphanumeric) cases to ASIS → UPPER → LOWER → CAPITALIZED.
// example:
//   "moZc": moZc (ASIS) → MOZC (UPPER) → mozc (LOWER) → Mozc (CAPITALIZED) →
//           moZc (ASIS) → ...
//
// If UPPER, LOWER, or CAPITALIZED is the same as ASIS, skip it and cycle to the
// next case.
// example:
//   "mozc": mozc (ASIS | LOWER) → MOZC (UPPER) → Mozc (CAPITALIZED) →
//           mozc (ASIS | LOWER) →
//   "MOZC": MOZC (ASIS | UPPER) → mozc (LOWER) → Mozc (CAPITALIZED) →
//           MOZC (ASIS | UPPER) →
//   "m": m (ASIS | LOWER) → M (UPPER | CAPACALIZED) → m (ASIS | LOWER) →
//   "M": M (ASIS | UPPER | CAPACALIZED) → m (LOWER) →
//        M (ASIS | UPPER | CAPACALIZED) →
void CycleAlphaCase(Attributes query_attr, CandidateList& candidate_list) {
  Attributes current_attr =
      candidate_list.GetDeepestFocusedCandidate().attributes();

  // If the current case is same as the user typed, move to the next case.
  if (current_attr & ASIS) {
    // The next case is basically UPPER.
    // However, if the ASIS is also UPPER, skip it and move to the LOWER case.
    query_attr |= ((current_attr & UPPER) ? LOWER : UPPER);
    candidate_list.MoveNextAttributes(query_attr);
    return;
  }

  // Move to the next case. If the next case is also ASIS, skip it as it's
  // already cycled before.
  // Try up to 3 times as there are 4 cases and avoid infinite loop.
  const Attributes base_query_attr = query_attr;
  for (int i = 0; i < 3; ++i) {
    // Set query_attr to the next case and move it.
    if (current_attr & UPPER) {
      query_attr = base_query_attr | LOWER;
    } else if (current_attr & LOWER) {
      query_attr = base_query_attr | CAPITALIZED;
    } else if (current_attr & CAPITALIZED) {
      query_attr = base_query_attr | ASIS;
    } else {  // nothing.
      query_attr = base_query_attr | UPPER;
    }
    candidate_list.MoveNextAttributes(query_attr);

    // If the next case is intentional ASIS, no need to skip it.
    if (query_attr & ASIS) {
      break;
    }

    const Attributes new_attr =
        candidate_list.GetDeepestFocusedCandidate().attributes();

    // If the next case is not ASIS, no need to skip it.
    if (!(new_attr & ASIS)) {
      break;
    }

    // This checks an edge case. Even if the next case is also ASIS,
    // but the next case is only available case, we should not skip it.
    // If all possible attributes are covered by the current and next cases,
    // it means the next case is only available case.
    const Attributes sum_attr = new_attr | current_attr;
    if ((sum_attr & ASIS) && (sum_attr & UPPER) && (sum_attr & LOWER) &&
        (sum_attr & CAPITALIZED)) {
      break;
    }

    // The new case also contains ASIS, skip it and get the next case.
    current_attr = new_attr;
  }
}
}  // namespace

bool EngineConverter::ConvertToTransliteration(
    const composer::Composer& composer,
    const transliteration::TransliterationType type) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));
  if (CheckState(PREDICTION)) {
    // TODO(komatsu): A better way is to transliterate the key of the
    // focused candidate.  However it takes a long time.
    Cancel();
    DCHECK(CheckState(COMPOSITION));
  }

  Attributes query_attr =
      (GetT13nAttributes(type) &
       (HALF_WIDTH | FULL_WIDTH | ASCII | HIRAGANA | KATAKANA));

  if (CheckState(COMPOSITION | SUGGESTION)) {
    if (!Convert(composer)) {
      LOG(ERROR) << "Conversion failed";
      return false;
    }

    // TODO(komatsu): This is a workaround to transliterate the whole
    // preedit as a single segment.  We should modify
    // converter/converter.cc to enable to accept mozc::Segment::FIXED
    // from the session layer.
    if (segment_index_ + 1 != segments_.conversion_segments_size()) {
      size_t offset = 0;
      for (const Segment& segment :
           segments_.conversion_segments().drop(segment_index_ + 1)) {
        offset += segment.key_len();
      }
      ResizeSegmentWidth(composer, offset);
    }

    DCHECK(CheckState(CONVERSION));

    // The initial transliteration to ASCII is always as-is case.
    // e.g. もZc → moZc
    if (query_attr & ASCII) {
      query_attr |= ASIS;
    }
    candidate_list_.MoveToAttributes(query_attr);
  } else {
    DCHECK(CheckState(CONVERSION));
    Attributes current_attr =
        candidate_list_.GetDeepestFocusedCandidate().attributes();
    const Attributes common_attr = current_attr & query_attr;

    // Transliterations among half-width and full-width will keep the case.
    // e.g. Mozc → Ｍｏｚｃ
    if ((common_attr & ASCII) &&
        ((((query_attr & HALF_WIDTH) && (current_attr & FULL_WIDTH))) ||
         (((query_attr & FULL_WIDTH) && (current_attr & HALF_WIDTH))))) {
      query_attr |= (current_attr & (UPPER | LOWER | CAPITALIZED | ASIS));
    }

    if ((common_attr & ASCII) &&
        ((common_attr & HALF_WIDTH) || (common_attr & FULL_WIDTH))) {
      CycleAlphaCase(query_attr, candidate_list_);
    } else {
      candidate_list_.MoveNextAttributes(query_attr);
    }
  }
  candidate_list_visible_ = false;
  // Mozlumi (Build 92): a new list of the same segment, not moved yet.
  user_edited_conversion_ = true;
  candidate_moved_ = false;
  // Treat as top conversion candidate on usage stats.
  selected_candidate_indices_[segment_index_] = 0;
  SegmentFocus();
  return true;
}

bool EngineConverter::ConvertToHalfWidth(const composer::Composer& composer) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));
  if (CheckState(PREDICTION)) {
    // TODO(komatsu): A better way is to transliterate the key of the
    // focused candidate.  However it takes a long time.
    Cancel();
    DCHECK(CheckState(COMPOSITION));
  }

  std::string composition;
  if (CheckState(COMPOSITION | SUGGESTION)) {
    composition = composer.GetStringForPreedit();
  } else {
    composition = GetSelectedCandidate(segment_index_).value;
  }

  // TODO(komatsu): make a function to return a logical sum of ScriptType.
  // If composition_ is "あｂｃ", it should be treated as Katakana.
  if (Util::ContainsScriptType(composition, Util::KATAKANA) ||
      Util::ContainsScriptType(composition, Util::HIRAGANA) ||
      Util::ContainsScriptType(composition, Util::KANJI) ||
      Util::IsKanaSymbolContained(composition)) {
    return ConvertToTransliteration(composer, transliteration::HALF_KATAKANA);
  } else {
    return ConvertToTransliteration(composer, transliteration::HALF_ASCII);
  }
}

bool EngineConverter::SwitchKanaType(const composer::Composer& composer) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));
  if (CheckState(PREDICTION)) {
    // TODO(komatsu): A better way is to transliterate the key of the
    // focused candidate.  However it takes a long time.
    Cancel();
    DCHECK(CheckState(COMPOSITION));
  }

  Attributes attributes = NO_ATTRIBUTES;
  if (CheckState(COMPOSITION | SUGGESTION)) {
    if (!Convert(composer)) {
      LOG(ERROR) << "Conversion failed";
      return false;
    }

    // TODO(komatsu): This is a workaround to transliterate the whole
    // preedit as a single segment.  We should modify
    // converter/converter.cc to enable to accept mozc::Segment::FIXED
    // from the session layer.
    if (segments_.conversion_segments_size() != 1) {
      uint8_t offset = 0;
      for (size_t i = 0; i < segments_.conversion_segments_size(); ++i) {
        offset += segments_.conversion_segment(i).key_len();
      }
      DCHECK(request_);
      DCHECK(config_);
      const ConversionRequest conversion_request =
          ConversionRequestBuilder()
              .SetComposer(composer)
              .SetRequestView(*request_)
              .SetConfigView(*config_)
              .SetRequestType(ConversionRequest::CONVERSION)
              .Build();
      if (!converter_->ResizeSegments(&segments_, conversion_request, 0,
                                      {offset})) {
        LOG(WARNING) << "ResizeSegment failed for segments.";
        DLOG(WARNING) << segments_.DebugString();
      }
      UpdateCandidateList();
    }

    attributes = (FULL_WIDTH | KATAKANA);
  } else {
    const Attributes current_attributes =
        candidate_list_.GetDeepestFocusedCandidate().attributes();
    // "漢字" -> "かんじ" -> "カンジ" -> "ｶﾝｼﾞ" -> "かんじ" -> ...
    if (current_attributes & HIRAGANA) {
      attributes = (FULL_WIDTH | KATAKANA);
    } else if ((current_attributes & KATAKANA) &&
               (current_attributes & FULL_WIDTH)) {
      attributes = (HALF_WIDTH | KATAKANA);
    } else {
      attributes = HIRAGANA;
    }
  }

  DCHECK(CheckState(CONVERSION));
  candidate_list_.MoveNextAttributes(attributes);
  candidate_list_visible_ = false;
  // Mozlumi (Build 92): a new list of the same segment, not moved yet.
  user_edited_conversion_ = true;
  candidate_moved_ = false;
  // Treat as top conversion candidate on usage stats.
  selected_candidate_indices_[segment_index_] = 0;
  SegmentFocus();
  return true;
}

bool EngineConverter::Suggest(const composer::Composer& composer,
                              const commands::Context& context,
                              const ConversionPreferences& preferences) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION));
  candidate_list_visible_ = false;

  // Normalize the current state by resetting the previous state.
  ResetState();

  // If we are on a password field, suppress suggestion.
  if (!preferences.request_suggestion ||
      composer.GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }

  // Initialize the conversion request and segments for suggestion.
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = preferences.use_history;
  segments_.clear_conversion_segments();

  const size_t cursor = composer.GetCursor();

  // We have four (2x2) conditions for
  // (use_prediction_candidate, use_partial_composition):
  // - (false, false): Original suggestion behavior on desktop.
  // - (false, true): Never happens.
  // - (true, false): Mobile suggestion with richer candidates through
  //                  prediction API.
  // - (true, true): Mobile suggestion with richer candidates through
  //                  prediction API, using partial composition text.
  const bool use_prediction_candidate = request_->mixed_conversion();
  const bool use_partial_composition =
      (cursor != composer.GetLength() && cursor != 0 &&
       request_->mixed_conversion());

  // Setup request based on the above two flags.
  options.use_actual_converter_for_realtime_conversion = true;
  if (use_partial_composition) {
    // Auto partial suggestion should be activated only when we use all the
    // composition.
    // Note: For now, use_partial_composition is only for mobile typing.
    SetRequestType(ConversionRequest::PARTIAL_PREDICTION, options);
  } else {
    options.create_partial_candidates = request_->auto_partial_suggestion();
    if (use_prediction_candidate) {
      SetRequestType(ConversionRequest::PREDICTION, options);
    } else {
      SetRequestType(ConversionRequest::SUGGESTION, options);
    }
  }

  DCHECK(config_);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .Build();

  // Start actual suggestion/prediction.
  bool result = converter_->StartPrediction(conversion_request, &segments_);
  if (!result) {
    MOZC_VLOG(1)
        << "Start(Partial?)(Suggestion|Prediction)ForRequest() returns no "
           "suggestions.";
    // Clear segments and keep the context
    converter_->CancelConversion(&segments_);
    return false;
  }

  // Fill incognito candidates if required.
  // The candidates are always from suggestion API
  // as richer results are not needed.
  if (request_->fill_incognito_candidate_words()) {
    ConversionRequest::Options incognito_options = conversion_request.options();
    incognito_options.enable_user_history_for_conversion = false;
    incognito_options.request_type = use_partial_composition
                                         ? ConversionRequest::PARTIAL_SUGGESTION
                                         : ConversionRequest::SUGGESTION;
    incognito_options.incognito_mode = true;
    const ConversionRequest incognito_conversion_request =
        ConversionRequestBuilder()
            .SetConversionRequestView(conversion_request)
            .SetConfigView(*config_)
            .SetOptions(std::move(incognito_options))
            .Build();
    incognito_segments_.Clear();
    result = converter_->StartPrediction(incognito_conversion_request,
                                         &incognito_segments_);
    if (!result) {
      MOZC_VLOG(1)
          << "Start(Partial?)SuggestionForRequest() for incognito request "
             "returned no suggestions.";
      // TODO(noriyukit): Check if fall through here is ok.
    }
  }
  DCHECK_EQ(segments_.conversion_segments_size(), 1);

  // Copy current suggestions so that we can merge
  // prediction/suggestions later
  previous_suggestions_ = segments_.conversion_segment(0);

  // Overwrite the request type to SUGGESTION.
  // Without this logic, a candidate gets focused that is unexpected behavior.
  request_type_ = ConversionRequest::SUGGESTION;

  // TODO(komatsu): the next line can be deleted.
  segment_index_ = 0;
  state_ = SUGGESTION;
  UpdateCandidateList();
  candidate_list_visible_ = true;
  InitializeSelectedCandidateIndices();
  return true;
}

bool EngineConverter::IsEmptySegment(const Segment& segment) const {
  return ((segment.candidates_size() == 0) &&
          (segment.meta_candidates_size() == 0));
}

bool EngineConverter::Predict(const composer::Composer& composer,
                              const commands::Context& context,
                              const ConversionPreferences& preferences) {
  // TODO(komatsu): DCHECK should be
  // DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION));
  DCHECK(CheckState(COMPOSITION | SUGGESTION | CONVERSION | PREDICTION));
  ResetResult();

  // Keep the focused suggestion's provenance until a replacement candidate
  // list has actually been built. A failed expansion must not turn the held
  // suggestion into an unrelated prediction.
  // Initialize the segments and conversion_request for prediction
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = preferences.use_history;
  DCHECK(request_);
  DCHECK(config_);
  SetRequestType(ConversionRequest::PREDICTION, options);
  options.use_actual_converter_for_realtime_conversion = true;
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .Build();

  const bool predict_first =
      !CheckState(PREDICTION) && IsEmptySegment(previous_suggestions_);

  const bool predict_expand =
      (CheckState(PREDICTION) && !IsEmptySegment(previous_suggestions_) &&
       candidate_list_.size() > 0 && candidate_list_.focused() &&
       candidate_list_.focused_index() == candidate_list_.last_index());

  if (predict_expand) {
    // Expansion is speculative: preserve the held suggestion and its focused
    // candidate if the predictor fails or produces no usable candidates.
    // In particular, never rebuild CandidateList from an empty Segments.
    Segments expanded = segments_;
    expanded.clear_conversion_segments();
    if (!converter_->StartPredictionWithPreviousSuggestion(
            conversion_request, previous_suggestions_, &expanded) ||
        expanded.conversion_segments_size() != 1 ||
        expanded.conversion_segment(0).candidates_size() == 0) {
      return false;
    }
    segments_ = std::move(expanded);
  } else {
    segments_.clear_conversion_segments();
    if (predict_first) {
      if (!converter_->StartPredictionWithPreviousSuggestion(
              conversion_request, previous_suggestions_, &segments_)) {
        ResetState();
        return false;
      }
    } else {
      converter_->PrependCandidates(conversion_request, previous_suggestions_,
                                    &segments_);
    }
  }

  // This marker refers to the old displayed suggestion IDs. It must only be
  // invalidated after successfully replacing that list.
  focused_suggestion_for_learning_ = false;
  segment_index_ = 0;
  state_ = PREDICTION;
  UpdateCandidateList();
  candidate_list_visible_ = true;
  InitializeSelectedCandidateIndices();
  return true;
}

void EngineConverter::MaybeExpandPrediction(
    const composer::Composer& composer) {
  DCHECK(CheckState(PREDICTION | CONVERSION));

  // Expand the current suggestions and fill with Prediction results.
  if (!CheckState(PREDICTION) || IsEmptySegment(previous_suggestions_) ||
      !candidate_list_.focused() ||
      candidate_list_.focused_index() != candidate_list_.last_index()) {
    return;
  }
  // A displayed suggestion can be held while a trailing romaji is pending.
  // Do not merge that stale list into a prediction for a different key.
  // On a matching key the original end-of-list expansion remains available.
  if (focused_suggestion_for_learning_ &&
      previous_suggestions_.key() != composer.GetQueryForPrediction()) {
    return;
  }

  DCHECK(CheckState(PREDICTION));
  ResetResult();

  // Candidate indices and integer IDs are local to one prediction result.
  // Preserve the focused candidate by its reading and surface, rather than
  // interpreting an old index as a candidate in a newly generated list.
  if (segments_.conversion_segments_size() != 1) {
    return;
  }
  const Segment& previous_segment = segments_.conversion_segment(0);
  const int previous_id = candidate_list_.focused_id();
  if (!previous_segment.is_valid_index(previous_id)) {
    return;
  }
  const converter::Candidate& previous_candidate =
      previous_segment.candidate(previous_id);
  const std::string previous_key = previous_candidate.key;
  const std::string previous_value = previous_candidate.value;
  if (!Predict(composer, conversion_preferences_)) {
    return;
  }

  // Successful expansion always has a nonempty regular candidate list (the
  // speculative Predict path rejects empty results). The old candidate may
  // have moved, disappeared, or received a different numeric candidate ID.
  const Segment& expanded_segment = segments_.conversion_segment(0);
  bool restored = false;
  for (size_t i = 0; i < candidate_list_.size(); ++i) {
    const Candidate& item = candidate_list_.candidate(i);
    if (item.HasSubcandidateList() ||
        !expanded_segment.is_valid_index(item.id())) {
      continue;
    }
    const converter::Candidate& candidate =
        expanded_segment.candidate(item.id());
    if (candidate.key == previous_key && candidate.value == previous_value) {
      restored = candidate_list_.MoveToId(item.id());
      break;
    }
  }
  if (!restored) {
    // No equivalent candidate survived: do not select an unrelated result at
    // the old integer index. CandidateNext() will wrap from here to the new
    // first candidate. This also works when the expanded list shrinks.
    candidate_list_.MoveLast();
  }
  UpdateSelectedCandidateIndex();
}

void EngineConverter::Cancel() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  ResetResult();

  // Clear segments and keep the context
  converter_->CancelConversion(&segments_);
  ResetState();
}

void EngineConverter::Reset() {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));

  // Even if composition mode, call ResetConversion
  // in order to clear history segments.
  converter_->ResetConversion(&segments_);

  // Reset() must also clear the pending output result.  In COMPOSITION state,
  // callers such as Session::CommitStringDirectly() may reset the converter
  // before setting their own direct-commit result.  If a previous CommitPreedit
  // left result_ populated, PopOutput() would otherwise emit that stale result
  // instead of the direct-commit string.
  ResetResult();

  if (CheckState(COMPOSITION)) {
    return;
  }

  // Reset segments (and its internal context)
  ResetState();
}

void EngineConverter::Commit(const composer::Composer& composer,
                             const commands::Context& context) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  if (!UpdateResult(0, segments_.conversion_segments_size(), nullptr)) {
    Cancel();
    ResetState();
    return;
  }
  MaybeLearnTypingCorrection(composer, context);
  MaybeLearnSelfFixFeedback(composer, context);

  for (size_t i = 0; i < segments_.conversion_segments_size();
       i += GetSegmentSpan(i)) {
    const int cand_idx = GetCandidateIndexForConverter(i);
    if (!converter_->CommitSegmentValue(&segments_, i, cand_idx)) {
      LOG(WARNING) << "Failed to commit segment " << i;
    }
  }
  CommitSegmentsSize(state_, context);
  DCHECK(request_);
  DCHECK(config_);
  // A suggestion promoted to a focused prediction still represents the
  // original explicitly selected suggestion.  Do not lose that provenance
  // when Session switches to CONVERSION and uses the ordinary Commit path.
  // This marker is set only by successful suggestion-list focus and cleared
  // on a fresh conversion, prediction, cancellation, or completed commit.
  ConversionRequest::Options options;
  options.enable_verified_suggestion_segment_learning =
      focused_suggestion_for_learning_ && !request_->mixed_conversion() &&
      !request_->zero_query_suggestion() && conversion_preferences_.use_history;
  const ConversionRequest conversion_request = ConversionRequestBuilder()
                                                   .SetComposer(composer)
                                                   .SetRequestView(*request_)
                                                   .SetContextView(context)
                                                   .SetConfigView(*config_)
                                                   .SetOptions(options)
                                                   .Build();
  converter_->FinishConversion(conversion_request, &segments_);
  ResetState();
}

void EngineConverter::CommitContext(const composer::Composer& composer,
                                    const commands::Context& context) {
  const ConversionRequest conversion_request = ConversionRequestBuilder()
                                                   .SetComposer(composer)
                                                   .SetRequestView(*request_)
                                                   .SetContextView(context)
                                                   .SetConfigView(*config_)
                                                   .Build();
  converter_->CommitContext(conversion_request);
}

bool EngineConverter::LearnExternalConversionResult(
    absl::string_view key,
    absl::string_view value,
    const commands::Context& context) {
  if (key.empty() || value.empty()) {
    return false;
  }

  DCHECK(request_);
  DCHECK(config_);

  if (!conversion_preferences_.use_history) {
    return false;
  }

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;

  // This path intentionally learns exactly one external full-sequence
  // conversion result.  It must not write Zenz feedback TSV records or infer
  // segment-local evidence.
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(key)
          .Build();

  return converter_->LearnExternalConversionResult(
      conversion_request, key, value);
}

bool EngineConverter::LearnExternalConversionSegments(
    absl::Span<const ExternalConversionSegment> segments,
    const commands::Context& context) {
  if (segments.empty()) {
    return false;
  }

  DCHECK(request_);
  DCHECK(config_);

  if (!conversion_preferences_.use_history) {
    return false;
  }

  std::string full_key;
  for (const ExternalConversionSegment& segment : segments) {
    if (segment.key.empty() || segment.value.empty()) {
      return false;
    }
    absl::StrAppend(&full_key, segment.key);
  }

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;

  // Learn one externally committed segmented result.  The segment list is
  // already projected by session code and represents a virtual normal
  // conversion commit, not segment-local Zenz feedback-store records.
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(full_key)
          .Build();

  return converter_->LearnExternalConversionSegments(
      conversion_request, segments);
}

uint64_t EngineConverter::LearnExternalConversionResultReversibly(
    absl::string_view key,
    absl::string_view value,
    const commands::Context& context) {
  if (key.empty() || value.empty() ||
      external_learning_revert_segments_.size() >=
          kMaxExternalLearningRevertEntries) {
    return 0;
  }

  DCHECK(request_);
  DCHECK(config_);
  if (!conversion_preferences_.use_history) {
    return 0;
  }

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  options.reversible_external_learning = true;
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(key)
          .Build();

  Segments revert_segments;
  if (!converter_->LearnExternalConversionResultReversibly(
          conversion_request, key, value, &revert_segments)) {
    return 0;
  }
  const uint64_t revert_id = revert_segments.revert_id();
  if (revert_id == 0) {
    LOG(ERROR) << "Reversible external learning returned no revert_id";
    return 0;
  }
  external_learning_revert_segments_.push_back(revert_segments);
  return revert_id;
}

uint64_t EngineConverter::LearnExternalConversionSegmentsReversibly(
    absl::Span<const ExternalConversionSegment> segments,
    const commands::Context& context) {
  if (segments.empty() ||
      external_learning_revert_segments_.size() >=
          kMaxExternalLearningRevertEntries) {
    return 0;
  }

  DCHECK(request_);
  DCHECK(config_);
  if (!conversion_preferences_.use_history) {
    return 0;
  }

  std::string full_key;
  for (const ExternalConversionSegment& segment : segments) {
    if (segment.key.empty() || segment.value.empty()) {
      return 0;
    }
    absl::StrAppend(&full_key, segment.key);
  }

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  options.reversible_external_learning = true;
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(full_key)
          .Build();

  Segments revert_segments;
  if (!converter_->LearnExternalConversionSegmentsReversibly(
          conversion_request, segments, &revert_segments)) {
    return 0;
  }
  const uint64_t revert_id = revert_segments.revert_id();
  if (revert_id == 0) {
    LOG(ERROR) << "Reversible external segment learning returned no revert_id";
    return 0;
  }
  external_learning_revert_segments_.push_back(revert_segments);
  return revert_id;
}

bool EngineConverter::RevertExternalConversionLearning(uint64_t revert_id) {
  const auto it = std::find_if(
      external_learning_revert_segments_.begin(),
      external_learning_revert_segments_.end(),
      [revert_id](const Segments& segments) {
        return segments.revert_id() == revert_id;
      });
  if (it == external_learning_revert_segments_.end()) {
    return false;
  }

  converter_->RevertConversion(&*it);
  external_learning_revert_segments_.erase(it);
  return true;
}

bool EngineConverter::ConfirmExternalConversionLearning(uint64_t revert_id) {
  const auto it = std::find_if(
      external_learning_revert_segments_.begin(),
      external_learning_revert_segments_.end(),
      [revert_id](const Segments& segments) {
        return segments.revert_id() == revert_id;
      });
  if (it == external_learning_revert_segments_.end()) {
    return false;
  }

  converter_->DiscardConversionRevertState(&*it);
  external_learning_revert_segments_.erase(it);
  return true;
}

// The successful successor and the old owner share the same backing
// converter. Move opaque rollback tokens exactly once; Clone() must
// continue to drop ownership in ordinary snapshots/Undo contexts.
bool EngineConverter::TransferExternalConversionLearningOwnershipTo(
    EngineConverterInterface* successor) {
  if (successor == nullptr || successor == this) {
    return false;
  }
  return successor->ReceiveExternalConversionLearningOwnership(
      converter_.get(), &external_learning_revert_segments_);
}

bool EngineConverter::ReceiveExternalConversionLearningOwnership(
    const ConverterInterface* source_backend,
    std::vector<Segments>* handles) {
  if (source_backend == nullptr || source_backend != converter_.get() ||
      handles == nullptr || !external_learning_revert_segments_.empty()) {
    return false;
  }
  external_learning_revert_segments_ = std::move(*handles);
  return true;
}

void EngineConverter::AddTypingCorrectionCandidates(
    const composer::Composer& composer, const commands::Context& context) {
  // Mozlumi (Build 89): the fixes of a conversion can be turned off apart
  // from the other typo fixes (use_typo_correction_conversion). Build 92:
  // romaji input only (IsRomajiInput()).
  if (!CheckState(CONVERSION) || !config_->use_typing_correction() ||
      !config_->use_typo_correction_conversion() ||
      !IsRomajiInput(*config_) || request_->mixed_conversion() ||
      segments_.conversion_segments_size() == 0) {
    return;
  }
  // Only romaji input typed with the keyboard can be corrected.
  const std::string raw = composer.GetRawString();
  const bool romaji_only = std::all_of(raw.begin(), raw.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || c == '-';
  });
  // Mozlumi (Build 94): input with other keys typed with the keyboard (a word
  // in the alphabet such as "ChiFi", numbers, "、") is corrected too, by the
  // sentence fixes, which keep those keys (GenerateTypedRomajiTypos(),
  // RetypeComposer()). Until Build 93 such input was not corrected at all.
  if (raw.size() < 3 ||
      (!romaji_only && std::any_of(raw.begin(), raw.end(), [](char c) {
        return c < 0x21 || c > 0x7E;
      }))) {
    return;
  }
  const bool has_sentence_fix =
      raw.size() >= 4 && (AddDanglingRomajiFix(composer, context) ||
                          AddSentenceTypoFixes(composer, context));
  const std::string key = composer.GetQueryForConversion();
  const bool history = conversion_uses_history_ && !config_->incognito_mode() &&
                       !request_->is_incognito_mode() &&
                       config_->history_learning_level() != Config::NO_HISTORY &&
                       config_->use_history_suggest() && !context.is_private_input() &&
                       context.input_field_type() != commands::Context::PASSWORD &&
                       composer.GetInputFieldType() != commands::Context::PASSWORD &&
                       IsHistoryTypoKey(key);
  const bool words = !has_sentence_fix && romaji_only && raw.size() >= 4;
  const bool short_input = !has_sentence_fix && romaji_only && raw.size() <= 5;
  if (!history && !words && !short_input) return;

  const Segment& top = segments_.conversion_segment(0);
  if (top.candidates_size() == 0) return;
  int focused = segment_index_ == 0 ? candidate_list_.focused_id() : 0;
  const auto* selected = focused > 0 && top.is_valid_index(focused)
                             ? &top.candidate(focused)
                             : nullptr;
  Segments predicted;
  if (words || history) PredictCorrections(composer, context, &predicted);
  const Segment* prediction = predicted.conversion_segments_size() == 0
                                  ? nullptr
                                  : &predicted.conversion_segment(0);
  const size_t length = Util::CharsLen(key);
  const size_t word_count =
      words && prediction ? AddWordCorrections(*prediction, length) : 0;
  const bool placed = short_input &&
                      AddShortCorrections(composer, context, raw, key,
                                          word_count == 0 ? 1 : 2);
  const bool from_history =
      history && prediction && AddHistoryCorrection(*prediction, length);
  if (word_count == 0 && !placed && !from_history) return;
  typing_correction_offered_ = true;
  if (segment_index_ == 0) {
    if (selected) {
      for (size_t i = 1; i < top.candidates_size(); ++i) {
        if (&top.candidate(i) == selected) {
          focused = i;
          break;
        }
      }
    }
    UpdateCandidateList();
    candidate_list_.MoveToId(focused);
    if (focused > 0) UpdateSelectedCandidateIndex();
  }
}

bool EngineConverter::IsHistoryTypoKey(absl::string_view key) {
  bool has_letter = false;
  bool has_kana = false;
  for (char32_t c : Util::Utf8ToUtf32(key)) {
    if (Util::GetScriptType(c) == Util::HIRAGANA || c == U'ー') {
      has_kana = true;
    } else if (!has_letter &&
               ((c >= U'a' && c <= U'z') || (c >= U'ａ' && c <= U'ｚ'))) {
      has_letter = true;
    } else {
      return false;
    }
  }
  return has_kana && has_letter;
}

bool EngineConverter::AddHistoryCorrection(const Segment& predicted,
                                            size_t key_len) {
  constexpr auto flags = converter::Attribute::USER_HISTORY_PREDICTION |
                         converter::Attribute::SPELLING_CORRECTION;
  for (size_t i = 0; i < predicted.candidates_size(); ++i) {
    const auto& c = predicted.candidate(i);
    if ((c.attributes & flags) != flags) continue;
    const size_t length = Util::CharsLen(c.key);
    if (c.key.empty() || c.value.empty() || length + 1 < key_len ||
        length > key_len + 1) {
      continue;
    }
    return PlaceSupplementalFix(c, c.key, c.value, 1);
  }
  return false;
}

void EngineConverter::PredictCorrections(const composer::Composer& composer,
                                         const commands::Context& context,
                                         Segments* predicted) const {
  ConversionRequest::Options options;
  options.request_type = ConversionRequest::PREDICTION;
  options.enable_user_history_for_conversion =
      conversion_uses_history_;
  // Only the corrected words are used; skip the costly sentence conversion.
  config::Config prediction_config = *config_;
  prediction_config.set_use_realtime_conversion(false);
  // The corrected words of a conversion follow the setting of conversions,
  // also when the corrected suggestions are turned off.
  prediction_config.set_use_typo_correction_suggestion(true);
  const ConversionRequest prediction_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(prediction_config)
          .SetOptions(std::move(options))
          .Build();
  if (!converter_->StartPrediction(prediction_request, predicted)) {
    predicted->Clear();
  }
}

size_t EngineConverter::AddWordCorrections(const Segment& predicted_segment,
                                           size_t key_len) {
  // At most this many corrected candidates are added after the top candidate.
  constexpr size_t kMaxCorrections = 3;
  // A corrected reading may differ from the typed one by this many
  // characters (e.g. a missed or an extra mora). Longer predicted words are
  // not what the user typed.
  constexpr size_t kMaxLengthDiff = 2;
  Segment* top_segment = segments_.mutable_conversion_segment(0);
  const uint32_t span = segments_.conversion_segments_size();
  int position = std::min<int>(1, top_segment->candidates_size());
  size_t added = 0;
  for (size_t i = 0;
       i < predicted_segment.candidates_size() && added < kMaxCorrections;
       ++i) {
    const converter::Candidate& c = predicted_segment.candidate(i);
    if (!(c.attributes & converter::Attribute::TYPING_CORRECTION)) {
      continue;
    }
    const size_t len = Util::CharsLen(c.key);
    if (len + kMaxLengthDiff < key_len || len > key_len + kMaxLengthDiff) {
      continue;
    }
    bool duplicated = false;
    for (size_t j = 0; j < top_segment->candidates_size(); ++j) {
      const converter::Candidate& existing = top_segment->candidate(j);
      if (existing.value == c.value &&
          existing.effective_converted_segment_count() == span) {
        duplicated = true;
        break;
      }
    }
    if (duplicated) {
      continue;
    }
    auto candidate = std::make_unique<converter::Candidate>(c);
    candidate->converted_segment_count = span;
    MarkTypingCorrection(candidate.get());
    if (candidate->description.empty()) {
      candidate->description = "補正";
    }
    top_segment->insert_candidate(position++, std::move(candidate));
    ++added;
  }
  return added;
}

bool EngineConverter::PlaceSupplementalFix(const converter::Candidate& source,
                                           const std::string& key,
                                           const std::string& value,
                                           size_t position) {
  Segment* top = segments_.mutable_conversion_segment(0);
  const uint32_t span = segments_.conversion_segments_size();
  for (size_t i = 0; i < top->candidates_size(); ++i) {
    const auto& existing = top->candidate(i);
    if (existing.value != value ||
        existing.effective_converted_segment_count() != span) {
      continue;
    }
    if (i < position) return false;
    if (i > position) top->move_candidate(i, position);
    return true;
  }
  auto candidate = std::make_unique<converter::Candidate>(source);
  candidate->key = candidate->content_key = key;
  candidate->value = candidate->content_value = value;
  candidate->converted_segment_count = span;
  candidate->inner_segment_boundary = converter::InnerSegmentBoundary();
  candidate->proper_noun_spans.clear();
  MarkTypingCorrection(candidate.get());
  candidate->mozlumi_supplemental_fix = true;
  candidate->description = "補正";
  candidate->a11y_description.clear();
  candidate->display_value.clear();
  candidate->prefix.clear();
  candidate->mozlumi_misreading_correction.clear();
  top->insert_candidate(position, std::move(candidate));
  return true;
}

namespace {

// Number of trailing Latin letters, i.e. romaji that is still pending in the
// composition ("よくやry" -> 2). The preedit shows them in full width
// ("よくやｒｙ") with the default character form, so both are counted.
size_t TrailingAsciiLetters(absl::string_view preedit) {
  const std::string s = japanese::FullWidthAsciiToHalfWidthAscii(preedit);
  size_t n = 0;
  while (n < s.size()) {
    const char c = s[s.size() - 1 - n];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
      break;
    }
    ++n;
  }
  return n;
}

// Mozlumi: the learned typos (the typo habits and the fixes the user typed
// again) follow the rules of Mozc's user history. They are not even read in
// incognito mode or when learning is off (NO_HISTORY).
bool CanUseLearnedTypos(const config::Config& config,
                        const commands::Request& request) {
  // Build 89: they can also be turned off by themselves
  // (use_typo_correction_learning). Build 92: romaji input only.
  return config.use_typo_correction_learning() && !config.incognito_mode() &&
         !request.is_incognito_mode() &&
         config.history_learning_level() != config::Config::NO_HISTORY &&
         IsRomajiInput(config);
}

// Mozlumi (Build 89): how readily the typo fixes of a conversion and of Enter
// are offered (typo_correction_strength). NORMAL is the Build 87 setting.
// The sentence fixes were set with eval/analyze_sent2.py on the Aozora phrases
// (sent_out2_a.tsv; one typo / two typos fixed, correctly typed phrases that
// get a fix): WEAK 51.5% / 16.4% / 2.0%, NORMAL 56.5% / 17.6% / 4.9%,
// STRONG 60.5% / 19.9% / 8.8%.
struct TypoCorrectionLimits {
  SentenceTypoDecision decision;
  size_t max_sentence_offers;
  size_t max_learned_fixes;
  size_t max_enter_fixes;
};

TypoCorrectionLimits GetTypoCorrectionLimits(const config::Config& config) {
  TypoCorrectionLimits limits;
  limits.decision.cost_per_typo = 3000.0f;
  limits.decision.margin = 3000;
  limits.decision.two_edit_penalty = 2000;
  limits.max_sentence_offers = 3;
  limits.max_learned_fixes = 2;
  limits.max_enter_fixes = 5;
  switch (config.typo_correction_strength()) {
    case config::Config::TYPO_CORRECTION_WEAK:
      limits.decision.margin = 5000;
      limits.decision.two_edit_penalty = 3000;
      limits.max_learned_fixes = 1;
      limits.max_enter_fixes = 3;
      break;
    case config::Config::TYPO_CORRECTION_STRONG:
      limits.decision.margin = 2000;
      limits.max_sentence_offers = 5;
      break;
    default:
      break;
  }
  return limits;
}

// Only the default learning level learns, and never from private input or
// password fields.
bool CanLearnTypos(const config::Config& config,
                   const commands::Request& request,
                   const commands::Context& context,
                   const composer::Composer& composer) {
  return CanUseLearnedTypos(config, request) &&
         config.history_learning_level() == config::Config::DEFAULT_HISTORY &&
         !context.is_private_input() &&
         context.input_field_type() != commands::Context::PASSWORD &&
         composer.GetInputFieldType() != commands::Context::PASSWORD;
}

// AutoSwitchMode can already have changed a word to ASCII before Space.
// Then the segment key and the surface both contain the whole word. Check
// the underlying kana for the same span rather than guessing from its length.
bool IsRecognizedLatinWord(const composer::Composer& composer,
                           const Segment& segment, size_t offset) {
  const auto key = segment.key();
  if (!HasLatinAfterAlphabetWords(key)) return false;
  const auto& value = segment.candidate(0).value;
  if (HasExpandedLatinWord(key, value)) return true;
  const size_t length = Util::CharsLen(key);
  if (offset + length > composer.GetLength()) return false;
  const std::string kana = composer.GetSubTransliteration(
      transliteration::HIRAGANA, offset, length);
  return HasExpandedLatinWord(kana, value);
}

}  // namespace

namespace {
constexpr double kShortTypoCost = 3000;
constexpr int kShortSwapMargin = 2000;
constexpr size_t kShortConversionLimit = 24;
constexpr size_t kShortOfferLimit = 2;
constexpr size_t kShortWeakOfferLimit = 1;
constexpr size_t kShortSwapLimit = 1;

bool UnusualInitial(absl::string_view key) {
  return !key.empty() &&
         std::u32string_view(U"んっーぁぃぅぇぉゃゅょゎ").find(
             Util::Utf8ToCodepoint(key)) != std::u32string_view::npos;
}

bool HasShortTypoSignal(absl::string_view key) {
  if (key.empty()) return false;
  const char32_t first = Util::Utf8ToCodepoint(key);
  if (std::u32string_view(U"ぁぃぅぇぉゃゅょゎ").find(first) !=
      std::u32string_view::npos) {
    return false;
  }
  if (HasStrayRomaji(key)) return true;
  if (first != U'ん' && first != U'っ' && first != U'ー') return false;
  for (const auto prefix : {"んで", "んじゃ", "んだ", "んな", "んち", "って",
                            "っす", "っぽ", "っけ", "っしょ", "っと"}) {
    if (absl::StartsWith(key, prefix)) return false;
  }
  return true;
}
}  // namespace

bool EngineConverter::AddShortCorrections(const composer::Composer& composer,
                                           const commands::Context& context,
                                           const std::string& raw,
                                           const std::string& key,
                                           size_t position) {
  const bool signal = HasShortTypoSignal(key);
  const bool weak =
      config_->typo_correction_strength() == Config::TYPO_CORRECTION_WEAK;
  if (!signal && (weak || raw.size() < 4 || HasLatinFrom(key, 0))) return false;
  const Segment& top = segments_.conversion_segment(0);
  if (top.candidates_size() == 0) return false;

  const size_t limit = signal ? (weak ? kShortWeakOfferLimit : kShortOfferLimit)
                              : kShortSwapLimit;
  const auto original_cost = SentenceCost(segments_);
  auto edits = prediction::GenerateRomanTypoCandidates(raw, 3);
  auto* habits = prediction::TypoHabitStore::Get();
  if (CanUseLearnedTypos(*config_, *request_)) {
    for (auto& edit : edits) {
      edit.cost = std::max(0.0f, edit.cost + habits->CostAdjustment(edit.edit));
    }
    std::stable_sort(edits.begin(), edits.end(),
                     [](const auto& a, const auto& b) { return a.cost < b.cost; });
  }
  const auto score = [](const SentenceTypoCandidate& c) {
    return c.sentence_cost + kShortTypoCost * c.typo_cost;
  };
  std::set<std::string> seen = {key};
  std::vector<SentenceTypoCandidate> fixes;
  for (const auto& edit : edits) {
    // Even a zero-cost conversion must beat the typed sentence.
    if (!signal && (!absl::StartsWith(edit.edit, "t:") ||
                    kShortTypoCost * edit.cost + kShortSwapMargin >= original_cost)) {
      continue;
    }
    const auto retyped = RetypeComposer(composer, edit.romaji);
    if (!retyped) continue;
    const std::string reading = retyped->GetQueryForConversion();
    if (reading.empty() || UnusualInitial(reading) || HasLatinFrom(reading, 0) ||
        !seen.insert(reading).second) {
      continue;
    }
    auto fix = ConvertSentenceTypoFix(*converter_, composer, edit.romaji,
                                      *request_, *config_, context,
                                      conversion_uses_history_, {});
    if (fix) {
      fix->edit = edit.edit;
      fix->typo_cost = edit.cost;
      if (signal || score(*fix) + kShortSwapMargin < original_cost) {
        fixes.push_back(std::move(*fix));
      }
    }
    if (seen.size() - 1 >= kShortConversionLimit) break;
  }
  std::stable_sort(fixes.begin(), fixes.end(), [&](const auto& a, const auto& b) {
    return score(a) < score(b);
  });
  const bool learn = CanLearnTypos(*config_, *request_, context, composer);
  size_t added = 0;
  for (const auto& fix : fixes) {
    if (!PlaceSupplementalFix(top.candidate(0), fix.key, fix.value,
                              position + added)) {
      continue;
    }
    if (learn && top.candidate(position + added).mozlumi_supplemental_fix) {
      habits->Remember(raw, fix.key, fix.edit);
    }
    if (++added == limit) break;
  }
  return added != 0;
}

bool EngineConverter::AddDanglingRomajiFix(const composer::Composer& composer,
                                           const commands::Context& context) {
  // One pending letter is often intended ("おk", "ｗ"). Two or more letters
  // that could not become kana ("ry", "ky", "sh") are almost always a typo.
  constexpr size_t kMinDanglingLetters = 2;
  // Only the most plausible fix is added; a second one is usually noise
  // ("よくやりゃ").
  constexpr size_t kMaxFixes = 1;
  // Fixes that still leave pending romaji are skipped cheaply; this bounds
  // how many are tried.
  constexpr size_t kMaxFixesToCheck = 80;

  const std::string raw = composer.GetRawString();
  const size_t dangling = TrailingAsciiLetters(composer.GetStringForPreedit());
  if (dangling < kMinDanglingLetters || dangling >= raw.size()) {
    return false;
  }
  const size_t fixed_prefix = raw.size() - dangling;

  std::vector<prediction::RomanTypoCandidate> candidates =
      prediction::GenerateRomanTypoCandidates(raw);
  // Only the dangling letters are changed.
  std::erase_if(candidates, [&](const prediction::RomanTypoCandidate& c) {
    return c.romaji.size() < fixed_prefix ||
           absl::string_view(c.romaji).substr(0, fixed_prefix) !=
               absl::string_view(raw).substr(0, fixed_prefix);
  });
  prediction::TypoHabitStore* habits = prediction::TypoHabitStore::Get();
  const bool learn_typos =
      CanLearnTypos(*config_, *request_, context, composer);
  if (CanUseLearnedTypos(*config_, *request_)) {
    for (prediction::RomanTypoCandidate& c : candidates) {
      c.cost = std::max(0.0f, c.cost + habits->CostAdjustment(c.edit));
    }
  }
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const prediction::RomanTypoCandidate& a,
                      const prediction::RomanTypoCandidate& b) {
                     return a.cost < b.cost;
                   });

  Segment* top_segment = segments_.mutable_conversion_segment(0);
  if (top_segment->candidates_size() == 0) {
    return false;
  }
  const uint32_t span = segments_.conversion_segments_size();
  size_t added = 0;
  size_t checked = 0;
  std::vector<std::string> seen_keys;
  for (const prediction::RomanTypoCandidate& fix : candidates) {
    if (added >= kMaxFixes || checked >= kMaxFixesToCheck) {
      break;
    }
    ++checked;
    composer::Composer fixed = composer;
    fixed.EditErase();
    fixed.SetInputMode(composer.GetInputMode());
    fixed.InsertCharacter(fix.romaji);
    // The fix must leave no pending romaji.
    if (TrailingAsciiLetters(fixed.GetStringForPreedit()) != 0) {
      continue;
    }
    const std::string fixed_key = fixed.GetQueryForConversion();
    if (fixed_key.empty() ||
        std::find(seen_keys.begin(), seen_keys.end(), fixed_key) !=
            seen_keys.end()) {
      continue;
    }
    seen_keys.push_back(fixed_key);

    ConversionRequest::Options options;
    options.request_type = ConversionRequest::CONVERSION;
    options.enable_user_history_for_conversion =
        conversion_preferences_.use_history;
    const ConversionRequest fixed_request =
        ConversionRequestBuilder()
            .SetComposer(fixed)
            .SetRequestView(*request_)
            .SetContextView(context)
            .SetConfigView(*config_)
            .SetOptions(std::move(options))
            .Build();
    Segments fixed_segments;
    if (!converter_->StartConversion(fixed_request, &fixed_segments) ||
        fixed_segments.conversion_segments_size() == 0) {
      continue;
    }
    std::string key;
    std::string value;
    bool complete = true;
    for (const Segment& segment : fixed_segments.conversion_segments()) {
      if (segment.candidates_size() == 0) {
        complete = false;
        break;
      }
      key.append(segment.key());
      value.append(segment.candidate(0).value);
    }
    if (!complete || value.empty()) {
      continue;
    }

    auto candidate = std::make_unique<converter::Candidate>(
        fixed_segments.conversion_segment(0).candidate(0));
    candidate->key = key;
    candidate->content_key = key;
    candidate->value = value;
    candidate->content_value = value;
    candidate->converted_segment_count = span;
    candidate->inner_segment_boundary = converter::InnerSegmentBoundary();
    candidate->proper_noun_spans.clear();
    MarkTypingCorrection(candidate.get());
    candidate->description = "補正";
    candidate->a11y_description.clear();
    candidate->display_value.clear();
    // Mozlumi (Build 80): a copied candidate is not a もしかして
    // (reading correction) candidate: no "→ ", no mark, no badge.
    candidate->prefix.clear();
    candidate->mozlumi_misreading_correction.clear();
    // The fix becomes the visible one; the typed text stays second.
    top_segment->insert_candidate(0, std::move(candidate));
    if (learn_typos) {
      habits->Remember(raw, key, fix.edit);
    }
    ++added;
  }
  if (added == 0) {
    return false;
  }
  // Mozlumi (1.3.7 Build 101): the badge shows that the conversion shown is
  // a fix ("補正あり"), as for the Enter fixes. Until Build 100 it had no
  // badge.
  typing_correction_offered_ = true;
  if (!selected_candidate_indices_.empty()) {
    selected_candidate_indices_[0] = 0;
  }
  if (segment_index_ == 0) {
    UpdateCandidateList();
    candidate_list_.MoveToId(0);
  }
  return true;
}

bool EngineConverter::AddStrayRomajiFixes(const composer::Composer& composer,
                                          const commands::Context& context) {
  // Each fix that becomes kana only is converted once (to rank it by how
  // natural its sentence is); this bounds the time on Enter.
  constexpr size_t kMaxConversions = 10;
  // Mozlumi (Build 85): 5 (3 before), so that the fix the user wants is less
  // often left out ("dakedo" for "daked" was not among the 3 in Build 84).
  // Build 89: 3 with the weak typo correction (GetTypoCorrectionLimits()).
  const size_t max_fixes = GetTypoCorrectionLimits(*config_).max_enter_fixes;
  // Same weight as the sentence typo correction (about one key).
  constexpr double kCostPerTypo = 2000.0;
  // Build 89: the session checks the settings too; checked here as well so
  // that no fix is offered with them off. Build 92: romaji input only.
  if (!config_->use_typing_correction() ||
      !config_->use_typo_correction_enter() || !IsRomajiInput(*config_) ||
      !CheckState(CONVERSION) || segments_.conversion_segments_size() == 0) {
    return false;
  }
  const std::string preedit = composer.GetStringForPreedit();
  if (!HasStrayRomaji(preedit)) {
    return false;
  }
  stray_fix_romaji_.clear();
  const std::string raw = composer.GetRawString();
  std::vector<StrayRomajiEdit> edits =
      GenerateStrayRomajiEdits(raw, StrayRomajiLetters(preedit));
  if (edits.empty()) {
    return false;
  }
  // Mozlumi (Build 83): the user's typing habits (the same store as the other
  // typo fixes) make the fixes they chose before cheaper, so that, e.g., a
  // missed final "o" ("dakedo" typed "daked") comes first once chosen.
  // Build 84: they weigh 3 times more here than in the other typo fixes (600
  // of the score per time chosen); with the Build 83 weight (at most 800) a
  // fix chosen before never passed a fix whose sentence cost was more than
  // 800 lower. Build 85: a missed vowel is counted with its letter ("i:do"),
  // apart from the other typo fixes (see GenerateStrayRomajiEdits()).
  constexpr float kHabitWeight = 3.0f;
  prediction::TypoHabitStore* habits = prediction::TypoHabitStore::Get();
  const bool use_learned_typos = CanUseLearnedTypos(*config_, *request_);
  const bool learn_typos =
      CanLearnTypos(*config_, *request_, context, composer);
  if (use_learned_typos) {
    for (StrayRomajiEdit& edit : edits) {
      edit.cost = std::max(
          0.0f, edit.cost + kHabitWeight * habits->CostAdjustment(edit.edit));
    }
  }
  std::stable_sort(edits.begin(), edits.end(),
                   [](const StrayRomajiEdit& a, const StrayRomajiEdit& b) {
                     return a.cost < b.cost;
                   });
  // Mozlumi (Build 84): the fix the user chose before for this whole input
  // (TypoSelfFixStore::LearnWhole(), see MaybeLearnTypingCorrection()) is
  // converted first and offered first.
  std::string learned_romaji;
  if (use_learned_typos) {
    const std::optional<prediction::TypoSelfFixStore::Fix> learned =
        prediction::TypoSelfFixStore::Get()->FindWholeFix(raw);
    if (learned.has_value()) {
      learned_romaji = learned->romaji;
      StrayRomajiEdit first;
      const auto it = std::find_if(
          edits.begin(), edits.end(), [&](const StrayRomajiEdit& e) {
            return e.romaji == learned_romaji;
          });
      if (it != edits.end()) {
        first = std::move(*it);
        edits.erase(it);
      } else {
        // Not a fix of this build (no typing habit to learn).
        first.romaji = learned_romaji;
        first.cost = 0.0f;
        first.edit.clear();
      }
      edits.insert(edits.begin(), std::move(first));
    }
  }

  struct Scored {
    double score = 0.0;
    std::string romaji;
    std::string key;
    std::string edit;
    bool learned = false;
  };
  std::vector<Scored> scored;
  std::vector<std::string> seen_keys;
  SentenceTypoOptions options;
  size_t conversions = 0;
  for (const StrayRomajiEdit& edit : edits) {
    if (conversions >= kMaxConversions) {
      break;
    }
    // Returns nullopt without converting when Latin letters are left.
    const std::optional<SentenceTypoCandidate> converted =
        ConvertSentenceTypoFix(*converter_, composer, edit.romaji, *request_,
                               *config_, context,
                               conversion_preferences_.use_history, options);
    if (!converted.has_value()) {
      continue;
    }
    ++conversions;
    if (std::find(seen_keys.begin(), seen_keys.end(), converted->key) !=
        seen_keys.end()) {
      continue;
    }
    seen_keys.push_back(converted->key);
    scored.push_back(
        {static_cast<double>(converted->sentence_cost) +
             kCostPerTypo * edit.cost,
         edit.romaji, converted->key, edit.edit,
         !learned_romaji.empty() && edit.romaji == learned_romaji});
  }
  if (scored.empty()) {
    return false;
  }
  std::stable_sort(scored.begin(), scored.end(),
                   [](const Scored& a, const Scored& b) {
                     return a.score < b.score;
                   });
  // The learned fix first.
  std::stable_partition(scored.begin(), scored.end(),
                        [](const Scored& s) { return s.learned; });

  Segment* top_segment = segments_.mutable_conversion_segment(0);
  if (top_segment->candidates_size() == 0) {
    return false;
  }
  const uint32_t span = segments_.conversion_segments_size();
  // The candidates are the composition as kana (Enter commits kana), over all
  // the segments. They are not learned by the conversion history: the user
  // did not choose a conversion. Committing a fix still teaches the typing
  // habit and the fix for this whole input (MaybeLearnTypingCorrection).
  auto make_candidate = [&](const std::string& key, const std::string& value,
                            bool fix) {
    auto candidate =
        std::make_unique<converter::Candidate>(top_segment->candidate(0));
    candidate->key = key;
    candidate->content_key = key;
    candidate->value = value;
    candidate->content_value = value;
    candidate->converted_segment_count = span;
    candidate->inner_segment_boundary = converter::InnerSegmentBoundary();
    candidate->proper_noun_spans.clear();
    MarkTypingCorrection(candidate.get());
    if (!fix) {
      candidate->attributes &= ~converter::Attribute::TYPING_CORRECTION;
    }
    candidate->description = fix ? "補正" : "入力のまま";
    candidate->a11y_description.clear();
    candidate->display_value.clear();
    candidate->prefix.clear();
    candidate->mozlumi_misreading_correction.clear();
    return candidate;
  };
  std::vector<std::string> values;
  int position = 0;
  for (const Scored& s : scored) {
    if (static_cast<size_t>(position) >= max_fixes) {
      break;
    }
    // Mozlumi (Build 94): a word typed in the alphabet before the fix is kept
    // (RetypeComposer()).
    const std::optional<composer::Composer> fixed =
        RetypeComposer(composer, s.romaji);
    if (!fixed.has_value()) {
      continue;
    }
    const std::string value = fixed->GetStringForSubmission();
    if (value.empty() ||
        std::find(values.begin(), values.end(), value) != values.end()) {
      continue;
    }
    values.push_back(value);
    top_segment->insert_candidate(position, make_candidate(s.key, value, true));
    stray_fix_romaji_.emplace_back(s.key, s.romaji);
    if (learn_typos && !s.edit.empty()) {
      // Learned when the user commits this fix (MaybeLearnTypingCorrection).
      habits->Remember(raw, s.key, s.edit);
    }
    ++position;
  }
  if (position == 0) {
    return false;
  }
  const std::string typed = composer.GetStringForSubmission();
  if (!typed.empty() &&
      std::find(values.begin(), values.end(), typed) == values.end()) {
    top_segment->insert_candidate(
        position,
        make_candidate(composer.GetQueryForConversion(), typed, false));
  }
  typing_correction_offered_ = true;
  if (!selected_candidate_indices_.empty()) {
    selected_candidate_indices_[0] = 0;
  }
  if (segment_index_ == 0) {
    UpdateCandidateList();
    candidate_list_.MoveToId(0);
  }
  // Mozlumi (Build 89): the fixes are shown to be chosen, so the selection
  // shortcuts work at once (candidate_shortcut_only_after_move).
  candidate_moved_ = true;
  return true;
}

bool EngineConverter::AddSentenceTypoFixes(const composer::Composer& composer,
                                           const commands::Context& context) {
  // Tuned with eval/analyze_sent2.py on phrases from the bundled Aozora text:
  // the right fix is offered for 56% of the conversions broken by one typo
  // and 18% of those broken by two, and about 5% of correctly typed phrases
  // get an extra candidate (the conversion itself never changes).
  // Build 89: the strength of the typo correction (GetTypoCorrectionLimits()).
  const TypoCorrectionLimits limits = GetTypoCorrectionLimits(*config_);
  const size_t max_offers = limits.max_sentence_offers;
  SentenceTypoOptions options;
  options.max_conversions = 48;
  options.second_round_seeds = 2;
  options.second_round_conversions = 16;
  const SentenceTypoDecision decision = limits.decision;

  Segment* top_segment = segments_.mutable_conversion_segment(0);
  if (top_segment->candidates_size() == 0) {
    return false;
  }
  // Mozlumi: fixes the user taught by typing the input again
  // (TypoSelfFixStore, learned by the session). They are offered first, even
  // when the typed text converts naturally (一寸 for "issunn" meant as 一瞬).
  const size_t max_learned_fixes = limits.max_learned_fixes;
  const bool use_learned_typos = CanUseLearnedTypos(*config_, *request_);
  const bool learn_typos =
      CanLearnTypos(*config_, *request_, context, composer);
  const std::string typed_value = SentenceValue(segments_);
  std::vector<SentenceTypoCandidate> learned;
  std::vector<prediction::TypoSelfFixStore::Fix> self_fixes;
  self_fix_offers_.clear();
  self_fix_offer_raw_ = composer.GetRawString();
  if (use_learned_typos) {
    self_fixes = prediction::TypoSelfFixStore::Get()->FindFixes(
        composer.GetRawString(), max_learned_fixes);
  }
  for (const prediction::TypoSelfFixStore::Fix& f : self_fixes) {
    std::optional<SentenceTypoCandidate> c = ConvertSentenceTypoFix(
        *converter_, composer, f.romaji, *request_, *config_, context,
        conversion_preferences_.use_history, options);
    if (!c.has_value() || c->key == composer.GetQueryForConversion() ||
        c->value == typed_value ||
        std::any_of(learned.begin(), learned.end(),
                    [&](const SentenceTypoCandidate& l) {
                      return l.value == c->value;
                    })) {
      continue;
    }
    c->edit = "learned";
    c->typo_cost = 0.5f;
    self_fix_offers_.emplace_back(c->value, f.pattern);
    learned.push_back(std::move(*c));
  }

  prediction::TypoHabitStore* habits = prediction::TypoHabitStore::Get();
  const SentenceTypoAnalysis analysis = AnalyzeSentenceTypos(
      *converter_, composer, segments_, *request_, *config_, context,
      conversion_preferences_.use_history, options,
      use_learned_typos ? habits : nullptr);
  const std::vector<size_t> offers =
      RankSentenceTypoOffers(analysis, decision, max_offers);

  // Mozlumi: keep the best fixes (Mozc's offers among them) so that the
  // session can score them with Zenz and the context after the conversion
  // is shown (eval/zenz_typo_eval.py: 4 fixes are enough).
  {
    constexpr size_t kMaxFixesForZenz = 4;
    const std::string typed_key = composer.GetQueryForConversion();
    std::vector<std::pair<double, size_t>> ranked;
    for (size_t i = 0; i < analysis.candidates.size(); ++i) {
      const SentenceTypoCandidate& c = analysis.candidates[i];
      const bool two_edits = c.edit.find('|') != std::string::npos;
      ranked.emplace_back(static_cast<double>(c.sentence_cost) +
                              decision.cost_per_typo * c.typo_cost +
                              (two_edits ? decision.two_edit_penalty : 0),
                          i);
    }
    std::stable_sort(ranked.begin(), ranked.end());
    sentence_typo_pool_.clear();
    for (const SentenceTypoCandidate& c : learned) {
      SentenceTypoFixForZenz fix;
      fix.key = c.key;
      fix.value = c.value;
      fix.edit = c.edit;
      fix.typo_cost = c.typo_cost;
      fix.offered = true;
      sentence_typo_pool_.push_back(std::move(fix));
    }
    for (const auto& [score, index] : ranked) {
      if (sentence_typo_pool_.size() >= kMaxFixesForZenz) {
        break;
      }
      const SentenceTypoCandidate& c = analysis.candidates[index];
      // Mozlumi (Build 96): words typed in the alphabet on purpose ("ChiFi",
      // Build 94) may stay; only romaji left after them keeps a fix out.
      const bool latin = HasLatinAfterAlphabetWords(c.key);
      if (c.key.empty() || c.value.empty() || latin || c.key == typed_key ||
          std::any_of(sentence_typo_pool_.begin(), sentence_typo_pool_.end(),
                      [&](const SentenceTypoFixForZenz& f) {
                        return f.key == c.key;
                      })) {
        continue;
      }
      SentenceTypoFixForZenz fix;
      fix.key = c.key;
      fix.value = c.value;
      fix.edit = c.edit;
      fix.typo_cost = c.typo_cost;
      fix.offered =
          std::find(offers.begin(), offers.end(), index) != offers.end();
      sentence_typo_pool_.push_back(std::move(fix));
    }
    sentence_typo_pool_key_ = sentence_typo_pool_.empty() ? "" : typed_key;
    sentence_typo_pool_can_learn_ = learn_typos;
    sentence_typo_original_.clear();
    const std::string preedit = composer.GetStringForPreedit();
    bool save_original = !sentence_typo_pool_.empty() && HasStrayRomaji(preedit);
#if MOZLUMI_CURREN_DESKTOP
    // Word corrections can also be offered when the sentence pool is empty.
    const bool kana = !HasLatinFrom(preedit, 0);
    save_original |= kana;
#endif
    if (save_original) {
      // Inspect Mozc's result before either AI ranking stage can change it.
      size_t offset = 0;
      for (const Segment& segment : segments_.conversion_segments()) {
        if (segment.candidates_size() == 0 ||
            (segment.candidate(0).attributes &
             converter::Attribute::USER_DICTIONARY) ||
            IsRecognizedLatinWord(composer, segment, offset)) {
          sentence_typo_original_.clear();
          break;
        }
        offset += Util::CharsLen(segment.key());
        sentence_typo_original_.push_back({sentence_typo_original_.size(),
                                           std::string(segment.key()),
                                           segment.candidate(0).value});
      }
#if MOZLUMI_CURREN_DESKTOP
      if (kana && CountUserChosenTopSegments(sentence_typo_original_) != 0) {
        sentence_typo_original_.clear();
      }
#endif
    }
  }

  if (offers.empty() && learned.empty()) {
    return false;
  }

  const std::string raw = composer.GetRawString();
  const uint32_t span = segments_.conversion_segments_size();
  int position = 1;
  std::vector<const SentenceTypoCandidate*> fixes_to_add;
  for (const SentenceTypoCandidate& fix : learned) {
    fixes_to_add.push_back(&fix);
  }
  for (const size_t index : offers) {
    fixes_to_add.push_back(&analysis.candidates[index]);
  }
  for (const SentenceTypoCandidate* fix_ptr : fixes_to_add) {
    const SentenceTypoCandidate& fix = *fix_ptr;
    bool duplicated = false;
    for (size_t j = 0; j < top_segment->candidates_size(); ++j) {
      const converter::Candidate& existing = top_segment->candidate(j);
      if (existing.value == fix.value &&
          existing.effective_converted_segment_count() == span) {
        duplicated = true;
        break;
      }
    }
    if (duplicated) {
      continue;
    }
    auto candidate =
        std::make_unique<converter::Candidate>(top_segment->candidate(0));
    candidate->key = fix.key;
    candidate->content_key = fix.key;
    candidate->value = fix.value;
    candidate->content_value = fix.value;
    candidate->converted_segment_count = span;
    candidate->inner_segment_boundary = converter::InnerSegmentBoundary();
    candidate->proper_noun_spans.clear();
    MarkTypingCorrection(candidate.get());
    candidate->description = "補正";
    candidate->a11y_description.clear();
    candidate->display_value.clear();
    // Mozlumi (Build 80): a copied candidate is not a もしかして
    // (reading correction) candidate: no "→ ", no mark, no badge.
    candidate->prefix.clear();
    candidate->mozlumi_misreading_correction.clear();
    top_segment->insert_candidate(
        std::min<int>(position, static_cast<int>(top_segment->candidates_size())),
        std::move(candidate));
    if (learn_typos && fix.edit != "learned") {
      habits->Remember(raw, fix.key, fix.edit);
    }
    ++position;
  }
  const int added = position - 1;
  if (added == 0) {
    return false;
  }
  typing_correction_offered_ = true;
  if (segment_index_ == 0) {
    const int focused_id = candidate_list_.focused_id();
    UpdateCandidateList();
    candidate_list_.MoveToId(focused_id >= 1 ? focused_id + added
                                             : focused_id);
  }
  return true;
}

void EngineConverter::MaybeLearnTypingCorrection(
    const composer::Composer& composer, const commands::Context& context) {
  // Mozlumi: nothing is learned in incognito mode, in private input, in
  // password fields, or unless the learning level is the default one.
  if (!config_->use_typing_correction() ||
      !CanLearnTypos(*config_, *request_, context, composer) ||
      segments_.conversion_segments_size() == 0) {
    return;
  }
  const converter::Candidate& candidate = GetSelectedCandidate(0);
  if (!(candidate.attributes & converter::Attribute::TYPING_CORRECTION)) {
    return;
  }
  prediction::TypoHabitStore::Get()->LearnCommitted(composer.GetRawString(),
                                                    candidate.key);
  // Mozlumi (Build 84): an Enter fix of stray romaji (AddStrayRomajiFixes())
  // is also remembered for the whole input, to be offered first the next
  // time the same input is typed.
  for (const auto& [key, romaji] : stray_fix_romaji_) {
    if (key == candidate.key) {
      prediction::TypoSelfFixStore::Get()->LearnWhole(composer.GetRawString(),
                                                      romaji);
      break;
    }
  }
}

void EngineConverter::MaybeLearnSelfFixFeedback(
    const composer::Composer& composer, const commands::Context& context) {
  if (self_fix_offers_.empty()) {
    return;
  }
  const std::vector<std::pair<std::string, std::string>> offers =
      std::move(self_fix_offers_);
  self_fix_offers_.clear();
  // Not after a partial commit or an edit (another raw input), and not where
  // nothing is learned (see MaybeLearnTypingCorrection()).
  if (!config_->use_typing_correction() ||
      !CanLearnTypos(*config_, *request_, context, composer) ||
      composer.GetRawString() != self_fix_offer_raw_) {
    return;
  }
  // Build 92: only the fixes still among the corrections of the whole input
  // are judged. A fix that is not there (skipped for a usual candidate of
  // the same value, replaced with the fixes scored by Zenz, or gone after the
  // segments were resized) is not forgotten for it.
  std::vector<std::pair<std::string, std::string>> shown;
  if (segments_.conversion_segments_size() > 0) {
    const Segment& top_segment = segments_.conversion_segment(0);
    const uint32_t span = segments_.conversion_segments_size();
    for (const auto& offer : offers) {
      for (size_t i = 0; i < top_segment.candidates_size(); ++i) {
        const converter::Candidate& c = top_segment.candidate(i);
        if (c.value == offer.first &&
            (c.attributes & converter::Attribute::TYPING_CORRECTION) &&
            c.effective_converted_segment_count() == span) {
          shown.push_back(offer);
          break;
        }
      }
    }
  }
  const std::string& committed = result_.value();
  std::vector<std::string> done;
  for (const auto& [value, pattern] : shown) {
    if (pattern.empty() ||
        std::find(done.begin(), done.end(), pattern) != done.end()) {
      continue;
    }
    done.push_back(pattern);
    const bool chosen = std::any_of(
        shown.begin(), shown.end(), [&](const auto& offer) {
          return offer.second == pattern && offer.first == committed;
        });
    prediction::TypoSelfFixStore::Get()->Feedback(pattern, chosen);
  }
}

std::vector<SentenceTypoFixForZenz>
EngineConverter::GetSentenceTypoFixesForZenz(std::string* typed_key) const {
  if (!CheckState(CONVERSION) || sentence_typo_pool_.empty()) {
    typed_key->clear();
    return {};
  }
  *typed_key = sentence_typo_pool_key_;
  return sentence_typo_pool_;
}

bool EngineConverter::RestoreTypedSegmentsForTypoPromotion() {
  // The user must be able to get back the entire typed conversion with
  // one Space. Verify every segment before moving even the first one.
  if (sentence_typo_original_.empty() ||
      sentence_typo_original_.size() != segments_.conversion_segments_size()) {
    return false;
  }
  std::vector<int> indices;
  for (const auto& original : sentence_typo_original_) {
    const Segment& segment =
        segments_.conversion_segment(original.segment_index);
    if (segment.key() != original.key) return false;
    size_t i = 0;
    while (i < segment.candidates_size() &&
           (segment.candidate(i).value != original.value ||
            segment.candidate(i).effective_converted_segment_count() != 1 ||
            (segment.candidate(i).attributes &
             converter::Attribute::TYPING_CORRECTION))) {
      ++i;
    }
    if (i == segment.candidates_size()) return false;
    indices.push_back(static_cast<int>(i));
  }
  for (size_t i = 0; i < indices.size(); ++i) {
    if (indices[i] != 0) {
      segments_.mutable_conversion_segment(i)->move_candidate(indices[i], 0);
    }
  }
  return true;
}

std::string EngineConverter::ChangedAiReading(size_t start, size_t count,
                                               absl::string_view value) {
  const size_t size = segments_.conversion_segments_size();
  if (!CheckState(CONVERSION) || value.empty() || count == 0 ||
      start >= size || count > size - start) {
    return {};
  }

  // An ambiguous surface may have several correct readings. Prefer evidence
  // from this exact conversion over the single best reverse conversion. For
  // an aggregate, track reachable byte offsets instead of guessing a split.
  std::vector<size_t> offsets = {0};
  std::string key;
  for (size_t i = start; i < start + count; ++i) {
    const Segment& segment = segments_.conversion_segment(i);
    key.append(segment.key());
    std::vector<size_t> next;
    for (size_t offset : offsets) {
      for (size_t j = 0; j < segment.candidates_size(); ++j) {
        const auto& c = segment.candidate(j);
        if ((c.attributes & converter::Attribute::TYPING_CORRECTION) ||
            c.effective_converted_segment_count() != 1 || c.value.empty() ||
            !absl::StartsWith(value.substr(offset), c.value)) {
          continue;
        }
        const size_t end = offset + c.value.size();
        if (i + 1 == start + count && end == value.size()) return {};
        if (end < value.size()) next.push_back(end);
      }
    }
    std::sort(next.begin(), next.end());
    next.erase(std::unique(next.begin(), next.end()), next.end());
    offsets = std::move(next);
  }

  std::string reading;
  if (!GetReadingText(value, &reading) || reading.empty()) return {};
  const auto normalized = [](absl::string_view text) {
    return japanese::KatakanaToHiragana(japanese::HalfWidthToFullWidth(text));
  };
  if (normalized(reading) == normalized(key)) return {};
  return reading;
}

bool EngineConverter::InsertAiReadingCorrection(absl::string_view reading,
                                                absl::string_view value) {
  if (!CheckState(CONVERSION) || reading.empty() || value.empty() ||
      user_edited_conversion_ || candidate_moved_ || segment_index_ != 0 ||
      segments_.conversion_segments_size() == 0 || candidate_list_.size() == 0 ||
      candidate_list_.focused_id() != 0) {
    return false;
  }
  Segment* top = segments_.mutable_conversion_segment(0);
  const uint32_t span = segments_.conversion_segments_size();
  if (top->candidates_size() == 0 ||
      top->candidate(0).mozlumi_ai_reading_fix ||
      segments_.conversion_segment(span - 1).candidates_size() == 0) {
    return false;
  }
  for (size_t i = 0; i < top->candidates_size(); ++i) {
    const auto& c = top->candidate(i);
    if (c.effective_converted_segment_count() == span && c.value == value) {
      if (i == 0) return false;
      top->erase_candidate(i);
      break;
    }
  }

  // One choice replaces the whole sentence, including ambiguous boundaries.
  // Never teach the original, mistyped key as a reading of this surface.
  auto c = std::make_unique<converter::Candidate>();
  c->key = c->content_key = std::string(reading);
  c->value = c->content_value = std::string(value);
  c->lid = top->candidate(0).lid;
  c->rid = segments_.conversion_segment(span - 1).candidate(0).rid;
  c->converted_segment_count = span;
  c->attributes = converter::Attribute::TYPING_CORRECTION |
                  converter::Attribute::NO_LEARNING;
  c->mozlumi_ai_reading_fix = true;
  c->description = "AI補正";
  top->insert_candidate(1, std::move(c));
  typing_correction_offered_ = true;
  UpdateCandidateList();
  candidate_list_.MoveToId(0);
  return true;
}

namespace {
constexpr auto kReadingSearchBudget = std::chrono::milliseconds(20);
constexpr size_t kMaxReadingReplays = 4096;
constexpr size_t kMaxReadingSteps = 32768;
enum class ReadingLimit { kTime, kReplays, kSteps };

void RecordReadingLimit(ReadingLimit reason) {
  static std::atomic<uint64_t> hits[3] = {};
  const size_t index = static_cast<size_t>(reason);
  const auto count = hits[index].fetch_add(1, std::memory_order_relaxed) + 1;
  MOZC_VLOG(1) << "Reading limit " << index << " count " << count;
}

// An outer deadline (Enter, or all offers for this conversion) wins. Record
// only the first local stop, even while unwinding a recursive search.
class ReadingBudget {
 public:
  explicit ReadingBudget(const std::function<bool()>& expired)
      : expired_(expired) {}
  bool Stop() {
    if (stopped_) return true;
    if (expired_ && expired_()) return stopped_ = true;
    if (ReadingClock::now() < deadline_) return false;
    return Hit(ReadingLimit::kTime);
  }
  bool Hit(ReadingLimit reason) {
    if (!stopped_) RecordReadingLimit(reason);
    stopped_ = true;
    return true;
  }

 private:
  const ReadingClock::time_point deadline_ =
      ReadingClock::now() + kReadingSearchBudget;
  const std::function<bool()>& expired_;
  bool stopped_ = false;
};

std::string NormalizeReading(absl::string_view s) {
  return japanese::KatakanaToHiragana(japanese::HalfWidthToFullWidth(s));
}

struct EditWindow {
  size_t begin;
  size_t end;
  size_t first;
  size_t last;
  std::string replacement;
  size_t changed_keys;
};

// Map the changed kana back to whole chunks, not a reverse spelling of the
// unchanged prefix. Leave a chunk on either side for n, doubled consonants,
// small kana, and transpositions crossing a boundary.
EditWindow FindEditWindow(const composer::Composer& composer,
                          const std::string& raw, const std::string& typed,
                          const std::string& target) {
  const auto from = Util::Utf8ToUtf32(typed);
  const auto to = Util::Utf8ToUtf32(target);
  const auto bounds = composer.GetConversionBoundaries();
  const size_t common = std::min(from.size(), to.size());
  size_t prefix = 0;
  while (prefix < common && from[prefix] == to[prefix]) ++prefix;
  size_t suffix = 0;
  while (suffix < common - prefix &&
         from[from.size() - 1 - suffix] == to[to.size() - 1 - suffix]) {
    ++suffix;
  }
  // Count only whole chunks strictly inside the differences. Do not use
  // padding or the repeat-expanded window for the one-edit upper bound.
  size_t changed_keys = 0;
  if (bounds.back().reading == from.size() && bounds.back().raw == raw.size()) {
    size_t first = 0;
    while (first < bounds.size() && bounds[first].reading <= prefix) ++first;
    size_t last = bounds.size() - 1;
    while (last > first && bounds[last].reading >= from.size() - suffix) --last;
    if (first < last) changed_keys = bounds[last].raw - bounds[first].raw;
  }
  // When a single rule can emit several kana, the common prefix may
  // consume the very rule that was deleted (e.g. q -> いい in qiiii).
  // Keep both ends of a repeated run eligible, including insertions.
  if (std::adjacent_find(bounds.begin(), bounds.end(),
                         [](const auto& a, const auto& b) {
                           return b.reading > a.reading + 1;
                         }) != bounds.end()) {
    const auto in_run = [](const auto& text, size_t i) {
      return i > 0 && i < text.size() && text[i - 1] == text[i];
    };
    while (in_run(from, prefix) || in_run(to, prefix)) --prefix;
    while (in_run(from, from.size() - suffix) ||
           in_run(to, to.size() - suffix)) {
      --suffix;
    }
  }
  // A width fold (e.g. half-width kana followed by a voicing mark) can
  // merge characters across chunks. Anchor each end independently and
  // include the uncertainty in the padding instead of dropping both anchors.
  const auto distance = [](size_t a, size_t b) {
    return a > b ? a - b : b - a;
  };
  const size_t total = bounds.back().reading;
  const size_t slack = distance(total, from.size());
  const size_t raw_slack = distance(bounds.back().raw, raw.size());
  prefix -= std::min(slack, prefix);
  suffix -= std::min(slack, suffix);
  size_t left = 0;
  while (left + 1 < bounds.size() && bounds[left + 1].reading <= prefix) ++left;
  size_t right = bounds.size() - 1;
  while (right > left && total - bounds[right - 1].reading <= suffix) --right;
  const size_t pad = (slack || raw_slack) ? 2 : 1;
  const size_t lo = bounds[left - std::min(left, pad)].raw;
  const size_t hi = bounds[std::min(right + pad, bounds.size() - 1)].raw;
  const size_t start = bounds[left].reading;
  const size_t end = to.size() - (total - bounds[right].reading);
  return {lo - std::min(lo, raw_slack), std::min(hi + raw_slack, raw.size()),
          std::min(bounds[left].raw, raw.size()),
          std::min(bounds[right].raw, raw.size()),
          japanese::HiraganaToRomanji(Util::Utf8SubString(target, start,
                                                          end - start)),
          changed_keys};
}

// A key that always completes a rule and cannot occur inside a longer
// rule resets the pending state. Even a swap can disturb at most two
// consecutive such keys, plus the block up to the next intact boundary.
// Use the longest block for this input. Without reliable boundaries the
// bound is the full input, so custom rules can only disable the shortcut.
bool BeyondOneEdit(const std::vector<const composer::Entry*>& entries,
                   absl::string_view raw, size_t changed_keys) {
  if (changed_keys <= 3 ||
      raw.find_first_not_of("abcdefghijklmnopqrstuvwxyz,.-") !=
          absl::string_view::npos) {
    return false;
  }
  std::array<bool, 128> single = {}, blocked = {};
  for (const auto* entry : entries) {
    const auto input = entry->input();
    if (input.empty()) continue;
    const unsigned char last = input.back();
    if (last < single.size()) {
      if (input.size() == 1 && !entry->result().empty()) single[last] = true;
      if (!entry->pending().empty() || entry->result().empty()) {
        blocked[last] = true;
      }
    }
    for (unsigned char c : input.substr(0, input.size() - 1)) {
      if (c < blocked.size()) blocked[c] = true;
    }
  }
  size_t longest = 0;
  size_t block = 0;
  for (unsigned char c : raw) {
    longest = std::max(longest, ++block);
    if (single[c] && !blocked[c] && c >= 'a' && c <= 'z') block = 0;
  }
  return changed_keys > 3 * longest;
}

// A printable key can contribute through a rule or survive as a literal.
// Work with the active table (including custom rules), not a static alphabet.
std::string ReadingEditKeys(const std::vector<const composer::Entry*>& entries,
                            absl::string_view target) {
  std::array<bool, 128> seen = {};
  std::string keys;
  const auto add = [&](absl::string_view text) {
    for (unsigned char c : text) {
      if (c >= ' ' && c <= '~' && !seen[c]) {
        keys.push_back(c);
        seen[c] = true;
      }
    }
  };
  add(japanese::FullWidthAsciiToHalfWidthAscii(target));
  for (const auto* entry : entries) add(entry->input());
  return keys;
}

template <typename Matches>
bool TryReadingHint(const std::string& raw, const EditWindow& window,
                    absl::string_view keys, const Matches& matches) {
  // A canonical spelling is a hint only. Always verify one actual edit with
  // the user's composer, preserving the original keys even for si / shi.
  const std::string hint = std::string(raw).replace(
      window.first, window.last - window.first,
      japanese::FullWidthAsciiToHalfWidthAscii(window.replacement));
  size_t pos = window.first;
  while (pos < window.end && pos < hint.size() && raw[pos] == hint[pos]) ++pos;
  if (pos < window.end && matches(std::string(raw).erase(pos, 1))) return true;
  if (pos < hint.size() && keys.find(hint[pos]) != absl::string_view::npos) {
    if (pos < window.end &&
        matches(std::string(raw).replace(pos, 1, 1, hint[pos]))) return true;
    if (matches(std::string(raw).insert(pos, 1, hint[pos]))) return true;
  }
  if (pos + 1 < window.end && raw[pos] != raw[pos + 1]) {
    std::string swapped = raw;
    std::swap(swapped[pos], swapped[pos + 1]);
    if (matches(std::move(swapped))) return true;
  }

  return false;
}
}  // namespace

bool EngineConverter::IsOneKeyReadingFix(
    const composer::Composer& composer, absl::string_view reading,
    const std::function<bool()>& expired) {
  ReadingBudget budget(expired);
  return CanReplayOneEdit(composer, reading, [&] { return budget.Stop(); });
}

bool EngineConverter::CanReplayOneEdit(
    const composer::Composer& composer, absl::string_view reading,
    const std::function<bool()>& expired) {
  size_t attempts = 0;
  const auto stop = [&] {
    return attempts > kMaxReadingReplays || expired();
  };
  const std::string raw = composer.GetRawString();
  if (raw.empty() || reading.empty() || stop() ||
      !std::all_of(raw.begin(), raw.end(),
                   [](unsigned char c) { return c >= ' ' && c <= '~'; })) {
    return false;
  }
  const std::string typed = NormalizeReading(composer.GetQueryForConversion());
  const std::string target = NormalizeReading(reading);
  if (typed == target) return false;
  const EditWindow window = FindEditWindow(composer, raw, typed, target);
  composer::Composer prefix = composer;
  prefix.EditErase();
  prefix.SetInputMode(composer.GetInputMode());
  // Only fixed chunks can rule out a match. Do not trim shifted input.
  const bool can_trim = raw.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") ==
                        std::string::npos;
  const composer::Composer empty = prefix;
  absl::string_view remaining = target;
  std::string pending;
  const auto matches = [&](std::string suffix) {
    if (stop()) return false;
    if (++attempts > kMaxReadingReplays) {
      RecordReadingLimit(ReadingLimit::kReplays);
      return false;
    }
    // A short lookahead is only a rejection filter. Retain pending keys
    // (e.g. n, doubled consonants), and verify every possible match in full.
    constexpr size_t kLookahead = 4;
    if (can_trim &&
        (remaining.size() < target.size() || suffix.size() > kLookahead)) {
      composer::Composer probe = empty;
      std::string ahead = pending + suffix.substr(0, kLookahead);
      if (!ahead.empty()) probe.InsertCharacter(std::move(ahead));
      const auto fixed = NormalizeReading(probe.GetFixedConversionPrefix());
      if (!absl::StartsWith(remaining, fixed)) return false;
    }
    composer::Composer trial = prefix;
    if (!suffix.empty()) trial.InsertCharacter(std::move(suffix));
    return NormalizeReading(trial.GetQueryForConversion()) == target &&
           !stop();
  };

  std::vector<const composer::Entry*> entries;
  composer.GetTable().LookUpPredictiveAll("", &entries);
  if (can_trim && BeyondOneEdit(entries, raw, window.changed_keys)) return false;
  const std::string keys = ReadingEditKeys(entries, target);
  if (TryReadingHint(raw, window, keys, matches)) return true;

  if (window.begin) prefix.InsertCharacter(raw.substr(0, window.begin));
  for (size_t i = window.begin; i <= window.end; ++i) {
    if (stop()) return false;
    if (can_trim) {
      size_t fixed_keys = 0;
      const auto fixed =
          NormalizeReading(prefix.GetFixedConversionPrefix(&fixed_keys));
      // Later edits all share these keys. No need to search the gap
      // between two distant differences once the first one is fixed.
      if (!absl::StartsWith(target, fixed)) break;
      remaining = absl::string_view(target).substr(fixed.size());
      fixed_keys = std::min(fixed_keys, i);
      pending = raw.substr(fixed_keys, i - fixed_keys);
    }
    if (i < window.end && matches(raw.substr(i + 1))) return true;
    if (i + 1 < window.end && raw[i] != raw[i + 1]) {
      std::string swapped = raw.substr(i);
      std::swap(swapped[0], swapped[1]);
      if (matches(std::move(swapped))) return true;
    }
    std::string inserted = " " + raw.substr(i);
    std::string substituted = raw.substr(i);
    for (const char key : keys) {
      if (stop()) return false;
      if (i < window.end && raw[i] != key) {
        substituted[0] = key;
        if (matches(substituted)) return true;
      }
      if (i == window.begin || key != raw[i - 1]) {
        inserted[0] = key;
        if (matches(inserted)) return true;
      }
    }
    if (i < window.end) prefix.InsertCharacter(raw.substr(i, 1));
  }
  return false;
}

namespace {
// One band of the Damerau-Levenshtein matrix per spelling prefix. The
// shortest path may transpose across a kana boundary or skip characters
// between the swapped keys. Distances above three are indistinguishable.
class ReadingKeySearch {
 public:
  ReadingKeySearch(const composer::Composer& composer, std::string raw,
                   std::string target, const std::function<bool()>& expired)
      : composer_(composer), raw_(std::move(raw)), target_(std::move(target)),
        expired_(expired), rows_(raw_.size() + kLimit + 1),
        rules_(target_.size()) {
    for (int i = 0; i <= kLimit; ++i) rows_[0][kLimit + i] = i;
  }

  bool exhausted() const { return steps_ > kMaxReadingSteps; }

  int Run() {
    // Index the active table by matching output position. Carry pending
    // keys (e.g. the second k of kk) over to the following rule.
    std::vector<const composer::Entry*> entries;
    composer_.GetTable().LookUpPredictiveAll("", &entries);
    for (const auto* entry : entries) {
      if (Expired()) return 0;
      const std::string result = Normalize(entry->result());
      if (result.empty() || entry->input().empty() ||
          !Printable(entry->input())) continue;
      for (size_t i = target_.find(result); i != std::string::npos;
           i = target_.find(result, i + 1)) {
        if (Expired()) return 0;
        rules_[i].push_back({std::string(entry->input()),
                             std::string(entry->pending()), result.size()});
      }
    }
    // Digits and punctuation without a table rule pass through the composer.
    for (size_t i = 0; i < target_.size();) {
      size_t bytes = 1;
      while (i + bytes < target_.size() &&
             (target_[i + bytes] & 0xc0) == 0x80) ++bytes;
      const std::string literal = japanese::FullWidthAsciiToHalfWidthAscii(
          target_.substr(i, bytes));
      if (literal.size() == 1 && Printable(literal)) {
        rules_[i].push_back({literal, "", bytes});
      }
      i += bytes;
    }
    Search(0, "");
    return Expired() || best_ > kLimit ? 0 : best_;
  }

 private:
  struct Rule {
    std::string keys;
    std::string pending;
    size_t bytes;
  };
  static constexpr int kLimit = 3;
  static bool Printable(absl::string_view keys) {
    return std::all_of(keys.begin(), keys.end(),
                       [](unsigned char c) { return c >= ' ' && c <= '~'; });
  }
  static std::string Normalize(absl::string_view s) {
    return japanese::KatakanaToHiragana(japanese::HalfWidthToFullWidth(s));
  }
  bool Expired() {
    if (exhausted() || (expired_ && expired_())) return true;
    if (++steps_ <= kMaxReadingSteps) return false;
    RecordReadingLimit(ReadingLimit::kSteps);
    return true;
  }
  size_t steps_ = 0;
  int Cost(int i, int j) const {
    if (i < 0 || j < 0 || j - i > kLimit || i - j > kLimit) return kLimit + 1;
    return rows_[i][j - i + kLimit];
  }
  bool Append(char key) {
    if (keys_.size() + 1 >= rows_.size()) return false;
    keys_.push_back(key);
    const int i = keys_.size();
    int lowest = kLimit + 1;
    const int last = std::min<int>(raw_.size(), i + kLimit);
    for (int j = std::max(0, i - kLimit); j <= last; ++j) {
      int d = std::min(Cost(i - 1, j), Cost(i, j - 1)) + 1;
      if (j > 0) d = std::min(d, Cost(i - 1, j - 1) + (raw_[j - 1] != key));
      for (int a = 1; a < i && a <= kLimit; ++a) {
        if (j == 0 || keys_[i - a - 1] != raw_[j - 1]) continue;
        for (int b = 1; b < j && a + b - 1 <= kLimit; ++b) {
          if (raw_[j - b - 1] == key) {
            d = std::min(d, Cost(i - a - 1, j - b - 1) + a + b - 1);
          }
        }
      }
      rows_[i][j - i + kLimit] = d;
      lowest = std::min(lowest, d);
    }
    return lowest < best_;
  }
  void Search(size_t offset, absl::string_view pending) {
    // A run of n keys can reach an identical prefix via many combinations
    // of n and nn. Explore that spelling only once at each reading offset.
    if (pending.empty() && !visited_[offset].insert(keys_).second) return;
    if (offset == target_.size()) {
      const int distance = Cost(keys_.size(), raw_.size());
      if (distance >= best_) return;
      // A reverse spelling can be ambiguous (especially n before a vowel).
      // Only a full replay can establish what Space will actually convert.
      composer::Composer check = composer_;
      check.EditErase();
      check.SetInputMode(composer_.GetInputMode());
      check.InsertCharacter(keys_);
      if (Normalize(check.GetQueryForConversion()) == target_) best_ = distance;
      return;
    }
    for (const Rule& rule : rules_[offset]) {
      if (best_ <= 1 || Expired()) return;
      if (!absl::StartsWith(rule.keys, pending)) continue;
      const size_t old_size = keys_.size();
      const auto suffix = absl::string_view(rule.keys).substr(pending.size());
      bool viable = true;
      for (char c : suffix) {
        if (!Append(c)) {
          viable = false;
          break;
        }
      }
      if (viable) Search(offset + rule.bytes, rule.pending);
      keys_.resize(old_size);
    }
  }

  const composer::Composer& composer_;
  const std::string raw_;
  const std::string target_;
  const std::function<bool()> expired_;
  std::vector<std::array<int, 2 * kLimit + 1>> rows_;
  std::vector<std::vector<Rule>> rules_;
  std::vector<std::set<std::string>> visited_{target_.size() + 1};
  std::string keys_;
  int best_ = kLimit + 1;
};
}  // namespace

int EngineConverter::ReadingKeyDistance(const composer::Composer& composer,
                                        absl::string_view reading,
                                        const std::function<bool()>& expired) {
  ReadingBudget budget(expired);
  const auto stop = [&] { return budget.Stop(); };
  const std::string raw = composer.GetRawString();
  if (raw.empty() || reading.empty() || stop() ||
      !std::all_of(raw.begin(), raw.end(),
                   [](unsigned char c) { return c >= ' ' && c <= '~'; })) {
    return 0;
  }
  const std::string typed = NormalizeReading(composer.GetQueryForConversion());
  const std::string target = NormalizeReading(reading);
  if (typed == target) return 0;
  // CanReplayOneEdit tries the spelling hint first, then replays the
  // remaining edits with the actual table. Reverse lookup can miss pending
  // rules or exhaust its step limit. Share the single deadline above.
  if (CanReplayOneEdit(composer, reading, stop)) return 1;
  if (stop()) return 0;
  ReadingKeySearch search(composer, raw, target, stop);
  const int distance = search.Run();
  return search.exhausted() || stop() ? 0 : distance;
}

namespace {
bool IsKanaTypoOffer(const converter::Candidate& c, size_t span) {
  return c.description == "補正" && !c.mozlumi_ai_reading_fix &&
         !c.mozlumi_supplemental_fix &&
         (c.attributes & converter::Attribute::TYPING_CORRECTION) &&
         c.effective_converted_segment_count() == span;
}
}  // namespace

std::vector<AiReadingPromotion> EngineConverter::GetKanaTypoPromotions(
    const composer::Composer& composer,
    const std::function<bool()>& expired) const {
  // Share one budget across the entire offer list.
  ReadingBudget budget(expired);
  const auto stop = [&] { return budget.Stop(); };
  const Segments& offered = before_kana_ai_merge_ ? *before_kana_ai_merge_
                                                   : segments_;
  const size_t span = offered.conversion_segments_size();
  AiReadingPromotion base;
  if (user_edited_conversion_ || candidate_moved_ || segment_index_ != 0 ||
      span == 0 || sentence_typo_original_.size() != span ||
      candidate_list_.size() == 0 || candidate_list_.focused_id() != 0 ||
      !GetConversionSegmentKeys(&base.segment_keys) ||
      CountUserChosenTopSegments(sentence_typo_original_) != 0) {
    return {};
  }
  base.raw = composer.GetRawString();
  for (const auto& original : sentence_typo_original_) {
    if (offered.conversion_segment(original.segment_index).key() !=
        original.key) {
      return {};
    }
    base.typed_value += original.value;
  }
  std::vector<AiReadingPromotion> offers;
  const Segment& top = offered.conversion_segment(0);
  for (size_t i = 1; i < top.candidates_size(); ++i) {
    const auto& c = top.candidate(i);
    if (!IsKanaTypoOffer(c, span) || c.value == base.typed_value ||
        c.key.empty() || c.value.empty()) {
      continue;
    }
    // Word fixes have no pool from which to recreate a discarded offer.
    if (before_kana_ai_merge_ && sentence_typo_pool_.empty()) {
      const Segment& current = segments_.conversion_segment(0);
      bool present = false;
      for (size_t j = 1; j < current.candidates_size(); ++j) {
        const auto& item = current.candidate(j);
        if (IsKanaTypoOffer(item, segments_.conversion_segments_size()) &&
            item.key == c.key && item.value == c.value) {
          present = true;
          break;
        }
      }
      if (!present) continue;
    }
    if (stop()) break;
    if (!IsOneKeyReadingFix(composer, c.key, stop)) continue;
    base.key = c.key;
    base.value = c.value;
    offers.push_back(base);
  }
  return offers;
}

bool EngineConverter::PromoteKanaTypoCorrection(const AiReadingPromotion& fix) {
  std::vector<std::string> current_keys;
  if (user_edited_conversion_ || candidate_moved_ || segment_index_ != 0 ||
      candidate_list_.size() < 2 || candidate_list_.focused_id() != 0 ||
      !GetConversionSegmentKeys(&current_keys) || current_keys != fix.segment_keys ||
      CountUserChosenTopSegments(sentence_typo_original_) != 0 ||
      std::any_of(selected_candidate_indices_.begin(),
                  selected_candidate_indices_.end(), [](int i) { return i != 0; })) {
    return false;
  }
  std::string original_value;
  for (const auto& original : sentence_typo_original_) {
    original_value += original.value;
  }
  if (original_value != fix.typed_value || original_value == fix.value) {
    return false;
  }
  // Only promote offers still present after the ordinary rerank. Preserve
  // their attributes and order even if the AI merged original segments.
  const auto span = segments_.conversion_segments_size();
  Segment* top = segments_.mutable_conversion_segment(0);
  for (size_t i = 1; i < top->candidates_size(); ++i) {
    const auto& c = top->candidate(i);
    if (!IsKanaTypoOffer(c, span) || c.key != fix.key || c.value != fix.value) {
      continue;
    }
    if (before_kana_ai_merge_) {
      Segments restored = *before_kana_ai_merge_;
      const auto count = restored.conversion_segments_size();
      if (count != sentence_typo_original_.size()) return false;
      for (const auto& original : sentence_typo_original_) {
        const Segment& s = restored.conversion_segment(original.segment_index);
        if (s.key() != original.key || s.candidates_size() == 0 ||
            s.candidate(0).value != original.value) {
          return false;
        }
      }
      Segment* first = restored.mutable_conversion_segment(0);
      for (int j = static_cast<int>(first->candidates_size()) - 1; j > 0; --j) {
        const auto& old = first->candidate(j);
        if ((old.attributes & converter::Attribute::TYPING_CORRECTION) &&
            old.effective_converted_segment_count() == count) {
          first->erase_candidate(j);
        }
      }
      int next = 1;
      for (size_t j = 1; j < top->candidates_size(); ++j) {
        const auto& item = top->candidate(j);
        if (!IsOfferedTypingCorrection(item)) continue;
        auto copy = std::make_unique<converter::Candidate>(item);
        copy->converted_segment_count = count;
        first->insert_candidate(j == i ? 0 : next, std::move(copy));
        ++next;
      }
      segments_ = std::move(restored);
      selected_candidate_indices_.assign(count, 0);
      before_kana_ai_merge_.reset();
    } else {
      // Moving the original to the front can shift the offer one position.
      const auto* offer = &c;
      if (!RestoreTypedSegmentsForTypoPromotion()) return false;
      if (&top->candidate(i) != offer) ++i;
      top->move_candidate(i, 0);
    }
    typing_correction_offered_ = true;
    UpdateCandidateList();
    candidate_list_.MoveToId(0);
    return true;
  }
  return false;
}

bool EngineConverter::CanRestoreTypedReading(const AiReadingPromotion& fix) const {
  if (!CheckState(CONVERSION) || recognized_latin_word_ ||
      user_edited_conversion_ || candidate_moved_ || segment_index_ != 0 ||
      candidate_list_.size() < 2 || candidate_list_.focused_id() != 0 ||
      candidate_list_.candidate(1).id() != 1 || fix.segment_keys.empty() ||
      segments_.conversion_segments_size() != fix.segment_keys.size()) {
    return false;
  }
  // Unlike stray-romaji fixes there need not be a typo pool. The original
  // top of *every* segment must still reconstruct the scored Space text.
  std::vector<ExternalSegmentCandidate> typed;
  std::string value;
  for (size_t i = 0; i < fix.segment_keys.size(); ++i) {
    const Segment& segment = segments_.conversion_segment(i);
    if (segment.key() != fix.segment_keys[i] || segment.candidates_size() == 0 ||
        segment.candidate(0).effective_converted_segment_count() != 1 ||
        (i < selected_candidate_indices_.size() &&
         selected_candidate_indices_[i] != 0)) {
      return false;
    }
    value.append(segment.candidate(0).value);
    typed.push_back({i, fix.segment_keys[i], segment.candidate(0).value});
  }
  const Segment& top = segments_.conversion_segment(0);
  if (value != fix.typed_value || top.candidates_size() < 2 ||
      value == fix.value || CountUserChosenTopSegments(typed)) {
    return false;
  }
  const auto& second = top.candidate(1);
  return second.mozlumi_ai_reading_fix && second.key == fix.key &&
         second.value == fix.value &&
         second.effective_converted_segment_count() == fix.segment_keys.size();
}

int EngineConverter::AiReadingPromotionDistance(
    const composer::Composer& composer, const AiReadingPromotion& fix,
    const std::function<bool()>& expired) const {
  if (!CanRestoreTypedReading(fix)) return 0;
  return ReadingKeyDistance(composer, fix.key, expired);
}

std::vector<AiReadingPromotion> EngineConverter::GetAiCorrectionOffers(
    absl::string_view raw, absl::string_view original) const {
  const size_t span = segments_.conversion_segments_size();
  if (!CheckState(CONVERSION) || recognized_latin_word_ ||
      span == 0 || user_edited_conversion_ || candidate_moved_ ||
      segment_index_ != 0 || candidate_list_.size() < 2 ||
      candidate_list_.focused_id() != 0 || original.empty()) {
    return {};
  }
  // All segments of the original must still be selected. Moving a whole
  // sentence to the front will then leave that exact conversion second.
  AiReadingPromotion base;
  base.raw = std::string(raw);
  std::vector<ExternalSegmentCandidate> typed;
  for (size_t i = 0; i < span; ++i) {
    const Segment& segment = segments_.conversion_segment(i);
    if (segment.candidates_size() == 0 ||
        segment.candidate(0).effective_converted_segment_count() != 1 ||
        (i < selected_candidate_indices_.size() &&
         selected_candidate_indices_[i] != 0)) {
      return {};
    }
    base.segment_keys.emplace_back(segment.key());
    base.typed_value += segment.candidate(0).value;
    typed.push_back({i, base.segment_keys.back(), segment.candidate(0).value});
  }
  if (base.typed_value != original || CountUserChosenTopSegments(typed)) {
    return {};
  }
  std::vector<AiReadingPromotion> offers;
  const Segment& top = segments_.conversion_segment(0);
  for (size_t i = 1; i < candidate_list_.size(); ++i) {
    const int id = candidate_list_.candidate(i).id();
    if (id <= 0 || !top.is_valid_index(id)) continue;
    const auto& c = top.candidate(id);
    if (c.description != "AI補正" ||
        !(c.attributes & converter::Attribute::TYPING_CORRECTION) ||
        c.effective_converted_segment_count() != span ||
        c.value.empty() || c.value == original || c.key.empty()) {
      continue;
    }
    base.key = c.key;
    base.value = c.value;
    offers.push_back(base);
  }
  return offers;
}

bool EngineConverter::PromoteAiCorrectionOffer(const AiReadingPromotion& fix) {
  const auto offers = GetAiCorrectionOffers(fix.raw, fix.typed_value);
  if (std::none_of(offers.begin(), offers.end(), [&](const auto& offer) {
        return offer.segment_keys == fix.segment_keys && offer.key == fix.key &&
               offer.value == fix.value;
      })) {
    return false;
  }
  Segment* top = segments_.mutable_conversion_segment(0);
  for (size_t i = 1; i < top->candidates_size(); ++i) {
    const auto& c = top->candidate(i);
    if (c.key != fix.key || c.value != fix.value || c.description != "AI補正" ||
        !(c.attributes & converter::Attribute::TYPING_CORRECTION) ||
        c.effective_converted_segment_count() != fix.segment_keys.size()) {
      continue;
    }
    // Move the original object, keeping its reading, label and learning flags.
    top->move_candidate(i, 0);
    typing_correction_offered_ = true;
    UpdateCandidateList();
    candidate_list_.MoveToId(0);
    return true;
  }
  return false;
}

bool EngineConverter::PromoteAiReadingCorrection(const AiReadingPromotion& fix) {
  if (!CanRestoreTypedReading(fix)) return false;
  segments_.mutable_conversion_segment(0)->move_candidate(1, 0);
  if (!selected_candidate_indices_.empty()) selected_candidate_indices_[0] = 0;
  typing_correction_offered_ = true;
  UpdateCandidateList();
  candidate_list_.MoveToId(0);
  return true;
}

int EngineConverter::ReplaceSentenceTypoFixes(
    absl::Span<const SentenceTypoChoiceToApply> choices,
    absl::string_view raw, bool* promoted) {
  if (promoted) *promoted = false;
  if (!CheckState(CONVERSION) || segments_.conversion_segments_size() == 0 ||
      sentence_typo_pool_.empty()) {
    return -1;
  }
  // Do not change the list under the user, even if they moved back to 0.
  const bool wants_first = !choices.empty() && choices.front().promote;
  if (user_edited_conversion_ || (wants_first && candidate_moved_) ||
      segment_index_ != 0 || candidate_list_.focused_id() != 0 ||
      (!selected_candidate_indices_.empty() &&
       selected_candidate_indices_[0] != 0)) {
    return -1;
  }
  Segment* top_segment = segments_.mutable_conversion_segment(0);
  if (top_segment->candidates_size() == 0) {
    return -1;
  }
  const uint32_t span = segments_.conversion_segments_size();

  // Reserve both the promoted AI correction and the original conversion.
  const bool reading_first = top_segment->candidate(0).mozlumi_ai_reading_fix;
  if (reading_first && (candidate_moved_ || top_segment->candidates_size() < 2)) {
    return -1;
  }
  for (int i = static_cast<int>(top_segment->candidates_size()) - 1;
       i >= (reading_first ? 2 : 1);
       --i) {
    const converter::Candidate& c = top_segment->candidate(i);
    if (c.mozlumi_ai_reading_fix || c.mozlumi_supplemental_fix ||
        !(c.attributes & converter::Attribute::TYPING_CORRECTION) ||
        c.effective_converted_segment_count() != span) {
      continue;
    }
    const bool in_pool = std::any_of(
        sentence_typo_pool_.begin(), sentence_typo_pool_.end(),
        [&](const SentenceTypoFixForZenz& f) { return f.key == c.key; });
    if (in_pool) {
      top_segment->erase_candidate(i);
    }
  }

  prediction::TypoHabitStore* habits = prediction::TypoHabitStore::Get();
  const std::string raw_string(raw);
  // Keep the independent reading fix second, unless the existing scorer
  // promotes a fix. In that case the typed conversion must remain second.
  const auto has_reading_fix = [&](size_t index) {
    return index < top_segment->candidates_size() &&
           top_segment->candidate(index).mozlumi_ai_reading_fix;
  };
  int position = reading_first || has_reading_fix(1) ? 2 : 1;
  int added = 0;
  std::string original_value;
  for (const auto& segment : sentence_typo_original_) {
    original_value += segment.value;
  }
  // Copy the typed candidate, clearing any inherited history flags.
  int typed_position = reading_first ? 1 : 0;
  for (const SentenceTypoChoiceToApply& choice : choices) {
    if (choice.key.empty() || choice.value.empty() ||
        choice.value == original_value) {
      continue;
    }
    const bool first =
        !reading_first && wants_first && &choice == &choices.front() &&
        !HasLatinAfterAlphabetWords(choice.key) &&
        RestoreTypedSegmentsForTypoPromotion();
    bool duplicated = false;
    for (size_t j = 0; j < top_segment->candidates_size(); ++j) {
      const converter::Candidate& existing = top_segment->candidate(j);
      if (existing.value == choice.value &&
          existing.effective_converted_segment_count() == span) {
        // An AI candidate may already have this surface form. Keep one
        // instance with the corrected reading and typing-correction flag.
        if ((first || existing.mozlumi_supplemental_fix) && j > 0) {
          top_segment->erase_candidate(j);
        } else {
          duplicated = true;
        }
        break;
      }
    }
    if (duplicated) {
      continue;
    }
    auto candidate = std::make_unique<converter::Candidate>(
        top_segment->candidate(typed_position));
    candidate->key = choice.key;
    candidate->content_key = choice.key;
    candidate->value = choice.value;
    candidate->content_value = choice.value;
    candidate->converted_segment_count = span;
    candidate->inner_segment_boundary = converter::InnerSegmentBoundary();
    candidate->proper_noun_spans.clear();
    MarkTypingCorrection(candidate.get());
    candidate->description = choice.description;
    candidate->a11y_description.clear();
    candidate->display_value.clear();
    // Mozlumi (Build 80): a copied candidate is not a もしかして
    // (reading correction) candidate: no "→ ", no mark, no badge.
    candidate->prefix.clear();
    candidate->mozlumi_misreading_correction.clear();
    top_segment->insert_candidate(
        first ? 0 : position,
        std::move(candidate));
    if (first) {
      typed_position = 1;
      if (promoted) *promoted = true;
      if (!selected_candidate_indices_.empty()) {
        selected_candidate_indices_[0] = 0;
      }
    }
    if (sentence_typo_pool_can_learn_ && !raw_string.empty() &&
        !choice.edit.empty()) {
      habits->Remember(raw_string, choice.key, choice.edit);
    }
    ++added;
    position = first ? (has_reading_fix(2) ? 3 : 2) : position + 1;
  }
  // Mozlumi (1.3.7 Build 101): the badge follows the fixes that are still
  // candidates (HasOfferedTypingCorrection()), so a fix of another kind (a
  // word fix) keeps it when Zenz shows no sentence fix.
  if (added > 0) {
    typing_correction_offered_ = true;
  }
  UpdateCandidateList();
  candidate_list_.MoveToId(0);
  return added;
}

size_t EngineConverter::InsertExternalSegmentCandidates(
    absl::Span<const ExternalSegmentCandidate> candidates,
    absl::string_view description, int position) {
  if (!CheckState(CONVERSION) || position < 0 ||
      (position == 0 && user_edited_conversion_)) {
    return 0;
  }
  size_t changed = 0;
  for (const ExternalSegmentCandidate& item : candidates) {
    if (item.value.empty() ||
        item.segment_index >= segments_.conversion_segments_size()) {
      continue;
    }
    Segment* segment = segments_.mutable_conversion_segment(item.segment_index);
    if (segment->key() != item.key || segment->candidates_size() == 0) {
      continue;
    }

    int existing = -1;
    for (size_t i = 0; i < segment->candidates_size(); ++i) {
      if (!segment->candidate(i).mozlumi_supplemental_fix &&
          segment->candidate(i).value == item.value) {
        existing = static_cast<int>(i);
        break;
      }
    }
    if (existing == 0) {
      // The external result agrees with the top candidate: only label it.
      converter::Candidate* top = segment->mutable_candidate(0);
      if (!absl::StrContains(top->description, description)) {
        top->description = top->description.empty()
                               ? std::string(description)
                               : absl::StrCat(top->description, " ",
                                              description);
      }
      ++changed;
      continue;
    }

    // Maps an old candidate index to the index after the change.
    int moved_from = -1;
    int inserted_at = -1;
    if (existing > 0) {
      const int target = std::min(position, existing);
      if (existing > target) {
        segment->move_candidate(existing, target);
        moved_from = existing;
      }
      converter::Candidate* candidate = segment->mutable_candidate(target);
      candidate->description = std::string(description);
      inserted_at = target;
    } else {
      const int target =
          std::min<int>(position, static_cast<int>(segment->candidates_size()));
      auto candidate =
          std::make_unique<converter::Candidate>(segment->candidate(0));
      candidate->key = item.key;
      candidate->content_key = item.key;
      candidate->value = item.value;
      candidate->content_value = item.value;
      candidate->inner_segment_boundary = converter::InnerSegmentBoundary();
      candidate->proper_noun_spans.clear();
      // A copy of the top candidate: the AI word is not the user's learned
      // word nor a user dictionary word.
      // Mozlumi (Build 76): nor is it the user's choice. It is not marked
      // RERANKED, so committing it while it is the first candidate (Enter
      // without choosing it) does not teach it to the conversion learning.
      // When the user chooses it from the second place or below,
      // Converter::CommitSegmentValueInternal() marks it RERANKED as usual.
      candidate->attributes &=
          ~(converter::Attribute::BEST_CANDIDATE |
            converter::Attribute::USER_SEGMENT_HISTORY_REWRITER |
            converter::Attribute::USER_HISTORY_PREDICTION |
            converter::Attribute::USER_DICTIONARY |
            converter::Attribute::RERANKED);
      candidate->description = std::string(description);
      candidate->a11y_description.clear();
      candidate->display_value.clear();
      // Mozlumi (Build 80): a copied candidate is not a もしかして
      // (reading correction) candidate: no "→ ", no mark, no badge.
      candidate->prefix.clear();
      candidate->attributes &= ~converter::Attribute::SPELLING_CORRECTION;
      candidate->mozlumi_misreading_correction.clear();
      segment->insert_candidate(target, std::move(candidate));
      inserted_at = target;
    }

    const auto remap = [&](int index) {
      if (index < 0) {
        return index;  // Transliteration ids are not affected.
      }
      if (moved_from >= 0) {
        if (index == moved_from) return inserted_at;
        if (index >= inserted_at && index < moved_from) return index + 1;
        return index;
      }
      if (moved_from < 0 && existing < 0 && index >= inserted_at) {
        return index + 1;
      }
      return index;
    };

    // With position 0 the external candidate becomes the visible one, unless
    // the user has already moved to another candidate.
    const auto remap_selection = [&](int index) {
      return (position == 0 && index == 0) ? 0 : remap(index);
    };
    if (item.segment_index < selected_candidate_indices_.size()) {
      selected_candidate_indices_[item.segment_index] =
          remap_selection(selected_candidate_indices_[item.segment_index]);
    }
    if (item.segment_index == segment_index_) {
      const int focused_id = remap_selection(candidate_list_.focused_id());
      UpdateCandidateList();
      candidate_list_.MoveToId(focused_id);
    }
    ++changed;
  }
  return changed;
}

size_t EngineConverter::CountUserChosenTopSegments(
    absl::Span<const ExternalSegmentCandidate> candidates) const {
  if (!CheckState(CONVERSION)) {
    return 0;
  }
  // Mozlumi (Build 80): a もしかして (reading correction) candidate on top is
  // kept too. The AI does not know misreadings (そうさつ → 相殺) and would put
  // a wrong word (捜査つ) first.
  constexpr uint32_t kUserChosen =
      converter::Attribute::USER_SEGMENT_HISTORY_REWRITER |
      converter::Attribute::USER_DICTIONARY |
      converter::Attribute::SPELLING_CORRECTION;
  size_t count = 0;
  for (const ExternalSegmentCandidate& item : candidates) {
    if (item.segment_index >= segments_.conversion_segments_size()) {
      continue;
    }
    const Segment& segment = segments_.conversion_segment(item.segment_index);
    if (segment.key() != item.key || segment.candidates_size() == 0) {
      continue;
    }
    const converter::Candidate& top = segment.candidate(0);
    if ((top.attributes & kUserChosen) ||
        (!segment.learned_top_for_ai().empty() &&
         segment.learned_top_for_ai() == top.value)) {
      ++count;
    }
  }
  return count;
}

bool EngineConverter::CanAiReplaceContextIndependentHistory(
    const ExternalSegmentCandidate& item) const {
  if (!CheckState(CONVERSION) ||
      item.segment_index >= segments_.conversion_segments_size()) {
    return false;
  }
  const Segment& segment = segments_.conversion_segment(item.segment_index);
  if (segment.key() != item.key || !segment.HasContextIndependentTopForAi()) {
    return false;
  }
  const converter::Candidate& top = segment.candidate(0);
  const auto normalized = [](absl::string_view value) {
    return japanese::KatakanaToHiragana(japanese::HalfWidthToFullWidth(value));
  };
  const std::string from = normalized(top.value);
  const std::string to = normalized(item.value);
  const auto without_kana = [](absl::string_view value) {
    std::string result;
    while (!value.empty()) {
      size_t length = 0;
      const char32_t c = Util::Utf8ToCodepoint(value, &length);
      if (length == 0) {
        break;
      }
      if (Util::GetScriptType(c) != Util::HIRAGANA &&
          Util::GetScriptType(c) != Util::KATAKANA) {
        result.append(value.substr(0, length));
      }
      value.remove_prefix(length);
    }
    return result;
  };
  // Full-size/half-size, kana script, kana versus kanji, and okurigana
  // alternatives are user spelling preferences, even with a large margin.
  const std::string from_without_kana = without_kana(from);
  const std::string to_without_kana = without_kana(to);
  if (from == to || from_without_kana.empty() || to_without_kana.empty() ||
      from_without_kana == to_without_kana) {
    return false;
  }
  for (size_t i = 1; i < segment.candidates_size(); ++i) {
    const converter::Candidate& replacement = segment.candidate(i);
    if (!replacement.mozlumi_supplemental_fix &&
        replacement.effective_converted_segment_count() == 1 &&
        replacement.value == item.value) {
      return converter_->AllowsAiHistoryReplacement(top, replacement);
    }
  }
  return false;
}

bool EngineConverter::ResizeConversionSegmentsForExternal(
    const composer::Composer& composer, absl::Span<const uint8_t> new_sizes) {
  if (!CheckState(CONVERSION) || new_sizes.empty() || segment_index_ != 0 ||
      user_edited_conversion_ || candidate_moved_) {
    return false;
  }
  const size_t segments_size = segments_.conversion_segments_size();
  if (new_sizes.size() >= segments_size) {
    return false;  // Nothing is made one.
  }
  for (const int index : selected_candidate_indices_) {
    if (index != 0) {
      return false;  // The user chose a candidate.
    }
  }
  size_t total = 0;
  for (size_t i = 0; i < segments_size; ++i) {
    total += segments_.conversion_segment(i).key_len();
  }
  size_t new_total = 0;
  for (const uint8_t size : new_sizes) {
    if (size == 0) {
      return false;
    }
    new_total += size;
  }
  if (new_total != total) {
    return false;
  }

  DCHECK(request_);
  DCHECK(config_);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetConfigView(*config_)
          .SetRequestType(ConversionRequest::CONVERSION)
          .Build();
  Segments backup = segments_;
  if (!converter_->ResizeSegments(&segments_, conversion_request, 0,
                                  new_sizes) ||
      segments_.conversion_segments_size() != new_sizes.size()) {
    segments_ = std::move(backup);
    return false;
  }
  const Segment& old = backup.conversion_segment(0);
  Segment* first = segments_.mutable_conversion_segment(0);
  if (first->candidates_size() > 0) {
    size_t position = 1;
    for (size_t i = 0; i < old.candidates_size(); ++i) {
      const auto& c = old.candidate(i);
      if (c.mozlumi_supplemental_fix) {
        if (i > 0 && PlaceSupplementalFix(c, c.key, c.value, position)) {
          ++position;
        }
        continue;
      }
      if (!(c.attributes & converter::Attribute::USER_DICTIONARY) ||
          c.effective_converted_segment_count() != segments_size) {
        continue;
      }
      bool present = false;
      for (size_t j = 0; j < first->candidates_size(); ++j) {
        if (first->candidate(j).value == c.value) {
          present = true;
          break;
        }
      }
      if (!present) {
        auto word = std::make_unique<converter::Candidate>(c);
        word->converted_segment_count = new_sizes.size();
        first->insert_candidate(position++, std::move(word));
      }
    }
  }
#if MOZLUMI_CURREN_DESKTOP
  if (!before_kana_ai_merge_ && !sentence_typo_original_.empty() &&
      typing_correction_offered_ &&
      !HasLatinFrom(composer.GetStringForPreedit(), 0)) {
    before_kana_ai_merge_ = std::make_shared<Segments>(std::move(backup));
  }
#endif
  // Not the user's boundary edit: UserBoundaryHistoryRewriter does not learn
  // it when the conversion is committed.
  segments_.set_resized(false);

  ResetResult();
  UpdateCandidateList();
  selected_candidate_indices_.assign(segments_.conversion_segments_size(), 0);
  if (candidate_list_.size() > 0) UpdateSelectedCandidateIndex();
  return true;
}

bool EngineConverter::ResolveExternalConversionSegments(
    absl::string_view key, absl::string_view value,
    const commands::Context& context,
    std::vector<ExternalConversionSegment>* segments) {
  if (segments == nullptr) {
    return false;
  }
  segments->clear();
  if (key.empty() || value.empty()) {
    return false;
  }

  DCHECK(request_);
  DCHECK(config_);

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = false;

  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(key)
          .Build();

  return converter_->ResolveExternalConversionSegments(
      conversion_request, key, value, segments);
}

bool EngineConverter::EvaluateExternalConversionSegments(
    absl::Span<const ExternalConversionSegment> segments,
    const commands::Context& context,
    std::vector<ExternalConversionSegment>* evaluated_segments) {
  if (evaluated_segments == nullptr) {
    return false;
  }
  evaluated_segments->clear();
  if (segments.empty()) {
    return false;
  }

  DCHECK(request_);
  DCHECK(config_);

  std::string full_key;
  for (const ExternalConversionSegment& segment : segments) {
    if (segment.key.empty() || segment.value.empty()) {
      return false;
    }
    absl::StrAppend(&full_key, segment.key);
  }

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = false;

  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(full_key)
          .Build();

  return converter_->EvaluateExternalConversionSegments(
      conversion_request, segments, evaluated_segments);
}

void EngineConverter::LookupUserDictionaryPrefixEntries(
    absl::string_view key,
    std::vector<UserDictionaryLookupResult>* results) const {
  if (results == nullptr) {
    return;
  }
  results->clear();
  if (!converter_) {
    return;
  }
  converter_->LookupUserDictionaryPrefixEntries(key, results);
}

bool EngineConverter::CommitSuggestionInternal(
    const composer::Composer& composer, const commands::Context& context,
    size_t* consumed_key_size) {
  DCHECK(consumed_key_size);
  DCHECK(CheckState(SUGGESTION));
  ResetResult();
  const std::string preedit = composer.GetStringForPreedit();

  if (!UpdateResult(0, segments_.conversion_segments_size(),
                    consumed_key_size)) {
    // Do not need to call Cancel like Commit because the current
    // state is SUGGESTION.
    ResetState();
    return false;
  }

  const size_t preedit_length = Util::CharsLen(preedit);

  // TODO(horo): When we will support hardware keyboard and introduce
  // shift+enter keymap in Android, this if condition may be insufficient.
  if (request_->zero_query_suggestion() &&
      *consumed_key_size < composer.GetLength()) {
    // A candidate was chosen from partial suggestion.
    if (!converter_->CommitPartialSuggestionSegmentValue(
            &segments_, 0, GetCandidateIndexForConverter(0),
            Util::Utf8SubString(preedit, 0, *consumed_key_size),
            Util::Utf8SubString(preedit, *consumed_key_size,
                                preedit_length - *consumed_key_size))) {
      LOG(WARNING) << "CommitPartialSuggestionSegmentValue failed";
      return false;
    }
    CommitSegmentsSize(EngineConverterInterface::SUGGESTION, context);
    InitializeSelectedCandidateIndices();
    // One or more segments must exist because new segment is inserted
    // just after the committed segment.
    DCHECK_GT(segments_.conversion_segments_size(), 0);
  } else {
    MaybeLearnTypingCorrection(composer, context);
    // Not partial suggestion so let's reset the state.
    if (!converter_->CommitSegmentValue(&segments_, 0,
                                        GetCandidateIndexForConverter(0))) {
      LOG(WARNING) << "CommitSegmentValue failed";
      return false;
    }
    CommitSegmentsSize(EngineConverterInterface::SUGGESTION, context);
    DCHECK(config_);
    // Only a complete desktop suggestion commit may request a separate
    // learning view. The ordinary commit, output, and undo ownership stay
    // unchanged; mobile/mixed and zero-query commits retain their old path.
    ConversionRequest::Options options;
    options.enable_verified_suggestion_segment_learning =
        !request_->mixed_conversion() && !request_->zero_query_suggestion() &&
        conversion_preferences_.use_history;
    const ConversionRequest conversion_request = ConversionRequestBuilder()
                                                     .SetComposer(composer)
                                                     .SetRequestView(*request_)
                                                     .SetContextView(context)
                                                     .SetConfigView(*config_)
                                                     .SetOptions(options)
                                                     .Build();
    converter_->FinishConversion(conversion_request, &segments_);
    DCHECK_EQ(0, segments_.conversion_segments_size());
    ResetState();
  }
  return true;
}

bool EngineConverter::CommitSuggestionByIndex(
    const size_t index, const composer::Composer& composer,
    const commands::Context& context, size_t* consumed_key_size) {
  DCHECK(CheckState(SUGGESTION));
  if (index >= candidate_list_.size()) {
    LOG(ERROR) << "index is out of the range: " << index;
    return false;
  }
  candidate_list_.MoveToPageIndex(index);
  UpdateSelectedCandidateIndex();
  return CommitSuggestionInternal(composer, context, consumed_key_size);
}

bool EngineConverter::CommitSuggestionById(const int id,
                                           const composer::Composer& composer,
                                           const commands::Context& context,
                                           size_t* consumed_key_size) {
  DCHECK(CheckState(SUGGESTION));
  if (!candidate_list_.MoveToId(id)) {
    // Don't use CandidateMoveToId() method, which overwrites candidates.
    // This is harmful for EXPAND_SUGGESTION session command.
    LOG(ERROR) << "No id found";
    return false;
  }
  UpdateSelectedCandidateIndex();
  return CommitSuggestionInternal(composer, context, consumed_key_size);
}

void EngineConverter::CommitHeadToFocusedSegments(
    const composer::Composer& composer, const commands::Context& context,
    size_t* consumed_key_size) {
  CommitSegmentsInternal(composer, context,
                         segment_index_ + GetSegmentSpan(segment_index_),
                         consumed_key_size);
}

void EngineConverter::CommitFirstSegment(const composer::Composer& composer,
                                         const commands::Context& context,
                                         size_t* consumed_key_size) {
  CommitSegmentsInternal(composer, context, GetSegmentSpan(0),
                         consumed_key_size);
}

void EngineConverter::CommitSegmentsInternal(const composer::Composer& composer,
                                             const commands::Context& context,
                                             size_t segments_to_commit,
                                             size_t* consumed_key_size) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  DCHECK(segments_.conversion_segments_size() >= segments_to_commit);
  ResetResult();
  candidate_list_visible_ = false;
  // Mozlumi (Build 92): the next segment is focused, not moved yet.
  candidate_moved_ = false;
  *consumed_key_size = 0;

  // If the selected candidate on the first segment covers all conversion
  // segments (e.g. full-sentence candidate), commit the entire conversion
  // rather than partially committing only the first segment.
  if (IsFullSentenceCandidateSelected()) {
    Commit(composer, context);
    return;
  }

  // If commit all segments, just call Commit.
  if (segments_.conversion_segments_size() <= segments_to_commit) {
    Commit(composer, context);
    return;
  }

  user_edited_conversion_ = true;
  ClearSentenceTypoState();
  // Store the first conversion segment to the result.
  if (!UpdateResult(0, segments_to_commit, nullptr)) {
    // If the selected candidate of the first segment has the command
    // attribute, Cancel is performed instead of Commit.
    Cancel();
    ResetState();
    return;
  }

  for (size_t i = 0; i < segments_to_commit; ++i) {
    // Accumulate the size of every covered raw segment's key so that the
    // composer consumes the entire reading of multi-segment candidates.
    *consumed_key_size += segments_.conversion_segment(i).key_len();
  }

  std::vector<size_t> candidate_ids;
  for (size_t i = 0; i < segments_to_commit; i += GetSegmentSpan(i)) {
    // Select one candidate per logical segment, skipping covered segments.
    candidate_ids.push_back(GetCandidateIndexForConverter(i));
  }
  if (!converter_->CommitSegments(&segments_, candidate_ids)) {
    LOG(WARNING) << "CommitSegments failed";
  }

  // Commit the [0, segments_to_commit - 1] conversion segment.
  CommitSegmentsSize(segments_to_commit);

  // Adjust the segment_index, since the [0, segment_to_commit - 1] segments
  // disappeared.
  // Note that segment_index_ is unsigned.
  segment_index_ = segment_index_ > segments_to_commit
                       ? segment_index_ - segments_to_commit
                       : 0;
  UpdateCandidateList();
}

namespace {

bool InitRerankedPreeditCommitSegmentsWithSegmentKeys(
    absl::string_view key,
    absl::string_view value,
    const std::vector<std::string>& segment_keys,
    Segments* segments) {
  if (segment_keys.empty()) {
    return false;
  }

  std::string joined_key;
  joined_key.reserve(key.size());
  for (const std::string& segment_key : segment_keys) {
    if (segment_key.empty()) {
      return false;
    }
    joined_key.append(segment_key);
  }

  // This segmented path is intentionally narrow.  It is used only for raw
  // hiragana commits after ConvertCancel, where key and value are identical.
  // If normalization changed the committed value or the saved segment keys no
  // longer match the restored preedit, fall back to the regular single-segment
  // CommitPreedit path.
  if (joined_key != key || joined_key != value) {
    return false;
  }

  segments->clear_conversion_segments();
  for (const std::string& segment_key : segment_keys) {
    Segment* segment = segments->add_segment();
    segment->set_key(segment_key);
    segment->set_segment_type(Segment::FIXED_VALUE);

    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = segment_key;
    candidate->content_key = segment_key;
    candidate->value = segment_key;
    candidate->content_value = segment_key;
    candidate->attributes |= converter::Attribute::RERANKED;
  }
  return true;
}

}  // namespace

void EngineConverter::CommitPreedit(const composer::Composer& composer,
                                    const commands::Context& context) {
  CommitPreedit(composer, context, false);
}

void EngineConverter::CommitPreedit(const composer::Composer& composer,
                                    const commands::Context& context,
                                    bool mark_preedit_as_reranked) {
  CommitPreedit(composer, context, mark_preedit_as_reranked,
                std::vector<std::string>());
}

void EngineConverter::CommitPreedit(
    const composer::Composer& composer,
    const commands::Context& context,
    bool mark_preedit_as_reranked,
    const std::vector<std::string>& segment_keys) {
  const std::string key = composer.GetQueryForConversion();
  const std::string preedit = composer.GetStringForSubmission();
  std::string normalized_preedit = TextNormalizer::NormalizeText(preedit);
  output::FillPreeditResult(preedit, &result_);

  // Add ResultToken
  commands::ResultToken* token = result_.add_tokens();
  token->set_key(preedit);
  token->set_value(preedit);

  // Cursor offset needs to be calculated based on normalized text.
  output::FillCursorOffsetResult(CalculateCursorOffset(normalized_preedit),
                                 &result_);
  if (!mark_preedit_as_reranked ||
      !InitRerankedPreeditCommitSegmentsWithSegmentKeys(
          key, normalized_preedit, segment_keys, &segments_)) {
    segments_.InitForCommit(key, normalized_preedit);
  }
  if (mark_preedit_as_reranked && segments_.conversion_segments_size() == 1 &&
      segments_.conversion_segment(0).candidates_size() == 1) {
    segments_.mutable_conversion_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
  }
  CommitSegmentsSize(EngineConverterInterface::COMPOSITION, context);
  DCHECK(request_);
  DCHECK(config_);
  // the request mode is CONVERSION, as the user experience
  // is similar to conversion. UserHistoryPredictor distinguishes
  // CONVERSION from SUGGESTION now.
  ConversionRequest::Options options;
  SetRequestType(ConversionRequest::CONVERSION, options);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .Build();
  converter_->FinishConversion(conversion_request, &segments_);
  ResetState();
}

void EngineConverter::CommitHead(size_t count,
                                 const composer::Composer& composer,
                                 size_t* consumed_key_size) {
  std::string preedit = composer.GetStringForSubmission();
  if (count > preedit.length()) {
    *consumed_key_size = preedit.length();
  } else {
    *consumed_key_size = count;
  }
  Util::Utf8SubString(preedit, 0, *consumed_key_size, &preedit);
  const std::string composition = TextNormalizer::NormalizeText(preedit);
  output::FillPreeditResult(composition, &result_);
  output::FillCursorOffsetResult(CalculateCursorOffset(composition), &result_);
}

void EngineConverter::Revert() { converter_->RevertConversion(&segments_); }

bool EngineConverter::DeleteCandidateFromHistory(std::optional<int> id) {
  // Clients may send `DELETE_CANDIDATE_FROM_HISTORY` in `PRECOMPOSITION` or
  // `COMPOSITION` state when no conversion/suggestion is active.
  if (!IsActive()) {
    return false;
  }
  if (segment_index_ >= segments_.conversion_segments_size()) [[unlikely]] {
    LOG(DFATAL) << "Invalid segment_index_: " << segment_index_
                << ", segments_size: " << segments_.conversion_segments_size();
    return false;
  }
  if (id == std::nullopt) {
    if (!candidate_list_.focused() || candidate_list_.size() == 0) {
      return false;
    }
    id = candidate_list_.focused_id();
  }
  const Segment& segment = segments_.conversion_segment(segment_index_);
  if (!segment.is_valid_index(*id)) {
    return false;
  }
  user_edited_conversion_ = true;
  return converter_->DeleteCandidateFromHistory(
      segments_, segments_.history_segments_size() + segment_index_, *id);
}

bool EngineConverter::DeleteOrSuppressCandidate(std::optional<int> id) {
  if (!IsActive() || candidate_list_.size() == 0) {
    return false;
  }
  if (segment_index_ >= segments_.conversion_segments_size()) {
    return false;
  }

  if (id == std::nullopt) {
    if (!candidate_list_.focused()) {
      return false;
    }
    id = candidate_list_.focused_id();
  }

  const Segment& segment = segments_.conversion_segment(segment_index_);
  if (!segment.is_valid_index(*id)) {
    return false;
  }
  user_edited_conversion_ = true;

  // Preserve the existing meaning first: if this exact candidate has any
  // deletable predictor/segment history, Ctrl+Del removes that history only.
  // Suppression is a fallback only when no history entry could be deleted.
  if (converter_->DeleteCandidateFromHistory(
          segments_, segments_.history_segments_size() + segment_index_, *id)) {
    return true;
  }

  if (!IsSuppressibleCandidate(segment, *id)) {
    return false;
  }
  const converter::Candidate& candidate = segment.candidate(*id);
  return converter_->AddSuppressionEntry(candidate.key, candidate.value);
}

void EngineConverter::SegmentFocusInternal(size_t index) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  candidate_list_visible_ = false;
  user_edited_conversion_ = true;
  candidate_moved_ = false;
  if (CheckState(PREDICTION)) {
    return;  // Do nothing.
  }
  ResetResult();

  if (segment_index_ == index) {
    return;
  }

  SegmentFix();
  segment_index_ = index;
  UpdateCandidateList();
}

void EngineConverter::SegmentFocusRight() {
  DCHECK_LT(segment_index_, segments_.conversion_segments_size());
  const size_t span =
      GetSelectedCandidate(segment_index_).effective_converted_segment_count();
  if (segment_index_ + span >= segments_.conversion_segments_size()) {
    // If the next segment position reaches or exceeds the tail of the
    // segments, focus on the head.
    SegmentFocusLeftEdge();
  } else {
    SegmentFocusInternal(segment_index_ + span);
  }
}

void EngineConverter::SegmentFocusLast() {
  const size_t size = segments_.conversion_segments_size();
  if (!size) return;
  size_t last = 0;
  for (size_t i = 0; i < size; i += GetSegmentSpan(i)) last = i;
  SegmentFocusInternal(last);
}

void EngineConverter::SegmentFocusLeft() {
  if (segment_index_ <= 0) {
    // If |segment_index_| is at the head of the segments,
    // focus on the tail.
    SegmentFocusLast();
  } else {
    // With multi-segment candidates, the previous segment's start index is not
    // necessarily `segment_index_ - 1`. Traverse from the beginning using
    // segment spans to find the start index of the segment immediately
    // preceding `segment_index_`.
    size_t prev = 0;
    for (size_t i = 0; i < segment_index_; i += GetSegmentSpan(i)) {
      prev = i;
    }
    SegmentFocusInternal(prev);
  }
}

void EngineConverter::SegmentFocusLeftEdge() { SegmentFocusInternal(0); }

void EngineConverter::ResizeSegmentWidth(const composer::Composer& composer,
                                         int delta) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  candidate_list_visible_ = false;
  user_edited_conversion_ = true;
  candidate_moved_ = false;
  if (CheckState(PREDICTION)) {
    return;  // Do nothing.
  }
  ResetResult();

  DCHECK(request_);
  DCHECK(config_);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetConfigView(*config_)
          .SetRequestType(ConversionRequest::CONVERSION)
          .Build();
  const Segment& segment = segments_.conversion_segment(segment_index_);
  const converter::Candidate& candidate = GetSelectedCandidate(segment_index_);

  // Resize across the entire selected span. For corrections, use the
  // original typed length, since the corrected key may have changed length.
  // e.g. For 2-segment candidate "私の名前は" (key: "わたしのなまえは", 8
  // chars) when segment(0).key_len() is 4, delta=+1 should target 9 chars
  // (offset = 9 - 4 = +5) rather than 5 chars (4 + 1).
  size_t current_len = segment.key_len();
  if (std::abs(delta) == 1 && GetSegmentSpan(segment_index_) > 1) {
    if (candidate.attributes & converter::Attribute::TYPING_CORRECTION) {
      const size_t end = std::min(segment_index_ + GetSegmentSpan(segment_index_),
                                  segments_.conversion_segments_size());
      for (size_t i = segment_index_ + 1; i < end; ++i) {
        current_len += segments_.conversion_segment(i).key_len();
      }
    } else if (!candidate.key.empty()) {
      current_len = Util::CharsLen(candidate.key);
    }
  }

  // target_len: The desired absolute key length after resizing (+/- delta).
  const int target_len = static_cast<int>(current_len) + delta;
  // offset_length: The relative offset from segment.key_len() passed to
  // ResizeSegment.
  const int offset_length = target_len - static_cast<int>(segment.key_len());

  if (target_len <= 0 || target_len > std::numeric_limits<uint8_t>::max() ||
      offset_length == 0) {
    return;
  }

  if (!converter_->ResizeSegment(&segments_, conversion_request, segment_index_,
                                 offset_length)) {
    return;
  }

  ClearSentenceTypoState();
  UpdateCandidateList();
  // Clears selected index of a focused segment and trailing segments.
  // TODO(hsumita): Keep the indices if the segment type is FIXED_VALUE.
  selected_candidate_indices_.resize(segments_.conversion_segments_size());
  std::fill(selected_candidate_indices_.begin() + segment_index_ + 1,
            selected_candidate_indices_.end(), 0);
  UpdateSelectedCandidateIndex();
}

void EngineConverter::SegmentWidthExpand(const composer::Composer& composer) {
  ResizeSegmentWidth(composer, 1);
}

void EngineConverter::SegmentWidthShrink(const composer::Composer& composer) {
  ResizeSegmentWidth(composer, -1);
}

bool EngineConverter::FocusSuggestionCandidateWithoutPrediction(const int id) {
  if (!CheckState(SUGGESTION) ||
      segments_.conversion_segments_size() == 0) {
    return false;
  }

  ResetResult();
  if (!candidate_list_.MoveToId(id)) {
    return false;
  }

  // Keep the exact displayed suggestion segments/candidate IDs.  Transition
  // only the state needed for focused candidate navigation.
  focused_suggestion_for_learning_ = true;
  state_ = PREDICTION;
  request_type_ = ConversionRequest::PREDICTION;
  segment_index_ = 0;

  // MoveToId() changes only the candidate index.  SUGGESTION deliberately
  // keeps CandidateList::focused_ false, so explicitly mark this exact held
  // list as focused when promoting it to PREDICTION.
  candidate_list_.set_focused(true);
  candidate_list_visible_ = true;

  // Keep the displayed suggestion snapshot for normal end-of-list
  // expansion. MaybeExpandPrediction refuses stale composer keys; an actual
  // Predict() resets focused_suggestion_for_learning_ because the list
  // changes and the original suggestion provenance no longer applies.

  UpdateSelectedCandidateIndex();
  SegmentFocus();
  return true;
}

void EngineConverter::CandidateNext(const composer::Composer& composer) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  MaybeExpandPrediction(composer);
  candidate_list_.MoveNext();
  candidate_list_visible_ = true;
  user_edited_conversion_ = true;
  candidate_moved_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidateNextPage() {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MoveNextPage();
  candidate_list_visible_ = true;
  user_edited_conversion_ = true;
  candidate_moved_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidatePrev() {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MovePrev();
  candidate_list_visible_ = true;
  user_edited_conversion_ = true;
  candidate_moved_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidatePrevPage() {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MovePrevPage();
  candidate_list_visible_ = true;
  user_edited_conversion_ = true;
  candidate_moved_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidateMoveToId(const int id,
                                        const composer::Composer& composer) {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  ResetResult();

  if (CheckState(SUGGESTION)) {
    // The candidate ID belongs to the displayed suggestion list, not to a
    // regenerated prediction list. Preserve the exact selected candidate and
    // its provenance across Session's later CONVERSION-state commit.
    // Invalid/stale IDs fail closed instead of being reinterpreted.
    (void)FocusSuggestionCandidateWithoutPrediction(id);
    return;
  }
  DCHECK(CheckState(PREDICTION | CONVERSION));

  candidate_list_.MoveToId(id);
  candidate_list_visible_ = false;
  user_edited_conversion_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidateMoveToPageIndex(const size_t index) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MoveToPageIndex(index);
  candidate_list_visible_ = false;
  user_edited_conversion_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

bool EngineConverter::IsCandidateShortcutWaitingForMove() const {
  return CheckState(CONVERSION) &&
         config_->candidate_shortcut_only_after_move() && !candidate_moved_;
}

bool EngineConverter::CandidateMoveToShortcut(const char shortcut) {
  DCHECK(CheckState(PREDICTION | CONVERSION));

  if (!candidate_list_visible_) {
    MOZC_VLOG(1) << "Candidate list is not displayed.";
    return false;
  }

  // Mozlumi (Build 89): right after a conversion, the shortcut is typed as is
  // (the session commits the conversion first) until the candidate is moved
  // with Space or the arrow keys (candidate_shortcut_only_after_move).
  if (IsCandidateShortcutWaitingForMove()) {
    MOZC_VLOG(1) << "The candidate has not been moved since the conversion.";
    return false;
  }

  const absl::string_view shortcuts(GetCandidateShortcuts(selection_shortcut_));
  if (shortcuts.empty()) {
    MOZC_VLOG(1) << "No shortcuts";
    return false;
  }

  // Check if the input character is in the shortcut.
  // TODO(komatsu): Support non ASCII characters such as Unicode and
  // special keys.
  const absl::string_view::size_type index = shortcuts.find(shortcut);
  if (index == absl::string_view::npos) {
    MOZC_VLOG(1) << "shortcut is not a member of shortcuts.";
    return false;
  }

  if (!candidate_list_.MoveToPageIndex(index)) {
    MOZC_VLOG(1) << "shortcut is out of the range.";
    return false;
  }
  user_edited_conversion_ = true;
  UpdateSelectedCandidateIndex();
  ResetResult();
  SegmentFocus();
  return true;
}

void EngineConverter::SetCandidateListVisible(bool visible) {
  candidate_list_visible_ = visible;
}

void EngineConverter::PopOutput(const composer::Composer& composer,
                                commands::Output* output) {
  FillOutput(composer, output);
  updated_command_ = converter::Candidate::DEFAULT_COMMAND;
  ResetResult();
}

namespace {
void MaybeFillConfig(converter::Candidate::Command command,
                     const config::Config& base_config,
                     commands::Output* output) {
  if (command == converter::Candidate::DEFAULT_COMMAND) {
    return;
  }

  *output->mutable_config() = base_config;
  switch (command) {
    case converter::Candidate::ENABLE_INCOGNITO_MODE:
      output->mutable_config()->set_incognito_mode(true);
      break;
    case converter::Candidate::DISABLE_INCOGNITO_MODE:
      output->mutable_config()->set_incognito_mode(false);
      break;
    case converter::Candidate::ENABLE_PRESENTATION_MODE:
      output->mutable_config()->set_presentation_mode(true);
      break;
    case converter::Candidate::DISABLE_PRESENTATION_MODE:
      output->mutable_config()->set_presentation_mode(false);
      break;
    default:
      LOG(WARNING) << "Unknown command: " << command;
      break;
  }
}
}  // namespace

void EngineConverter::FillPreedit(const composer::Composer& composer,
                                  commands::Preedit* preedit) const {
  output::FillPreedit(composer, preedit);
}

bool EngineConverter::GetConversionSegmentKeys(
    std::vector<std::string>* segment_keys) const {
  if (segment_keys == nullptr) {
    return false;
  }

  segment_keys->clear();
  if (!CheckState(CONVERSION) || segments_.conversion_segments_size() == 0) {
    return false;
  }

  segment_keys->reserve(segments_.conversion_segments_size());
  for (const Segment& segment : segments_.conversion_segments()) {
    if (segment.key().empty()) {
      segment_keys->clear();
      return false;
    }
    segment_keys->push_back(std::string(segment.key()));
  }

  return !segment_keys->empty();
}

bool EngineConverter::GetSelectedProperNounSpans(
    std::vector<converter::ProperNounSpan>* spans) const {
  if (spans == nullptr) {
    return false;
  }
  spans->clear();
  if (!CheckState(CONVERSION) || segments_.conversion_segments_size() == 0) {
    return false;
  }

  size_t key_offset = 0;
  size_t value_offset = 0;
  for (size_t i = 0; i < segments_.conversion_segments_size();
       i += GetSegmentSpan(i)) {
    const converter::Candidate& candidate = GetSelectedCandidate(i);
    if (candidate.key.empty() || candidate.value.empty()) {
      spans->clear();
      return false;
    }
    for (const converter::ProperNounSpan& span : candidate.proper_noun_spans) {
      // Rewriters can change a candidate after N-best generation.  Stale
      // lexical metadata must never become a protection instruction.
      if (span.key.empty() || span.value.empty() ||
          span.key_offset > candidate.key.size() ||
          span.value_offset > candidate.value.size() ||
          candidate.key.compare(span.key_offset, span.key.size(), span.key) != 0 ||
          candidate.value.compare(span.value_offset, span.value.size(),
                                  span.value) != 0) {
        continue;
      }
      converter::ProperNounSpan selected = span;
      selected.key_offset += key_offset;
      selected.value_offset += value_offset;
      spans->push_back(std::move(selected));
    }
    key_offset += candidate.key.size();
    value_offset += candidate.value.size();
  }
  return !spans->empty();
}

namespace {

// Mozlumi: the correct reading of one of Mozlumi's own misreading entries
// among the conversion candidates (the focused segment first), or empty.
absl::string_view FindMozlumiMisreadingCorrection(const Segments& segments,
                                                  size_t focused_index) {
  auto find_in = [](const Segment& segment) -> absl::string_view {
    for (size_t i = 0; i < segment.candidates_size(); ++i) {
      const converter::Candidate& candidate = segment.candidate(i);
      if (!candidate.mozlumi_misreading_correction.empty()) {
        return candidate.mozlumi_misreading_correction;
      }
    }
    return "";
  };
  const size_t size = segments.conversion_segments_size();
  if (focused_index < size) {
    const absl::string_view correction =
        find_in(segments.conversion_segment(focused_index));
    if (!correction.empty()) {
      return correction;
    }
  }
  for (size_t i = 0; i < size; ++i) {
    const absl::string_view correction =
        find_in(segments.conversion_segment(i));
    if (!correction.empty()) {
      return correction;
    }
  }
  return "";
}

}  // namespace

void EngineConverter::FillOutput(const composer::Composer& composer,
                                 commands::Output* output) const {
  if (!output) {
    LOG(ERROR) << "output is nullptr.";
    return;
  }
  if (result_.has_value()) {
    FillResult(output->mutable_result());
  }
  if (CheckState(COMPOSITION)) {
    if (!composer.Empty()) {
      output::FillPreedit(composer, output->mutable_preedit());
    }
  }

  MaybeFillConfig(updated_command_, *config_, output);

  if (!IsActive()) {
    return;
  }

  if (segment_index_ >= segments_.conversion_segments_size()) [[unlikely]] {
    LOG(DFATAL) << "Invalid segment_index_: " << segment_index_
                << ", segments_size: " << segments_.conversion_segments_size();
    return;
  }

  // Composition on Suggestion
  if (CheckState(SUGGESTION)) {
    // When the suggestion comes from zero query suggestion, the
    // composer is empty.  In that case, preedit is not rendered.
    if (!composer.Empty()) {
      output::FillPreedit(composer, output->mutable_preedit());
    }
  } else if (CheckState(PREDICTION | CONVERSION)) {
    // Conversion on Prediction or Conversion
    FillConversion(output->mutable_preedit());
    // Mozlumi (1.3.7 Build 101): only while a fix is still a candidate. A
    // fix is gone after the segments are resized by the user or for the AI
    // conversion, or after the first segment is committed; until Build 100
    // the badge stayed then.
    if (CheckState(CONVERSION) && HasOfferedTypingCorrection()) {
      output->set_typing_correction_available(true);
      // Mozlumi (Build 100): the badge shows the fix ("補正：...").
      std::string hint = GetTypingCorrectionHint();
      if (!hint.empty()) {
        output->set_typing_correction_hint(std::move(hint));
      }
    }
    // Mozlumi: one of Mozlumi's own misreading entries is a candidate. The
    // conversion status badge shows its correct reading.
    if (CheckState(CONVERSION)) {
      const absl::string_view correction =
          FindMozlumiMisreadingCorrection(segments_, segment_index_);
      if (!correction.empty()) {
        output->set_mozlumi_misreading_correction(std::string(correction));
      }
    }
  }
  // Candidate list
  if (CheckState(SUGGESTION | PREDICTION | CONVERSION) &&
      candidate_list_visible_) {
    FillCandidateWindow(output->mutable_candidate_window());
  }

  // All candidate words
  if (CheckState(SUGGESTION | PREDICTION | CONVERSION)) {
    FillAllCandidateWords(output->mutable_all_candidate_words());
    // The bounds check must happen before mutable_incognito_candidate_words()
    // so that the field is not materialized (and hence
    // has_incognito_candidate_words() stays false) when the incognito
    // prediction produced no segments.
    if (request_->fill_incognito_candidate_words() &&
        segment_index_ < incognito_segments_.conversion_segments_size()) {
      FillIncognitoCandidateWords(output->mutable_incognito_candidate_words());
    }
  }

  // For debug. Removed candidate words through the conversion process.
  if (CheckState(SUGGESTION | PREDICTION | CONVERSION)) {
    output::FillRemovedCandidates(
        segments_.conversion_segment(segment_index_),
        output->mutable_removed_candidate_words_for_debug());
  }
}

EngineConverter* EngineConverter::Clone() const {
  EngineConverter* engine_converter =
      new EngineConverter(converter_, request_, config_);
  *engine_converter = *this;

  // Reversible external-learning handles are transaction ownership tokens, not
  // ordinary converter state. Snapshot clones must never duplicate ownership.
  engine_converter->external_learning_revert_segments_.clear();

  if (engine_converter->CheckState(SUGGESTION | PREDICTION | CONVERSION)) {
    // UpdateCandidateList() is not simple setter and it uses some members.
    engine_converter->UpdateCandidateList();
    engine_converter->candidate_list_.MoveToId(candidate_list_.focused_id());
    engine_converter->SetCandidateListVisible(candidate_list_visible_);
  }

  return engine_converter;
}

void EngineConverter::ResetResult() { result_.Clear(); }

void EngineConverter::ClearSentenceTypoState() {
  sentence_typo_pool_.clear();
  sentence_typo_pool_key_.clear();
  sentence_typo_original_.clear();
  before_kana_ai_merge_.reset();
  sentence_typo_pool_can_learn_ = false;
}

void EngineConverter::ResetState() {
  focused_suggestion_for_learning_ = false;
  typing_correction_offered_ = false;
  conversion_uses_history_ = false;
  ClearSentenceTypoState();
  user_edited_conversion_ = false;
  recognized_latin_word_ = false;
  stray_fix_romaji_.clear();
  self_fix_offers_.clear();
  self_fix_offer_raw_.clear();
  state_ = COMPOSITION;
  segment_index_ = 0;
  previous_suggestions_.clear();
  candidate_list_visible_ = false;
  candidate_moved_ = false;
  candidate_list_.Clear();
  selected_candidate_indices_.clear();
  incognito_segments_.Clear();
}

void EngineConverter::SegmentFocus() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  if (!converter_->FocusSegmentValue(
          &segments_, segment_index_,
          GetCandidateIndexForConverter(segment_index_))) {
    LOG(ERROR) << "FocusSegmentValue failed";
  }
}

void EngineConverter::SegmentFix() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  if (!converter_->CommitSegmentValue(
          &segments_, segment_index_,
          GetCandidateIndexForConverter(segment_index_))) {
    LOG(WARNING) << "CommitSegmentValue failed";
    return;
  }
  // CommitSegmentValue moves the selected candidate to candidate(0),
  // so reset the selected index for this segment to 0.
  if (segment_index_ < selected_candidate_indices_.size()) {
    selected_candidate_indices_[segment_index_] = 0;
  }
}

void EngineConverter::GetPreedit(const size_t index, const size_t size,
                                 std::string* preedit) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());
  DCHECK(preedit);

  preedit->clear();
  if (CheckState(CONVERSION)) {
    const size_t end = index + size;
    for (size_t i = index; i < end; i += GetSegmentSpan(i)) {
      const Segment& segment = segments_.conversion_segment(i);
      const converter::Candidate& candidate = GetSelectedCandidate(i);
      if (candidate.effective_converted_segment_count() > 1 &&
          !candidate.key.empty()) {
        preedit->append(candidate.key);
      } else {
        preedit->append(segment.key());
      }
    }
  } else {
    DCHECK(CheckState(SUGGESTION | PREDICTION));
    // In suggestion or prediction modes, each key may have
    // different keys, so content_key is used although it is
    // possibly dropped the conjugational word (ex. the content_key
    // of "はしる" is "はし").
    for (size_t i = index; i < size; ++i) {
      preedit->append(GetSelectedCandidate(i).content_key);
    }
  }
}

void EngineConverter::GetConversion(const size_t index, const size_t size,
                                    std::string* conversion) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());
  DCHECK(conversion);

  conversion->clear();
  const size_t end = index + size;
  for (size_t i = index; i < end; i += GetSegmentSpan(i)) {
    conversion->append(GetSelectedCandidateValue(i));
  }
}

bool EngineConverter::IsOfferedTypingCorrection(
    const converter::Candidate& candidate) const {
  return (candidate.attributes & converter::Attribute::TYPING_CORRECTION) &&
         candidate.effective_converted_segment_count() ==
             segments_.conversion_segments_size();
}

bool EngineConverter::HasOfferedTypingCorrection() const {
  if (!CheckState(CONVERSION) || !typing_correction_offered_ ||
      segments_.conversion_segments_size() == 0) {
    return false;
  }
  const Segment& top_segment = segments_.conversion_segment(0);
  for (size_t i = 0; i < top_segment.candidates_size(); ++i) {
    if (IsOfferedTypingCorrection(top_segment.candidate(i))) {
      return true;
    }
  }
  return false;
}

std::string EngineConverter::GetTypingCorrectionHint() const {
  DCHECK(CheckState(CONVERSION));
  const size_t size = segments_.conversion_segments_size();
  if (size == 0 || segments_.conversion_segment(0).candidates_size() == 0) {
    return "";
  }
  // The fix is already the conversion shown.
  if (GetSelectedCandidate(0).attributes &
      converter::Attribute::TYPING_CORRECTION) {
    return "";
  }
  std::string shown;
  GetConversion(0, size, &shown);
  const Segment& top_segment = segments_.conversion_segment(0);
  for (size_t i = 0; i < top_segment.candidates_size(); ++i) {
    const converter::Candidate& candidate = top_segment.candidate(i);
    if (!IsOfferedTypingCorrection(candidate) || candidate.value == shown) {
      continue;
    }
    // The first fix, the best one.
    return TypingCorrectionHint(shown, candidate.value);
  }
  return "";
}

std::vector<std::string> EngineConverter::GetOfferedTypingCorrectionKeys()
    const {
  std::vector<std::string> keys;
  if (!HasOfferedTypingCorrection()) {
    return keys;
  }
  const Segment& top_segment = segments_.conversion_segment(0);
  for (size_t i = 0; i < top_segment.candidates_size(); ++i) {
    const converter::Candidate& candidate = top_segment.candidate(i);
    // This list also gates AI promotion of kana-only answers.
    if (candidate.mozlumi_supplemental_fix ||
        !IsOfferedTypingCorrection(candidate) || candidate.key.empty() ||
        std::find(keys.begin(), keys.end(), candidate.key) != keys.end()) {
      continue;
    }
    keys.push_back(candidate.key);
  }
  return keys;
}

void EngineConverter::UpdateResultTokens(const size_t index,
                                         const size_t size) {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());

  auto add_tokens = [this](absl::string_view content_key,
                           absl::string_view content_value,
                           absl::string_view functional_key,
                           absl::string_view functional_value) {
    commands::ResultToken* token1 = result_.add_tokens();
    token1->set_key(content_key);
    token1->set_value(content_value);
    if (!functional_key.empty() || !functional_value.empty()) {
      commands::ResultToken* token2 = result_.add_tokens();
      token2->set_key(functional_key);
      token2->set_value(functional_value);
    }
  };

  const size_t end = index + size;
  for (size_t i = index; i < end; i += GetSegmentSpan(i)) {
    const int cand_idx = GetCandidateIndexForConverter(i);
    const converter::Candidate& candidate =
        segments_.conversion_segment(i).candidate(cand_idx);
    const int first_token_idx = result_.tokens_size();

    for (const auto& it : candidate.inner_segments()) {
      add_tokens(it.GetContentKey(), it.GetContentValue(),
                 it.GetFunctionalKey(), it.GetFunctionalValue());
    }
    // Set lid and rid to the first and last tokens respectively.
    // Other lids and rids are filled with the default POS (i.e. -1 as unknown).
    const int last_token_idx = result_.tokens_size() - 1;
    DCHECK_GE(last_token_idx, first_token_idx);
    result_.mutable_tokens(first_token_idx)->set_lid(candidate.lid);
    result_.mutable_tokens(last_token_idx)->set_rid(candidate.rid);
  }
}

size_t EngineConverter::GetConsumedPreeditSize(const size_t index,
                                               const size_t size) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());

  if (CheckState(SUGGESTION | PREDICTION)) {
    DCHECK_EQ(1, size);
    const Segment& segment = segments_.conversion_segment(0);
    const int id = GetCandidateIndexForConverter(0);
    const converter::Candidate& candidate = segment.candidate(id);
    return (candidate.attributes & converter::Attribute::PARTIALLY_KEY_CONSUMED)
               ? candidate.consumed_key_size
               : kConsumedAllCharacters;
  }

  DCHECK(CheckState(CONVERSION));
  // If the selected candidate on the first segment covers all conversion
  // segments, all characters are considered consumed.
  if (IsFullSentenceCandidateSelected()) {
    return kConsumedAllCharacters;
  }
  size_t result = 0;
  for (size_t i = index; i < size; ++i) {
    const int id = GetCandidateIndexForConverter(i);
    const converter::Candidate& candidate =
        segments_.conversion_segment(i).candidate(id);
    DCHECK(
        !(candidate.attributes & converter::Attribute::PARTIALLY_KEY_CONSUMED));
    result += segments_.conversion_segment(i).key_len();
  }
  return result;
}

bool EngineConverter::MaybePerformCommandCandidate(const size_t index,
                                                   const size_t size) {
  // If a candidate has the command attribute, Cancel is performed
  // instead of Commit after executing the specified action.
  for (size_t i = index; i < size; ++i) {
    const int id = GetCandidateIndexForConverter(i);
    const converter::Candidate& candidate =
        segments_.conversion_segment(i).candidate(id);
    if (candidate.attributes & converter::Attribute::COMMAND_CANDIDATE) {
      switch (candidate.command) {
        case converter::Candidate::DEFAULT_COMMAND:
          // Do nothing
          break;
        case converter::Candidate::ENABLE_INCOGNITO_MODE:
        case converter::Candidate::DISABLE_INCOGNITO_MODE:
        case converter::Candidate::ENABLE_PRESENTATION_MODE:
        case converter::Candidate::DISABLE_PRESENTATION_MODE:
          updated_command_ = candidate.command;
          break;
        default:
          LOG(WARNING) << "Unknown command: " << candidate.command;
          break;
      }
      return true;
    }
  }
  return false;
}

bool EngineConverter::UpdateResult(size_t index, size_t size,
                                   size_t* consumed_key_size) {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));

  // If command candidate is performed, result is not updated and
  // returns false.
  if (MaybePerformCommandCandidate(index, size)) {
    return false;
  }

  std::string preedit, conversion;
  GetPreedit(index, size, &preedit);
  GetConversion(index, size, &conversion);
  if (consumed_key_size) {
    *consumed_key_size = GetConsumedPreeditSize(index, size);
  }
  output::FillConversionResult(preedit, conversion, &result_);
  output::FillCursorOffsetResult(CalculateCursorOffset(conversion), &result_);
  UpdateResultTokens(index, size);
  return true;
}

namespace {
// Convert transliteration::TransliterationType to id used in the
// converter.  The id number are negative values, and 0 of
// transliteration::TransliterationType is bound for -1 of the id.
int GetT13nId(const transliteration::TransliterationType type) {
  return -(type + 1);
}
}  // namespace

void EngineConverter::AppendCandidateList() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));

  // Meta candidates are added iff |candidate_list_| is empty.
  // This is because if |candidate_list_| is not empty we cannot decide
  // where to add meta candidates, especially use_cascading_window flag
  // is true (If there are two or more sub candidate lists, and existent
  // meta candidates are not located in the same list (distributed over
  // some lists), the most appropriate location to be added new meta candidates
  // cannot be decided).
  const bool add_meta_candidates = (candidate_list_.size() == 0);

  if (segment_index_ >= segments_.conversion_segments_size()) [[unlikely]] {
    LOG(DFATAL) << "Invalid segment_index_: " << segment_index_
                << ", segments_size: " << segments_.conversion_segments_size();
    return;
  }
  const Segment& segment = segments_.conversion_segment(segment_index_);

  // A single-segment surface may also be a whole-sentence correction.
  // Those choices commit different texts and must both remain selectable.
  std::string span_key;
  auto get_candidate_dedup_key =
      [&span_key](const converter::Candidate& c) -> absl::string_view {
    const auto span = c.effective_converted_segment_count();
    if (span == 1) return c.value;
    span_key = absl::StrCat(c.value, absl::string_view("\0", 1), span);
    return span_key;
  };

  for (size_t i = candidate_list_.next_available_id();
       i < segment.candidates_size(); ++i) {
    const converter::Candidate& c = segment.candidate(i);
    candidate_list_.AddCandidate(i, get_candidate_dedup_key(c));
    // if candidate has spelling correction attribute,
    // always display the candidate to let user know the
    // miss spelled candidate.
    if (i < 10 && (segment.candidate(i).attributes &
                   converter::Attribute::SPELLING_CORRECTION)) {
      candidate_list_visible_ = true;
    }
  }

  const bool focused =
      (request_type_ != ConversionRequest::SUGGESTION &&
       request_type_ != ConversionRequest::PARTIAL_SUGGESTION &&
       request_type_ != ConversionRequest::PARTIAL_PREDICTION);
  candidate_list_.set_focused(focused);

  if (segment.meta_candidates_size() == 0) {
    // For suggestion mode, it is natural that T13N is not initialized.
    if (CheckState(SUGGESTION)) {
      return;
    }
    // For other modes, records |segment| just in case.
    MOZC_VLOG(1) << "T13N is not initialized: " << segment.key();
    return;
  }

  if (!add_meta_candidates) {
    return;
  }

  // Set transliteration candidates
  CandidateList* transliterations;
  if (use_cascading_window_) {
    transliterations = candidate_list_.AddSubCandidateList();
    transliterations->set_rotate(false);
    transliterations->set_focused(true);

    constexpr char kT13nLabel[] = "そのほかの文字種";
    transliterations->set_name(kT13nLabel);
  } else {
    transliterations = &candidate_list_;
  }

  // Add transliterations.
  for (size_t i = 0; i < transliteration::NUM_T13N_TYPES; ++i) {
    const transliteration::TransliterationType type =
        transliteration::TransliterationTypeArray[i];
    transliterations->AddCandidateWithAttributes(
        GetT13nId(type), get_candidate_dedup_key(segment.meta_candidate(i)),
        GetT13nAttributes(type));
  }
}

void EngineConverter::UpdateCandidateList() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  candidate_list_.Clear();
  AppendCandidateList();
}

int EngineConverter::GetCandidateIndexForConverter(
    const size_t segment_index) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  // If segment_index does not point to the focused segment, the value
  // should be always zero.
  if (segment_index != segment_index_) {
    return 0;
  }
  return candidate_list_.focused_id();
}

std::string EngineConverter::GetSelectedCandidateValue(
    const size_t segment_index) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  const int id = GetCandidateIndexForConverter(segment_index);
  const converter::Candidate& candidate =
      segments_.conversion_segment(segment_index).candidate(id);
  if (candidate.attributes & converter::Attribute::COMMAND_CANDIDATE) {
    // Return an empty string, however this path should not be reached.
    return "";
  }
  return candidate.value;
}

const converter::Candidate& EngineConverter::GetSelectedCandidate(
    const size_t segment_index) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  const int id = GetCandidateIndexForConverter(segment_index);
  return segments_.conversion_segment(segment_index).candidate(id);
}

size_t EngineConverter::GetSegmentSpan(const size_t segment_index) const {
  const converter::Candidate& candidate = GetSelectedCandidate(segment_index);
  const size_t count = candidate.effective_converted_segment_count();
  if (segment_index < segment_index_ &&
      segment_index + count > segment_index_) {
    return segment_index_ - segment_index;
  }
  return count;
}

bool EngineConverter::IsFullSentenceCandidateSelected() const {
  if (segment_index_ != 0) {
    return false;
  }
  return GetSelectedCandidate(0).effective_converted_segment_count() >=
         segments_.conversion_segments_size();
}

void EngineConverter::FillConversion(commands::Preedit* preedit) const {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  output::FillConversion(segments_, segment_index_,
                         candidate_list_.focused_id(), preedit);
}

void EngineConverter::FillResult(commands::Result* result) const {
  *result = result_;
}

void EngineConverter::FillCandidateWindow(
    commands::CandidateWindow* candidate_window) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  if (!candidate_list_visible_) {
    return;
  }

  // The position to display the candidate window.
  size_t position = 0;
  std::string conversion;
  for (size_t i = 0; i < segment_index_; i += GetSegmentSpan(i)) {
    position += Util::CharsLen(GetSelectedCandidate(i).value);
  }

  // Temporarily added to see if this condition is really satisfied in the
  // real world or not.
#ifdef CHANNEL_DEV
  CHECK_LT(0, segments_.conversion_segments_size());
#endif  // CHANNEL_DEV
  if (segment_index_ >= segments_.conversion_segments_size()) {
    LOG(WARNING) << "Invalid segment_index_: " << segment_index_
                 << ", segments_size: " << segments_.conversion_segments_size();
    return;
  }

  const Segment& segment = segments_.conversion_segment(segment_index_);
  output::FillCandidateWindow(segment, candidate_list_, position,
                              candidate_window);

  // Shortcut keys
  // Mozlumi (Build 92): not shown while the number keys are typed as they are
  // (candidate_shortcut_only_after_move, see CandidateMoveToShortcut()).
  if (CheckState(PREDICTION | CONVERSION) &&
      !IsCandidateShortcutWaitingForMove()) {
    output::FillShortcuts(GetCandidateShortcuts(selection_shortcut_),
                          candidate_window);
  }

  // Store category
  switch (request_type_) {
    case ConversionRequest::CONVERSION:
      candidate_window->set_category(commands::CONVERSION);
      break;
    case ConversionRequest::PREDICTION:
      candidate_window->set_category(commands::PREDICTION);
      break;
    case ConversionRequest::SUGGESTION:
      candidate_window->set_category(commands::SUGGESTION);
      break;
    case ConversionRequest::PARTIAL_PREDICTION:
      // Not PREDICTION because we do not want to get focused candidate.
      candidate_window->set_category(commands::SUGGESTION);
      break;
    case ConversionRequest::PARTIAL_SUGGESTION:
      candidate_window->set_category(commands::SUGGESTION);
      break;
    default:
      LOG(WARNING) << "Unknown request type: " << request_type_;
      candidate_window->set_category(commands::CONVERSION);
      break;
  }

  if (candidate_window->has_usages()) {
    candidate_window->mutable_usages()->set_category(commands::USAGE);
  }
  if (candidate_window->has_sub_candidate_window()) {
    // TODO(komatsu): Subcandidate is not always for transliterations.
    // The category of the sub candidate window should be checked.
    candidate_window->mutable_sub_candidate_window()->set_category(
        commands::TRANSLITERATION);
  }

  // Store display type
  candidate_window->set_display_type(commands::MAIN);
  if (candidate_window->has_usages()) {
    candidate_window->mutable_usages()->set_display_type(commands::CASCADE);
  }
  if (candidate_window->has_sub_candidate_window()) {
    // TODO(komatsu): Sub candidate window is not always for transliterations.
    // The category of the sub candidate window should be checked.
    candidate_window->mutable_sub_candidate_window()->set_display_type(
        commands::CASCADE);
  }

  // Store footer.
  output::FillFooter(candidate_window->category(), candidate_window);
}

void EngineConverter::FillAllCandidateWords(
    commands::CandidateList* candidates) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  commands::Category category;
  switch (request_type_) {
    case ConversionRequest::CONVERSION:
      category = commands::CONVERSION;
      break;
    case ConversionRequest::PREDICTION:
      category = commands::PREDICTION;
      break;
    case ConversionRequest::SUGGESTION:
      category = commands::SUGGESTION;
      break;
    case ConversionRequest::PARTIAL_PREDICTION:
      // Not PREDICTION because we do not want to get focused candidate.
      category = commands::SUGGESTION;
      break;
    case ConversionRequest::PARTIAL_SUGGESTION:
      category = commands::SUGGESTION;
      break;
    default:
      LOG(WARNING) << "Unknown request type: " << request_type_;
      category = commands::CONVERSION;
      break;
  }

  if (segment_index_ >= segments_.conversion_segments_size()) {
    LOG(WARNING) << "Invalid segment_index_: " << segment_index_
                 << ", segments_size: " << segments_.conversion_segments_size();
    return;
  }
  const Segment& segment = segments_.conversion_segment(segment_index_);
  output::FillAllCandidateWords(segment, candidate_list_, category, candidates);
}

void EngineConverter::FillIncognitoCandidateWords(
    commands::CandidateList* candidates) const {
  // |incognito_segments_| can be empty when the incognito prediction failed
  // to produce suggestions (e.g. no user history in incognito mode).  The
  // caller (FillOutput) checks the size before materializing the output field,
  // so this precondition is guaranteed to hold here.
  DCHECK_LT(segment_index_, incognito_segments_.conversion_segments_size());
  const Segment& segment =
      incognito_segments_.conversion_segment(segment_index_);
  for (size_t i = 0; i < segment.candidates_size(); ++i) {
    commands::CandidateWord* candidate_word_proto =
        candidates->add_candidates();
    const converter::Candidate cand = segment.candidate(i);

    candidate_word_proto->set_id(i);
    candidate_word_proto->set_index(i);
    candidate_word_proto->set_key(cand.key);
    candidate_word_proto->set_value(cand.value);
  }
}

void EngineConverter::SetRequest(
    std::shared_ptr<const commands::Request> request) {
  DCHECK(request);
  request_ = std::move(request);
  candidate_list_.set_page_size(request_->candidate_page_size());
}

void EngineConverter::SetConfig(std::shared_ptr<const config::Config> config) {
  DCHECK(config);
  if (config_ && config_->enabled_dictionary_packs() !=
                     config->enabled_dictionary_packs()) {
    previous_suggestions_.clear();
  }
  config_ = std::move(config);
  updated_command_ = converter::Candidate::DEFAULT_COMMAND;
  selection_shortcut_ = config_->selection_shortcut();
  use_cascading_window_ = config_->use_cascading_window();
}

void EngineConverter::OnStartComposition(const commands::Context& context) {
  bool revision_changed = false;
  if (context.has_revision()) {
    revision_changed = (context.revision() != client_revision_);
    client_revision_ = context.revision();
  }

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
  if (context.has_preceding_text()) {
    MozcLeftContextDebugOutput(absl::StrCat(
        "[mozc-left-context] engine preceding_text=[",
        context.preceding_text(), "]"));
  } else {
    MozcLeftContextDebugOutput(
        "[mozc-left-context] engine context has no preceding_text");
  }
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

  if (!context.has_preceding_text()) {
    // In this case, reset history segments when the revision is mismatched.
    if (revision_changed) {
      converter_->ResetConversion(&segments_);
    }
    return;
  }

  absl::string_view preceding_text = context.preceding_text();
  // If preceding text is empty, it is OK to reset the history segments by
  // calling ResetConversion.
  if (preceding_text.empty()) {
    converter_->ResetConversion(&segments_);

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
    MozcLeftContextDebugOutput(
        "[mozc-left-context] engine preceding_text is empty; reset history");
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

    return;
  }

  // Hereafter, we keep the existing history segments as long as it is
  // consistent with the preceding text even when revision_changed is true.
  std::string history_text;
  for (const Segment& segment : segments_) {
    if (segment.segment_type() != Segment::HISTORY) {
      break;
    }
    if (segment.candidates_size() == 0) {
      break;
    }
    history_text.append(segment.candidate(0).value);
  }

  if (!history_text.empty()) {
    // Compare |preceding_text| with |history_text| to check if the history
    // segments are still valid or not.
    DCHECK(!preceding_text.empty());
    DCHECK(!history_text.empty());
    if (preceding_text.size() > history_text.size()) {
      if (preceding_text.ends_with(history_text)) {
        // History segments seem to be consistent with preceding text.
#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
        MozcLeftContextDebugOutput(absl::StrCat(
            "[mozc-left-context] engine keep existing history=[",
            history_text, "]"));
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
        return;
      }
    } else {
      if (history_text.ends_with(preceding_text)) {
        // History segments seem to be consistent with preceding text.
#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
        MozcLeftContextDebugOutput(absl::StrCat(
            "[mozc-left-context] engine keep existing history=[",
            history_text, "]"));
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
        return;
      }
    }
  }

  // Here we reconstruct history segments from |preceding_text| regardless
  // of revision mismatch. If it fails the history segments is cleared anyway.
  if (!converter_->ReconstructHistory(&segments_, preceding_text)) {
    LOG(WARNING) << "ReconstructHistory failed.";
    DLOG(WARNING) << "preceding_text: " << preceding_text
                  << ", segments: " << segments_.DebugString();

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
    MozcLeftContextDebugOutput(absl::StrCat(
        "[mozc-left-context] engine reconstruct failed preceding_text=[",
        preceding_text, "]"));
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

    return;
  }

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
  std::string reconstructed_history;
  for (const Segment& segment : segments_) {
    if (segment.segment_type() != Segment::HISTORY) {
      break;
    }
    if (segment.candidates_size() == 0) {
      break;
    }
    reconstructed_history.append(segment.candidate(0).value);
  }
  MozcLeftContextDebugOutput(absl::StrCat(
      "[mozc-left-context] engine reconstructed history=[",
      reconstructed_history, "]"));
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
}

void EngineConverter::UpdateSelectedCandidateIndex() {
  int index;
  const Candidate& focused_candidate = candidate_list_.focused_candidate();
  if (focused_candidate.HasSubcandidateList()) {
    const int t13n_index =
        focused_candidate.subcandidate_list().focused_index();
    index = -1 - t13n_index;
  } else {
    // TODO(hsumita): Use id instead of focused index.
    index = candidate_list_.focused_index();
  }
  selected_candidate_indices_[segment_index_] = index;
}

void EngineConverter::InitializeSelectedCandidateIndices() {
  selected_candidate_indices_.clear();
  selected_candidate_indices_.resize(segments_.conversion_segments_size());
}

void EngineConverter::UpdateCandidateStats(absl::string_view base_name,
                                           int32_t index) {
  std::string name;
  if (index < 0) {
    name = "TransliterationCandidates";
    index = -1 - index;
  } else {
    absl::StrAppend(&name, base_name, "Candidates");
  }

  if (index <= 9) {
    absl::StrAppend(&name, index);
  } else {
    name += "GE10";
  }
}

void EngineConverter::CommitSegmentsSize(
    EngineConverterInterface::State commit_state,
    const commands::Context& context) {
  size_t commit_segment_size = 0;
  switch (commit_state) {
    case COMPOSITION:
      commit_segment_size = 0;
      break;
    case SUGGESTION:
    case PREDICTION:
      commit_segment_size = 1;
      break;
    case CONVERSION:
      commit_segment_size = segments_.conversion_segments_size();
      break;
    default:
      LOG(DFATAL) << "Unexpected state: " << commit_state;
  }
  CommitSegmentsSize(commit_segment_size);
}

void EngineConverter::CommitSegmentsSize(size_t commit_segments_size) {
  CHECK_LE(commit_segments_size, selected_candidate_indices_.size());
  const auto it = selected_candidate_indices_.begin();
  selected_candidate_indices_.erase(it, it + commit_segments_size);
}

// Sets request type and update the engine_converter's state
void EngineConverter::SetRequestType(
    ConversionRequest::RequestType request_type,
    ConversionRequest::Options& options) {
  request_type_ = request_type;
  options.request_type = request_type;
}

}  // namespace engine
}  // namespace mozc
