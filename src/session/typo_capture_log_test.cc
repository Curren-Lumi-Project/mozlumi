#include "session/typo_capture_log.h"

#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "base/file/temp_dir.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace session {
namespace {

using State = TypoCaptureState;
using Key = TypoCaptureKey;

// Columns of typo_capture_v2.tsv.
enum Column {
  kTime = 0,
  kKind,
  kRaw1,
  kKeys1,
  kReading1,
  kShown1,
  kConverted1,
  kFixes1,
  kCommit1,
  kBackspaces,
  kRaw2,
  kKeys2,
  kReading2,
  kShown2,
  kConverted2,
  kFixes2,
  kCommit2,
  kSeconds,
  kNote,
  kColumns,
};

std::vector<std::string> Fields(const std::string& line) {
  return absl::StrSplit(line, '\t');
}

class TypoCaptureSessionTest : public ::testing::Test {
 protected:
  // Seconds after the start.
  absl::Time At(double seconds) const {
    return absl::FromUnixSeconds(1796169600) + absl::Seconds(seconds);
  }

  // Runs a step and keeps the lines.
  void Run(const TypoCaptureStep& step) {
    for (std::string& line : capture_.Step(step, absl::UTCTimeZone())) {
      lines_.push_back(std::move(line));
    }
  }

  TypoCaptureStep Base(double seconds) const {
    TypoCaptureStep step;
    step.now = At(seconds);
    step.allowed = true;
    return step;
  }

  // Types the first key of a composition.
  void StartComposition(double seconds, const std::string& key_text,
                        const std::string& preedit) {
    TypoCaptureStep step = Base(seconds);
    step.before = State::kPrecomposition;
    step.after = State::kComposition;
    step.key = Key::kOther;
    step.key_text = key_text;
    step.consumed = true;
    step.preedit = preedit;
    Run(step);
  }

  // Types a key in the composition (Backspace too).
  void TypeKey(double seconds, const std::string& key_text,
               const std::string& preedit) {
    TypoCaptureStep step = Base(seconds);
    step.before = State::kComposition;
    step.after = State::kComposition;
    step.key = key_text == "⌫" ? Key::kBackspace : Key::kOther;
    step.key_text = key_text;
    step.consumed = true;
    step.preedit = preedit;
    Run(step);
  }

  // Backspace or Escape back to precomposition without a commit.
  void CancelComposition(double seconds, const std::string& key_text) {
    TypoCaptureStep step = Base(seconds);
    step.before = State::kComposition;
    step.after = State::kPrecomposition;
    step.key = key_text == "⌫" ? Key::kBackspace : Key::kOther;
    step.key_text = key_text;
    step.consumed = true;
    Run(step);
  }

  // Converts with Space.
  void Convert(double seconds, const std::string& raw,
               const std::string& reading, const std::string& shown,
               const std::string& fixes) {
    TypoCaptureStep step = Base(seconds);
    step.before = State::kComposition;
    step.after = State::kConversion;
    step.key = Key::kOther;
    step.key_text = "␣";
    step.consumed = true;
    step.raw_before = raw;
    step.reading_before = reading;
    step.preedit = shown;
    step.fixes = fixes;
    Run(step);
  }

  // Commits with Enter.
  void Commit(double seconds, State before, const std::string& raw,
              const std::string& reading, const std::string& result) {
    TypoCaptureStep step = Base(seconds);
    step.before = before;
    step.after = State::kPrecomposition;
    step.key = Key::kOther;
    step.key_text = "⏎";
    step.consumed = true;
    step.raw_before = raw;
    step.reading_before = reading;
    step.result = result;
    Run(step);
  }

  // A key that goes to the application.
  void PassedKey(double seconds, Key key) {
    TypoCaptureStep step = Base(seconds);
    step.before = State::kPrecomposition;
    step.after = State::kPrecomposition;
    step.key = key;
    step.key_text = key == Key::kBackspace ? "⌫" : "·";
    step.consumed = false;
    Run(step);
  }

  // Types (first key only), converts and commits.
  void TypeAndCommit(double seconds, const std::string& raw,
                     const std::string& reading, const std::string& shown,
                     const std::string& fixes, const std::string& result) {
    StartComposition(seconds, raw.substr(0, 1), reading.substr(0, 3));
    Convert(seconds + 1, raw, reading, shown, fixes);
    Commit(seconds + 2, State::kConversion, raw, reading, result);
  }

  std::vector<std::string> Kinds() const {
    std::vector<std::string> kinds;
    for (const std::string& line : lines_) {
      kinds.push_back(Fields(line)[kKind]);
    }
    return kinds;
  }

  TypoCaptureSession capture_;
  std::vector<std::string> lines_;
};

TEST_F(TypoCaptureSessionTest, RecordsCommitBackspaceAndRetype) {
  TypeAndCommit(0, "kattekitq", "かってきtq", "買ってきtq",
                "*買ってきた(かってきた)", "買ってきtq");
  PassedKey(3, Key::kBackspace);
  PassedKey(3.2, Key::kBackspace);
  EXPECT_TRUE(lines_.empty());
  TypeAndCommit(5, "ta", "た", "た", "", "た");
  ASSERT_EQ(lines_.size(), 1);
  const std::vector<std::string> f = Fields(lines_[0]);
  ASSERT_EQ(f.size(), kColumns);
  EXPECT_EQ(f[kTime], "2026-12-02 00:00:02");
  EXPECT_EQ(f[kKind], "bs_retype");
  EXPECT_EQ(f[kRaw1], "kattekitq");
  EXPECT_EQ(f[kKeys1], "k␣⏎");
  EXPECT_EQ(f[kReading1], "かってきtq");
  EXPECT_EQ(f[kShown1], "買ってきtq");
  EXPECT_EQ(f[kConverted1], "1");
  EXPECT_EQ(f[kFixes1], "*買ってきた(かってきた)");
  EXPECT_EQ(f[kCommit1], "買ってきtq");
  EXPECT_EQ(f[kBackspaces], "2");
  EXPECT_EQ(f[kRaw2], "ta");
  EXPECT_EQ(f[kKeys2], "t␣⏎");
  EXPECT_EQ(f[kReading2], "た");
  EXPECT_EQ(f[kShown2], "た");
  EXPECT_EQ(f[kConverted2], "1");
  EXPECT_EQ(f[kFixes2], "");
  EXPECT_EQ(f[kCommit2], "た");
  EXPECT_EQ(f[kSeconds], "5.0");
  EXPECT_EQ(f[kNote], "");
}

TEST_F(TypoCaptureSessionTest, NothingWithoutBackspace) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  TypeAndCommit(4, "inu", "いぬ", "犬", "", "犬");
  TypeAndCommit(8, "tori", "とり", "鳥", "", "鳥");
  EXPECT_TRUE(lines_.empty());
}

TEST_F(TypoCaptureSessionTest, LateBackspaceIsSkipped) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(32.5, Key::kBackspace);
  PassedKey(33, Key::kBackspace);  // only one skip line
  TypeAndCommit(34, "inu", "いぬ", "犬", "", "犬");
  ASSERT_EQ(lines_.size(), 1);
  const std::vector<std::string> f = Fields(lines_[0]);
  ASSERT_EQ(f.size(), kColumns);
  EXPECT_EQ(f[kKind], "skip");
  EXPECT_EQ(f[kNote], "late_backspace");
  EXPECT_EQ(f[kRaw1], "");
  EXPECT_EQ(f[kCommit1], "");
}

TEST_F(TypoCaptureSessionTest, OtherKeyCancels) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kBackspace);
  PassedKey(4, Key::kOther);  // e.g. a cursor key
  PassedKey(5, Key::kBackspace);
  TypeAndCommit(6, "inu", "いぬ", "犬", "", "犬");
  ASSERT_EQ(lines_.size(), 1);
  EXPECT_EQ(Fields(lines_[0])[kKind], "skip");
  EXPECT_EQ(Fields(lines_[0])[kNote], "other_key");
}

TEST_F(TypoCaptureSessionTest, OtherKeyWithoutBackspaceIsSilent) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kOther);
  PassedKey(4, Key::kBackspace);
  TypeAndCommit(5, "inu", "いぬ", "犬", "", "犬");
  EXPECT_TRUE(lines_.empty());
}

TEST_F(TypoCaptureSessionTest, ModifierOnlyKeyDoesNotCancel) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kModifierOnly);
  PassedKey(4, Key::kBackspace);
  TypeAndCommit(5, "inu", "いぬ", "犬", "", "犬");
  ASSERT_EQ(lines_.size(), 1);
  EXPECT_EQ(Fields(lines_[0])[kKind], "bs_retype");
}

TEST_F(TypoCaptureSessionTest, NotAllowedInputIsNotRecorded) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kBackspace);
  TypoCaptureStep step = Base(4);
  step.before = State::kPrecomposition;
  step.after = State::kComposition;
  step.key = Key::kOther;
  step.consumed = true;
  step.allowed = false;  // e.g. a password field
  Run(step);
  step = Base(6);
  step.before = State::kConversion;
  step.after = State::kPrecomposition;
  step.key = Key::kOther;
  step.consumed = true;
  step.allowed = false;
  step.raw_before = "inu";
  step.result = "犬";
  Run(step);
  ASSERT_EQ(lines_.size(), 1);
  const std::vector<std::string> f = Fields(lines_[0]);
  EXPECT_EQ(f[kKind], "skip");
  EXPECT_EQ(f[kNote], "not_allowed");
  EXPECT_EQ(lines_[0].find("犬"), std::string::npos);
  EXPECT_EQ(lines_[0].find("inu"), std::string::npos);
}

TEST_F(TypoCaptureSessionTest, ContextChangeCancels) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(2.2, Key::kBackspace);
  TypoCaptureStep step = Base(2.5);
  step.before = State::kPrecomposition;
  step.after = State::kPrecomposition;
  step.context_changed = true;  // e.g. the focus moved
  Run(step);
  PassedKey(3, Key::kBackspace);
  TypeAndCommit(4, "inu", "いぬ", "犬", "", "犬");
  ASSERT_EQ(lines_.size(), 1);
  EXPECT_EQ(Fields(lines_[0])[kNote], "context_change");
}

TEST_F(TypoCaptureSessionTest, DirectInputCancels) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kBackspace);
  TypoCaptureStep step = Base(3.5);
  step.before = State::kPrecomposition;
  step.after = State::kOther;  // IME off
  Run(step);
  TypeAndCommit(4, "inu", "いぬ", "犬", "", "犬");
  ASSERT_EQ(lines_.size(), 1);
  EXPECT_EQ(Fields(lines_[0])[kNote], "context_change");
}

TEST_F(TypoCaptureSessionTest, RetypeTooLate) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kBackspace);
  StartComposition(10, "i", "い");
  Convert(100, "inu", "いぬ", "犬", "");
  Commit(124, State::kConversion, "inu", "いぬ", "犬");
  ASSERT_EQ(lines_.size(), 1);
  EXPECT_EQ(Fields(lines_[0])[kNote], "late_retype");
}

TEST_F(TypoCaptureSessionTest, CommitByTypingOnFinishesThePair) {
  TypeAndCommit(0, "kattrta", "かっtrた", "かっtrた", "", "かっtrた");
  PassedKey(3, Key::kBackspace);
  StartComposition(4, "k", "k");
  Convert(5, "kattera", "かってた", "飼ってた", "");
  // Typing the next word commits the conversion and starts a composition.
  TypoCaptureStep step = Base(6);
  step.before = State::kConversion;
  step.after = State::kComposition;
  step.key = Key::kOther;
  step.key_text = "n";
  step.consumed = true;
  step.raw_before = "kattera";
  step.reading_before = "かってた";
  step.preedit = "n";
  step.result = "飼ってた";
  Run(step);
  ASSERT_EQ(lines_.size(), 1);
  const std::vector<std::string> f = Fields(lines_[0]);
  EXPECT_EQ(f[kCommit2], "飼ってた");
  EXPECT_EQ(f[kKeys2], "k␣");  // "n" belongs to the next composition
  // The next composition is committed with its own keys.
  TypeKey(6.5, "e", "ね");
  Commit(7, State::kComposition, "ne", "ね", "ね");
  EXPECT_EQ(lines_.size(), 1);
}

TEST_F(TypoCaptureSessionTest, AiUpdateBeforeAnyKeyChangesTheShownConversion) {
  StartComposition(0, "k", "k");
  Convert(1, "katteta", "かってた", "買ってた", "");
  TypoCaptureStep ai = Base(1.2);
  ai.before = State::kConversion;
  ai.after = State::kConversion;
  ai.ai_update = true;
  ai.preedit = "飼ってた";
  Run(ai);
  // Space again: the second candidate. Then the AI must not change the shown.
  TypoCaptureStep space = Base(1.5);
  space.before = State::kConversion;
  space.after = State::kConversion;
  space.key = Key::kOther;
  space.key_text = "␣";
  space.consumed = true;
  space.preedit = "勝ってた";
  Run(space);
  ai.now = At(1.7);
  ai.preedit = "刈ってた";
  Run(ai);
  Commit(2, State::kConversion, "katteta", "かってた", "勝ってた");
  PassedKey(3, Key::kBackspace);
  TypeAndCommit(4, "katteta", "かってた", "買ってた", "", "飼ってた");
  ASSERT_EQ(lines_.size(), 1);
  const std::vector<std::string> f = Fields(lines_[0]);
  EXPECT_EQ(f[kShown1], "飼ってた");
  EXPECT_EQ(f[kCommit1], "勝ってた");
  EXPECT_EQ(f[kKeys1], "k␣␣⏎");
}

TEST_F(TypoCaptureSessionTest, ShownFallsBackToTheLastText) {
  // The conversion was shown without a preedit in that step.
  StartComposition(0, "h", "h");
  Convert(1, "hito", "ひと", "", "");
  TypoCaptureStep next = Base(1.5);
  next.before = State::kConversion;
  next.after = State::kConversion;
  next.key = Key::kOther;
  next.key_text = "␣";
  next.consumed = true;
  next.preedit = "人";
  Run(next);
  Commit(2, State::kConversion, "hito", "ひと", "人");
  PassedKey(3, Key::kBackspace);
  TypeAndCommit(4, "hito", "ひと", "人", "", "人");
  ASSERT_EQ(lines_.size(), 1);
  EXPECT_EQ(Fields(lines_[0])[kShown1], "人");
}

TEST_F(TypoCaptureSessionTest, CancelledRetypeKeepsCounting) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kBackspace);
  StartComposition(4, "i", "い");
  CancelComposition(5, "⎋");
  PassedKey(6, Key::kBackspace);
  TypeAndCommit(7, "inu", "いぬ", "犬", "", "犬");
  ASSERT_EQ(lines_.size(), 1);
  EXPECT_EQ(Fields(lines_[0])[kBackspaces], "2");
}

TEST_F(TypoCaptureSessionTest, CommitWithoutConversion) {
  StartComposition(0, "d", "d");
  TypeKey(0.5, "a", "だkら");
  Commit(1, State::kComposition, "dakra", "だkら", "だｋら");
  PassedKey(2, Key::kBackspace);
  PassedKey(2.1, Key::kBackspace);
  StartComposition(3, "k", "k");
  Commit(4, State::kComposition, "kara", "から", "から");
  ASSERT_EQ(lines_.size(), 1);
  const std::vector<std::string> f = Fields(lines_[0]);
  EXPECT_EQ(f[kShown1], "だkら");  // the composition shown
  EXPECT_EQ(f[kConverted1], "0");
  EXPECT_EQ(f[kFixes1], "");
  EXPECT_EQ(f[kConverted2], "0");
}

TEST_F(TypoCaptureSessionTest, TypedOnThenErasedKeepsTheCommit) {
  // Commit, type one more letter, notice the typo, erase the letter and the
  // end of the commit, type again.
  TypeAndCommit(0, "kyou", "きょう", "今日", "", "今日");
  StartComposition(3, "h", "h");
  CancelComposition(4, "⌫");
  PassedKey(5, Key::kBackspace);
  PassedKey(5.2, Key::kBackspace);
  TypeAndCommit(6, "kinou", "きのう", "昨日", "", "昨日");
  ASSERT_EQ(lines_.size(), 1);
  const std::vector<std::string> f = Fields(lines_[0]);
  EXPECT_EQ(f[kKind], "bs_retype");
  EXPECT_EQ(f[kCommit1], "今日");
  EXPECT_EQ(f[kBackspaces], "2");
  EXPECT_EQ(f[kCommit2], "昨日");
}

TEST_F(TypoCaptureSessionTest, ChainOfCommits) {
  // The typo is in the first commit; the user typed on before noticing.
  TypeAndCommit(0, "watasihq", "わたしhq", "私hq", "", "私hq");
  TypeAndCommit(3, "kyou", "きょう", "今日", "", "今日");
  TypeAndCommit(6, "ikimasu", "いきます", "行きます", "", "行きます");
  TypeAndCommit(9, "yo", "よ", "よ", "", "よ");
  PassedKey(12, Key::kBackspace);
  for (int i = 0; i < 8; ++i) {
    PassedKey(12.1 + i * 0.1, Key::kBackspace);
  }
  TypeAndCommit(14, "kyouikimasuyo", "きょういきますよ", "今日行きますよ", "",
                "今日行きますよ");
  ASSERT_EQ(lines_.size(), 1);
  const std::vector<std::string> f = Fields(lines_[0]);
  // The last 3 commits.
  EXPECT_EQ(f[kRaw1], "kyou ¦ ikimasu ¦ yo");
  EXPECT_EQ(f[kCommit1], "今日 ¦ 行きます ¦ よ");
  EXPECT_EQ(f[kConverted1], "1 ¦ 1 ¦ 1");
  EXPECT_EQ(f[kBackspaces], "9");
  EXPECT_EQ(f[kTime], "2026-12-02 00:00:11");
  EXPECT_EQ(f[kSeconds], "5.0");
}

TEST_F(TypoCaptureSessionTest, OldCommitsAreNotChained) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  TypeAndCommit(200, "inu", "いぬ", "犬", "", "犬");
  PassedKey(203, Key::kBackspace);
  TypeAndCommit(204, "tori", "とり", "鳥", "", "鳥");
  ASSERT_EQ(lines_.size(), 1);
  EXPECT_EQ(Fields(lines_[0])[kCommit1], "犬");
}

TEST_F(TypoCaptureSessionTest, BackspaceInsideTheComposition) {
  StartComposition(0, "d", "d");
  TypeKey(0.1, "a", "だ");
  TypeKey(0.2, "k", "だk");
  TypeKey(0.3, "r", "だkr");
  TypeKey(0.4, "⌫", "だk");
  TypeKey(0.5, "a", "だか");
  TypeKey(0.6, "r", "だかr");
  TypeKey(0.7, "a", "だから");
  Commit(1, State::kComposition, "dakara", "だから", "だから");
  ASSERT_EQ(lines_.size(), 1);
  const std::vector<std::string> f = Fields(lines_[0]);
  EXPECT_EQ(f[kKind], "in_composition");
  EXPECT_EQ(f[kKeys1], "dakr⌫ara⏎");
  EXPECT_EQ(f[kRaw1], "dakara");
  EXPECT_EQ(f[kCommit1], "だから");
  EXPECT_EQ(f[kBackspaces], "");
  EXPECT_EQ(f[kRaw2], "");
}

TEST_F(TypoCaptureSessionTest, BackspaceInsideTheRetypeIsInTheSameLine) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kBackspace);
  StartComposition(4, "i", "い");
  TypeKey(4.1, "m", "いm");
  TypeKey(4.2, "⌫", "い");
  TypeKey(4.3, "n", "いn");
  TypeKey(4.4, "u", "いぬ");
  Commit(5, State::kComposition, "inu", "いぬ", "いぬ");
  ASSERT_EQ(lines_.size(), 1);
  const std::vector<std::string> f = Fields(lines_[0]);
  EXPECT_EQ(f[kKind], "bs_retype");
  EXPECT_EQ(f[kKeys2], "im⌫nu⏎");
}

TEST_F(TypoCaptureSessionTest, EnterFix) {
  // Enter on "だkら" shows the fixes.
  StartComposition(0, "d", "だkら");
  TypoCaptureStep offer = Base(1);
  offer.before = State::kComposition;
  offer.after = State::kConversion;
  offer.key = Key::kOther;
  offer.key_text = "⏎";
  offer.consumed = true;
  offer.enter_fix_offer = true;
  offer.preedit = "だから";
  offer.fixes = "だから(補正) | だきら(補正) | だｋら(入力のまま)";
  offer.enter_fix_values = {"だから", "だきら"};
  offer.enter_fix_typed = "だｋら";
  Run(offer);
  Commit(2, State::kConversion, "dakra", "だkら", "だから");
  ASSERT_EQ(lines_.size(), 1);
  std::vector<std::string> f = Fields(lines_[0]);
  EXPECT_EQ(f[kKind], "enter_fix");
  EXPECT_EQ(f[kNote], "first");
  EXPECT_EQ(f[kFixes1], "だから(補正) | だきら(補正) | だｋら(入力のまま)");
  EXPECT_EQ(f[kCommit1], "だから");
  EXPECT_EQ(f[kKeys1], "d⏎⏎");

  // Escape, then Enter commits as typed.
  StartComposition(10, "d", "だkら");
  offer.now = At(11);
  Run(offer);
  TypoCaptureStep esc = Base(12);
  esc.before = State::kConversion;
  esc.after = State::kComposition;
  esc.key = Key::kOther;
  esc.key_text = "⎋";
  esc.consumed = true;
  esc.preedit = "だkら";
  Run(esc);
  Commit(13, State::kComposition, "dakra", "だkら", "だｋら");
  ASSERT_EQ(lines_.size(), 2);
  f = Fields(lines_[1]);
  EXPECT_EQ(f[kKind], "enter_fix");
  EXPECT_EQ(f[kNote], "typed");
  EXPECT_EQ(f[kConverted1], "0");
}

TEST_F(TypoCaptureSessionTest, SpaceInPrecompositionIsNotAComposition) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  TypoCaptureStep space = Base(2.5);
  space.before = State::kPrecomposition;
  space.after = State::kPrecomposition;
  space.key = Key::kOther;
  space.consumed = true;
  space.result = "　";
  Run(space);
  PassedKey(3, Key::kBackspace);
  TypeAndCommit(4, "inu", "いぬ", "犬", "", "犬");
  EXPECT_TRUE(lines_.empty());
}

TEST(FormatTypoCaptureLineTest, EscapesSpecialCharacters) {
  TypoCaptureText first;
  first.raw = "a\tb";
  first.committed = "c\nd\\e\r";
  first.commit_time = absl::FromUnixSeconds(0);
  TypoCaptureText second;
  second.commit_time = absl::FromUnixSeconds(1);
  const std::string line =
      FormatTypoCaptureLine("bs_retype", {first}, 1, &second, "",
                            first.commit_time, absl::UTCTimeZone());
  const std::vector<std::string> f = Fields(line);
  ASSERT_EQ(f.size(), kColumns);
  EXPECT_EQ(f[kRaw1], "a\\tb");
  EXPECT_EQ(f[kCommit1], "c\\nd\\\\e\\r");
  EXPECT_EQ(f[kSeconds], "1.0");
  EXPECT_EQ(Fields(TypoCaptureHeader()).size(), kColumns);
  const std::vector<std::string> skip = Fields(FormatTypoCaptureLine(
      "skip", {}, -1, nullptr, "other_key", first.commit_time,
      absl::UTCTimeZone()));
  ASSERT_EQ(skip.size(), kColumns);
  EXPECT_EQ(skip[kNote], "other_key");
}

std::string ReadAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

TEST(AppendTypoCaptureLineTest, WritesHeaderOnceWithOwnerOnlyMode) {
  const TempDirectory dir = mozc::testing::MakeTempDirectoryOrDie();
  ASSERT_TRUE(AppendTypoCaptureLine(dir.path(), "line1"));
  ASSERT_TRUE(AppendTypoCaptureLine(dir.path(), "line2"));
  const std::string path = dir.path() + "/typo_capture_v2.tsv";
  EXPECT_EQ(ReadAll(path), TypoCaptureHeader() + "\nline1\nline2\n");
  struct stat st;
  ASSERT_EQ(::stat(path.c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 0777, 0600);
}

TEST(AppendTypoCaptureLineTest, DoesNotFollowSymbolicLink) {
  const TempDirectory dir = mozc::testing::MakeTempDirectoryOrDie();
  const std::string other = dir.path() + "/other.txt";
  { std::ofstream(other) << "keep\n"; }
  ASSERT_EQ(::symlink(other.c_str(),
                      (dir.path() + "/typo_capture_v2.tsv").c_str()),
            0);
  EXPECT_FALSE(AppendTypoCaptureLine(dir.path(), "line"));
  EXPECT_EQ(ReadAll(other), "keep\n");
}

TEST(AppendTypoCaptureLineTest, RotatesLargeFile) {
  const TempDirectory dir = mozc::testing::MakeTempDirectoryOrDie();
  const std::string path = dir.path() + "/typo_capture_v2.tsv";
  {
    std::ofstream out(path, std::ios::binary);
    out << std::string(kTypoCaptureMaxBytes + 1, 'x');
  }
  ASSERT_TRUE(AppendTypoCaptureLine(dir.path(), "new"));
  EXPECT_EQ(ReadAll(path), TypoCaptureHeader() + "\nnew\n");
  EXPECT_EQ(ReadAll(path + ".1").size(),
            static_cast<size_t>(kTypoCaptureMaxBytes) + 1);
}

TEST(AppendTypoCaptureLineTest, EmptyDirectoryWritesNothing) {
  EXPECT_FALSE(AppendTypoCaptureLine("", "line"));
}

}  // namespace
}  // namespace session
}  // namespace mozc
