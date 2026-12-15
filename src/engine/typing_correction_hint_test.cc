#include "engine/typing_correction_hint.h"

#include "testing/gunit.h"

namespace mozc {
namespace engine {
namespace {

TEST(TypingCorrectionHintTest, ShortFixIsShownWhole) {
  EXPECT_EQ(TypingCorrectionHint("さかなえおたべる", "魚を食べる"),
            "魚を食べる");
  EXPECT_EQ(TypingCorrectionHint("電ひゃ", "電車"), "電車");
}

TEST(TypingCorrectionHintTest, NothingToShow) {
  EXPECT_EQ(TypingCorrectionHint("魚を食べる", "魚を食べる"), "");
  EXPECT_EQ(TypingCorrectionHint("さかなえおたべる", ""), "");
}

TEST(TypingCorrectionHintTest, LongFixAroundTheChange) {
  // 17 characters; the change at the 8th.
  EXPECT_EQ(TypingCorrectionHint("今日は朝から電ひゃで会社に行きました",
                                 "今日は朝から電車で会社に行きました"),
            "…ら電車で会社に行きま…");
}

TEST(TypingCorrectionHintTest, LongFixChangedAtTheBeginning) {
  EXPECT_EQ(TypingCorrectionHint("伝車で会社に行って朝から仕事をしました",
                                 "電車で会社に行って朝から仕事をしました"),
            "電車で会社に行って朝か…");
}

TEST(TypingCorrectionHintTest, LongFixChangedAtTheEnd) {
  EXPECT_EQ(TypingCorrectionHint("今日は朝から会社に行って仕事をしまいた",
                                 "今日は朝から会社に行って仕事をしました"),
            "…に行って仕事をしました");
}

}  // namespace
}  // namespace engine
}  // namespace mozc
