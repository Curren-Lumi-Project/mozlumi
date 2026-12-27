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

// Session class of Mozc server.

#ifndef MOZC_SESSION_SESSION_H_
#define MOZC_SESSION_SESSION_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "composer/composer.h"
#include "composer/table.h"
#include "engine/engine_converter_interface.h"
#include "engine/engine_interface.h"
#include "prediction/typo_learning_undo.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/ime_context.h"
#include "session/keymap.h"
#include "session/zenz_adoption_policy.h"
#include "session/zenz_client_context.h"
#include "session/zenz_context_assembler.h"
#include "session/zenz_context_sanitizer.h"
#include "session/zenz_feedback_store.h"
#include "session/zenz_live_corrector.h"
#include "session/zenz_output_validator.h"
#include "session/zenz_recent_commit_context.h"
#include "session/zenz_repeat_check.h"
#include "session/zenz_segment_projection.h"
#include "transliteration/transliteration.h"

namespace mozc {
namespace session {

struct ZenzProjectedLearningSegment {
  std::string key;
  std::string value;
  bool is_reranked = false;

  // Sequence-level signal consumed by LearnExternalConversionSegments.
  bool boundary_resized = false;

  // True only for an aggregate projection whose internal live-Mozc boundary
  // was intentionally left unresolved. SetPendingZenzFeedbackAccepted tries
  // Mozc-native resegmentation for this unit without affecting neighboring
  // safe units.
  bool needs_native_resolution = false;

  // Original live-Mozc segment keys inside an unresolved aggregate. Used only
  // to decide whether a successfully resolved native sequence really changed
  // a boundary; never used to guess a boundary.
  std::vector<std::string> baseline_keys;
};

// Mozlumi (1.3.6 Build 81): records "commit, Backspace, type again" in test
// builds only (session/typo_capture_log.h). Declared here so that Session is
// the same with and without --define=mozlumi_typo_capture=1.
class TypoCaptureSession;

class Session {
 public:
  explicit Session(const EngineInterface& engine);
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  bool SendKey(mozc::commands::Command* command);

  // Check if the input key event will be consumed by the session.
  bool TestSendKey(mozc::commands::Command* command);

  // Perform the SEND_COMMAND command defined commands.proto.
  bool SendCommand(mozc::commands::Command* command);

  // Turn on IME. Do nothing (but the keyevent is consumed) when IME is already
  // turned on.
  bool IMEOn(mozc::commands::Command* command);

  // Turn off IME. Do nothing (but the keyevent is consumed) when IME is already
  // turned off.
  bool IMEOff(mozc::commands::Command* command);

  // Unlike IMEOn/IMEOff, these commands 1) can update composition mode, and
  // 2) are functional even when IME is already turned on/off.
  // TODO(team): Merge these into IMEOn/Off once b/10250883 is fixed.
  bool MakeSureIMEOn(mozc::commands::Command* command);
  bool MakeSureIMEOff(mozc::commands::Command* command);

  bool EchoBack(mozc::commands::Command* command);
  bool EchoBackAndClearUndoContext(mozc::commands::Command* command);
  bool DoNothing(mozc::commands::Command* command);

  // Tries deleting the specified candidate from the user prediction history.
  // The candidate is determined by command.input.command.id, or the current
  // focused candidate if that ....command.id is not specified. If
  // that candidate, as a key value pair, doesn't exist in the user history,
  // nothing happens. Regardless of the result of internal history deletion,
  // invoking this method has the same effect as ConvertCancel() from the
  // viewpoint of session, meaning that the session state gets back to
  // composition.
  bool DeleteCandidateFromHistory(mozc::commands::Command* command);

  // Handles the keymap-level DeleteSelectedCandidate action.
  bool DeleteSelectedCandidate(mozc::commands::Command* command);

  // Resets the composer and clear conversion segments.
  // History segments will not be cleared.
  // Therefore if a user commits "風"(かぜ) and Revert method is called,
  // preedit "ひいた"  will be converted into "邪引いた".
  bool Revert(mozc::commands::Command* command);
  // Reset the composer and clear all the segments (including history segments).
  // Therefore preedit "ひいた"  will *not* be converted into "邪引いた"
  // on the situation described above.
  bool ResetContext(mozc::commands::Command* command);

  // Returns the current status such as a composition string, input mode, etc.
  bool GetStatus(mozc::commands::Command* command);

  // Fills Output::Callback with the CONVERT_REVERSE SessionCommand to
  // ask the client to send back the SessionCommand to the server.
  // This function is called when the key event representing the
  // ConvertReverse keybinding is called.
  bool RequestConvertReverse(mozc::commands::Command* command);

  // Generates the normal InsertSpace fallback output and attaches a callback
  // asking the TSF client to reconvert selected application text, if any.
  bool RequestReconvertSelectionOrInsertSpace(
      mozc::commands::Command* command);

  // Begins reverse conversion for the given session.  This function
  // is called when the CONVERT_REVERSE SessionCommand is called.
  bool ConvertReverse(mozc::commands::Command* command);

  // Fills Output::Callback with the Undo SessionCommand to ask the
  // client to send back the SessionCommand to the server.
  // This function is called when the key event representing the
  // Undo keybinding is called.
  bool RequestUndo(mozc::commands::Command* command);

  // Undos the commitment.  This function is called when the
  // UNDO SessionCommand is called.
  bool Undo(mozc::commands::Command* command);

  bool InsertSpace(mozc::commands::Command* command);
  bool InsertSpaceToggled(mozc::commands::Command* command);
  bool InsertSpaceHalfWidth(mozc::commands::Command* command,
                            bool allow_pass_through = true);
  bool InsertSpaceFullWidth(mozc::commands::Command* command);
  bool InsertCharacter(mozc::commands::Command* command);
  void RefreshClientContextAfterCommitForNextInput(
      const mozc::commands::Command& command);
  bool UpdateComposition(mozc::commands::Command* command);
  bool UpdateCompositionInternal(mozc::commands::Command* command);
  bool Delete(mozc::commands::Command* command);
  bool Backspace(mozc::commands::Command* command);
  bool EditCancel(mozc::commands::Command* command);
  bool EditCancelAndIMEOff(mozc::commands::Command* command);

  bool MoveCursorRight(mozc::commands::Command* command);
  bool MoveCursorLeft(mozc::commands::Command* command);
  bool MoveCursorToEnd(mozc::commands::Command* command);
  bool MoveCursorToBeginning(mozc::commands::Command* command);
  bool MoveCursorTo(mozc::commands::Command* command);
  bool Convert(mozc::commands::Command* command);
  // Starts conversion not using user history.  This is used for debugging.
  bool ConvertWithoutHistory(mozc::commands::Command* command);
  bool ConvertNext(mozc::commands::Command* command);
  bool ConvertPrev(mozc::commands::Command* command);
  // Shows the next page of candidates.
  bool ConvertNextPage(mozc::commands::Command* command);
  // Shows the previous page of candidates.
  bool ConvertPrevPage(mozc::commands::Command* command);
  bool ConvertCancel(mozc::commands::Command* command);
  bool PredictAndConvert(mozc::commands::Command* command);
  // Note: Commit() also triggers zero query suggestion.
  // TODO(team): Rename this method to CommitWithZeroQuerySuggest.
  bool Commit(mozc::commands::Command* command);
  bool CommitNotTriggeringZeroQuerySuggest(commands::Command* command);
  bool CommitFirstSuggestion(mozc::commands::Command* command);
  // Select a candidate located by input.command.id and commit.
  bool CommitCandidate(mozc::commands::Command* command);

  // Commits only the first segment.
  bool CommitSegment(mozc::commands::Command* command);
  // Commits some characters at the head of the preedit.
  bool CommitHead(size_t count, mozc::commands::Command* command);
  // Commits preedit if in password mode.
  bool CommitIfPassword(mozc::commands::Command* command);

  bool SegmentFocusRight(mozc::commands::Command* command);
  bool SegmentFocusLeft(mozc::commands::Command* command);
  bool SegmentFocusLast(mozc::commands::Command* command);
  bool SegmentFocusLeftEdge(mozc::commands::Command* command);
  bool SegmentWidthExpand(mozc::commands::Command* command);
  bool SegmentWidthShrink(mozc::commands::Command* command);

  // Selects the transliteration candidate.  If the current state is
  // composition, candidates will be generated with only translitaration
  // candidates.
  bool ConvertToHiragana(mozc::commands::Command* command);
  bool ConvertToFullKatakana(mozc::commands::Command* command);
  bool ConvertToHalfKatakana(mozc::commands::Command* command);
  bool ConvertToFullASCII(mozc::commands::Command* command);
  bool ConvertToHalfASCII(mozc::commands::Command* command);
  bool ConvertToHalfWidth(mozc::commands::Command* command);
  // Switch the composition to Hiragana, full-width Katakana or
  // half-width Katakana by rotation.
  bool SwitchKanaType(mozc::commands::Command* command);

  // Select the transliteration candidate if the current status is
  // conversion.  This is same with the above ConvertTo functions.  If
  // the current state is composition, the display mode is changed to the
  // transliteration and the composition state still remains.
  bool DisplayAsHiragana(mozc::commands::Command* command);
  bool DisplayAsFullKatakana(mozc::commands::Command* command);
  bool DisplayAsHalfKatakana(mozc::commands::Command* command);
  bool TranslateFullASCII(mozc::commands::Command* command);
  bool TranslateHalfASCII(mozc::commands::Command* command);
  bool TranslateHalfWidth(mozc::commands::Command* command);
  bool ToggleAlphanumericMode(mozc::commands::Command* command);

  // Switch the composition mode.
  bool CompositionModeHiragana(mozc::commands::Command* command);
  bool CompositionModeFullKatakana(mozc::commands::Command* command);
  bool CompositionModeHalfKatakana(mozc::commands::Command* command);
  bool CompositionModeFullASCII(mozc::commands::Command* command);
  bool CompositionModeHalfASCII(mozc::commands::Command* command);
  bool CompositionModeSwitchKanaType(mozc::commands::Command* command);

  // Specify the input field type.
  bool SwitchInputFieldType(mozc::commands::Command* command);

  // Let client launch config dialog
  bool LaunchConfigDialog(mozc::commands::Command* command);

  // Let client launch dictionary tool
  bool LaunchDictionaryTool(mozc::commands::Command* command);

  // Let client launch word register dialog
  bool LaunchWordRegisterDialog(mozc::commands::Command* command);

  // Undo if pre-composition is empty. Rewind KANA cycle otherwise.
  bool UndoOrRewind(mozc::commands::Command* command);

  // Stops key toggling in the composer.
  bool StopKeyToggling(mozc::commands::Command* command);

  // Special IME action key on mobile, such as Search, Send, Go, and Next
  // keys.
  bool ImeAction(mozc::commands::Command* command);

  bool ReportBug(mozc::commands::Command* command);

  void SetConfig(std::shared_ptr<const mozc::config::Config> config);

  void SetKeyMapManager(
      std::shared_ptr<const mozc::keymap::KeyMapManager> key_map_manager);

  void SetRequest(std::shared_ptr<const mozc::commands::Request> request);

  void SetConfig(mozc::config::Config config) {
    SetConfig(std::make_shared<const config::Config>(std::move(config)));
  }

  void SetRequest(mozc::commands::Request request) {
    SetRequest(
        std::make_shared<const mozc::commands::Request>(std::move(request)));
  }

  void SetTable(std::shared_ptr<const mozc::composer::Table> table);

  // Set client capability for this session.  Used by unittest.
  void set_client_capability(mozc::commands::Capability capability);

  // Set application information for this session.
  void set_application_info(mozc::commands::ApplicationInfo application_info);

  // Get application information
  const mozc::commands::ApplicationInfo& application_info() const;

  // Return the time when this instance was created.
  absl::Time create_session_time() const;

  // return 0 (default value) if no command is executed in this session.
  absl::Time last_command_time() const;

  // TODO(komatsu): delete this function.
  // For unittest only
  mozc::composer::Composer* get_internal_composer_only_for_unittest();

  const ImeContext& context() const;

 private:
  friend class SessionTestPeer;

  struct PassiveSuggestionSnapshot {
    commands::CandidateWindow candidate_window;
    std::unique_ptr<ImeContext> context;
  };

  // One continuation per IME session. Invalidated on every physical key.
  // Never retain a pointer to a stack-allocated commands::Command.
  keymap::CommandSequence pending_command_sequence_;
  uint32_t command_sequence_generation_ = 0;
  bool command_sequence_waits_for_reconversion_ = false;
  std::string pending_command_sequence_key_;

  std::unique_ptr<ImeContext> context_;

  // True only while ordinary composition is displaying a passive suggestion
  // that was intentionally held across unresolved trailing Roman input.
  bool composition_holds_passive_suggestion_ = false;

  // True while the current CONVERSION state was started by live conversion.
  // In this mode, ordinary character input should keep editing the underlying
  // composition instead of committing the conversion.
  bool live_conversion_active_ = false;

  // Provenance of the active live conversion. A forced Zenz request sets
  // live_conversion_active_ even for ordinary conversion with live mode OFF
  // or ON.  That temporary state must not acquire LiveConversion bindings or
  // live-edit continuation unless conversion actually started from streaming
  // composition (including a pending live-conversion request).
  bool live_conversion_from_composition_ = false;

  // An explicit Zenz conversion is accepted when the next ordinary text key
  // starts a new composition. Automatic Zenz corrections keep live editing.
  // Keep this intent independent of pending asynchronous Zenz state: a failed
  // or delayed response still leaves an explicitly requested Mozc conversion.
  bool manual_zenz_commit_on_next_input_ = false;

  // True while a live conversion request has been scheduled but not applied yet.
  bool live_conversion_pending_ = false;

  // Monotonically increasing generation used to ignore stale delayed callbacks.
  uint32_t live_conversion_generation_ = 0;
  uint32_t pending_live_conversion_generation_ = 0;

  // Reading at the time when the current delayed live conversion was scheduled.
  std::string pending_live_conversion_key_;

  // Original SEND_KEY input that scheduled the current delayed live conversion.
  // Delayed APPLY_LIVE_CONVERSION callbacks are SEND_COMMAND inputs, so this is
  // reused to keep passive suggestion generation consistent after the delay.
  commands::Input pending_live_conversion_input_;

  // Passive suggestion window generated for the current delayed live conversion.
  // It is reused if the delayed callback cannot regenerate suggestions, which
  // prevents the visible suggestion window from disappearing at materialization.
  commands::CandidateWindow pending_live_conversion_suggestion_candidate_window_;

  // Exact cloned context that owns candidate IDs in the pending window above.
  // Pending and active live-conversion suggestions are separate semantic
  // snapshots and must never share ownership implicitly.
  std::unique_ptr<ImeContext> pending_live_conversion_suggestion_context_;

  // True when the delayed live-conversion request was scheduled from a
  // physical lower-case Roman key whose unresolved suffix must keep the
  // previously visible passive suggestion instead of refreshing prediction.
  // Keep this explicit: Composer state alone cannot distinguish Roman keyboard
  // input from key_string/mobile input that may use pending_ internally.
  bool pending_live_conversion_holds_passive_suggestion_ = false;

  // Passive suggestion window currently associated with live conversion output.
  // Some delayed callbacks re-render live conversion without regenerating
  // suggestions; this cache keeps the passive suggestion window stable there.
  commands::CandidateWindow live_conversion_suggestion_candidate_window_;

  // Exact cloned context that produced the passive suggestion window above.
  // Candidate IDs in that window belong to this converter state, not to the
  // real live-conversion converter which intentionally remains in CONVERSION.
  std::unique_ptr<ImeContext> live_conversion_suggestion_context_;

  // True only when the active live-conversion passive suggestion is an exact
  // held snapshot from before the current unresolved Roman suffix.
  bool live_conversion_holds_passive_suggestion_ = false;

  // The reading used for the latest successful live conversion.
  std::string live_conversion_key_;

  // The raw preedit string at the time of the latest successful live
  // conversion. This is used to compute the pending raw suffix.
  std::string live_conversion_preedit_;

  // The visible converted preedit generated by the latest live conversion.
  // This is used as the stable converted prefix while a delayed live
  // conversion is pending.
  std::string live_conversion_value_;

  // The full preedit generated by the latest successful live conversion.
  // Pending live conversion reuses its segment structure and annotations
  // to avoid display-attribute flicker.
  commands::Preedit live_conversion_preedit_output_;

  // A presentation-only basis used while ordinary character input continues
  // from a visible Zenz/deferred result.  The live_conversion_* fields remain
  // the Mozc baseline for Zenz validation/fallback; this state exists only so
  // pending preedit output and pending direct commit extend what the user
  // actually saw rather than leaking the hidden Mozc surface.
  struct StablePresentationSpan {
    std::string key;
    std::string raw_preedit;
    std::string value;
    commands::Preedit::Segment preedit_segment;
  };

  struct PendingLiveConversionPresentation {
    std::string key;
    std::string raw_preedit;
    std::string value;
    commands::Preedit preedit_output;

    // Leading reading/value spans whose correspondence was already proven by
    // the Mozc result that existed when this presentation was visible.  These
    // spans may survive a later converter re-segmentation as long as their
    // reading still matches the current composition at the same position.
    std::vector<StablePresentationSpan> stable_spans;
  };
  std::optional<PendingLiveConversionPresentation>
      pending_live_conversion_presentation_;

  // User-dictionary surfaces selected by the latest normal live conversion.
  // Zenz live correction may improve the surrounding sentence, but these
  // surfaces must be preserved or safely repaired before adoption.
  std::vector<ProtectedConversionSpan> live_conversion_protected_spans_;

  // Presentation snapshot used when normal live conversion is computed as the
  // first stage for Zenz, but its result is intentionally kept hidden until
  // Zenz finishes. The previous visible basis is captured before Convert(), and
  // any previously proven reading/value spans are kept independent of the next
  // Mozc segmentation. The converter and live_conversion_* fields continue to
  // represent the newly computed Mozc result.
  struct DeferredZenzLivePresentation {
    std::string visible_key;
    std::string visible_value;
    std::string visible_raw_preedit;
    commands::Preedit visible_preedit;

    // Stable live-conversion state from before the hidden Mozc conversion.
    // Restore this state when the user edits the still-visible preedit so the
    // hidden Mozc result never leaks into the next pending display.
    std::string previous_live_key;
    std::string previous_live_preedit;
    std::string previous_live_value;
    commands::Preedit previous_live_preedit_output;
    commands::CandidateWindow previous_live_suggestion_candidate_window;

    // Exact cloned context that produced the previous passive suggestion
    // window. Candidate IDs are meaningful only together with this converter
    // state, so deferred presentation must preserve both as one snapshot.
    std::unique_ptr<ImeContext> previous_live_suggestion_context;

    // Stable presentation basis from before any transient unresolved-romaji
    // suffix.  Keep this basis across hidden Mozc/Zenz rounds so a sequence
    // such as "s" -> "su" can rewrite the suffix to "す" without exposing
    // the hidden Mozc surface.
    std::optional<PendingLiveConversionPresentation>
        continued_input_presentation;
  };

  std::optional<DeferredZenzLivePresentation>
      deferred_zenz_live_presentation_;

  // Set only after an explicit conversion Cancel command, such as Esc or Ctrl+Z
  // in the default keymap.  If the user commits the unchanged hiragana preedit
  // immediately after that cancel, the raw preedit should be learned like an
  // explicitly selected non-default candidate, matching F6 -> Enter behavior.
  bool pending_reranked_preedit_commit_after_convert_cancel_ = false;
  std::string pending_reranked_preedit_commit_key_;
  std::string pending_reranked_preedit_commit_value_;
  std::vector<std::string> pending_reranked_preedit_commit_segment_keys_;

  struct PendingZenzLiveCorrection {
    uint32_t generation = 0;
    std::string key;
    std::string left_context;
    std::string right_context;
    std::string context_class;
    std::string mozc_value;
    std::string symbol_style_source;
    std::string prompt;
    // Input actually sent to the model; original key remains unchanged.
    std::string prompt_reading;
    bool proper_name_proxy_active = false;
    std::vector<ProtectedConversionSpan> protected_spans;
    std::vector<ZenzBaselineSegment> baseline_segments;
    absl::Time issued_at;
    bool pending = false;
    bool submitted = false;
    // Snapshot manual invocation policy for asynchronous responses.
    bool forced = false;
    bool bypass_automatic_feedback = false;
    uint32_t poll_count = 0;
  };

  uint32_t zenz_live_generation_ = 0;
  PendingZenzLiveCorrection pending_zenz_live_;

  // Mozlumi: an AI conversion requested after an ordinary conversion. The
  // result is added to the candidates instead of replacing the conversion.
  struct PendingAiCandidates {
    bool pending = false;
    uint32_t generation = 0;
    std::string key;
    std::string mozc_value;
    std::string left_context;
    std::vector<ZenzBaselineSegment> baseline_segments;
    absl::Time issued_at;
    uint32_t poll_count = 0;
  };
  PendingAiCandidates pending_ai_candidates_;

  struct PendingTypoZenz {
    bool pending = false;
    uint32_t generation = 0;
    std::string key;
    std::string left_context;
    std::vector<engine::SentenceTypoFixForZenz> fixes;
    std::optional<engine::AiReadingPromotion> reading_fix;
    std::vector<engine::AiReadingPromotion> kana_fixes;
    // The extra comparison runs only after the ordinary scores have been
    // applied. It shares the callback, cancellation and Enter deadline.
    std::string original;
    std::string prefix;
    std::vector<engine::AiReadingPromotion> ai_offers;
    bool has_forced_scores() const {
      return reading_fix.has_value() || !kana_fixes.empty();
    }
    absl::Time issued_at;
    uint32_t poll_count = 0;
  };
  PendingTypoZenz pending_typo_zenz_;
  // Mozlumi: compares the normal conversion and the AI conversion with Zenz
  // (Config.ai_candidate_auto_first). `prepared` is set by the AI candidates
  // and the request is submitted right after them.
  // Mozlumi (Build 98): an AI word whose reading spans several conversion
  // segments (an aggregate of the segment projection), e.g. "作り込んで" over
  // "付く｜離婚で". It cannot be a candidate of one segment; when the AI rank
  // puts the AI conversion first, the spanned segments are made one.
  struct AiAggregate {
    ZenzAggregateSpan span;
    std::string key;
    std::string mozc_value;
    std::string ai_value;
  };
  struct PendingAiRank {
    bool prepared = false;
    bool pending = false;
    uint32_t generation = 0;
    std::string key;
    std::string mozc_value;
    std::string ai_value;
    std::vector<engine::ExternalSegmentCandidate> changed;
    // The whole conversion in order, and the changed segments judged again
    // because their new word is also elsewhere (zenz_repeat_check.h). The
    // results of their three jobs (normal, AI, Zenz's own answer) follow the
    // two whole conversions, in this order.
    std::vector<ZenzRankPart> parts;
    // Indices whose winner was supported only by context-independent history.
    // Their score comparisons follow the normal whole-sentence pair.
    std::vector<size_t> context_independent_changes;
    std::vector<ZenzRepeatCheck> repeat_checks;
    // Unchanged segments whose word is also before them (Build 60). Their two
    // jobs (the segment, Zenz's own answer) follow the repeat checks. When
    // nothing is changed, the two whole conversions are not sent.
    std::vector<ZenzSameWordCheck> same_checks;
    // Mozlumi (Build 98): the AI words over several segments. With them, the
    // two whole conversions are sent even when no single segment changed.
    std::vector<AiAggregate> aggregates;
    absl::Time issued_at;
    uint32_t poll_count = 0;
  };
  PendingAiRank pending_ai_rank_;
  // Mozlumi: true while FinishAiWorkBeforeCommit() applies the AI results;
  // only typo scoring that can affect the first candidate may start then.
  bool finishing_ai_before_commit_ = false;
  absl::Time ai_commit_deadline_ = absl::InfiniteFuture();
  // Mozlumi (1.3.7 Build 104): the number of physical keys (SendKey()), and
  // the conversion as shown before the AI conversion went first, when it went
  // first, the number of keys then, and the preedit right after it went first
  // (serialized). See RememberShownBeforeAiFirst().
  uint32_t key_event_count_ = 0;
  std::unique_ptr<ImeContext> shown_before_ai_first_;
  absl::Time shown_before_ai_first_time_;
  uint32_t shown_before_ai_first_key_count_ = 0;
  std::string shown_after_ai_first_;
  // Mozlumi: recently committed text, Zenz's left context for applications
  // that do not provide surrounding text. Memory only. Used when the client
  // did not tell the application (zenz_context_app_ is empty); otherwise the
  // text is kept by application in ZenzRecentCommitStore.
  ZenzRecentCommitContext recent_commit_context_;
  // Mozlumi: the application of this input (SET_ZENZ_CONTEXT_APP), e.g. the
  // macOS bundle identifier. Empty when the client does not tell it.
  std::string zenz_context_app_;
  // Mozlumi: the recent commits returned by the last GetZenzContextView(), so
  // that the returned view can point to them.
  mutable std::string recent_commit_snapshot_;
  // Mozlumi: romaji inputs converted before the next commit, to learn a typo
  // that the user fixes by typing again (prediction::TypoSelfFixStore).
  struct SelfFixConvertedInput {
    std::string raw;
    absl::Time converted_at;
    // Build 100: the readings of the typo fixes offered for the conversion,
    // to log whether the input typed again is one of them (no text logged).
    // Build 101: all the fixes offered while it was converted, also those
    // gone later (until Build 100 the list was replaced by the current one,
    // empty after the segments were resized).
    std::vector<std::string> offered_fix_keys;
    // Build 101: the badge showed a fix ("補正：...").
    bool badge_shown = false;
  };
  std::vector<SelfFixConvertedInput> self_fix_converted_raws_;
  // Mozlumi (1.3.6 Build 81): used only in test builds made with
  // --define=mozlumi_typo_capture=1. Always empty in release builds.
  std::shared_ptr<TypoCaptureSession> typo_capture_;
  // Mozlumi (1.3.6 Build 82): the typed romaji for which Enter last showed
  // stray romaji fixes. Enter on the same input again commits it as typed.
  std::string stray_fix_offered_raw_;
  // Mozlumi: shown on the conversion status badge for the current conversion.
  enum class AiCandidateBadge { kNone, kAvailable, kApplied };
  AiCandidateBadge ai_candidate_badge_ = AiCandidateBadge::kNone;
  // Mozlumi: the differing AI words shown on the badge (Output.ai_candidate_hint).
  std::string ai_candidate_hint_;

  struct PendingZenzFeedback {
    enum class Action {
      kNone,
      kAccepted,
      kCompareFinalCommit,
    };

    bool pending = false;
    Action action = Action::kNone;
    std::string key;
    std::string context_class;
    std::string value;
    std::string reason;

    // Set when a Zenz candidate is compared with a later real commit. Visible
    // overrides and auto-blocked shadow candidates share this final-observation
    // path so one user decision contributes at most one accepted/rejected event.
    bool has_final_committed_value = false;
    std::string final_committed_value;

    // Auto-block shadow observations are speculative prefixes until the same
    // full reading is actually committed. Require an exact committed key match
    // for those observations so continued typing is never miscounted as a reject.
    bool require_final_committed_key_match = false;
    std::string final_committed_key;

    // Snapshot of reverse-projected segment-local learning pairs derived from
    // the Mozc live-conversion segments that were visible when the Zenz result
    // was accepted.  These pairs are learned only through Mozc history; they
    // are never written to ZenzFeedbackStore.
    std::vector<std::pair<std::string, std::string>> reverse_learning_segments;

    // Full projected Mozc live-conversion segment sequence after applying the
    // accepted Zenz result.  This is learned as one external multi-segment
    // conversion commit so Mozc history can observe phrase-boundary context.
    std::vector<ZenzProjectedLearningSegment>
        reverse_projected_learning_segments;

    // Only a successfully flushed accepted record requires Undo compensation.
    // Do not compensate earlier accepted records if this append failed.
    std::shared_future<bool> acceptance_write;
    bool FeedbackAcceptanceWriteSucceeded() const {
      return acceptance_write.valid() && acceptance_write.get();
    }
    bool mozc_history_learning_requested = false;

    // Phase 2: generalized Mozc history may be applied at the same explicit
    // commit point as the Zenz acceptance. Each handle corresponds to one
    // reversible external FinishConversion operation and must be reverted in
    // reverse order if the commit is immediately undone.
    bool mozc_history_learning_applied = false;
    std::vector<uint64_t> mozc_history_revert_ids;
  };

  PendingZenzFeedback pending_zenz_feedback_;

  struct PendingDirectCommitLearning {
    bool pending = false;
    std::string key;
    std::string value;
    std::string reason;

    // Snapshot immediately after normal CommitInternal().
    // It preserves the converter's revert_id and committed Segments so that
    // delayed cancellation can revert the original rich Mozc learning even
    // after the current converter is reset by CommitStringDirectly().
    std::unique_ptr<ImeContext> revert_context;
  };

  PendingDirectCommitLearning pending_direct_commit_learning_;

  uint32_t zenz_live_visible_generation_ = 0;
  std::string zenz_live_key_;
  std::string zenz_live_display_key_;
  std::string zenz_live_value_;
  std::string zenz_live_mozc_value_;
  std::string zenz_live_context_class_;
  std::string zenz_live_left_context_;
  commands::Preedit zenz_live_preedit_output_;

  // Reading/value spans that were proven by an earlier Mozc presentation and
  // are still valid for the currently visible Zenz result.  Unlike the latest
  // Mozc segmentation, these spans are intentionally persistent: a later
  // conversion may merge or split segments without invalidating an unchanged
  // leading reading/value correspondence.
  std::vector<StablePresentationSpan> zenz_live_stable_spans_;

  ZenzContextAssembler zenz_context_assembler_;
  ZenzContextSanitizer zenz_context_sanitizer_;
  ZenzOutputValidator zenz_output_validator_;
  ZenzAdoptionPolicy zenz_adoption_policy_;
  ZenzFeedbackStore zenz_feedback_store_;
  std::unique_ptr<ZenzLiveCorrector> zenz_live_corrector_;
  // Mozlumi (Build 97): wakes the Zenz scorer when typing starts after the AI
  // has not been used for a while (MaybeWarmUpZenz). A separate worker, so
  // that the requests of zenz_live_corrector_ are never replaced or cleared.
  std::unique_ptr<ZenzLiveCorrector> zenz_warmup_corrector_;
  uint32_t zenz_warmup_generation_ = 0;
  bool zenz_warmup_pending_ = false;
  absl::Time zenz_warmup_issued_at_;

  struct PendingLiveConversionUndoState {
    std::string pending_key;
    commands::Input pending_input;
    std::optional<PendingLiveConversionPresentation> pending_presentation;
    commands::CandidateWindow pending_suggestion_candidate_window;
    std::unique_ptr<ImeContext> pending_suggestion_context;
    commands::CandidateWindow live_suggestion_candidate_window;
    std::unique_ptr<ImeContext> live_suggestion_context;
    std::string live_key;
    std::string live_preedit;
    std::string live_value;
    commands::Preedit live_preedit_output;
  };

  struct UndoEntry {
    std::shared_ptr<prediction::TypoLearningUndo::Actions> typo_changes =
        std::make_shared<prediction::TypoLearningUndo::Actions>();
    std::unique_ptr<ImeContext> context;
    std::optional<PendingLiveConversionUndoState> pending_live_conversion;
    bool revert_converter_on_undo = true;
  };

  // Undo stack. *begin is the oldest, and *back is the newest.
  std::deque<UndoEntry> undo_contexts_;

  std::unique_ptr<ImeContext> CreateContext(
      const EngineInterface& engine) const;

  void PushUndoContext();
  void PushDirectCommitUndoContext();
  void PopUndoContext();
  bool ShouldRevertConverterOnUndo() const;
  // Clear the undo context.
  // This should be called when the composer's preedit or cursor position
  // is updated by non-undo related operations. This achieves intuitive
  // behavior, which clears the undo context on the user's edit operation.
  void ClearUndoContext();
  bool HasUndoContext() const;

  // Returns true if |key| is assigned to Cancel in the current composition or
  // conversion keymap.
  bool IsCancelKeyForCompositionOrConversion(
      const mozc::commands::KeyEvent& key) const;

  // Set command.output.status.undo_available to true if HasUndoContext()==true.
  // Otherwise no-op.
  // Some code treats empty Status and default Status differently so
  // we don't want to create a new Status instance if not required.
  void MaybeSetUndoStatus(commands::Command* command) const;

  // Return true if full width space is preferred in the given new input
  // state than half width space. When |input| does not have new input mode,
  // the current mode will be considered.
  bool IsFullWidthInsertSpace(const mozc::commands::Input& input) const;

  bool EditCancelOnPasswordField(mozc::commands::Command* command);

  void MaybeSetPendingRerankedPreeditCommitAfterConvertCancel();
  void ClearPendingRerankedPreeditCommitAfterConvertCancel();
  bool ShouldMarkPreeditCommitAsRerankedAfterConvertCancel() const;
  bool ShouldMarkPreeditCommitAsRerankedAfterConvertCancel(
      const composer::Composer& composer) const;
  bool CommitPendingRerankedPreeditAfterConvertCancelForDirectCommit(
      const composer::Composer& composer,
      const commands::Context& context,
      absl::string_view reason);

  bool ConvertToTransliteration(
      mozc::commands::Command* command,
      mozc::transliteration::TransliterationType type);

  // Select a candidate located by input.command.id.  This command
  // would not be used from SendKey but used from SendCommand because
  // it requires the argument id.
  bool SelectCandidate(mozc::commands::Command* command);

  // Calls EngineConverter::ConmmitHeadToFocusedSegments()
  // and deletes characters from the composer.
  void CommitHeadToFocusedSegmentsInternal(const commands::Context& context);

  // Commits without EngineConverter.
  void CommitCompositionDirectly(commands::Command* command);
  std::pair<std::string, std::string>
  GetDirectCommitStringsWithDirectCommitSuffixFallback(
      const composer::Composer& composer_before_insert,
      const commands::KeyEvent& key) const;
  void CommitSourceTextDirectly(commands::Command* command);
  void CommitRawTextDirectly(commands::Command* command);
  void CommitStringDirectly(absl::string_view key, absl::string_view preedit,
                            commands::Command* command);
  // Mozlumi (1.3.6 Build 82): see session.cc.
  bool MaybeOfferStrayRomajiFixOnEnter(commands::Command* command);
  bool CommitInternal(commands::Command* command,
                      bool trigger_zero_query_suggest);

  // Calls EngineConverter::Suggest if the condition is applicable to
  // call it.  True is returned when EngineConverter::Suggest is
  // called and results exist.  False is returned when
  // EngineConverter::Suggest is not called or no results exist.
  bool Suggest(const mozc::commands::Input& input);

  // Commands like EditCancel should restore the original string used for
  // the reverse conversion without any modification.
  // Returns true if the |source_text| is committed to cancel reconversion.
  // Returns false if this function has nothing to do.
  bool TryCancelConvertReverse(mozc::commands::Command* command);

  // Set the focus to the candidate located by input.command.id.  This
  // command would not be used from SendKey but used from SendCommand
  // because it requires the argument id.  The difference from
  // SelectCandidate is that HighlightCandidate does not close the
  // candidate window while SelectCandidate closes the candidate
  // window.
  bool HighlightCandidate(mozc::commands::Command* command);

  // The internal implementation of both SelectCandidate and HighlightCandidate.
  bool SelectCandidateInternal(mozc::commands::Command* command);

  // If the command is a shortcut to select a candidate from a list,
  // Process it and return true, otherwise return false.
  bool MaybeSelectCandidate(mozc::commands::Command* command);

  // Live conversion.
  bool MaybeStartLiveConversion(mozc::commands::Command* command);
  bool MaybeStartLiveConversionInternal(
      mozc::commands::Command* command, bool allow_zenz_live_correction,
      PassiveSuggestionSnapshot* held_suggestion);
  bool MaybeStartLiveConversionAfterEditing(
      mozc::commands::Command* command);
  bool MaybeScheduleLiveConversion(
      mozc::commands::Command* command,
      PassiveSuggestionSnapshot* held_suggestion = nullptr);
  bool ApplyDelayedLiveConversion(mozc::commands::Command* command);
  bool IgnoreStaleDelayedLiveConversion(mozc::commands::Command* command);
  void CancelPendingLiveConversion();
  void ClearLiveConversionState();
  void CancelLiveConversionForEditing();
  // Starts prediction candidate selection from a live-conversion-backed
  // CONVERSION state.  Other conversion keys keep following their existing
  // keymap-defined conversion path, while Tab-style prediction keys focus
  // prediction candidates.
  bool PredictAndConvertFromLiveConversion(mozc::commands::Command* command);
  // Adds a non-focused suggestion candidate window to live-conversion output
  // without mutating the real converter state.  This keeps live conversion as a
  // CONVERSION state for normal conversion keys while still showing passive
  // suggestions.
  bool CaptureVisiblePassiveSuggestionSnapshot(
      PassiveSuggestionSnapshot* snapshot) const;
  bool AttachPassiveSuggestionSnapshot(
      const mozc::commands::Input& input,
      PassiveSuggestionSnapshot* snapshot,
      mozc::commands::Output* output);
  // Focus the actual displayed passive-suggestion list, held or freshly made.
  bool FocusDisplayedPassiveSuggestion(mozc::commands::Command* command);
  bool AttachLiveConversionSuggestionCandidateWindow(
      const mozc::commands::Input& input,
      mozc::commands::Output* output);
  bool AttachCachedLiveConversionSuggestionCandidateWindow(
      mozc::commands::Output* output);
  bool CommitLiveConversionResult(mozc::commands::Command* command);
  std::pair<std::string, std::string>
  GetPendingLiveConversionDisplayCommitStrings() const;
  bool CommitPendingLiveConversionDisplayDirectly(
      mozc::commands::Command* command);
  bool CommitPendingLiveConversionDisplayForSubmit(
      mozc::commands::Command* command);
  bool OutputPendingLiveConversion(mozc::commands::Command* command) const;
  bool OutputPendingLiveConversionWithPresentation(
      mozc::commands::Command* command,
      const PendingLiveConversionPresentation* presentation,
      PendingLiveConversionPresentation* stable_presentation) const;
  std::vector<StablePresentationSpan> BuildStablePresentationSpans(
      absl::string_view visible_value) const;
  std::vector<StablePresentationSpan> MergeStablePresentationSpans(
      absl::string_view visible_value,
      const std::vector<StablePresentationSpan>& previous_spans) const;
  std::optional<PendingLiveConversionPresentation>
  CapturePendingLiveConversionPresentationForContinuedInput() const;
  void AttachDelayedLiveConversionCallback(
      mozc::commands::Command* command) const;

  // Deferred Zenz presentation keeps the pre-Zenz display visible while the
  // normal Mozc result remains available internally as the Zenz baseline and
  // fallback.
  bool HasDeferredZenzLivePresentation() const;
  void ClearDeferredZenzLivePresentation();
  void OverrideOutputWithDeferredZenzLivePresentation(
      mozc::commands::Command* command) const;
  void RestoreDeferredZenzLivePresentationForEditing();
  bool CommitDeferredZenzLivePresentationForSubmit(
      mozc::commands::Command* command);
  bool RevealDeferredZenzLiveConversion(
      mozc::commands::Command* command);

  // zenz live correction.
  bool MaybeApplyZenzFeedbackLiveCorrection(
      mozc::commands::Command* command);
  bool MaybeScheduleZenzLiveCorrection(
      mozc::commands::Command* command, bool forced = false,
      bool bypass_automatic_feedback = false);
  bool ForceZenzLiveCorrection(
      mozc::commands::Command* command,
      bool bypass_automatic_feedback = false);
  bool ResumeCommandSequence(mozc::commands::Command* command);
  void AttachZenzLiveCorrectionStartCallback(
      mozc::commands::Command* command) const;
  void AttachZenzLiveCorrectionPollCallback(
      mozc::commands::Command* command) const;
  bool ApplyZenzLiveCorrection(mozc::commands::Command* command);
  bool AdvancePendingZenzLiveCorrection(
      mozc::commands::Command* command,
      bool refresh_output_on_submit);
  bool IsCurrentZenzLiveCorrectionCallback(
      const mozc::commands::Command& command) const;
  bool OutputCurrentLiveConversionWithZenzPending(
      mozc::commands::Command* command);
  bool OutputCurrentLiveConversionAfterZenzStop(
      mozc::commands::Command* command,
      absl::string_view debug);
  bool HasZenzBackend() const;
  ZenzLiveCorrector* EnsureZenzLiveCorrector();
  // Mozlumi (Build 97): when the AI has not been used for a while, sends the
  // Zenz scorer a small request at the first typed character, so that the AI
  // candidates after Space do not pay for waking it up. Also writes the
  // result of the last warm-up to zenz_debug.log once it is ready.
  void MaybeWarmUpZenz(const commands::KeyEvent& key);

  // Mozlumi: AI candidates.
  void MaybeScheduleAiCandidates(commands::Command* command);
  bool ApplyAiCandidates(commands::Command* command);
  bool ApplyAiCandidatesInternal(
      commands::Command* command,
      std::optional<engine::AiReadingPromotion>* reading_fix);
  void AttachAiCandidatesPollCallback(commands::Command* command) const;
  void ClearAiCandidates();
  void ClearConversionAiState();
  bool ChangeSegmentWidth(mozc::commands::Command* command, bool expand);

  // Mozlumi: scores the sentence typo fixes with Zenz and the context, after
  // the conversion (and its AI candidate) is shown, and replaces the fixes
  // in the candidate list with the ones Zenz prefers.
  bool CanPromoteTypoFix() const;
  bool CanScoreAiReadingFix(bool allow_latin = false) const;
  void MaybeScheduleTypoZenz(
      commands::Command* command,
      std::optional<engine::AiReadingPromotion> reading_fix = std::nullopt,
      bool rank_applied = false);
  void MaybeRankAiCorrections(commands::Command* command,
                              const PendingTypoZenz& previous,
                              bool stray_allowed);
  static double AiCorrectionMargin(bool latin, size_t length);
  bool ApplyTypoZenz(commands::Command* command);
  void AttachTypoZenzPollCallback(commands::Command* command) const;
  void ClearTypoZenz();
  // Mozlumi: Zenz compares the normal conversion and the AI conversion, and
  // the AI conversion becomes the top candidate when it is clearly more likely.
  void MaybeScheduleAiRank(commands::Command* command);
  // Mozlumi (Build 98): the segments spanned by the AI words of `aggregates`,
  // for CountUserChosenTopSegments().
  static std::vector<engine::ExternalSegmentCandidate> AiAggregateSegments(
      const std::vector<AiAggregate>& aggregates);
  // Mozlumi (Build 98): when the AI conversion is put first, makes the
  // segments spanned by each AI word of `aggregates` one segment, updates the
  // segment indices of `to_promote` and adds the words to it. A kana-only
  // word kept out (IsZenzKanaOnlyAnswerKeptOut, with `typo_fix_offered` since
  // 1.3.7 Build 103) is counted in `kana_kept`.
  // Returns the number of the words added.
  size_t MergeAiAggregatesForPromotion(
      const std::vector<AiAggregate>& aggregates, double margin,
      bool typo_fix_offered,
      std::vector<engine::ExternalSegmentCandidate>* to_promote,
      size_t* kana_kept);
  bool ApplyAiRank(commands::Command* command, bool* ranked = nullptr);
  void AttachAiRankPollCallback(commands::Command* command) const;
  void ClearAiRank();
  // Mozlumi: before a conversion is committed, waits a little for the AI
  // candidates and the AI rank still working on it, and applies them
  // (Config.wait_ai_before_commit; 1.3.7 Build 104: not with
  // Config::ENTER_COMMIT_SHOWN).
  void FinishAiWorkBeforeCommit();
  // Mozlumi (1.3.7 Build 104): "押したときに見えていた候補で確定する"
  // (Config::ENTER_COMMIT_SHOWN). Keeps the conversion as shown before the
  // AI conversion goes first, and Enter right after the change
  // (IsAiFirstUnseenAtCommit()), with the conversion not changed since,
  // commits that one. Returns true when the conversion was put back.
  void RememberShownBeforeAiFirst(std::unique_ptr<ImeContext> shown);
  bool RestoreShownBeforeUnseenAiFirst();
  // Mozlumi: the client context for Zenz. When the application provided no
  // preceding text at all, recently committed text is used instead
  // (`*from_recent_commit` tells which).
  ZenzClientContextView GetZenzContextView(
      bool* from_recent_commit = nullptr) const;
  // Mozlumi: remembers committed text and follows Enter / Backspace / cursor
  // keys that the application received.
  void UpdateRecentCommitContext(const commands::Command& command,
                                 ImeContext::State state_before,
                                 bool from_send_key);
  // Mozlumi: the recent commits of this input: kept by application when the
  // client told the application, else in this session only.
  void RecentCommitOnCommit(absl::string_view text, absl::Time now);
  void RecentCommitOnLineBreak(absl::Time now);
  void RecentCommitOnBackspace(absl::Time now);
  void RecentCommitClear();
  std::string RecentCommitGet(absl::Time now) const;
  // "session", "per_app" or "across_apps", for the debug log.
  const char* RecentCommitScope() const;
  // Mozlumi: remembers converted inputs, and when the committed input differs
  // from one of them by a small edit, learns it as the user's typo fix.
  void UpdateSelfFixLearning(const commands::Command& command,
                             ImeContext::State state_before,
                             const std::string& raw_before);
  bool ApplyZenzLiveCorrectionResult(
      const ZenzLiveResponse& response,
      mozc::commands::Command* command);
  bool OutputZenzLiveCorrection(
      absl::string_view value,
      mozc::commands::Command* command);
  bool RevertZenzLiveCorrectionToNormalConversion(
      mozc::commands::Command* command, bool record_rejection = true);
  bool BlockVisibleZenzCorrection(mozc::commands::Command* command);
  bool CommitZenzLiveCorrectionResult(mozc::commands::Command* command);

  std::string BuildZenzFeedbackContextClass(
      absl::string_view left_context) const;
  void RecordZenzLiveCorrectionAccepted(
      absl::string_view key,
      absl::string_view left_context,
      absl::string_view value);

  bool MaybeLearnZenzCandidateToMozcHistory(
      absl::string_view key,
      absl::string_view value,
      std::vector<uint64_t>* revert_ids = nullptr);
  int MaybeLearnZenzReverseSegmentsToMozcHistory(
      const std::vector<std::pair<std::string, std::string>>& segments,
      std::vector<uint64_t>* revert_ids = nullptr);
  int MaybeLearnZenzProjectedSegmentsToMozcHistory(
      const std::vector<ZenzProjectedLearningSegment>& segments,
      std::vector<uint64_t>* revert_ids = nullptr);

  bool SetPendingDirectCommitLearning(
      absl::string_view key,
      absl::string_view value,
      absl::string_view reason);
  bool SetPendingDirectCommitLearningFromCommittedResult(
      const mozc::commands::Command& command,
      absl::string_view reason);
  void ConfirmPendingDirectCommitLearning(absl::string_view reason);
  void DiscardPendingDirectCommitLearning(absl::string_view reason);
  void HandlePendingDirectCommitLearningForKeyEvent(
      const mozc::commands::KeyEvent& key);
  void HandlePendingDirectCommitLearningForSessionCommand(
      mozc::commands::SessionCommand::CommandType type);

  bool HasVisibleZenzLiveCorrection() const;
  void SetPendingZenzFeedbackAccepted(
      absl::string_view key,
      absl::string_view context_class,
      absl::string_view value);
  void ApplyPendingZenzAcceptedMozcHistoryLearning();
  void SetPendingZenzFeedbackComparison(
      absl::string_view key,
      absl::string_view context_class,
      absl::string_view value,
      absl::string_view reason,
      bool require_final_committed_key_match);
  void SetPendingZenzFeedbackRejected(absl::string_view reason);
  void ObservePendingZenzFeedbackCommittedResult(
      const mozc::commands::Command& command,
      absl::string_view reason);
  void ConfirmPendingZenzFeedback();
  void DiscardPendingZenzFeedback(absl::string_view reason);
  void HandlePendingZenzFeedbackForKeyEvent(
      const mozc::commands::KeyEvent& key);
  void HandlePendingZenzFeedbackForSessionCommand(
      mozc::commands::SessionCommand::CommandType type);

  void CancelPendingZenzLiveCorrection();
  void ClearZenzLiveCorrectionState();

  // Fill command's output according to the current state.
  void OutputFromState(mozc::commands::Command* command);
  void Output(mozc::commands::Command* command);
  void MaybeUpdateCandidateActionFooter(mozc::commands::Output* output) const;
  void OutputMode(mozc::commands::Command* command) const;
  void OutputComposition(mozc::commands::Command* command) const;
  void OutputKey(mozc::commands::Command* command) const;

  bool ExecuteCommandSequence(
      const mozc::keymap::CommandSequence& command_sequence,
      mozc::commands::Command* command);

  bool ExecuteCommandSequenceWithInitialOutput(
      const mozc::keymap::CommandSequence& command_sequence,
      const mozc::commands::Output* initial_output,
      mozc::commands::Command* command);

  bool ExecuteDirectInputCommand(
      mozc::keymap::DirectInputState::Commands key_command,
      mozc::commands::Command* command);

  // An IME ON key can restore hiragana from temporary Shift ASCII without
  // committing composition. Keep other already-on input modes unchanged.
  bool IMEOnWhenAlreadyOn(mozc::commands::Command* command);

  bool ExecutePrecompositionCommand(
      mozc::keymap::PrecompositionState::Commands key_command,
      mozc::commands::Command* command);

  bool ExecuteCompositionCommand(
      mozc::keymap::CompositionState::Commands key_command,
      mozc::commands::Command* command);

  bool ExecuteConversionCommand(
      mozc::keymap::ConversionState::Commands key_command,
      mozc::commands::Command* command);

  bool ExecuteCommandName(const std::string& command_name,
                          mozc::commands::Command* command);

  bool SendKeyDirectInputState(mozc::commands::Command* command);
  bool SendKeyPrecompositionState(mozc::commands::Command* command);
  bool SendKeyCompositionState(mozc::commands::Command* command);
  bool SendKeyConversionState(mozc::commands::Command* command);

  bool MoveCursorToEndInternal(mozc::commands::Command* command,
                               bool clear_undo);

  // update last_command_time;
  void UpdateTime();

  // update preferences only affecting this session.
  void UpdatePreferences(mozc::commands::Command* command);
  void ApplyInputPrivacy(commands::Input* input);
  // A desktop key can temporarily override SWITCH_INPUT_FIELD_TYPE.
  commands::Context::InputFieldType explicit_field_type_ =
      commands::Context::NORMAL;

  // Modify input of SendKey, TestSendKey, and SendCommand.
  void TransformInput(mozc::commands::Input* input);

  // ensure session status is not DIRECT.
  // if session status is DIRECT, set the status to PRECOMPOSITION.
  void EnsureIMEIsOn();

  // return true if |key_event| is a triggering key_event of
  // AutoIMEConversion.
  bool CanStartAutoConversion(const mozc::commands::KeyEvent& key_event) const;

  // return true if the pending live conversion display should be committed
  // directly after inserting the configured punctuation/symbol key.
  bool CanDirectCommitPendingLiveConversionBeforeInsert(
      const mozc::commands::KeyEvent& key_event) const;

  // return true if the current composition should be committed directly
  // after typing the configured punctuation/symbol key.
  bool CanDirectCommitAfterPunctuation(
      const mozc::commands::KeyEvent& key_event) const;

  // Handles KeyEvent::activated to support indirect IME on/off.
  bool HandleIndirectImeOnOff(mozc::commands::Command* command);

  // Commits the raw text of the composition.
  bool CommitRawText(commands::Command* command);
};

}  // namespace session
}  // namespace mozc

#endif  // MOZC_SESSION_SESSION_H_
