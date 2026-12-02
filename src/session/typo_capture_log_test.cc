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

class TypoCaptureSessionTest : public ::testing::Test {
 protected:
  // Seconds after the start.
  absl::Time At(double seconds) const {
    return absl::FromUnixSeconds(1796169600) + absl::Seconds(seconds);
  }

  std::string Run(const TypoCaptureStep& step) {
    return capture_.Step(step, absl::UTCTimeZone());
  }

  TypoCaptureStep Base(double seconds) const {
    TypoCaptureStep step;
    step.now = At(seconds);
    step.allowed = true;
    return step;
  }

  // Types the first key of a composition.
  std::string StartComposition(double seconds, const std::string& preedit) {
    TypoCaptureStep step = Base(seconds);
    step.before = State::kPrecomposition;
    step.after = State::kComposition;
    step.key = Key::kOther;
    step.consumed = true;
    step.preedit = preedit;
    return Run(step);
  }

  // Converts with Space.
  std::string Convert(double seconds, const std::string& raw,
                      const std::string& reading, const std::string& shown,
                      const std::string& fixes) {
    TypoCaptureStep step = Base(seconds);
    step.before = State::kComposition;
    step.after = State::kConversion;
    step.key = Key::kOther;
    step.consumed = true;
    step.raw_before = raw;
    step.reading_before = reading;
    step.preedit = shown;
    step.fixes = fixes;
    return Run(step);
  }

  // Commits the conversion with Enter.
  std::string CommitConversion(double seconds, const std::string& raw,
                               const std::string& reading,
                               const std::string& result) {
    TypoCaptureStep step = Base(seconds);
    step.before = State::kConversion;
    step.after = State::kPrecomposition;
    step.key = Key::kOther;
    step.consumed = true;
    step.raw_before = raw;
    step.reading_before = reading;
    step.result = result;
    return Run(step);
  }

  // A key that goes to the application.
  std::string PassedKey(double seconds, Key key) {
    TypoCaptureStep step = Base(seconds);
    step.before = State::kPrecomposition;
    step.after = State::kPrecomposition;
    step.key = key;
    step.consumed = false;
    return Run(step);
  }

  // Types, converts and commits.
  std::string TypeAndCommit(double seconds, const std::string& raw,
                            const std::string& reading,
                            const std::string& shown,
                            const std::string& fixes,
                            const std::string& result) {
    std::string out = StartComposition(seconds, reading.substr(0, 3));
    out += Convert(seconds + 1, raw, reading, shown, fixes);
    out += CommitConversion(seconds + 2, raw, reading, result);
    return out;
  }

  static std::vector<std::string> Fields(const std::string& line) {
    return absl::StrSplit(line, '\t');
  }

  TypoCaptureSession capture_;
};

TEST_F(TypoCaptureSessionTest, RecordsCommitBackspaceAndRetype) {
  EXPECT_EQ(TypeAndCommit(0, "kattekitq", "かってきtq", "買ってきtq",
                          "*買ってきた(かってきた)", "買ってきtq"),
            "");
  EXPECT_EQ(PassedKey(3, Key::kBackspace), "");
  EXPECT_EQ(PassedKey(3.2, Key::kBackspace), "");
  const std::string line = TypeAndCommit(5, "ta", "た", "た", "", "た");
  ASSERT_FALSE(line.empty());
  const std::vector<std::string> fields = Fields(line);
  ASSERT_EQ(fields.size(), 13);
  EXPECT_EQ(fields[0], "2026-12-02 00:00:02");
  EXPECT_EQ(fields[1], "kattekitq");
  EXPECT_EQ(fields[2], "かってきtq");
  EXPECT_EQ(fields[3], "買ってきtq");
  EXPECT_EQ(fields[4], "*買ってきた(かってきた)");
  EXPECT_EQ(fields[5], "買ってきtq");
  EXPECT_EQ(fields[6], "2");
  EXPECT_EQ(fields[7], "ta");
  EXPECT_EQ(fields[8], "た");
  EXPECT_EQ(fields[9], "た");
  EXPECT_EQ(fields[10], "");
  EXPECT_EQ(fields[11], "た");
  EXPECT_EQ(fields[12], "5.0");
}

TEST_F(TypoCaptureSessionTest, NothingWithoutBackspace) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  EXPECT_EQ(TypeAndCommit(4, "inu", "いぬ", "犬", "", "犬"), "");
  EXPECT_EQ(TypeAndCommit(8, "tori", "とり", "鳥", "", "鳥"), "");
}

TEST_F(TypoCaptureSessionTest, LateBackspaceIsNotACorrection) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(32.5, Key::kBackspace);
  EXPECT_EQ(TypeAndCommit(34, "inu", "いぬ", "犬", "", "犬"), "");
}

TEST_F(TypoCaptureSessionTest, OtherKeyCancels) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kBackspace);
  PassedKey(4, Key::kOther);  // e.g. a cursor key
  PassedKey(5, Key::kBackspace);
  EXPECT_EQ(TypeAndCommit(6, "inu", "いぬ", "犬", "", "犬"), "");
}

TEST_F(TypoCaptureSessionTest, ModifierOnlyKeyDoesNotCancel) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kModifierOnly);
  PassedKey(4, Key::kBackspace);
  EXPECT_FALSE(TypeAndCommit(5, "inu", "いぬ", "犬", "", "犬").empty());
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
  EXPECT_EQ(Run(step), "");
  EXPECT_EQ(Convert(5, "inu", "いぬ", "犬", ""), "");
  EXPECT_EQ(CommitConversion(6, "inu", "いぬ", "犬"), "");
}

TEST_F(TypoCaptureSessionTest, ContextChangeCancels) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  TypoCaptureStep step = Base(2.5);
  step.before = State::kPrecomposition;
  step.after = State::kPrecomposition;
  step.context_changed = true;  // e.g. the focus moved
  Run(step);
  PassedKey(3, Key::kBackspace);
  EXPECT_EQ(TypeAndCommit(4, "inu", "いぬ", "犬", "", "犬"), "");
}

TEST_F(TypoCaptureSessionTest, DirectInputCancels) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kBackspace);
  TypoCaptureStep step = Base(3.5);
  step.before = State::kPrecomposition;
  step.after = State::kOther;  // IME off
  Run(step);
  EXPECT_EQ(TypeAndCommit(4, "inu", "いぬ", "犬", "", "犬"), "");
}

TEST_F(TypoCaptureSessionTest, SecondCommitTooLate) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kBackspace);
  StartComposition(10, "い");
  Convert(100, "inu", "いぬ", "犬", "");
  EXPECT_EQ(CommitConversion(123, "inu", "いぬ", "犬"), "");
}

TEST_F(TypoCaptureSessionTest, CommitByTypingOnFinishesThePair) {
  TypeAndCommit(0, "kattrta", "かっtrた", "かっtrた", "", "かっtrた");
  PassedKey(3, Key::kBackspace);
  StartComposition(4, "か");
  Convert(5, "kattera", "かってた", "飼ってた", "");
  // Typing the next word commits the conversion and starts a composition.
  TypoCaptureStep step = Base(6);
  step.before = State::kConversion;
  step.after = State::kComposition;
  step.key = Key::kOther;
  step.consumed = true;
  step.raw_before = "kattera";
  step.reading_before = "かってた";
  step.preedit = "n";
  step.result = "飼ってた";
  const std::string line = Run(step);
  ASSERT_FALSE(line.empty());
  EXPECT_EQ(Fields(line)[11], "飼ってた");
  // The new composition is not a commit to be erased.
  PassedKey(7, Key::kBackspace);
  EXPECT_EQ(CommitConversion(8, "ne", "ね", "ね"), "");
}

TEST_F(TypoCaptureSessionTest, AiUpdateBeforeAnyKeyChangesTheShownConversion) {
  StartComposition(0, "か");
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
  space.consumed = true;
  space.preedit = "勝ってた";
  Run(space);
  ai.now = At(1.7);
  ai.preedit = "刈ってた";
  Run(ai);
  CommitConversion(2, "katteta", "かってた", "勝ってた");
  PassedKey(3, Key::kBackspace);
  const std::string line = TypeAndCommit(4, "katteta", "かってた", "買ってた",
                                         "", "飼ってた");
  ASSERT_FALSE(line.empty());
  EXPECT_EQ(Fields(line)[3], "飼ってた");
  EXPECT_EQ(Fields(line)[5], "勝ってた");
}

TEST_F(TypoCaptureSessionTest, CancelledRetypeKeepsCounting) {
  TypeAndCommit(0, "neko", "ねこ", "猫", "", "猫");
  PassedKey(3, Key::kBackspace);
  StartComposition(4, "い");
  // Escape: back to precomposition without a commit.
  TypoCaptureStep esc = Base(5);
  esc.before = State::kComposition;
  esc.after = State::kPrecomposition;
  esc.key = Key::kOther;
  esc.consumed = true;
  Run(esc);
  PassedKey(6, Key::kBackspace);
  const std::string line = TypeAndCommit(7, "inu", "いぬ", "犬", "", "犬");
  ASSERT_FALSE(line.empty());
  EXPECT_EQ(Fields(line)[6], "2");
}

TEST_F(TypoCaptureSessionTest, CommitWithoutConversion) {
  StartComposition(0, "ねこ");
  TypoCaptureStep step = Base(1);
  step.before = State::kComposition;
  step.after = State::kPrecomposition;
  step.key = Key::kOther;
  step.consumed = true;
  step.raw_before = "neko";
  step.reading_before = "ねこ";
  step.result = "ねこ";
  Run(step);
  PassedKey(2, Key::kBackspace);
  const std::string line = TypeAndCommit(3, "inu", "いぬ", "犬", "", "犬");
  ASSERT_FALSE(line.empty());
  EXPECT_EQ(Fields(line)[3], "ねこ");  // the composition shown
  EXPECT_EQ(Fields(line)[4], "");
}

TEST_F(TypoCaptureSessionTest, PairsChain) {
  TypeAndCommit(0, "a", "あ", "亜", "", "亜");
  PassedKey(3, Key::kBackspace);
  EXPECT_FALSE(TypeAndCommit(4, "i", "い", "胃", "", "胃").empty());
  PassedKey(7, Key::kBackspace);
  const std::string line = TypeAndCommit(8, "u", "う", "鵜", "", "鵜");
  ASSERT_FALSE(line.empty());
  EXPECT_EQ(Fields(line)[5], "胃");
  EXPECT_EQ(Fields(line)[11], "鵜");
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
  EXPECT_EQ(TypeAndCommit(4, "inu", "いぬ", "犬", "", "犬"), "");
}

TEST(FormatTypoCaptureLineTest, EscapesSpecialCharacters) {
  TypoCaptureText first;
  first.raw = "a\tb";
  first.committed = "c\nd\\e\r";
  first.commit_time = absl::FromUnixSeconds(0);
  TypoCaptureText second;
  second.commit_time = absl::FromUnixSeconds(1);
  const std::string line =
      FormatTypoCaptureLine(first, 1, second, absl::UTCTimeZone());
  const std::vector<std::string> fields = absl::StrSplit(line, '\t');
  ASSERT_EQ(fields.size(), 13);
  EXPECT_EQ(fields[1], "a\\tb");
  EXPECT_EQ(fields[5], "c\\nd\\\\e\\r");
  EXPECT_EQ(fields[12], "1.0");
  const std::vector<std::string> header = absl::StrSplit(TypoCaptureHeader(), '\t');
  EXPECT_EQ(header.size(), 13);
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
  const std::string path = dir.path() + "/typo_capture.tsv";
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
                      (dir.path() + "/typo_capture.tsv").c_str()),
            0);
  EXPECT_FALSE(AppendTypoCaptureLine(dir.path(), "line"));
  EXPECT_EQ(ReadAll(other), "keep\n");
}

TEST(AppendTypoCaptureLineTest, RotatesLargeFile) {
  const TempDirectory dir = mozc::testing::MakeTempDirectoryOrDie();
  const std::string path = dir.path() + "/typo_capture.tsv";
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
