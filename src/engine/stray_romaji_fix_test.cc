#include "engine/stray_romaji_fix.h"

#include <algorithm>
#include <string>
#include <vector>

#include "testing/gunit.h"

namespace mozc {
namespace engine {
namespace {

bool HasEdit(const std::vector<StrayRomajiEdit>& edits,
             const std::string& romaji) {
  return std::any_of(edits.begin(), edits.end(),
                     [&](const StrayRomajiEdit& e) { return e.romaji == romaji; });
}

size_t IndexOf(const std::vector<StrayRomajiEdit>& edits,
               const std::string& romaji) {
  for (size_t i = 0; i < edits.size(); ++i) {
    if (edits[i].romaji == romaji) {
      return i;
    }
  }
  return edits.size();
}

TEST(StrayRomajiFixTest, PreservedLatinPrefixMayChangeWidth) {
  EXPECT_FALSE(HasExpandedLatinWord("ＬｏｎｇＮａｍｅのだｋら", "LongNameのだkら"));
  EXPECT_TRUE(HasExpandedLatinWord("ＬｏｎｇＮａｍｅのごおｇぇ", "LongNameのgoogle"));
  EXPECT_TRUE(HasExpandedLatinWord("ＬｏｎｇＮａｍｅのだｋら", "OtherNameのだkら"));
}

TEST(StrayRomajiFixTest, ExpandedLatinWordIgnoresIntentionalPrefix) {
  EXPECT_TRUE(HasExpandedLatinWord("LongNameのごおｇぇ", "LongNameのgoogle"));
  EXPECT_FALSE(HasExpandedLatinWord("LongNameのだｋら", "LongNameのだkら"));
}

TEST(StrayRomajiFixTest, ExpandedLatinWordRequiresStrayLettersInThisSegment) {
  EXPECT_TRUE(HasExpandedLatinWord("ごおgぇで", "googleで"));
  EXPECT_TRUE(HasExpandedLatinWord("あんｄろいｄの", "Androidの"));
  EXPECT_FALSE(HasExpandedLatinWord("あい", "AI"));
  EXPECT_FALSE(HasExpandedLatinWord("ChiFiの", "ChiFiAudioの"));
  EXPECT_FALSE(HasExpandedLatinWord("ｄｍを", "dmを"));
  EXPECT_FALSE(HasExpandedLatinWord("だｋら", "だkら"));
  EXPECT_FALSE(HasExpandedLatinWord("ｄｍを", "ab-cdを"));
  EXPECT_FALSE(HasExpandedLatinWord("ごおｇぇ", "ｇｏｏｇｌｅ"));
}

TEST(StrayRomajiFixTest, HasStrayRomaji) {
  // The typos in the user's log (2026-12-02).
  EXPECT_TRUE(HasStrayRomaji("だkら"));
  EXPECT_TRUE(HasStrayRomaji("だｋら"));
  EXPECT_TRUE(HasStrayRomaji("ではm"));
  EXPECT_TRUE(HasStrayRomaji("だとそうだけd"));
  EXPECT_TRUE(HasStrayRomaji("カタカナk"));
  EXPECT_TRUE(HasStrayRomaji("えvl"));  // no fix of one key; commits as typed

  EXPECT_FALSE(HasStrayRomaji("だから"));
  EXPECT_FALSE(HasStrayRomaji(""));
  EXPECT_FALSE(HasStrayRomaji("evl"));       // no kana
  EXPECT_FALSE(HasStrayRomaji("あPI"));      // upper case: Latin on purpose
  EXPECT_FALSE(HasStrayRomaji("ＡＰＩ"));
  EXPECT_FALSE(HasStrayRomaji("あＰｉ"));
  EXPECT_FALSE(HasStrayRomaji("くさｗ"));    // laughing
  EXPECT_FALSE(HasStrayRomaji("くさwww"));
  EXPECT_FALSE(HasStrayRomaji("おk"));
  // Mozlumi (Build 86): "おk" in a longer composition.
  EXPECT_FALSE(HasStrayRomaji("おk、あと"));
  EXPECT_FALSE(HasStrayRomaji("おｋ、あと"));
  EXPECT_FALSE(HasStrayRomaji("これでおk"));
  EXPECT_FALSE(HasStrayRomaji("おk！"));
  EXPECT_FALSE(HasStrayRomaji("おkｗｗ"));
  EXPECT_TRUE(HasStrayRomaji("おkった"));    // "okutta" typed "oktta"
  EXPECT_TRUE(HasStrayRomaji("おkです"));    // kana after it
  EXPECT_TRUE(HasStrayRomaji("おk、だkら"));  // another stray letter
  EXPECT_TRUE(HasStrayRomaji("だkらｗ"));
  EXPECT_FALSE(HasStrayRomaji("おｋ"));
  // "w" in the middle is a typo.
  EXPECT_TRUE(HasStrayRomaji("くさwあ"));
  EXPECT_TRUE(HasStrayRomaji("おkです"));
}

TEST(StrayRomajiFixTest, StrayRomajiLetters) {
  EXPECT_EQ(StrayRomajiLetters("だｋら"), "k");
  EXPECT_EQ(StrayRomajiLetters("えvl"), "vl");
  EXPECT_EQ(StrayRomajiLetters("だから"), "");
}

// Mozlumi (Build 94): a word typed in the alphabet on purpose (with a capital
// letter) is kept; the letters after it are looked at.
TEST(StrayRomajiFixTest, AlphabetWordPrefixLength) {
  EXPECT_EQ(AlphabetWordPrefixLength(""), 0);
  EXPECT_EQ(AlphabetWordPrefixLength("だkら"), 0);
  EXPECT_EQ(AlphabetWordPrefixLength("まあChiFiしじょう"), 7);
  EXPECT_EQ(AlphabetWordPrefixLength(
                "まあChiFiしじょうはすこしとくしゅなのもあrだろうけど"),
            7);
  EXPECT_EQ(AlphabetWordPrefixLength("13まんPVもあるの"), 6);
  EXPECT_EQ(AlphabetWordPrefixLength("ＰＶとiPhoneのはなし"), 9);
  EXPECT_EQ(AlphabetWordPrefixLength("あＰｉ"), 3);
  EXPECT_EQ(AlphabetWordPrefixLength("あPI"), 3);
  EXPECT_EQ(AlphabetWordPrefixLength("testです"), 0);  // no capital letter
  // Build 95: the romaji left right after the word (full width) is not part
  // of it.
  EXPECT_EQ(AlphabetWordPrefixLength("まあChiFiｄから"), 7);
  EXPECT_EQ(AlphabetWordPrefixLength("まあChiFiｓかな"), 7);
  EXPECT_EQ(AlphabetWordPrefixLength("まあＣｈｉＦｉｄ"), 8);  // same width
}

TEST(StrayRomajiFixTest, HasLatinFrom) {
  EXPECT_FALSE(HasLatinFrom("", 0));
  EXPECT_FALSE(HasLatinFrom("まあChiFiだから", 7));
  EXPECT_TRUE(HasLatinFrom("まあChiFiだから", 6));
  EXPECT_TRUE(HasLatinFrom("まあChiFiｄから", 7));
  EXPECT_TRUE(HasLatinFrom("まあChiFisかな", 7));
  EXPECT_FALSE(HasLatinFrom("まあChiFi", 7));
}

TEST(StrayRomajiFixTest, HasLatinAfterAlphabetWords) {
  EXPECT_FALSE(HasLatinAfterAlphabetWords(""));
  EXPECT_FALSE(HasLatinAfterAlphabetWords("だから"));
  EXPECT_TRUE(HasLatinAfterAlphabetWords("だｋら"));
  EXPECT_FALSE(HasLatinAfterAlphabetWords("まあChiFiしじょう"));
  EXPECT_TRUE(HasLatinAfterAlphabetWords("まあChiFiしじょうのもあrだろう"));
  EXPECT_TRUE(HasLatinAfterAlphabetWords("あrだろうChiFiのはなしｋ"));
  EXPECT_FALSE(HasLatinAfterAlphabetWords("あrだろうChiFi"));  // before it
}

TEST(StrayRomajiFixTest, StrayLettersAfterAlphabetWord) {
  // The user's typo (2026-12-05): "aru" typed "ar" after "ChiFi".
  EXPECT_TRUE(
      HasStrayRomaji("まあChiFiしじょうはすこしとくしゅなのもあrだろうけど"));
  EXPECT_EQ(StrayRomajiLetters(
                "まあChiFiしじょうはすこしとくしゅなのもあrだろうけど"),
            "r");
  EXPECT_TRUE(HasStrayRomaji("13まんPVもあrの"));
  EXPECT_EQ(StrayRomajiLetters("13まんPVもあrの"), "r");
  // Nothing after the word, or only letters typed on purpose.
  EXPECT_FALSE(HasStrayRomaji("まあChiFi"));
  EXPECT_FALSE(HasStrayRomaji("まあChiFiしじょう"));
  EXPECT_FALSE(HasStrayRomaji("ChiFiしじょうｗ"));
  EXPECT_FALSE(HasStrayRomaji("ChiFiしじょう、おk"));
  // A stray letter before the word is not fixed (the part is kept).
  EXPECT_FALSE(HasStrayRomaji("あrだろうChiFiのはなし"));
  EXPECT_EQ(StrayRomajiLetters("あrだろうChiFiのはなし"), "");
  // Build 95: a stray letter right after the word.
  EXPECT_TRUE(HasStrayRomaji("まあChiFiｋらの"));
  EXPECT_EQ(StrayRomajiLetters("まあChiFiｋらの"), "k");
}

TEST(StrayRomajiFixTest, MissedVowel) {
  const std::vector<StrayRomajiEdit> edits =
      GenerateStrayRomajiEdits("dakra", "k");
  ASSERT_FALSE(edits.empty());
  EXPECT_TRUE(HasEdit(edits, "dakara"));
  EXPECT_EQ(edits[0].romaji, "dakara");  // after the letter, "a" first
  EXPECT_EQ(edits[0].type, StrayRomajiEdit::kInsertVowel);
  EXPECT_TRUE(HasEdit(edits, "dara"));    // deletion
  EXPECT_TRUE(HasEdit(edits, "daira"));   // neighbor key i
  EXPECT_TRUE(HasEdit(edits, "da,ra"));   // comma
  EXPECT_TRUE(HasEdit(edits, "darka"));   // swap
  EXPECT_FALSE(HasEdit(edits, "dakra"));  // not the input itself
  // Only the position of the stray letter is edited.
  EXPECT_FALSE(HasEdit(edits, "dakr"));
  EXPECT_FALSE(HasEdit(edits, "dakraa"));
  // Vowel insertions come first.
  EXPECT_LT(IndexOf(edits, "dakera"), IndexOf(edits, "dara"));
}

TEST(StrayRomajiFixTest, TrailingLetter) {
  const std::vector<StrayRomajiEdit> edits =
      GenerateStrayRomajiEdits("datosoudaked", "d");
  EXPECT_TRUE(HasEdit(edits, "datosoudakedo"));
  EXPECT_TRUE(HasEdit(edits, "datosoudake"));
  // The other "d" are tried too (the converter drops those that leave Latin).
  EXPECT_TRUE(HasEdit(edits, "daatosoudaked"));
  // The trailing letter is tried first.
  EXPECT_EQ(edits[0].romaji, "datosoudakeda");
}

TEST(StrayRomajiFixTest, CommaTypedAsM) {
  const std::vector<StrayRomajiEdit> edits =
      GenerateStrayRomajiEdits("deham", "m");
  EXPECT_TRUE(HasEdit(edits, "deha,"));
  EXPECT_TRUE(HasEdit(edits, "deha"));
  EXPECT_TRUE(HasEdit(edits, "dehamu"));
  EXPECT_TRUE(HasEdit(edits, "dehan"));  // neighbor n
  EXPECT_TRUE(HasEdit(edits, "dehak"));  // neighbor k
  for (const StrayRomajiEdit& e : edits) {
    if (e.romaji == "deha,") {
      EXPECT_EQ(e.type, StrayRomajiEdit::kPunctuation);
    }
  }
}

const StrayRomajiEdit* Find(const std::vector<StrayRomajiEdit>& edits,
                            const std::string& romaji) {
  for (const StrayRomajiEdit& e : edits) {
    if (e.romaji == romaji) {
      return &e;
    }
  }
  return nullptr;
}

TEST(StrayRomajiFixTest, EditLabelsForTheTypingHabits) {
  // The same format as prediction::RomanTypoCandidate::edit, except that a
  // missed vowel has the letter too (Build 85).
  const std::vector<StrayRomajiEdit> edits =
      GenerateStrayRomajiEdits("datosoudaked", "d");
  ASSERT_NE(Find(edits, "datosoudakedo"), nullptr);
  EXPECT_EQ(Find(edits, "datosoudakedo")->edit, "i:do");
  ASSERT_NE(Find(edits, "datosoudakede"), nullptr);
  EXPECT_EQ(Find(edits, "datosoudakede")->edit, "i:de");
  ASSERT_NE(Find(edits, "datosoudakeda"), nullptr);
  EXPECT_EQ(Find(edits, "datosoudakeda")->edit, "i:da");
  ASSERT_NE(Find(edits, "datosoudakeod"), nullptr);
  EXPECT_EQ(Find(edits, "datosoudakeod")->edit, "i:od");
  ASSERT_NE(Find(edits, "datosoudake"), nullptr);
  EXPECT_EQ(Find(edits, "datosoudake")->edit, "d:d");
  ASSERT_NE(Find(edits, "datosoudakes"), nullptr);
  EXPECT_EQ(Find(edits, "datosoudakes")->edit, "s:sd");
  ASSERT_NE(Find(edits, "datosoudakde"), nullptr);
  EXPECT_EQ(Find(edits, "datosoudakde")->edit, "t:ed");
  const std::vector<StrayRomajiEdit> comma =
      GenerateStrayRomajiEdits("deham", "m");
  ASSERT_NE(Find(comma, "deha,"), nullptr);
  EXPECT_EQ(Find(comma, "deha,")->edit, "s:,m");
  // The habit of "a" after "k" is not the one of "a" after "d".
  const std::vector<StrayRomajiEdit> dakra =
      GenerateStrayRomajiEdits("dakra", "k");
  ASSERT_NE(Find(dakra, "dakara"), nullptr);
  EXPECT_EQ(Find(dakra, "dakara")->edit, "i:ka");
  ASSERT_NE(Find(dakra, "daakra"), nullptr);
  EXPECT_EQ(Find(dakra, "daakra")->edit, "i:ak");
  for (const StrayRomajiEdit& e : edits) {
    EXPECT_FALSE(e.edit.empty()) << e.romaji;
    if (e.type == StrayRomajiEdit::kInsertVowel) {
      // Valid for TypoHabitStore: "i:" and two letters.
      EXPECT_EQ(e.edit.size(), 4) << e.romaji;
      EXPECT_EQ(e.edit.substr(0, 2), "i:") << e.romaji;
    }
  }
}

TEST(StrayRomajiFixTest, NothingForBadInput) {
  EXPECT_TRUE(GenerateStrayRomajiEdits("", "k").empty());
  EXPECT_TRUE(GenerateStrayRomajiEdits("dakra", "").empty());
  EXPECT_TRUE(GenerateStrayRomajiEdits("dakra", "z").empty());
  EXPECT_TRUE(GenerateStrayRomajiEdits(std::string(65, 'k'), "k").empty());
  EXPECT_TRUE(GenerateStrayRomajiEdits("da kra", "k").empty());
  EXPECT_TRUE(GenerateStrayRomajiEdits("だkら", "k").empty());
}

TEST(StrayRomajiFixTest, NoDuplicates) {
  const std::vector<StrayRomajiEdit> edits =
      GenerateStrayRomajiEdits("kkk", "k");
  std::vector<std::string> romaji;
  for (const StrayRomajiEdit& e : edits) {
    romaji.push_back(e.romaji);
  }
  std::sort(romaji.begin(), romaji.end());
  EXPECT_EQ(std::adjacent_find(romaji.begin(), romaji.end()), romaji.end());
}

}  // namespace
}  // namespace engine
}  // namespace mozc
