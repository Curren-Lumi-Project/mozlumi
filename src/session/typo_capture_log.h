#ifndef MOZC_SESSION_TYPO_CAPTURE_LOG_H_
#define MOZC_SESSION_TYPO_CAPTURE_LOG_H_

#include <string>

#include "absl/strings/string_view.h"
#include "absl/time/time.h"

namespace mozc {
namespace session {

// Mozlumi (1.3.6 Build 81, test builds only): records "commit, Backspace,
// type again" to study typing mistakes.
//
// The session uses this only when Bazel is given
// --define=mozlumi_typo_capture=1 (session/BUILD.bazel). Release builds do not
// link it and record nothing. Unlike the debug mode logs, the typed text is
// written as it is, to <logging directory>/typo_capture.tsv (0600). The file
// stays on the Mac: it is not in the debug log export (mac/debug_log_export.h)
// and nothing sends it. Nothing is recorded in incognito mode, in private input
// or in password fields (the session passes |allowed| = false).
//
// A line is written when the user
//   1. commits a composition (Enter, a candidate, ...),
//   2. presses Backspace within 30 seconds, with no other key between (the
//      Backspace goes to the application and deletes the committed text),
//   3. types again and commits within 120 seconds of the first commit.
// Any other key that goes to the application (cursor keys, Enter, Delete,
// shortcuts) or a change of the input field cancels the pair. A mouse click in
// the same text field is not seen by the input method, so a pair may still
// include an unrelated change.

// What the session tells about one step (a key or a session command).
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

struct TypoCaptureStep {
  absl::Time now;
  // False in incognito mode, in private input and in password fields.
  bool allowed = false;
  TypoCaptureState before = TypoCaptureState::kOther;
  TypoCaptureState after = TypoCaptureState::kOther;
  TypoCaptureKey key = TypoCaptureKey::kNone;
  // The input method used the key. When false, the key went to the
  // application as it is.
  bool consumed = false;
  // A session command that changes the context (focus change, revert, IME
  // off, undo, ...): cancels the pair.
  bool context_changed = false;
  // A session command that may change the conversion shown (the AI).
  bool ai_update = false;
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
  std::string raw;        // Typed romaji.
  std::string reading;    // Hiragana before conversion.
  std::string shown;      // First conversion shown, or the composition shown.
  std::string fixes;      // Sentence typo fixes of that conversion.
  std::string committed;  // Committed text.
  absl::Time commit_time;
};

class TypoCaptureSession {
 public:
  // The first Backspace must come within this time after the first commit.
  static constexpr absl::Duration kMaxFirstBackspaceDelay = absl::Seconds(30);
  // The second commit must come within this time after the first commit.
  static constexpr absl::Duration kMaxPairDuration = absl::Seconds(120);

  // Processes one step. Returns a finished TSV line (without "\n"), or an
  // empty string. |tz| is used for the time in the line.
  std::string Step(const TypoCaptureStep& step, absl::TimeZone tz);

 private:
  enum class Phase {
    kIdle,
    kCommitted,  // Committed; no Backspace yet.
    kErasing,    // Backspace pressed after the commit.
    kRetyping,   // Typing again after Backspace.
  };

  void Reset();

  Phase phase_ = Phase::kIdle;
  int backspaces_ = 0;
  TypoCaptureText first_;
  // The composition being typed.
  std::string shown_;
  std::string fixes_;
  // No key since the conversion was shown: an AI update still changes the
  // first conversion shown.
  bool conversion_untouched_ = false;
};

// The first line of typo_capture.tsv.
std::string TypoCaptureHeader();

// Formats a pair as one TSV line (without "\n"). Tabs, line breaks and
// backslashes in the text are escaped as \t, \n, \r and \\.
std::string FormatTypoCaptureLine(const TypoCaptureText& first, int backspaces,
                                  const TypoCaptureText& second,
                                  absl::TimeZone tz);

// The file name in the logging directory.
inline constexpr absl::string_view kTypoCaptureFileName = "typo_capture.tsv";
// typo_capture.tsv is renamed to typo_capture.tsv.1 (replacing the older one)
// when it is larger than this.
inline constexpr long long kTypoCaptureMaxBytes = 2LL << 20;

// Appends |line| to <dir>/typo_capture.tsv, with the header when the file is
// new. The file is created with mode 0600; a symbolic link or a non-regular
// file is never written. Returns false when nothing is written (and always on
// Windows).
bool AppendTypoCaptureLine(const std::string& dir, absl::string_view line);

}  // namespace session
}  // namespace mozc

#endif  // MOZC_SESSION_TYPO_CAPTURE_LOG_H_
