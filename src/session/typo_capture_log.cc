#include "session/typo_capture_log.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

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

constexpr absl::string_view kJoin = " ¦ ";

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

template <typename Getter>
std::string JoinField(const std::vector<TypoCaptureText>& texts,
                      Getter getter) {
  std::string joined;
  for (size_t i = 0; i < texts.size(); ++i) {
    if (i > 0) {
      absl::StrAppend(&joined, kJoin);
    }
    joined.append(EscapeField(getter(texts[i])));
  }
  return joined;
}

std::string SkipLine(absl::string_view reason, absl::Time now,
                     absl::TimeZone tz) {
  return FormatTypoCaptureLine("skip", {}, -1, nullptr, reason, now, tz);
}

}  // namespace

void TypoCaptureSession::AddKey(const TypoCaptureStep& step) {
  keys_.append(step.key_text);
  if (step.key == TypoCaptureKey::kBackspace) {
    had_backspace_ = true;
  }
}

std::vector<std::string> TypoCaptureSession::Step(const TypoCaptureStep& step,
                                                  absl::TimeZone tz) {
  std::vector<std::string> lines;
  const bool was_typing = IsTyping(step.before);
  const bool is_typing = IsTyping(step.after);
  const bool pair_in_progress =
      phase_ == Phase::kErasing || phase_ == Phase::kRetyping;

  if (!step.allowed) {
    if (!step.result.empty() && was_typing) {
      lines.push_back(SkipLine("not_allowed", step.now, tz));
    }
    Reset();
    ClearComposition();
    return lines;
  }
  if (step.context_changed || step.before == TypoCaptureState::kOther ||
      step.after == TypoCaptureState::kOther) {
    if (pair_in_progress) {
      lines.push_back(SkipLine("context_change", step.now, tz));
    }
    Reset();
    ClearComposition();
    return lines;
  }

  // A commit ends the composition (a new one may start in the same step,
  // e.g. typing on after a conversion).
  if (!step.result.empty()) {
    if (!was_typing) {
      // Not a composition (e.g. a space typed in precomposition).
      if (pair_in_progress) {
        lines.push_back(SkipLine("other_key", step.now, tz));
      }
      Reset();
      ClearComposition();
      return lines;
    }
    if (!is_typing) {
      AddKey(step);  // e.g. Enter
    }
    TypoCaptureText text;
    text.raw = step.raw_before;
    text.keys = keys_;
    text.reading = step.reading_before;
    text.converted = step.before == TypoCaptureState::kConversion;
    text.shown =
        text.converted && !first_shown_.empty() ? first_shown_ : last_preedit_;
    if (text.converted) {
      text.fixes = fixes_;
    }
    text.committed = step.result;
    text.commit_time = step.now;

    if (enter_fix_offered_) {
      std::string note = "other";
      if (!enter_fix_values_.empty() && step.result == enter_fix_values_[0]) {
        note = "first";
      } else if (std::find(enter_fix_values_.begin(), enter_fix_values_.end(),
                           step.result) != enter_fix_values_.end()) {
        note = "other_fix";
      } else if (!enter_fix_typed_.empty() &&
                 step.result == enter_fix_typed_) {
        note = "typed";
      }
      TypoCaptureText offered = text;
      offered.fixes = fixes_;
      lines.push_back(FormatTypoCaptureLine("enter_fix", {offered}, -1,
                                            nullptr, note, step.now, tz));
    }

    bool paired = false;
    if (phase_ == Phase::kRetyping && backspaces_ > 0) {
      if (step.now - erase_start_ <= kMaxRetypeDuration) {
        const std::vector<TypoCaptureText> chain(recent_.begin(),
                                                 recent_.end());
        const absl::Time time =
            chain.empty() ? erase_start_ : chain.back().commit_time;
        lines.push_back(FormatTypoCaptureLine("bs_retype", chain, backspaces_,
                                              &text, "", time, tz));
        paired = true;
      } else {
        lines.push_back(SkipLine("late_retype", step.now, tz));
      }
    }
    if (!paired && had_backspace_) {
      lines.push_back(FormatTypoCaptureLine("in_composition", {text}, -1,
                                            nullptr, "", step.now, tz));
    }

    // Keep the commit for the next pair.
    if (phase_ == Phase::kRetyping || phase_ == Phase::kIdle) {
      recent_.clear();
    }
    recent_.push_back(std::move(text));
    while (recent_.size() > kMaxChain ||
           (!recent_.empty() &&
            step.now - recent_.front().commit_time > kMaxChainAge)) {
      recent_.pop_front();
    }
    backspaces_ = 0;
    ClearComposition();
    if (is_typing) {
      // The key typed on starts the next composition.
      phase_ = Phase::kComposing;
      AddKey(step);
      if (!step.preedit.empty()) {
        last_preedit_ = step.preedit;
      }
    } else {
      phase_ = Phase::kCommitted;
      backspace_window_start_ = step.now;
    }
    return lines;
  }

  if (step.before == TypoCaptureState::kPrecomposition && is_typing) {
    // A new composition starts.
    ClearComposition();
    if (phase_ == Phase::kCommitted) {
      phase_ = Phase::kComposing;
    } else if (phase_ == Phase::kErasing) {
      phase_ = Phase::kRetyping;
    }
    AddKey(step);
  } else if (was_typing && step.key != TypoCaptureKey::kNone) {
    AddKey(step);
  }

  // The text shown for the composition being typed.
  if (step.after == TypoCaptureState::kConversion) {
    if (step.before != TypoCaptureState::kConversion) {
      // The conversion has just been shown.
      first_shown_ = step.preedit;
      fixes_ = step.fixes;
      conversion_untouched_ = true;
      if (step.enter_fix_offer) {
        enter_fix_offered_ = true;
        enter_fix_values_ = step.enter_fix_values;
        enter_fix_typed_ = step.enter_fix_typed;
      }
    } else if (step.key == TypoCaptureKey::kNone && step.ai_update) {
      if (conversion_untouched_) {
        if (!step.preedit.empty()) {
          first_shown_ = step.preedit;
        }
        if (!step.fixes.empty()) {
          fixes_ = step.fixes;
        }
      }
    } else if (step.key != TypoCaptureKey::kNone &&
               step.key != TypoCaptureKey::kModifierOnly) {
      conversion_untouched_ = false;
    }
  }
  if (is_typing && !step.preedit.empty()) {
    last_preedit_ = step.preedit;
  }

  // The composition was cancelled (Escape, or Backspace to the empty
  // composition).
  if (was_typing && step.after == TypoCaptureState::kPrecomposition) {
    if (phase_ == Phase::kRetyping) {
      phase_ = Phase::kErasing;
    } else if (phase_ == Phase::kComposing) {
      // Typed on, then erased it: the commit before can still be fixed.
      phase_ = Phase::kCommitted;
      backspace_window_start_ = step.now;
    }
    ClearComposition();
    return lines;
  }

  // A key that went to the application as it is.
  if (step.before == TypoCaptureState::kPrecomposition &&
      step.after == TypoCaptureState::kPrecomposition &&
      step.key != TypoCaptureKey::kNone && !step.consumed) {
    switch (step.key) {
      case TypoCaptureKey::kModifierOnly:
        break;
      case TypoCaptureKey::kBackspace:
        if (phase_ == Phase::kCommitted) {
          if (step.now - backspace_window_start_ <= kMaxFirstBackspaceDelay) {
            phase_ = Phase::kErasing;
            backspaces_ = 1;
            erase_start_ = step.now;
            while (!recent_.empty() &&
                   step.now - recent_.front().commit_time > kMaxChainAge) {
              recent_.pop_front();
            }
          } else {
            lines.push_back(SkipLine("late_backspace", step.now, tz));
            Reset();
          }
        } else if (phase_ == Phase::kErasing) {
          if (step.now - erase_start_ <= kMaxRetypeDuration) {
            ++backspaces_;
          } else {
            lines.push_back(SkipLine("late_retype", step.now, tz));
            Reset();
          }
        }
        break;
      default:
        // Cursor keys, Enter, Delete, shortcuts and others.
        if (pair_in_progress) {
          lines.push_back(SkipLine("other_key", step.now, tz));
        }
        Reset();
        break;
    }
  }
  return lines;
}

void TypoCaptureSession::Reset() {
  phase_ = Phase::kIdle;
  backspaces_ = 0;
  recent_.clear();
}

void TypoCaptureSession::ClearComposition() {
  first_shown_.clear();
  last_preedit_.clear();
  fixes_.clear();
  keys_.clear();
  conversion_untouched_ = false;
  had_backspace_ = false;
  enter_fix_offered_ = false;
  enter_fix_values_.clear();
  enter_fix_typed_.clear();
}

std::string TypoCaptureHeader() {
  return "time\tkind\traw1\tkeys1\treading1\tshown1\tconverted1\tfixes1\t"
         "commit1\tbackspaces\traw2\tkeys2\treading2\tshown2\tconverted2\t"
         "fixes2\tcommit2\tseconds\tnote";
}

std::string FormatTypoCaptureLine(absl::string_view kind,
                                  const std::vector<TypoCaptureText>& first,
                                  int backspaces,
                                  const TypoCaptureText* second,
                                  absl::string_view note, absl::Time time,
                                  absl::TimeZone tz) {
  auto converted = [](const TypoCaptureText& t) -> std::string {
    return t.converted ? "1" : "0";
  };
  std::string line = absl::StrCat(
      absl::FormatTime("%Y-%m-%d %H:%M:%S", time, tz), "\t", kind, "\t",
      JoinField(first, [](const TypoCaptureText& t) { return t.raw; }), "\t",
      JoinField(first, [](const TypoCaptureText& t) { return t.keys; }), "\t",
      JoinField(first, [](const TypoCaptureText& t) { return t.reading; }),
      "\t", JoinField(first, [](const TypoCaptureText& t) { return t.shown; }),
      "\t", JoinField(first, converted), "\t",
      JoinField(first, [](const TypoCaptureText& t) { return t.fixes; }), "\t",
      JoinField(first, [](const TypoCaptureText& t) { return t.committed; }),
      "\t", backspaces >= 0 ? absl::StrCat(backspaces) : std::string(), "\t");
  if (second != nullptr) {
    absl::StrAppend(&line, EscapeField(second->raw), "\t",
                    EscapeField(second->keys), "\t",
                    EscapeField(second->reading), "\t",
                    EscapeField(second->shown), "\t", converted(*second), "\t",
                    EscapeField(second->fixes), "\t",
                    EscapeField(second->committed), "\t");
    const absl::Time from =
        first.empty() ? second->commit_time : first.back().commit_time;
    absl::StrAppend(&line,
                    absl::StrFormat("%.1f", absl::ToDoubleSeconds(
                                                second->commit_time - from)));
  } else {
    line.append("\t\t\t\t\t\t\t");
  }
  absl::StrAppend(&line, "\t", EscapeField(note));
  return line;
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
