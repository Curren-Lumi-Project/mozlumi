// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.

#include "prediction/typo_self_fix_store.h"

#include <fstream>
#include <optional>
#include <sstream>
#include <memory>
#include <string>

#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace prediction {
namespace {

std::string ReadFile(const std::string& path) {
  std::ifstream in(path);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

TEST(TypoSelfFixStoreTest, UndoRetypeWholeAndFeedback) {
  TypoSelfFixStore store("");
  ASSERT_TRUE(store.Learn("issunn", "issyunn"));
  auto changes = std::make_shared<TypoLearningUndo::Actions>();
  {
    TypoLearningUndo::Capture capture(changes);
    store.Feedback("issunn", false);
    ASSERT_TRUE(store.LearnWhole("sunkai", "sinkai"));
    ASSERT_TRUE(store.Learn("issunn", "issyunn"));
    store.Feedback("issunn", true);
  }
  ASSERT_TRUE(store.FindWholeFix("sunkai").has_value());
  TypoLearningUndo::Revert(*changes);
  EXPECT_FALSE(store.FindWholeFix("sunkai").has_value());
  const auto fixes = store.FindFixes("issunn", 2);
  ASSERT_EQ(fixes.size(), 1);
  EXPECT_EQ(fixes[0].count, 1);
}

TEST(TypoSelfFixStoreTest, ExtractPattern) {
  // A dropped "y": 一寸 -> 一瞬.
  auto p = TypoSelfFixStore::ExtractPattern("issunnnodekigotodatta",
                                            "issyunnnodekigotodatta");
  ASSERT_TRUE(p.has_value());
  EXPECT_EQ(p->first, "issunn");
  EXPECT_EQ(p->second, "issyunn");

  // An extra "i".
  p = TypoSelfFixStore::ExtractPattern("issyiunn", "issyunn");
  ASSERT_TRUE(p.has_value());
  EXPECT_EQ(p->first, "ssyiunn");
  EXPECT_EQ(p->second, "ssyunn");

  // Too different, the same, or not romaji.
  EXPECT_FALSE(TypoSelfFixStore::ExtractPattern("kyouhaame", "asitahahare"));
  EXPECT_FALSE(TypoSelfFixStore::ExtractPattern("issyunn", "issyunn"));
  EXPECT_FALSE(TypoSelfFixStore::ExtractPattern("issunn", "ISSYUNN"));
  // Too short to be specific.
  EXPECT_FALSE(TypoSelfFixStore::ExtractPattern("ka", "ga"));
  // Mozlumi (Build 87): an ending alone is too short ...
  EXPECT_FALSE(TypoSelfFixStore::ExtractPattern("kedo", "kede"));
  EXPECT_FALSE(TypoSelfFixStore::ExtractPattern("akedo", "akede"));
  // ... and an edit at the end takes six keys before it.
  p = TypoSelfFixStore::ExtractPattern("naottakedo", "naottakede");
  ASSERT_TRUE(p.has_value());
  EXPECT_EQ(p->first, "ttakedo");
  EXPECT_EQ(p->second, "ttakede");
  p = TypoSelfFixStore::ExtractPattern("susumerukara", "susumerukana");
  ASSERT_TRUE(p.has_value());
  EXPECT_EQ(p->first, "erukara");
  EXPECT_EQ(p->second, "erukana");
  // Near the start, more keys after it.
  p = TypoSelfFixStore::ExtractPattern("skiyakidesu", "sukiyakidesu");
  ASSERT_TRUE(p.has_value());
  EXPECT_EQ(p->first, "skiyak");
  EXPECT_EQ(p->second, "sukiyak");
}

// Mozlumi (Build 87): a fix not chosen loses half its count and goes away at
// 0; a chosen one gains one. Also in the file.
TEST(TypoSelfFixStoreTest, Feedback) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string path =
      FileUtil::JoinPath(temp_dir.path(), "typo_self_fixes.tsv");
  {
    TypoSelfFixStore store(path);
    ASSERT_TRUE(
        store.Learn("issunnnodekigotodatta", "issyunnnodekigotodatta"));
    auto fixes = store.FindFixes("sorehaissunnnokotodesita", 2);
    ASSERT_EQ(fixes.size(), 1);
    EXPECT_EQ(fixes[0].pattern, "issunn");
    EXPECT_EQ(fixes[0].count, 1);
    store.Feedback("issunn", true);
    store.Feedback("issunn", true);
    store.Feedback("issunn", true);
    EXPECT_EQ(store.FindFixes("sorehaissunnnokotodesita", 2)[0].count, 4);
    store.Feedback("issunn", false);
    EXPECT_EQ(store.FindFixes("sorehaissunnnokotodesita", 2)[0].count, 2);
    store.Feedback("issunn", false);
    EXPECT_EQ(store.FindFixes("sorehaissunnnokotodesita", 2)[0].count, 1);
    // Unknown patterns are ignored.
    store.Feedback("kyoumo", false);
  }
  {
    TypoSelfFixStore store(path);
    ASSERT_EQ(store.FindFixes("sorehaissunnnokotodesita", 2).size(), 1);
    store.Feedback("issunn", false);
    EXPECT_TRUE(store.FindFixes("sorehaissunnnokotodesita", 2).empty());
  }
  TypoSelfFixStore store(path);
  EXPECT_TRUE(store.FindFixes("sorehaissunnnokotodesita", 2).empty());
}

// Mozlumi (Build 87): short patterns learned before Build 87 are dropped when
// the file is loaded.
TEST(TypoSelfFixStoreTest, DropsShortPatternsFromFile) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string path =
      FileUtil::JoinPath(temp_dir.path(), "typo_self_fixes.tsv");
  {
    std::ofstream out(path);
    out << "kedo\tkede\t5\n"
        << "ukara\tukana\t3\n"
        << "issunn\tissyunn\t2\n"
        << "=daked\tdakedo\t1\n";
  }
  TypoSelfFixStore store(path);
  EXPECT_TRUE(store.FindFixes("naottakedo", 2).empty());
  EXPECT_TRUE(store.FindFixes("susumerukara", 2).empty());
  EXPECT_EQ(store.FindFixes("sorehaissunnnokotodesita", 2).size(), 1);
  EXPECT_TRUE(store.FindWholeFix("daked").has_value());
}

TEST(TypoSelfFixStoreTest, LearnFindAndSave) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string path =
      FileUtil::JoinPath(temp_dir.path(), "typo_self_fixes.tsv");
  {
    TypoSelfFixStore store(path);
    EXPECT_TRUE(store.FindFixes("issunnnodekigoto", 2).empty());
    EXPECT_TRUE(store.Learn("issunnnodekigotodatta", "issyunnnodekigotodatta"));
    EXPECT_TRUE(store.Learn("issunndemiwakeru", "issyunndemiwakeru"));
    EXPECT_FALSE(store.Learn("kyouhaame", "asitahahare"));
  }
  // Loaded from the file.
  TypoSelfFixStore store(path);
  const auto fixes = store.FindFixes("sorehaissunnnokotodesita", 2);
  ASSERT_EQ(fixes.size(), 1);
  EXPECT_EQ(fixes[0].romaji, "sorehaissyunnnokotodesita");
  EXPECT_EQ(fixes[0].count, 2);
  EXPECT_TRUE(store.FindFixes("kyouhaame", 2).empty());
}

// Mozlumi (Build 84): the fix chosen for a whole input (the Enter fix of
// stray romaji) comes back only for the same whole input.
TEST(TypoSelfFixStoreTest, LearnWholeFindAndSave) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string path =
      FileUtil::JoinPath(temp_dir.path(), "typo_self_fixes.tsv");
  {
    TypoSelfFixStore store(path);
    EXPECT_FALSE(store.FindWholeFix("daked").has_value());
    EXPECT_TRUE(store.LearnWhole("daked", "dakedo"));
    EXPECT_TRUE(store.LearnWhole("daked", "dakedo"));
    EXPECT_TRUE(store.LearnWhole("deham", "deha,"));
    EXPECT_TRUE(store.Learn("issunnnodekigotodatta", "issyunnnodekigotodatta"));
    // The same, empty, a tab or a space, not ASCII, or too long.
    EXPECT_FALSE(store.LearnWhole("daked", "daked"));
    EXPECT_FALSE(store.LearnWhole("", "a"));
    EXPECT_FALSE(store.LearnWhole("da\tked", "dakedo"));
    EXPECT_FALSE(store.LearnWhole("dake d", "dakedo"));
    EXPECT_FALSE(store.LearnWhole("だked", "だkedo"));
    EXPECT_FALSE(store.LearnWhole(
        std::string(TypoSelfFixStore::kMaxWholeChars + 1, 'a'), "b"));
  }
  // Loaded from the file, with the patterns.
  TypoSelfFixStore store(path);
  std::optional<TypoSelfFixStore::Fix> fix = store.FindWholeFix("daked");
  ASSERT_TRUE(fix.has_value());
  EXPECT_EQ(fix->romaji, "dakedo");
  EXPECT_EQ(fix->count, 2);
  fix = store.FindWholeFix("deham");
  ASSERT_TRUE(fix.has_value());
  EXPECT_EQ(fix->romaji, "deha,");
  EXPECT_EQ(store.FindFixes("sorehaissunnnokotodesita", 2).size(), 1);
  // Only the whole input; not a pattern for other inputs.
  EXPECT_FALSE(store.FindWholeFix("dakedesu").has_value());
  EXPECT_FALSE(store.FindWholeFix("dake").has_value());
  EXPECT_TRUE(store.FindFixes("daked", 2).empty());
  EXPECT_TRUE(store.FindFixes("dakedesu", 2).empty());

  // Another choice replaces it.
  EXPECT_TRUE(store.LearnWhole("daked", "dakeda"));
  fix = store.FindWholeFix("daked");
  ASSERT_TRUE(fix.has_value());
  EXPECT_EQ(fix->romaji, "dakeda");
  EXPECT_EQ(fix->count, 1);
}

// Mozlumi (Build 69): clearing the learning forgets the fixes, also in the
// file.
TEST(TypoSelfFixStoreTest, ClearForgetsEverything) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string path =
      FileUtil::JoinPath(temp_dir.path(), "typo_self_fixes.tsv");
  {
    TypoSelfFixStore store(path);
    ASSERT_TRUE(
        store.Learn("issunnnodekigotodatta", "issyunnnodekigotodatta"));
    ASSERT_TRUE(store.LearnWhole("daked", "dakedo"));
    ASSERT_FALSE(store.FindFixes("sorehaissunnnokotodesita", 2).empty());
    ASSERT_TRUE(store.FindWholeFix("daked").has_value());
    store.Clear();
    EXPECT_TRUE(store.FindFixes("sorehaissunnnokotodesita", 2).empty());
    EXPECT_FALSE(store.FindWholeFix("daked").has_value());
  }
  TypoSelfFixStore loaded(path);
  EXPECT_TRUE(loaded.FindFixes("sorehaissunnnokotodesita", 2).empty());
  EXPECT_FALSE(loaded.FindWholeFix("daked").has_value());
}

// Mozlumi (Build 92): what the user typed is not in the file.
TEST(TypoSelfFixStoreTest, FileHasNoTypedText) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string path =
      FileUtil::JoinPath(temp_dir.path(), "typo_self_fixes.tsv");
  {
    TypoSelfFixStore store(path);
    ASSERT_TRUE(
        store.Learn("issunnnodekigotodatta", "issyunnnodekigotodatta"));
    ASSERT_TRUE(store.LearnWhole("kyouhaamedaked", "kyouhaamedakedo"));
  }
  const std::string file = ReadFile(path);
  EXPECT_EQ(file.rfind("S\t", 0), 0);
  for (const char* text : {"issunn", "issyunn", "kyouhaame", "daked"}) {
    EXPECT_EQ(file.find(text), std::string::npos) << text;
  }
  EXPECT_NE(file.find("\nP\t"), std::string::npos);
  EXPECT_NE(file.find("\nW\t"), std::string::npos);

  // The fixes are rebuilt from the input.
  TypoSelfFixStore store(path);
  const auto fixes = store.FindFixes("sorehaissunnnokotodesita", 2);
  ASSERT_EQ(fixes.size(), 1);
  EXPECT_EQ(fixes[0].romaji, "sorehaissyunnnokotodesita");
  EXPECT_EQ(fixes[0].pattern, "issunn");
  const std::optional<TypoSelfFixStore::Fix> fix =
      store.FindWholeFix("kyouhaamedaked");
  ASSERT_TRUE(fix.has_value());
  EXPECT_EQ(fix->romaji, "kyouhaamedakedo");
  EXPECT_FALSE(store.FindWholeFix("kyouhaamedakeo").has_value());

  // Another file has another salt.
  const std::string other_path =
      FileUtil::JoinPath(temp_dir.path(), "other.tsv");
  {
    TypoSelfFixStore other(other_path);
    ASSERT_TRUE(
        other.Learn("issunnnodekigotodatta", "issyunnnodekigotodatta"));
  }
  EXPECT_NE(ReadFile(other_path).substr(0, 19), file.substr(0, 19));
}

// Mozlumi (Build 92): the plain lines of older builds are converted, and the
// file is saved again without them.
TEST(TypoSelfFixStoreTest, ConvertsPlainLines) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string path =
      FileUtil::JoinPath(temp_dir.path(), "typo_self_fixes.tsv");
  {
    std::ofstream out(path);
    out << "issunn\tissyunn\t3\n"
        << "=kyouhaamedaked\tkyouhaamedakedo\t2\n";
  }
  {
    TypoSelfFixStore store(path);
    const auto fixes = store.FindFixes("sorehaissunnnokotodesita", 2);
    ASSERT_EQ(fixes.size(), 1);
    EXPECT_EQ(fixes[0].count, 3);
    const auto fix = store.FindWholeFix("kyouhaamedaked");
    ASSERT_TRUE(fix.has_value());
    EXPECT_EQ(fix->romaji, "kyouhaamedakedo");
    EXPECT_EQ(fix->count, 2);
  }
  const std::string file = ReadFile(path);
  EXPECT_EQ(file.find("issunn"), std::string::npos);
  EXPECT_EQ(file.find("kyouhaame"), std::string::npos);
  TypoSelfFixStore store(path);
  EXPECT_EQ(store.FindFixes("sorehaissunnnokotodesita", 2).size(), 1);
  EXPECT_TRUE(store.FindWholeFix("kyouhaamedaked").has_value());
}

// Mozlumi (Build 92): a whole-input fix changes at most kMaxEditChars keys at
// one place.
TEST(TypoSelfFixStoreTest, LearnWholeOnlySmallEdits) {
  TypoSelfFixStore store("");
  EXPECT_TRUE(store.LearnWhole("dakdeo", "dakedo"));  // swapped
  EXPECT_FALSE(store.LearnWhole("kyouhaame", "kyouhahare"));
  EXPECT_FALSE(store.LearnWhole("daked", "dakedesune"));
  ASSERT_TRUE(store.FindWholeFix("dakdeo").has_value());
  EXPECT_EQ(store.FindWholeFix("dakdeo")->romaji, "dakedo");
}

// Mozlumi: the profile path may contain non-ASCII characters (e.g. a user name
// in Japanese).
TEST(TypoSelfFixStoreTest, SavesUnderNonAsciiDirectory) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string dir = FileUtil::JoinPath(temp_dir.path(), "もずるみ");
  ASSERT_TRUE(FileUtil::CreateDirectory(dir).ok());
  const std::string path = FileUtil::JoinPath(dir, "typo_self_fixes.tsv");
  {
    TypoSelfFixStore store(path);
    EXPECT_TRUE(store.Learn("issunnnodekigotodatta", "issyunnnodekigotodatta"));
  }
  TypoSelfFixStore store(path);
  EXPECT_EQ(store.FindFixes("sorehaissunnnokotodesita", 2).size(), 1);
}

TEST(TypoSelfFixStoreTest, ClearReportsFailedWrite) {
  TempDirectory temp = testing::MakeTempDirectoryOrDie();
  TypoSelfFixStore store(FileUtil::JoinPath(temp.path(), "missing/data.tsv"));
  EXPECT_FALSE(store.Clear());
}

}  // namespace
}  // namespace prediction
}  // namespace mozc
