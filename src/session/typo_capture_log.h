#ifndef MOZC_SESSION_TYPO_CAPTURE_LOG_H_
#define MOZC_SESSION_TYPO_CAPTURE_LOG_H_

#include <cstddef>
#include <deque>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/time/time.h"

namespace mozc {
namespace session {

// Mozlumi (1.3.6 Build 81, widened in Build 82; test builds only): records
// typing mistakes and how they were fixed, to study them.
//
// The session uses this only when Bazel is given
// --define=mozlumi_typo_capture=1 (session/BUILD.bazel). Release builds do not
// link it and record nothing. Unlike the debug mode logs, the typed text is
// written as it is, to <logging directory>/typo_capture_v2.tsv (0600). The
// file stays on the Mac: it is not in the debug log export
// (mac/debug_log_export.h) and nothing sends it. Nothing is recorded in
// incognito mode, in private input or in password fields (the session passes
// |allowed| = false); such a commit only adds a "skip" line without text.
//
// Kinds of lines:
//   bs_retype       After one or more commits, Backspace (going to the
//                   application) within 30 seconds of the last commit, then a
//                   new composition committed within 120 seconds of the first
//                   Backspace. A composition typed after the commit and
//                   erased before it is committed does not break this (the
//                   user typed on before noticing). The last commits (up to 3
//                   within 120 seconds) are written, joined with " ¦ ",
//                   because the Backspace may erase more than the last one.
//   in_composition  A composition with Backspace inside it (fixed before the
//                   commit). keys1 shows the keys ("dakr⌫ara⏎").
//   enter_fix       Enter showed stray romaji fixes (Build 82). fixes1 is the
//                   list shown, commit1 what was committed; note is "first",
//                   "other_fix", "typed" or "other".
//   skip            A pair that was given up, or a commit not recorded, with
//                   the reason in note only (no text): late_backspace,
//                   late_retype, other_key, context_change, not_allowed.
// A mouse click in the same text field is not seen by the input method, so a
// pair may still include an unrelated change.

enum class TypoCaptureState {
  kOther,  // Direct input or no session.
  kPrecomposition,
  kComposition,
  kConversion,
};

enum class TypoCaptureKey {
  kNone,          // Not a key event (a session command).
  kBackspace,     // Backspace without modifiers (Shift and Caps are allowed).
  kModifierOnly,  // Only modifier keys.
  kOther,         // Any other key.
};

// What the session tells about one step (a key or a session command).
struct TypoCaptureStep {
  absl::Time now;
  // False in incognito mode, in private input and in password fields.
  bool allowed = false;
  TypoCaptureState before = TypoCaptureState::kOther;
  TypoCaptureState after = TypoCaptureState::kOther;
  TypoCaptureKey key = TypoCaptureKey::kNone;
  // The key as text: the character typed, or "⌫" (Backspace), "␣" (Space),
  // "⏎" (Enter), "⎋" (Escape), "·" (another key). Empty for a command or a
  // modifier key.
  std::string key_text;
  // The input method used the key. When false, the key went to the
  // application as it is.
  bool consumed = false;
  // A session command that changes the context (focus change, revert, IME
  // off, undo, ...): cancels the pair.
  bool context_changed = false;
  // A session command that may change the conversion shown (the AI).
  bool ai_update = false;
  // Enter showed stray romaji fixes in this step (Build 82). fixes is the
  // list shown; enter_fix_values the fixes (best first) and enter_fix_typed
  // the text as typed.
  bool enter_fix_offer = false;
  std::vector<std::string> enter_fix_values;
  std::string enter_fix_typed;
  std::string raw_before;      // Typed romaji before this step.
  std::string reading_before;  // Hiragana before this step.
  std::string preedit;         // Text shown after this step.
  // Sentence typo fixes after this step, in conversion ("*" marks the offered
  // ones). Only needed when the conversion has just been shown or the AI
  // changed it.
  std::string fixes;
  std::string result;  // Text committed in this step.
};

// One composition, from the first key to the commit.
struct TypoCaptureText {
  std::string raw;      // Typed romaji.
  std::string keys;     // Keys typed in the composition.
  std::string reading;  // Hiragana before conversion.
  // First conversion shown (or the last text shown when it is not known), or
  // the composition shown when not converted.
  std::string shown;
  bool converted = false;  // Committed from a conversion.
  std::string fixes;       // Sentence typo fixes of that conversion.
  std::string committed;   // Committed text.
  absl::Time commit_time;
};

class TypoCaptureSession {
 public:
  // The first Backspace must come within this time after the last commit (or
  // after a composition typed on was erased).
  static constexpr absl::Duration kMaxFirstBackspaceDelay = absl::Seconds(30);
  // The retyped composition must be committed within this time after the
  // first Backspace.
  static constexpr absl::Duration kMaxRetypeDuration = absl::Seconds(120);
  // Commits kept for a bs_retype line.
  static constexpr absl::Duration kMaxChainAge = absl::Seconds(120);
  static constexpr size_t kMaxChain = 3;

  // Processes one step. Returns the finished TSV lines (without "\n"). |tz|
  // is used for the time in the lines.
  std::vector<std::string> Step(const TypoCaptureStep& step,
                                absl::TimeZone tz);

 private:
  enum class Phase {
    kIdle,
    kCommitted,  // Committed; no Backspace yet.
    kComposing,  // Typing on after the commit (not committed yet).
    kErasing,    // Backspace pressed after the commit.
    kRetyping,   // Typing again after Backspace.
  };

  void Reset();
  void ClearComposition();
  void AddKey(const TypoCaptureStep& step);

  Phase phase_ = Phase::kIdle;
  int backspaces_ = 0;
  absl::Time backspace_window_start_;
  absl::Time erase_start_;
  std::deque<TypoCaptureText> recent_;
  // The composition being typed.
  std::string first_shown_;
  std::string last_preedit_;
  std::string fixes_;
  std::string keys_;
  // No key since the conversion was shown: an AI update still changes the
  // first conversion shown.
  bool conversion_untouched_ = false;
  bool had_backspace_ = false;
  bool enter_fix_offered_ = false;
  std::vector<std::string> enter_fix_values_;
  std::string enter_fix_typed_;
};

// The first line of typo_capture_v2.tsv (19 columns).
std::string TypoCaptureHeader();

// Formats one line (without "\n"). |first| may hold several commits (joined
// with " ¦ "). |second| and |backspaces| are left empty when null / negative.
// Tabs, line breaks and backslashes in the text are escaped as \t, \n, \r and
// \\.
std::string FormatTypoCaptureLine(absl::string_view kind,
                                  const std::vector<TypoCaptureText>& first,
                                  int backspaces,
                                  const TypoCaptureText* second,
                                  absl::string_view note, absl::Time time,
                                  absl::TimeZone tz);

// The file name in the logging directory.
inline constexpr absl::string_view kTypoCaptureFileName =
    "typo_capture_v2.tsv";
// typo_capture_v2.tsv is renamed to typo_capture_v2.tsv.1 (replacing the
// older one) when it is larger than this.
inline constexpr long long kTypoCaptureMaxBytes = 2LL << 20;

// Appends |line| to <dir>/typo_capture_v2.tsv, with the header when the file
// is new. The file is created with mode 0600; a symbolic link or a non-regular
// file is never written. Returns false when nothing is written (and always on
// Windows).
bool AppendTypoCaptureLine(const std::string& dir, absl::string_view line);

}  // namespace session
}  // namespace mozc

#endif  // MOZC_SESSION_TYPO_CAPTURE_LOG_H_
