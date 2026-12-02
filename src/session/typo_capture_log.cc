#include "session/typo_capture_log.h"

#include <cstddef>
#include <string>
#include <utility>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <mutex>
#endif  // !defined(_WIN32)

namespace mozc {
namespace session {
namespace {

std::string EscapeField(absl::string_view text) {
  std::string escaped;
  escaped.reserve(text.size());
  for (const char c : text) {
    switch (c) {
      case '\\':
        escaped.append("\\\\");
        break;
      case '\t':
        escaped.append("\\t");
        break;
      case '\n':
        escaped.append("\\n");
        break;
      case '\r':
        escaped.append("\\r");
        break;
      default:
        escaped.push_back(c);
        break;
    }
  }
  return escaped;
}

bool IsTyping(TypoCaptureState state) {
  return state == TypoCaptureState::kComposition ||
         state == TypoCaptureState::kConversion;
}

}  // namespace

std::string TypoCaptureSession::Step(const TypoCaptureStep& step,
                                     absl::TimeZone tz) {
  if (!step.allowed || step.context_changed ||
      step.before == TypoCaptureState::kOther ||
      step.after == TypoCaptureState::kOther) {
    Reset();
    shown_.clear();
    fixes_.clear();
    conversion_untouched_ = false;
    return "";
  }

  const bool was_typing = IsTyping(step.before);
  const bool is_typing = IsTyping(step.after);
  std::string line;

  // A commit ends the composition (a new one may start in the same step,
  // e.g. typing on after a conversion).
  if (!step.result.empty()) {
    if (was_typing) {
      TypoCaptureText text;
      text.raw = step.raw_before;
      text.reading = step.reading_before;
      text.shown = shown_;
      if (step.before == TypoCaptureState::kConversion) {
        text.fixes = fixes_;
      }
      text.committed = step.result;
      text.commit_time = step.now;
      if (phase_ == Phase::kRetyping && backspaces_ > 0 &&
          step.now - first_.commit_time <= kMaxPairDuration) {
        line = FormatTypoCaptureLine(first_, backspaces_, text, tz);
      }
      if (step.after == TypoCaptureState::kPrecomposition) {
        first_ = std::move(text);
        phase_ = Phase::kCommitted;
        backspaces_ = 0;
      } else {
        // Typing goes on, so a Backspace cannot erase this commit.
        Reset();
      }
    } else {
      // Not a composition (e.g. a space typed in precomposition).
      Reset();
    }
    shown_.clear();
    fixes_.clear();
    conversion_untouched_ = false;
  } else if (step.before == TypoCaptureState::kPrecomposition && is_typing) {
    // A new composition starts.
    shown_.clear();
    fixes_.clear();
    conversion_untouched_ = false;
    if (phase_ == Phase::kErasing) {
      phase_ = Phase::kRetyping;
    } else if (phase_ == Phase::kCommitted) {
      // Typed on without erasing the commit.
      Reset();
    }
  }

  // The text shown for the composition being typed.
  if (step.after == TypoCaptureState::kConversion) {
    if (step.before != TypoCaptureState::kConversion) {
      // The conversion has just been shown.
      shown_ = step.preedit;
      fixes_ = step.fixes;
      conversion_untouched_ = true;
    } else if (step.key == TypoCaptureKey::kNone && step.ai_update) {
      if (conversion_untouched_) {
        if (!step.preedit.empty()) {
          shown_ = step.preedit;
        }
        if (!step.fixes.empty()) {
          fixes_ = step.fixes;
        }
      }
    } else if (step.key != TypoCaptureKey::kModifierOnly) {
      conversion_untouched_ = false;
    }
  } else if (step.after == TypoCaptureState::kComposition) {
    if (!step.preedit.empty()) {
      shown_ = step.preedit;
    }
    fixes_.clear();
    conversion_untouched_ = false;
  }

  if (!step.result.empty()) {
    return line;
  }

  // The composition was cancelled (Escape, or Backspace to the empty
  // composition).
  if (was_typing && step.after == TypoCaptureState::kPrecomposition) {
    if (phase_ == Phase::kRetyping) {
      phase_ = Phase::kErasing;
    }
    shown_.clear();
    fixes_.clear();
    conversion_untouched_ = false;
    return line;
  }

  // A key that went to the application as it is.
  if (step.before == TypoCaptureState::kPrecomposition &&
      step.after == TypoCaptureState::kPrecomposition &&
      step.key != TypoCaptureKey::kNone && !step.consumed) {
    switch (step.key) {
      case TypoCaptureKey::kModifierOnly:
        break;
      case TypoCaptureKey::kBackspace:
        if (phase_ == Phase::kCommitted &&
            step.now - first_.commit_time <= kMaxFirstBackspaceDelay) {
          phase_ = Phase::kErasing;
          backspaces_ = 1;
        } else if (phase_ == Phase::kErasing &&
                   step.now - first_.commit_time <= kMaxPairDuration) {
          ++backspaces_;
        } else {
          Reset();
        }
        break;
      default:
        // Cursor keys, Enter, Delete, shortcuts and others.
        Reset();
        break;
    }
  }
  return line;
}

void TypoCaptureSession::Reset() {
  phase_ = Phase::kIdle;
  backspaces_ = 0;
  first_ = TypoCaptureText();
}

std::string TypoCaptureHeader() {
  return "time\traw1\treading1\tshown1\tfixes1\tcommit1\tbackspaces\t"
         "raw2\treading2\tshown2\tfixes2\tcommit2\tseconds";
}

std::string FormatTypoCaptureLine(const TypoCaptureText& first, int backspaces,
                                  const TypoCaptureText& second,
                                  absl::TimeZone tz) {
  return absl::StrCat(
      absl::FormatTime("%Y-%m-%d %H:%M:%S", first.commit_time, tz), "\t",
      EscapeField(first.raw), "\t", EscapeField(first.reading), "\t",
      EscapeField(first.shown), "\t", EscapeField(first.fixes), "\t",
      EscapeField(first.committed), "\t", backspaces, "\t",
      EscapeField(second.raw), "\t", EscapeField(second.reading), "\t",
      EscapeField(second.shown), "\t", EscapeField(second.fixes), "\t",
      EscapeField(second.committed), "\t",
      absl::StrFormat("%.1f", absl::ToDoubleSeconds(second.commit_time -
                                                    first.commit_time)));
}

bool AppendTypoCaptureLine(const std::string& dir, absl::string_view line) {
#if defined(_WIN32)
  return false;
#else   // defined(_WIN32)
  if (dir.empty()) {
    return false;
  }
  static std::mutex* const mutex = new std::mutex();
  std::lock_guard<std::mutex> lock(*mutex);

  const std::string path = absl::StrCat(dir, "/", kTypoCaptureFileName);
  struct stat st;
  if (::lstat(path.c_str(), &st) == 0) {
    if (!S_ISREG(st.st_mode)) {
      return false;
    }
    if (st.st_size > kTypoCaptureMaxBytes) {
      const std::string old_path = absl::StrCat(path, ".1");
      struct stat old_st;
      if (::lstat(old_path.c_str(), &old_st) == 0 &&
          !S_ISREG(old_st.st_mode)) {
        return false;
      }
      if (std::rename(path.c_str(), old_path.c_str()) != 0) {
        return false;
      }
    }
  }

  const int fd = ::open(path.c_str(),
                        O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC,
                        0600);
  if (fd < 0) {
    return false;
  }
  struct stat fst;
  if (::fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode)) {
    ::close(fd);
    return false;
  }
  std::string text;
  if (fst.st_size == 0) {
    text = TypoCaptureHeader();
    text.push_back('\n');
  }
  text.append(line.data(), line.size());
  text.push_back('\n');

  const char* data = text.data();
  size_t left = text.size();
  bool ok = true;
  while (left > 0) {
    const ssize_t written = ::write(fd, data, left);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      ok = false;
      break;
    }
    data += written;
    left -= static_cast<size_t>(written);
  }
  if (::close(fd) != 0) {
    ok = false;
  }
  return ok;
#endif  // defined(_WIN32)
}

}  // namespace session
}  // namespace mozc
