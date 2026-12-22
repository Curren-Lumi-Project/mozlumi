// Copyright 2026
// Licensed under the same terms as Mozc.

#include "session/zenz_repeat_check.h"

#include <vector>

#include "testing/gunit.h"

namespace mozc {
namespace session {
namespace {

TEST(ZenzRepeatCheckTest, ChangedWord) {
  EXPECT_EQ(ZenzChangedWord("同期してたら", "動悸してたら"), "動悸");
  EXPECT_EQ(ZenzChangedWord("動悸がした", "同期がした"), "同期");
  // Characters sharing some bytes (動/同, 機/期) are not cut in the middle.
  EXPECT_EQ(ZenzChangedWord("ファイルの動機を", "ファイルの同期を"), "同期");
  EXPECT_EQ(ZenzChangedWord("して高いままで", "してたか今まで"), "たか今");
  EXPECT_EQ(ZenzChangedWord("同じ", "同じ"), "");
}

TEST(ZenzRepeatCheckTest, WordBeforeInTheSentenceIsCut) {
  // 「どうきしてたら｜どうきがしてきた」: the AI made the 2nd one 「同期」 too.
  const std::vector<ZenzRankPart> parts = {
      {0, "どうきしてたら", "同期してたら", "同期してたら", false},
      {1, "どうきがしてきた", "動悸がしてきた", "同期がしてきた", true},
  };
  const std::vector<ZenzRepeatCheck> checks =
      FindZenzRepeatChecks("高域は鋭い、", parts, 4);
  ASSERT_EQ(checks.size(), 1u);
  EXPECT_EQ(checks[0].segment_index, 1u);
  EXPECT_EQ(checks[0].key, "どうきがしてきた");
  EXPECT_EQ(checks[0].mozc_value, "動悸がしてきた");
  EXPECT_EQ(checks[0].ai_value, "同期がしてきた");
  EXPECT_EQ(checks[0].left_context, "してたら");
}

TEST(ZenzRepeatCheckTest, WordInThePrecedingTextIsCut) {
  const std::vector<ZenzRankPart> parts = {
      {0, "どうきがした", "動悸がした", "同期がした", true},
  };
  const std::vector<ZenzRepeatCheck> checks =
      FindZenzRepeatChecks("ファイルの同期をしてたら", parts, 4);
  ASSERT_EQ(checks.size(), 1u);
  EXPECT_EQ(checks[0].left_context, "をしてたら");
}

TEST(ZenzRepeatCheckTest, WordAfterLeavesTheContext) {
  // The AI made the 1st one the same as the 2nd one.
  const std::vector<ZenzRankPart> parts = {
      {0, "どうきしてたら", "同期してたら", "動悸してたら", true},
      {1, "どうきがしてきた", "動悸がしてきた", "動悸がしてきた", false},
  };
  const std::vector<ZenzRepeatCheck> checks =
      FindZenzRepeatChecks("前の文。", parts, 4);
  ASSERT_EQ(checks.size(), 1u);
  EXPECT_EQ(checks[0].segment_index, 0u);
  EXPECT_EQ(checks[0].left_context, "前の文。");
}

TEST(ZenzRepeatCheckTest, NoRepeatNoCheck) {
  const std::vector<ZenzRankPart> parts = {
      {0, "どうきしておいて", "動悸しておいて", "同期しておいて", true},
  };
  EXPECT_TRUE(FindZenzRepeatChecks("データを", parts, 4).empty());
  // A changed word of one character or of hiragana only is not checked.
  const std::vector<ZenzRankPart> short_parts = {
      {0, "きがした", "木がした", "気がした", true},
      {1, "きのせい", "気のせい", "気のせい", false},
      {2, "いって", "行って", "言って", true},
      {3, "きょう", "今日", "きょう", true},
      {4, "きょうも", "きょうも", "きょうも", false},
  };
  EXPECT_TRUE(FindZenzRepeatChecks("", short_parts, 4).empty());
}

TEST(ZenzRepeatCheckTest, ChooseValue) {
  ZenzRepeatCheck check;
  check.key = "どうきがしてきた";
  check.mozc_value = "動機がしてきた";
  check.ai_value = "同期がしてきた";

  // 2026-11-25 20:32: the AI conversion was better than the normal one, and
  // Zenz's own answer without the other word was even better.
  ZenzRepeatCheckScores scores;
  scores.mozc = -22.27;
  scores.ai = -19.82;
  scores.local = -16.73;
  scores.local_value = "動悸がしてきた";
  EXPECT_EQ(ChooseZenzRepeatCheckValue(check, scores, 1.5), "動悸がしてきた");

  // Zenz's own answer is the AI conversion.
  scores.local = -19.82;
  scores.local_value = "同期がしてきた";
  EXPECT_EQ(ChooseZenzRepeatCheckValue(check, scores, 1.5), "同期がしてきた");

  // Not better by the margin: the normal conversion stays.
  scores.mozc = -19.0;
  scores.local = -18.0;
  scores.local_value = "動悸がしてきた";
  EXPECT_EQ(ChooseZenzRepeatCheckValue(check, scores, 1.5), "");

  // Zenz's own answer is the normal conversion.
  scores.mozc = -22.27;
  scores.ai = -23.0;
  scores.local = -22.27;
  scores.local_value = "動機がしてきた";
  EXPECT_EQ(ChooseZenzRepeatCheckValue(check, scores, 1.5), "");

  // The AI job failed; Zenz's own answer is used.
  scores.ai.reset();
  scores.local = -16.73;
  scores.local_value = "動悸がしてきた";
  EXPECT_EQ(ChooseZenzRepeatCheckValue(check, scores, 1.5), "動悸がしてきた");

  // No usable answer of Zenz; the AI conversion is better by the margin.
  scores.ai = -19.82;
  scores.local.reset();
  scores.local_value.clear();
  EXPECT_EQ(ChooseZenzRepeatCheckValue(check, scores, 1.5), "同期がしてきた");
}

TEST(ZenzRepeatCheckTest, LeadingWord) {
  EXPECT_EQ(ZenzLeadingWord("肛門から"), "肛門");
  EXPECT_EQ(ZenzLeadingWord("高校の"), "高校");
  EXPECT_EQ(ZenzLeadingWord("クリニックの"), "クリニック");
  EXPECT_EQ(ZenzLeadingWord("女子高生と"), "女子高生");
  EXPECT_EQ(ZenzLeadingWord("のこと"), "");
}

TEST(ZenzRepeatCheckTest, SameWordBefore) {
  // 2026-11-25 21:32: "高校の肛門" after "みと肛門クリニック"; the normal
  // conversion and the AI agreed.
  const std::vector<ZenzRankPart> parts = {
      {0, "まえにある", "前にある", "前にある", false},
      {1, "こうこうの", "高校の", "高校の", false},
      {2, "こうもんから", "肛門から", "肛門から", false},
  };
  const std::vector<ZenzSameWordCheck> checks =
      FindZenzSameWordChecks("水戸黄門がみと肛門クリニックの", parts, 3);
  ASSERT_EQ(checks.size(), 1u);
  EXPECT_EQ(checks[0].segment_index, 2u);
  EXPECT_EQ(checks[0].key, "こうもんから");
  EXPECT_EQ(checks[0].value, "肛門から");
  EXPECT_EQ(checks[0].word, "肛門");
  EXPECT_EQ(checks[0].left_context, "クリニックの前にある高校の");

  EXPECT_TRUE(IsZenzSameWordAnswer(checks[0], "校門から"));
  EXPECT_FALSE(IsZenzSameWordAnswer(checks[0], "肛門から"));
  EXPECT_FALSE(IsZenzSameWordAnswer(checks[0], "肛門より"));
  EXPECT_FALSE(IsZenzSameWordAnswer(checks[0], "校門"));
  EXPECT_FALSE(IsZenzSameWordAnswer(checks[0], "から"));
}

TEST(ZenzRepeatCheckTest, NoSameWordCheck) {
  const std::vector<ZenzRankPart> parts = {
      {0, "いやほんの", "イヤホンの", "イヤホンの", false},
      {1, "こうもんから", "肛門から", "肛門から", false},
      {2, "どうきが", "動機が", "同期が", true},
  };
  // Katakana only, not before, or changed by the AI.
  EXPECT_TRUE(
      FindZenzSameWordChecks("イヤホンが届いた。同期した。", parts, 3).empty());
}

TEST(ZenzRepeatCheckTest, MaxChecks) {
  const std::vector<ZenzRankPart> parts = {
      {0, "どうきを", "動機を", "同期を", true},
      {1, "どうきが", "動機が", "同期が", true},
      {2, "どうきで", "動機で", "同期で", true},
  };
  const std::vector<ZenzRepeatCheck> checks =
      FindZenzRepeatChecks("", parts, 2);
  ASSERT_EQ(checks.size(), 2u);
  EXPECT_EQ(checks[0].segment_index, 0u);
  // Nothing before the 1st one; the 2nd one is cut after the 1st one.
  EXPECT_EQ(checks[0].left_context, "");
  EXPECT_EQ(checks[1].segment_index, 1u);
  EXPECT_EQ(checks[1].left_context, "を");
}

// Mozlumi (Build 77): an AI answer that writes a kanji segment in kana only
// is not put first.
TEST(ZenzRepeatCheckTest, KanaOnlyAnswer) {
  EXPECT_TRUE(IsZenzKanaOnlyAnswer("夜が", "ヨガ"));
  EXPECT_TRUE(IsZenzKanaOnlyAnswer("明けた", "あけた"));
  EXPECT_TRUE(IsZenzKanaOnlyAnswer("指す", "さす"));
  EXPECT_TRUE(IsZenzKanaOnlyAnswer("買ってんだろうけど", "かってんだろうけど"));
  EXPECT_TRUE(IsZenzKanaOnlyAnswer("後で", "あとで"));
  // Some kanji is kept, or the normal conversion has no kanji.
  EXPECT_FALSE(IsZenzKanaOnlyAnswer("日本を", "に本を"));
  EXPECT_FALSE(IsZenzKanaOnlyAnswer("公開した", "後悔した"));
  EXPECT_FALSE(IsZenzKanaOnlyAnswer("三年", "3年"));
  EXPECT_FALSE(IsZenzKanaOnlyAnswer("かける", "駆ける"));
  EXPECT_FALSE(IsZenzKanaOnlyAnswer("一位", "1位"));
  // Not a change.
  EXPECT_FALSE(IsZenzKanaOnlyAnswer("夜が", "夜が"));
  EXPECT_FALSE(IsZenzKanaOnlyAnswer("夜が", ""));
}

TEST(ZenzRepeatCheckTest, EqualNumbersAreNotKanaOnlyAnswers) {
  EXPECT_FALSE(IsZenzKanaOnlyAnswerKeptOut("いち", "一", "1", 19.25));
  EXPECT_FALSE(IsZenzKanaOnlyAnswerKeptOut("にせんご", "二千五", "2005", 34.07));
  EXPECT_TRUE(IsZenzKanaOnlyAnswerKeptOut("いち", "一", "2", 19.25));
  EXPECT_TRUE(IsZenzKanaOnlyAnswerKeptOut("にせんご", "二千五", "25", 34.07));
  EXPECT_TRUE(IsZenzKanaOnlyAnswerKeptOut(
      "さかいに、きたぱらだ、みなみ", "境に、北パラダ、南",
      "サカイニ、キタパラダ、ミナミ", 20.0));
}

TEST(ZenzRepeatCheckTest, KanaOnlyAnswerKeptOut) {
  // The reading itself, and the AI is sure (eval/kayo-20261205).
  EXPECT_FALSE(
      IsZenzKanaOnlyAnswerKeptOut("かよって", "通って", "かよって", 7.52));
  EXPECT_FALSE(
      IsZenzKanaOnlyAnswerKeptOut("かよって", "通って", "かよって", 3.0));
  // Not sure enough.
  EXPECT_TRUE(
      IsZenzKanaOnlyAnswerKeptOut("かよって", "通って", "かよって", 2.99));
  EXPECT_TRUE(IsZenzKanaOnlyAnswerKeptOut("さす", "指す", "さす", 1.45));
  EXPECT_TRUE(IsZenzKanaOnlyAnswerKeptOut(
      "かってんだろうけど", "買ってんだろうけど", "かってんだろうけど", 0.12));
  // Not the reading (katakana).
  EXPECT_TRUE(IsZenzKanaOnlyAnswerKeptOut("よがあけた", "夜が明けた",
                                          "ヨガあけた", 6.46));
  EXPECT_TRUE(IsZenzKanaOnlyAnswerKeptOut("よが", "夜が", "ヨガ", 10.0));
  // Not a kana-only answer: not kept out here.
  EXPECT_FALSE(
      IsZenzKanaOnlyAnswerKeptOut("こうかいした", "公開した", "後悔した", 0.0));
  EXPECT_FALSE(IsZenzKanaOnlyAnswerKeptOut("さんねん", "三年", "3年", 0.0));
  // 1.3.7 Build 103: the reading is not put first while a typo fix is a
  // candidate, however sure the AI is.
  EXPECT_FALSE(
      IsZenzKanaOnlyAnswerKeptOut("すんかい", "寸会", "すんかい", 3.76));
  EXPECT_TRUE(IsZenzKanaOnlyAnswerKeptOut("すんかい", "寸会", "すんかい", 3.76,
                                          /*typo_fix_offered=*/true));
  EXPECT_TRUE(IsZenzKanaOnlyAnswerKeptOut("かよって", "通って", "かよって",
                                          13.76, /*typo_fix_offered=*/true));
  // An answer with kanji is not kept out here, with or without a fix.
  EXPECT_FALSE(IsZenzKanaOnlyAnswerKeptOut("こうかいした", "公開した",
                                           "後悔した", 0.0,
                                           /*typo_fix_offered=*/true));
}

TEST(ZenzRepeatCheckTest, ChangesKanaOnly) {
  // "学校" -> "がっこう": no badge of its own.
  const std::vector<ZenzRankPart> kana = {
      {0, "がっこう", "学校", "がっこう", true}};
  EXPECT_TRUE(AreZenzChangesKanaOnly(kana));
  // An unchanged segment does not count.
  const std::vector<ZenzRankPart> kana_after_unchanged = {
      {0, "きょうは", "今日は", "今日は", false},
      {1, "がっこう", "学校", "がっこう", true}};
  EXPECT_TRUE(AreZenzChangesKanaOnly(kana_after_unchanged));
  // Another changed segment with kanji keeps the badge.
  const std::vector<ZenzRankPart> kana_and_kanji = {
      {0, "がっこう", "学校", "がっこう", true},
      {1, "こうかいした", "公開した", "後悔した", true}};
  EXPECT_FALSE(AreZenzChangesKanaOnly(kana_and_kanji));
  const std::vector<ZenzRankPart> kanji = {
      {0, "こうかいした", "公開した", "後悔した", true}};
  EXPECT_FALSE(AreZenzChangesKanaOnly(kanji));
  // No change.
  const std::vector<ZenzRankPart> unchanged = {
      {0, "がっこう", "学校", "学校", false}};
  EXPECT_FALSE(AreZenzChangesKanaOnly(unchanged));
  EXPECT_FALSE(AreZenzChangesKanaOnly(std::vector<ZenzRankPart>()));
}

TEST(ZenzRepeatCheckTest, RankPromoteMarginOfShortReading) {
  // Readings of 1 to 3 characters need 0.5 more.
  EXPECT_DOUBLE_EQ(ZenzRankPromoteMargin(0.5, "き"), 1.0);
  EXPECT_DOUBLE_EQ(ZenzRankPromoteMargin(0.5, "はし"), 1.0);
  EXPECT_DOUBLE_EQ(ZenzRankPromoteMargin(0.5, "かんじ"), 1.0);
  // The settings keep their difference (strong 0.3, weak 1.5).
  EXPECT_DOUBLE_EQ(ZenzRankPromoteMargin(0.3, "はし"), 0.8);
  EXPECT_DOUBLE_EQ(ZenzRankPromoteMargin(1.5, "はし"), 2.0);
  // Longer readings, and no reading, are not changed.
  EXPECT_DOUBLE_EQ(ZenzRankPromoteMargin(0.5, "かんじを"), 0.5);
  EXPECT_DOUBLE_EQ(ZenzRankPromoteMargin(0.5, "きょうはいいてんき"), 0.5);
  EXPECT_DOUBLE_EQ(ZenzRankPromoteMargin(0.5, ""), 0.5);
}

TEST(ZenzRepeatCheckTest, AiFirstUnseenAtCommit) {
  // The Enter right after the AI conversion went first.
  EXPECT_TRUE(IsAiFirstUnseenAtCommit(0, 1));
  EXPECT_TRUE(IsAiFirstUnseenAtCommit(82, 1));
  EXPECT_TRUE(IsAiFirstUnseenAtCommit(248, 1));
  EXPECT_TRUE(IsAiFirstUnseenAtCommit(299, 1));
  // Late enough to have been seen.
  EXPECT_FALSE(IsAiFirstUnseenAtCommit(300, 1));
  EXPECT_FALSE(IsAiFirstUnseenAtCommit(341, 1));
  EXPECT_FALSE(IsAiFirstUnseenAtCommit(5000, 1));
  // Another key came between (the focus moved, or a letter was typed).
  EXPECT_FALSE(IsAiFirstUnseenAtCommit(100, 2));
  // No key: the application committed it.
  EXPECT_FALSE(IsAiFirstUnseenAtCommit(100, 0));
  // The clock went back.
  EXPECT_FALSE(IsAiFirstUnseenAtCommit(-1, 1));
}

}  // namespace
}  // namespace session
}  // namespace mozc
