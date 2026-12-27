#include "session/zenz_feedback_store.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "absl/crc/crc32c.h"
#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "storage/encrypted_string_storage.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/wait.h>

#include <cstdlib>

#endif

namespace mozc {
namespace session {
namespace {

#if defined(_WIN32)

std::wstring JoinPath(const std::wstring& lhs, const std::wstring& rhs) {
  if (lhs.empty()) {
    return rhs;
  }
  if (lhs.back() == L'\\') {
    return lhs + rhs;
  }
  return lhs + L"\\" + rhs;
}

bool EnsureDirectory(const std::wstring& path) {
  if (::CreateDirectoryW(path.c_str(), nullptr)) {
    return true;
  }
  return ::GetLastError() == ERROR_ALREADY_EXISTS;
}

class ScopedUserProfileForZenzFeedbackStoreTest {
 public:
  ScopedUserProfileForZenzFeedbackStoreTest() {
    wchar_t old_profile[32767] = {};
    const DWORD old_len =
        ::GetEnvironmentVariableW(L"USERPROFILE", old_profile, 32767);
    if (old_len > 0 && old_len < 32767) {
      has_old_profile_ = true;
      old_profile_.assign(old_profile, old_len);
    }

    wchar_t temp_path[MAX_PATH] = {};
    const DWORD temp_len = ::GetTempPathW(MAX_PATH, temp_path);
    if (temp_len == 0 || temp_len >= MAX_PATH) {
      return;
    }

    static std::atomic<uint64_t> next_profile_id{1};
    profile_dir_ =
        std::wstring(temp_path, temp_len) +
        L"mozc_zenz_feedback_store_test_" +
        std::to_wstring(::GetCurrentProcessId()) + L"_" +
        std::to_wstring(::GetTickCount64()) + L"_" +
        std::to_wstring(next_profile_id.fetch_add(1, std::memory_order_relaxed));

    const std::wstring app_data_dir = JoinPath(profile_dir_, L"AppData");
    const std::wstring local_low_dir = JoinPath(app_data_dir, L"LocalLow");

    if (!EnsureDirectory(profile_dir_) ||
        !EnsureDirectory(app_data_dir) ||
        !EnsureDirectory(local_low_dir)) {
      return;
    }

    ok_ = ::SetEnvironmentVariableW(L"USERPROFILE", profile_dir_.c_str());
    SystemUtil::SetUserProfileDirectory(key_dir_.path());
  }

  ~ScopedUserProfileForZenzFeedbackStoreTest() {
    SystemUtil::SetUserProfileDirectory(old_key_dir_);
    if (has_old_profile_) {
      ::SetEnvironmentVariableW(L"USERPROFILE", old_profile_.c_str());
    } else {
      ::SetEnvironmentVariableW(L"USERPROFILE", nullptr);
    }

    const std::wstring app_data_dir = JoinPath(profile_dir_, L"AppData");
    const std::wstring local_low_dir = JoinPath(app_data_dir, L"LocalLow");
    const std::wstring mozc_dir = JoinPath(local_low_dir, L"Mozlumi");
    const std::wstring feedback_path = JoinPath(mozc_dir, L"zenz_feedback.tsv");

    ::DeleteFileW(feedback_path.c_str());
    ::DeleteFileW((mozc_dir + L"\\zenz_feedback.lock").c_str());
    ::DeleteFileW((mozc_dir + L"\\zenz_feedback.db").c_str());
    ::RemoveDirectoryW(mozc_dir.c_str());
    ::RemoveDirectoryW(local_low_dir.c_str());
    ::RemoveDirectoryW(app_data_dir.c_str());
    ::RemoveDirectoryW(profile_dir_.c_str());
  }

  bool ok() const { return ok_; }

  std::wstring feedback_path() const {
    const std::wstring app_data_dir = JoinPath(profile_dir_, L"AppData");
    const std::wstring local_low_dir = JoinPath(app_data_dir, L"LocalLow");
    const std::wstring mozc_dir = JoinPath(local_low_dir, L"Mozlumi");
    return JoinPath(mozc_dir, L"zenz_feedback.tsv");
  }

  std::wstring temp_file_path(const std::string& name) const {
    return JoinPath(profile_dir_, std::wstring(name.begin(), name.end()));
  }

 private:
  bool ok_ = false;
  bool has_old_profile_ = false;
  const std::string old_key_dir_ = SystemUtil::GetUserProfileDirectory();
  TempDirectory key_dir_ = mozc::testing::MakeTempDirectoryOrDie();
  std::wstring old_profile_;
  std::wstring profile_dir_;
};

#elif defined(__APPLE__)

class ScopedUserProfileForZenzFeedbackStoreTest {
 public:
  ScopedUserProfileForZenzFeedbackStoreTest()
      : old_profile_dir_(SystemUtil::GetUserProfileDirectory()),
        profile_dir_(mozc::testing::MakeTempDirectoryOrDie()) {
    ok_ = !profile_dir_.path().empty();
    if (ok_) {
      SystemUtil::SetUserProfileDirectory(profile_dir_.path());
    }
  }

  ~ScopedUserProfileForZenzFeedbackStoreTest() {
    SystemUtil::SetUserProfileDirectory(old_profile_dir_);
  }

  bool ok() const { return ok_; }

  std::string feedback_path() const {
    return FileUtil::JoinPath(profile_dir_.path(), "zenz_feedback.tsv");
  }

  std::string temp_file_path(const std::string& name) const {
    return FileUtil::JoinPath(profile_dir_.path(), name);
  }

 private:
  bool ok_ = false;
  std::string old_profile_dir_;
  TempDirectory profile_dir_;
};

#endif  // defined(_WIN32) || defined(__APPLE__)

#if defined(_WIN32) || defined(__APPLE__)

using Profile = ScopedUserProfileForZenzFeedbackStoreTest;

std::filesystem::path DatabasePath(const Profile& profile) {
  return std::filesystem::path(profile.feedback_path()).replace_extension(".db");
}

std::string ReadBytes(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input), {});
}

TEST(ZenzFeedbackStoreTest, LegacyMigrationKeepsReadableRowsExactlyOnce) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  const std::filesystem::path old(profile.feedback_path());
  std::filesystem::create_directories(old.parent_path());
  const auto tmp = old.parent_path() / "zenz_feedback.tsv.tmp.123";
  const std::string mixed =
      "\xef\xbb\xbfv2\taccepted\tはる\tempty\t春\t\n"
      "broken\n"
      "v2\trejected\tなつ\tempty\t夏\tspace_revert_zenz_to_mozc\n"
      "v2\taccev2\taccepted\tとり\tempty\t鳥\t\n"
      "v2\trejected\tあき\tempty\t秋\thard_reject\n"
      "v2\taccepted\tそら\tempty\t空\t\r\n"
      "accepted\tふゆ\told context\t冬\t\n"
      "v2\taccepted\tはる\tempty\t春\t\n"
      "v2\taccepted\tうみ";
  // Repeat the same input as if the process stopped after publishing the DB.
  for (int attempt = 0; attempt < 2; ++attempt) {
    std::ofstream(old, std::ios::binary) << mixed;
    std::ofstream(tmp, std::ios::binary) << mixed;
    const auto spring = store.Decide("はる", "empty", "春");
    EXPECT_EQ(spring.accepted_count, 2);
    EXPECT_EQ(spring.action, ZenzFeedbackAction::kPrefer);
    const auto summer = store.Decide("なつ", "empty", "夏");
    EXPECT_EQ(summer.rejected_count, 1);
    EXPECT_EQ(summer.action, ZenzFeedbackAction::kNeutral);
    EXPECT_TRUE(store.IsManuallyBlocked("あき", "empty", "秋"));
    EXPECT_EQ(store.Decide("ふゆ", "empty", "冬").accepted_count, 1);
    // The old binary reader rejected CR in the reason field.
    EXPECT_EQ(store.Decide("そら", "empty", "空").accepted_count, 0);
    EXPECT_EQ(store.ListEntries().size(), 4);
    EXPECT_FALSE(std::filesystem::exists(old));
    EXPECT_FALSE(std::filesystem::exists(tmp));
    EXPECT_TRUE(std::filesystem::exists(DatabasePath(profile)));
  }
  const auto path = profile.temp_file_path("manual.tsv");
  std::ofstream(path, std::ios::binary) << mixed;
  EXPECT_FALSE(store.ImportFromFile(path, ZenzFeedbackImportMode::kReplace));
  EXPECT_EQ(store.Decide("はる", "empty", "春").accepted_count, 2);
  std::filesystem::remove(path);
}

TEST(ZenzFeedbackStoreTest, LegacyMigrationSkipsAllMalformedRows) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  const std::filesystem::path old(profile.feedback_path());
  std::filesystem::create_directories(old.parent_path());
  std::ofstream(old, std::ios::binary) << "bad\nv2\taccepted\t";
  EXPECT_FALSE(store.HasUnreadableRecords());
  EXPECT_FALSE(std::filesystem::exists(old));
  EXPECT_TRUE(store.RecordAccepted("はな", "empty", "花"));
  EXPECT_EQ(store.Decide("はな", "empty", "花").accepted_count, 1);
}

TEST(ZenzFeedbackStoreTest, LegacyUnreadableSourceLeavesFilesForRetry) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  const std::filesystem::path old(profile.feedback_path());
  ASSERT_TRUE(std::filesystem::create_directories(old));
  const auto tmp = old.parent_path() / "zenz_feedback.tsv.tmp.456";
  std::ofstream(tmp) << "pending";
  EXPECT_TRUE(store.HasUnreadableRecords());
  EXPECT_TRUE(std::filesystem::is_directory(old));
  EXPECT_EQ(ReadBytes(tmp), "pending");
  EXPECT_FALSE(std::filesystem::exists(DatabasePath(profile)));
  ASSERT_TRUE(std::filesystem::remove(old));
  std::ofstream(old, std::ios::binary) << "v2\taccepted\tゆき\tempty\t雪\t\n";
  EXPECT_EQ(store.Decide("ゆき", "empty", "雪").accepted_count, 1);
  EXPECT_FALSE(std::filesystem::exists(tmp));
}

TEST(ZenzFeedbackStoreTest, LegacyOrphansAndExplicitClearUseExactNames) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  const auto dir = DatabasePath(profile).parent_path();
  std::filesystem::create_directories(dir);
  const auto fixed = dir / "zenz_feedback.tsv.tmp";
  const auto pid = dir / "zenz_feedback.tsv.tmp.007";
  const auto subdir = dir / "zenz_feedback.tsv.tmp.8";
  ASSERT_TRUE(std::filesystem::create_directory(subdir));
  const std::vector<std::filesystem::path> keep = {
      dir / "zenz_feedback.tsv.tmp.1a", dir / "zenz_feedback.tsv.tmp.+5",
      dir / "zenz_feedback.tsv.tmp.3.4", dir / "other.tsv.tmp.12",
      subdir / "zenz_feedback.tsv.tmp.9",
#ifndef _WIN32
      dir / "zenz_feedback.tsv.tmp.",
#endif
  };
  for (const auto& path : keep) std::ofstream(path) << "keep";
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    std::ofstream(fixed) << "obsolete";
    std::ofstream(pid) << "obsolete";
    if (i == 0) {
      EXPECT_TRUE(store.ListEntries().empty());
      EXPECT_FALSE(std::filesystem::exists(DatabasePath(profile)));
    } else {
      EXPECT_TRUE(store.ClearAll());
    }
    EXPECT_FALSE(std::filesystem::exists(fixed));
    EXPECT_FALSE(std::filesystem::exists(pid));
    for (const auto& path : keep) EXPECT_EQ(ReadBytes(path), "keep");
  }
  EXPECT_FALSE(store.ExportToFile(pid.native()));
  EXPECT_FALSE(store.ExportToFile((dir / "ZENZ_FEEDBACK.TSV.TMP.5").native()));
  EXPECT_FALSE(store.ExportToFile(fixed.native()));
  for (const auto& path : keep) std::filesystem::remove(path);
  std::filesystem::remove(subdir);
}

TEST(ZenzFeedbackStoreTest, ClearAttemptsDatabaseAfterFailedTempRemoval) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("くも", "empty", "雲"));
  const auto db = DatabasePath(profile);
  const auto blocked = std::filesystem::path(db).concat(".new.tmp");
  ASSERT_TRUE(std::filesystem::create_directory(blocked));
  std::ofstream(blocked / "keep") << "blocked";
  const auto staging = std::filesystem::path(db).concat(".new");
  std::ofstream(staging) << "unused";
  EXPECT_FALSE(store.ClearAll());
  EXPECT_FALSE(std::filesystem::exists(staging));
  EXPECT_FALSE(std::filesystem::exists(db));
  std::filesystem::remove(blocked / "keep");
  std::filesystem::remove(blocked);
}

TEST(ZenzFeedbackStoreTest, FailedReadLeavesExportDestinationUntouched) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("かぜ", "empty", "風"));
  // Windows marks the encrypted file hidden. Recreate it instead of
  // relying on truncation, and verify the fixture before testing export.
  const auto db = DatabasePath(profile);
  ASSERT_TRUE(std::filesystem::remove(db));
  std::ofstream(db, std::ios::binary) << "broken";
  ASSERT_EQ(ReadBytes(db), "broken");
  ASSERT_TRUE(store.HasUnreadableRecords());
  const auto out = profile.temp_file_path("export.tsv");
  EXPECT_FALSE(store.ExportToFile(out));
  EXPECT_FALSE(std::filesystem::exists(out));
  std::ofstream(std::filesystem::path(out), std::ios::binary) << "keep";
  EXPECT_FALSE(store.ExportToFile(out));
  EXPECT_EQ(ReadBytes(out), "keep");
  std::filesystem::remove(out);
}

std::string MixedFeedbackRows() {
  return std::string("v2\taccepted\tなつ\tempty\t夏\t\n") +
         "v2\taccepted\tふゆ\tempty\t冬\xff\t\n" +
         "v2\taccepted\tはる\tempty\t春" + '\0' + "風\t\n" +
         "v2\taccepted\tあき\tempty\t秋\t\n";
}

TEST(ZenzFeedbackStoreTest, MigrationSkipsInvalidUtf8AndNul) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.ClearAll());
  std::ofstream(std::filesystem::path(profile.feedback_path()),
                std::ios::binary) << MixedFeedbackRows();
  EXPECT_EQ(store.ListEntries().size(), 2);
  EXPECT_FALSE(std::filesystem::exists(profile.feedback_path()));
  EXPECT_EQ(store.Decide("なつ", "empty", "夏").accepted_count, 1);
  EXPECT_EQ(store.Decide("あき", "empty", "秋").accepted_count, 1);
}

TEST(ZenzFeedbackStoreTest, VerifiedDatabaseSkipsOnlyInvalidRows) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.ClearAll());
  const auto db = DatabasePath(profile);
  const auto path = db.u8string();
  storage::EncryptedStringStorage file(std::string(path.begin(), path.end()));
  const std::string text = MixedFeedbackRows();
  const auto crc = static_cast<uint32_t>(absl::ComputeCrc32c(text));
  const std::string payload =
      "feedback-v1\t0\t" + std::to_string(crc) + "\n" + text;
  ASSERT_TRUE(file.Save(payload));
  EXPECT_FALSE(store.HasUnreadableRecords());
  EXPECT_EQ(store.ListEntries().size(), 2);
  EXPECT_EQ(store.Decide("なつ", "empty", "夏").accepted_count, 1);
  EXPECT_EQ(store.Decide("あき", "empty", "秋").accepted_count, 1);
  for (const std::string& damaged : {payload + "x", "bad" + payload}) {
    ASSERT_TRUE(file.Save(damaged));
    const auto before = ReadBytes(db);
    EXPECT_TRUE(store.HasUnreadableRecords());
    EXPECT_FALSE(store.RecordAccepted("はな", "empty", "花"));
    EXPECT_EQ(ReadBytes(db), before);
  }
}

TEST(ZenzFeedbackStoreTest, InvalidTextCannotBeSavedOrImported) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("ゆき", "empty", "雪"));
  const auto file = profile.temp_file_path("import.tsv");
  for (const std::string& bad : {std::string("x\0y", 3), std::string("\xc0\x80"),
                                 std::string("\xed\xa0\x80")}) {
    EXPECT_FALSE(store.RecordAccepted("あめ", "empty", bad));
    std::ofstream(std::filesystem::path(file), std::ios::binary)
        << "v2\taccepted\tなつ\tempty\t夏\t\nv2\taccepted\tあめ\tempty\t"
        << bad << "\t\n";
    EXPECT_FALSE(store.ImportFromFile(file, ZenzFeedbackImportMode::kReplace));
    EXPECT_EQ(store.Decide("ゆき", "empty", "雪").accepted_count, 1);
  }
  std::filesystem::remove(file);
}

TEST(ZenzFeedbackStoreTest, EncryptedMigrationMergesAndRetriesOnce) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("ふゆ", "empty", "冬"));
  const auto db = DatabasePath(profile);
  const std::filesystem::path old(profile.feedback_path());
  const auto tmp = std::filesystem::path(old).concat(".tmp");
  const std::string row = "v2\taccepted\tはるかぜ\tempty\t春風\t\n";
  std::ofstream(old, std::ios::binary) << row << row;
  std::ofstream(tmp, std::ios::binary) << row;
  EXPECT_EQ(store.Decide("はるかぜ", "empty", "春風").accepted_count, 2);
  EXPECT_FALSE(std::filesystem::exists(old));
  EXPECT_FALSE(std::filesystem::exists(tmp));
  const auto bytes = ReadBytes(db);
  ASSERT_FALSE(bytes.empty());
  EXPECT_EQ(bytes.find("はるかぜ"), std::string::npos);
  EXPECT_EQ(bytes.find("春風"), std::string::npos);
  // Simulate a crash between publishing the verified DB and unlinking TSV.
  std::ofstream(old, std::ios::binary) << row << row;
  ZenzFeedbackStore reopened;
  EXPECT_EQ(reopened.Decide("はるかぜ", "empty", "春風").accepted_count, 2);
  EXPECT_EQ(reopened.Decide("ふゆ", "empty", "冬").accepted_count, 1);
  EXPECT_FALSE(std::filesystem::exists(old));
}

TEST(ZenzFeedbackStoreTest, EncryptedMigrationPreservesOriginalOnFailure) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("き", "empty", "木"));
  const auto db = DatabasePath(profile);
  const auto before = ReadBytes(db);
  const auto blocked = std::filesystem::path(db).concat(".new.tmp");
  ASSERT_TRUE(std::filesystem::create_directory(blocked));
  const std::string row = "v2\taccepted\tとり\tempty\t鳥\t\n";
  std::ofstream(profile.feedback_path(), std::ios::binary) << row;
  EXPECT_FALSE(store.RecordAccepted("そら", "empty", "空"));
  EXPECT_EQ(ReadBytes(db), before);
  EXPECT_EQ(ReadBytes(profile.feedback_path()), row);
  ASSERT_TRUE(std::filesystem::remove(blocked));
  EXPECT_EQ(store.Decide("とり", "empty", "鳥").accepted_count, 1);
  EXPECT_FALSE(std::filesystem::exists(profile.feedback_path()));
  EXPECT_EQ(store.ListEntries().size(), 2);
}

TEST(ZenzFeedbackStoreTest, EncryptedWritesAreOrderedAndUndoSeesFailure) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  auto first = store.RecordAcceptedAsync("はな", "empty", "花");
  store.RecordRejectedAsync("はな", "empty", "花", "explicit_reject");
  const auto decision = ZenzFeedbackStore().Decide("はな", "empty", "花");
  ASSERT_TRUE(first.valid());
  EXPECT_TRUE(first.get());
  EXPECT_EQ(decision.accepted_count, 1);
  EXPECT_EQ(decision.rejected_count, 1);
  const auto blocked =
      std::filesystem::path(DatabasePath(profile)).concat(".new.tmp");
  ASSERT_TRUE(std::filesystem::create_directory(blocked));
  auto failure = store.RecordAcceptedAsync("はな", "empty", "花");
  ASSERT_TRUE(failure.valid());
  EXPECT_FALSE(failure.get());
  ASSERT_TRUE(std::filesystem::remove(blocked));
  EXPECT_EQ(store.Decide("はな", "empty", "花").accepted_count, 1);
  EXPECT_FALSE(std::filesystem::exists(profile.feedback_path()));
}

TEST(ZenzFeedbackStoreTest, EncryptedDamageRequiresExplicitClear) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("あき", "empty", "秋"));
  const auto db = DatabasePath(profile);
  ASSERT_FALSE(std::filesystem::exists(profile.feedback_path()));
  EXPECT_FALSE(store.HasUnreadableRecords());
  EXPECT_FALSE(store.ExportToFile(db.native()));
  EXPECT_FALSE(store.ExportToFile(profile.feedback_path()));
  const auto broken = ReadBytes(db).substr(0, 9);
  ASSERT_TRUE(std::filesystem::remove(db));
  std::ofstream(db, std::ios::binary) << broken;
  EXPECT_TRUE(store.HasUnreadableRecords());
  const auto import_path = profile.temp_file_path("recovery.tsv");
  std::ofstream(import_path, std::ios::binary) << "v2\taccepted\tとり\tempty\t鳥\t\n";
  EXPECT_FALSE(store.ImportFromFile(import_path,
                                    ZenzFeedbackImportMode::kReplace));
  EXPECT_TRUE(store.ListEntries().empty());
  EXPECT_FALSE(store.RecordAccepted("はる", "empty", "春"));
  EXPECT_EQ(ReadBytes(db), broken);
  EXPECT_FALSE(std::filesystem::exists(profile.feedback_path()));
  ASSERT_TRUE(store.ClearAll());
  EXPECT_TRUE(store.RecordAccepted("なつ", "empty", "夏"));
  EXPECT_EQ(store.ListEntries().size(), 1);
}

#if defined(_WIN32)
using TestHandle = std::unique_ptr<void, decltype(&::CloseHandle)>;
constexpr wchar_t kWorkerReady[] = L"MOZC_TEST_FEEDBACK_READY";

TEST(ZenzFeedbackStoreTest, EncryptedProcessWorker) {
  wchar_t event_name[128] = {};
  const DWORD length = ::GetEnvironmentVariableW(kWorkerReady, event_name, 128);
  if (length == 0) return;  // Only the child has a ready event.
  ASSERT_LT(length, 128u);
  TestHandle ready(::OpenEventW(EVENT_MODIFY_STATE, FALSE, event_name),
                   ::CloseHandle);
  ASSERT_NE(ready.get(), nullptr);

  // The parent replaced USERPROFILE before spawning us. The encryption
  // key is in a separate temporary directory, passed via a test-only file.
  wchar_t root[MAX_PATH] = {};
  const DWORD n = ::GetEnvironmentVariableW(L"USERPROFILE", root, MAX_PATH);
  ASSERT_GT(n, 0u);
  ASSERT_LT(n, static_cast<DWORD>(MAX_PATH));
  const auto dir = std::filesystem::path(root) / L"AppData\\LocalLow\\Mozlumi";
  ASSERT_TRUE(std::filesystem::equivalent(dir, std::filesystem::current_path()));
  const std::string key_dir = ReadBytes(dir / "test-only");
  ASSERT_FALSE(key_dir.empty());
  SystemUtil::SetUserProfileDirectory(key_dir);
  ASSERT_TRUE(::SetEvent(ready.get()));
  for (int i = 0; i < 30; ++i) {
    ASSERT_TRUE(ZenzFeedbackStore().RecordAccepted("うみ", "empty", "海"));
  }
}

TEST(ZenzFeedbackStoreTest, EncryptedConcurrentProcesses) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("うみ", "empty", "海"));
  const auto dir = DatabasePath(profile).parent_path();
  const auto marker = dir / "test-only";
  std::ofstream(marker, std::ios::binary) << SystemUtil::GetUserProfileDirectory();
  const std::wstring name = L"Local\\MozlumiFeedbackReady-" +
                            std::to_wstring(::GetCurrentProcessId());
  TestHandle ready(::CreateEventW(nullptr, TRUE, FALSE, name.c_str()),
                   ::CloseHandle);
  ASSERT_NE(ready.get(), nullptr);
  wchar_t exe[32768] = {};
  const DWORD n = ::GetModuleFileNameW(nullptr, exe, 32768);
  ASSERT_GT(n, 0u);
  ASSERT_LT(n, 32768u);
  std::wstring command = L"\"" + std::wstring(exe) +
      L"\" --gtest_filter=ZenzFeedbackStoreTest.EncryptedProcessWorker"
      L" --gtest_output=";
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process = {};
  // Keep the child's GoogleTest exit marker separate from Bazel's marker
  // for this process. Otherwise the child removes the parent's file.
  constexpr wchar_t kExitMarker[] = L"TEST_PREMATURE_EXIT_FILE";
  wchar_t marker_path[32768] = {};
  const DWORD size = ::GetEnvironmentVariableW(kExitMarker, marker_path, 32768);
  ASSERT_LT(size, 32768u);
  if (size != 0) {
    const std::wstring child_marker = std::wstring(marker_path) + L".child";
    ASSERT_TRUE(::SetEnvironmentVariableW(kExitMarker, child_marker.c_str()));
  }
  ASSERT_TRUE(::SetEnvironmentVariableW(kWorkerReady, name.c_str()));
  const BOOL started = ::CreateProcessW(exe, command.data(), nullptr, nullptr,
                                        FALSE, 0, nullptr, dir.c_str(),
                                        &startup, &process);
  EXPECT_TRUE(::SetEnvironmentVariableW(kWorkerReady, nullptr));
  if (size != 0) {
    EXPECT_TRUE(::SetEnvironmentVariableW(kExitMarker, marker_path));
  }
  ASSERT_TRUE(started);
  ::CloseHandle(process.hThread);
  TestHandle child(process.hProcess, ::CloseHandle);
  // Wait for the worker, not a fixed delay, before issuing our own writes.
  const HANDLE handles[] = {ready.get(), child.get()};
  EXPECT_EQ(::WaitForMultipleObjects(2, handles, FALSE, 30000), WAIT_OBJECT_0);
  for (int i = 0; i < 30; ++i) {
    EXPECT_TRUE(store.RecordAccepted("やま", "empty", "山"));
  }
  ASSERT_EQ(::WaitForSingleObject(child.get(), 30000), WAIT_OBJECT_0);
  DWORD code = 0;
  ASSERT_TRUE(::GetExitCodeProcess(child.get(), &code));
  EXPECT_EQ(code, 0u);
  EXPECT_TRUE(std::filesystem::remove(marker));
  EXPECT_EQ(store.Decide("うみ", "empty", "海").accepted_count, 31);
  EXPECT_EQ(store.Decide("やま", "empty", "山").accepted_count, 30);
  EXPECT_FALSE(std::filesystem::exists(profile.feedback_path()));
}
#elif defined(__APPLE__)
TEST(ZenzFeedbackStoreTest, EncryptedProcessWorker) {
  const char* dir = std::getenv("MOZC_TEST_FEEDBACK_DIR");
  if (!dir) return;  // Only the child below has a worker directory.
  ASSERT_EQ(ReadBytes(std::filesystem::path(dir) / "test-only"), "worker");
  SystemUtil::SetUserProfileDirectory(dir);
  for (int i = 0; i < 30; ++i) {
    ASSERT_TRUE(ZenzFeedbackStore().RecordAccepted("うみ", "empty", "海"));
  }
}

TEST(ZenzFeedbackStoreTest, EncryptedConcurrentProcesses) {
  Profile profile;
  ASSERT_TRUE(profile.ok());
  const auto db = DatabasePath(profile);
  std::ofstream(db.parent_path() / "test-only") << "worker";
  std::string dir = "MOZC_TEST_FEEDBACK_DIR=" + db.parent_path().string();
  char binary[4096];
  uint32_t size = sizeof(binary);
  ASSERT_EQ(_NSGetExecutablePath(binary, &size), 0);
  char filter[] = "--gtest_filter=ZenzFeedbackStoreTest.EncryptedProcessWorker";
  char* args[] = {binary, filter, nullptr};
  char* env[] = {dir.data(), nullptr};
  pid_t child;
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("うみ", "empty", "海"));
  ASSERT_EQ(posix_spawn(&child, binary, nullptr, nullptr, args, env), 0);
  for (int i = 0; i < 30; ++i) {
    EXPECT_TRUE(store.RecordAccepted("やま", "empty", "山"));
  }
  int status;
  ASSERT_EQ(waitpid(child, &status, 0), child);
  ASSERT_TRUE(WIFEXITED(status));
  ASSERT_EQ(WEXITSTATUS(status), 0);
  EXPECT_EQ(store.Decide("うみ", "empty", "海").accepted_count, 31);
  EXPECT_EQ(store.Decide("やま", "empty", "山").accepted_count, 30);
  EXPECT_FALSE(std::filesystem::exists(profile.feedback_path()));
}
#endif

TEST(ZenzFeedbackStoreTest, GetAcceptedCandidatesAllowsSingleAcceptedAndSorts) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  // One accepted record is enough and should be returned.
  store.RecordAccepted("k", "empty", "弱い");

  // accepted=2, rejected=0, margin=2. Returned.
  store.RecordAccepted("k", "empty", "強い");
  store.RecordAccepted("k", "empty", "強い");

  // accepted=3, rejected=1, margin=2. Returned and sorted before "強い"
  // because accepted_count is larger.
  store.RecordAccepted("k", "empty", "さらに強い");
  store.RecordAccepted("k", "empty", "さらに強い");
  store.RecordAccepted("k", "empty", "さらに強い");
  store.RecordRejected("k", "empty", "さらに強い", "explicit_reject");

  // Ordinary rejected feedback is a ranking signal, not a hard exclusion.
  // accepted=2 and two medium rejections still produce a positive score, so the
  // candidate remains available but is sorted below stronger candidates.
  store.RecordAccepted("k", "empty", "拒否優勢");
  store.RecordAccepted("k", "empty", "拒否優勢");
  store.RecordRejected("k", "empty", "拒否優勢", "explicit_reject");
  store.RecordRejected("k", "empty", "拒否優勢", "explicit_reject");

  // Different key must be ignored.
  store.RecordAccepted("other", "empty", "別キー");
  store.RecordAccepted("other", "empty", "別キー");
  store.RecordAccepted("other", "empty", "別キー");

  // Sensitive-like context must never be used for normal candidate promotion,
  // even if it has many accepted records.
  store.RecordAccepted("k", "sensitive_like", "機密文脈");
  store.RecordAccepted("k", "sensitive_like", "機密文脈");
  store.RecordAccepted("k", "sensitive_like", "機密文脈");

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetAcceptedCandidates("k", "empty");

  ASSERT_EQ(candidates.size(), 4);

  EXPECT_EQ(candidates[0].value, "さらに強い");
  EXPECT_EQ(candidates[0].accepted_count, 3);
  EXPECT_EQ(candidates[0].rejected_count, 1);
  EXPECT_EQ(candidates[0].reason, "feedback_preferred");

  EXPECT_EQ(candidates[1].value, "強い");
  EXPECT_EQ(candidates[1].accepted_count, 2);
  EXPECT_EQ(candidates[1].rejected_count, 0);
  EXPECT_EQ(candidates[1].reason, "feedback_preferred");

  EXPECT_EQ(candidates[2].value, "拒否優勢");
  EXPECT_EQ(candidates[2].accepted_count, 2);
  EXPECT_EQ(candidates[2].rejected_count, 2);
  EXPECT_EQ(candidates[2].reason, "feedback_preferred");
  EXPECT_GT(candidates[2].total_score, 0);

  EXPECT_EQ(candidates[3].value, "弱い");
  EXPECT_EQ(candidates[3].accepted_count, 1);
  EXPECT_EQ(candidates[3].rejected_count, 0);
  EXPECT_EQ(candidates[3].reason, "feedback_preferred");
}

TEST(ZenzFeedbackStoreTest,
     ManualHardRejectBypassesAutomaticLengthAndRespectsContext) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  store.RecordRejected("あい", "japanese_only", "亜衣", "hard_reject");
  store.RecordRejected("あい", "sensitive_like", "愛", "hard_reject");
  store.RecordRejected("あい", "empty", "藍", "space_revert_zenz_to_mozc");

  EXPECT_TRUE(store.IsManuallyBlocked("あい", "empty", "亜衣"));
  EXPECT_TRUE(store.IsManuallyBlocked("あい", "japanese_only", "亜衣"));
  EXPECT_FALSE(store.IsManuallyBlocked("あい", "empty", "愛"));
  EXPECT_TRUE(store.IsManuallyBlocked("あい", "sensitive_like", "愛"));
  EXPECT_FALSE(store.IsManuallyBlocked("あい", "empty", "藍"));
  EXPECT_FALSE(store.IsManuallyBlocked("あい", "empty", "青"));
}

TEST(ZenzFeedbackStoreTest, DecideTreatsOrdinaryRejectedAsSoftSignal) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");

  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kNeutral);
  EXPECT_EQ(decision.reason, "feedback_downgraded");
  EXPECT_EQ(decision.accepted_count, 0);
  EXPECT_EQ(decision.rejected_count, 1);
  EXPECT_LT(decision.total_score, 0);

  store.RecordAccepted("k", "empty", "v");
  decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(decision.reason, "feedback_preferred");
  EXPECT_EQ(decision.accepted_count, 1);
  EXPECT_EQ(decision.rejected_count, 1);
  EXPECT_GT(decision.total_score, 0);
}

TEST(ZenzFeedbackStoreTest,
     CancelVisibleZenzRejectUsesExplicitConversionWeight) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordRejected(
      "k", "empty", "v", "cancel_visible_zenz_to_composition");

  const ZenzFeedbackDecision decision =
      store.Decide("k", "empty", "v");

  EXPECT_EQ(decision.accepted_count, 1);
  EXPECT_EQ(decision.rejected_count, 1);
  EXPECT_EQ(decision.positive_score, 1000);
  EXPECT_EQ(decision.negative_score, 400);
  EXPECT_EQ(decision.total_score, 600);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
}

TEST(ZenzFeedbackStoreTest,
     DecideAutoBlockPolicyUsesMinimumRejectCountAndPercentageDynamically) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordAccepted("k", "empty", "v");
  store.RecordAccepted("k", "empty", "v");
  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");
  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");

  ZenzFeedbackAutoBlockPolicy policy;
  policy.enabled = true;
  policy.minimum_reject_count = 2;
  policy.minimum_reject_percentage = 50;

  // 2 / (3 + 2) = 40%, so the count is sufficient but the percentage is not.
  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(decision.reason, "feedback_preferred");
  EXPECT_FALSE(decision.auto_blocked);
  EXPECT_EQ(decision.accepted_count, 3);
  EXPECT_EQ(decision.rejected_count, 2);
  EXPECT_EQ(decision.auto_block_reject_count, 2);

  policy.minimum_reject_percentage = 40;
  decision = store.Decide("k", "empty", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kReject);
  EXPECT_EQ(decision.reason, "feedback_auto_blocked");
  EXPECT_TRUE(decision.auto_blocked);

  policy.minimum_reject_count = 3;
  decision = store.Decide("k", "empty", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_FALSE(decision.auto_blocked);

  policy.enabled = false;
  policy.minimum_reject_count = 1;
  policy.minimum_reject_percentage = 1;
  decision = store.Decide("k", "empty", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_FALSE(decision.auto_blocked);
}

TEST(ZenzFeedbackStoreTest, AutoBlockDefaultShapeSelfRecoversAfterMajorityMatches) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  ZenzFeedbackAutoBlockPolicy policy;
  policy.enabled = true;
  policy.minimum_reject_count = 1;
  policy.minimum_reject_percentage = 50;

  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");
  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v", policy);
  EXPECT_TRUE(decision.auto_blocked);

  store.RecordAccepted("k", "empty", "v");
  decision = store.Decide("k", "empty", "v", policy);
  EXPECT_TRUE(decision.auto_blocked);  // 1 / 2 == 50%.

  store.RecordAccepted("k", "empty", "v");
  decision = store.Decide("k", "empty", "v", policy);
  EXPECT_FALSE(decision.auto_blocked);  // 1 / 3 < 50%.
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries(policy);
  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].auto_block_reject_percentage, 33);
}

TEST(ZenzFeedbackStoreTest,
     DecideStopsPreferenceWhenOrdinaryRejectCountDominates) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");
  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");

  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kNeutral);
  EXPECT_EQ(decision.reason, "feedback_reject_count_dominant");
  EXPECT_FALSE(decision.auto_blocked);
  EXPECT_FALSE(decision.hard_rejected);
  EXPECT_EQ(decision.accepted_count, 1);
  EXPECT_EQ(decision.rejected_count, 2);
  EXPECT_EQ(decision.auto_block_reject_count, 2);
  EXPECT_GT(decision.total_score, 0);

  EXPECT_TRUE(store.GetRankedCandidates("k", "empty").empty());

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();
  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].reason, "feedback_reject_count_dominant");
}

TEST(ZenzFeedbackStoreTest, AutoBlockPolicyUsesExactContextClass) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "japanese_only", "v");
  store.RecordRejected("k", "japanese_only", "v",
                       "space_revert_zenz_to_mozc");
  store.RecordRejected("k", "japanese_only", "v",
                       "space_revert_zenz_to_mozc");

  ZenzFeedbackAutoBlockPolicy policy;
  policy.enabled = true;
  policy.minimum_reject_count = 2;
  policy.minimum_reject_percentage = 50;

  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(decision.reason, "feedback_preferred");
  EXPECT_FALSE(decision.auto_blocked);
  EXPECT_EQ(decision.auto_block_reject_count, 0);

  decision = store.Decide("k", "japanese_only", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kReject);
  EXPECT_EQ(decision.reason, "feedback_auto_blocked");
  EXPECT_TRUE(decision.auto_blocked);
  EXPECT_EQ(decision.auto_block_reject_count, 2);
}

TEST(ZenzFeedbackStoreTest, DecideAllowsFutureHardRejectReason) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordRejected("k", "empty", "v", "hard_reject");

  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kReject);
  EXPECT_EQ(decision.reason, "feedback_hard_rejected");
  EXPECT_TRUE(decision.hard_rejected);
}

TEST(ZenzFeedbackStoreTest, ManualBlockIsPersistentAndIdempotent) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  EXPECT_TRUE(store.RecordManualBlock("あいうえお", "empty", "愛上尾"));
  EXPECT_TRUE(store.RecordManualBlock("あいうえお", "empty", "愛上尾"));
  EXPECT_TRUE(store.IsManuallyBlocked("あいうえお", "empty", "愛上尾"));
  EXPECT_FALSE(store.IsManuallyBlocked("あいうえお", "empty", "愛上緒"));
  const auto entries = store.ListEntries();
  ASSERT_EQ(entries.size(), 1);
  EXPECT_TRUE(entries[0].hard_rejected);
  EXPECT_EQ(entries[0].rejected_count, 1);
  EXPECT_FALSE(store.RecordManualBlock("bad\nkey", "empty", "v"));
}

TEST(ZenzFeedbackStoreTest, DecideHardRejectOverridesAcceptedFeedback) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordAccepted("k", "empty", "v");
  store.RecordAccepted("k", "empty", "v");
  store.RecordRejected("k", "empty", "v", "hard_reject");

  const ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kReject);
  EXPECT_EQ(decision.reason, "feedback_hard_rejected");
  EXPECT_TRUE(decision.hard_rejected);
  EXPECT_GT(decision.total_score, 0);
}

TEST(ZenzFeedbackStoreTest, GetRankedCandidatesExcludesHardRejectedValue) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "kept");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordRejected("k", "empty", "blocked", "hard_reject");

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetRankedCandidates("k", "empty");

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "kept");
  EXPECT_FALSE(candidates[0].hard_rejected);
}

TEST(ZenzFeedbackStoreTest,
     GetRankedCandidatesExcludesAutoBlockedValueOnlyWhenPolicyEnabled) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "kept");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordRejected("k", "empty", "blocked",
                       "space_revert_zenz_to_mozc");
  store.RecordRejected("k", "empty", "blocked",
                       "space_revert_zenz_to_mozc");

  ZenzFeedbackAutoBlockPolicy policy;
  policy.enabled = true;
  policy.minimum_reject_count = 2;
  policy.minimum_reject_percentage = 40;

  std::vector<ZenzFeedbackCandidate> candidates =
      store.GetRankedCandidates("k", "empty", policy);

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "kept");

  policy.enabled = false;
  candidates = store.GetRankedCandidates("k", "empty", policy);

  ASSERT_EQ(candidates.size(), 2);
  EXPECT_EQ(candidates[0].value, "blocked");
  EXPECT_EQ(candidates[1].value, "kept");
}

TEST(ZenzFeedbackStoreTest,
     GetRankedCandidatesExcludesRejectDominantValueWithoutAutoBlock) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "kept");
  store.RecordAccepted("k", "empty", "dominant");
  store.RecordRejected("k", "empty", "dominant",
                       "space_revert_zenz_to_mozc");
  store.RecordRejected("k", "empty", "dominant",
                       "space_revert_zenz_to_mozc");

  ZenzFeedbackAutoBlockPolicy policy;
  policy.enabled = false;
  policy.minimum_reject_count = 1;
  policy.minimum_reject_percentage = 50;

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetRankedCandidates("k", "empty", policy);

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "kept");
}

TEST(ZenzFeedbackStoreTest,
     GetAcceptedCandidatesSharesSafeContextClassesForPromotion) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  // Feedback learned with a safe Japanese context must still help ordinary
  // conversion where the current lookup context is empty.  Otherwise a useful
  // Zenz correction disappears simply because the later conversion has no
  // preceding text.
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");

  const std::vector<ZenzFeedbackCandidate> empty_candidates =
      store.GetAcceptedCandidates("かれはてんてきです", "empty");

  ASSERT_EQ(empty_candidates.size(), 1);
  EXPECT_EQ(empty_candidates[0].value, "彼は天敵です");
  EXPECT_EQ(empty_candidates[0].accepted_count, 1);
  EXPECT_EQ(empty_candidates[0].rejected_count, 0);
  EXPECT_EQ(empty_candidates[0].reason, "feedback_preferred");

  const std::vector<ZenzFeedbackCandidate> symbol_candidates =
      store.GetAcceptedCandidates("かれはてんてきです", "symbol_or_other");

  ASSERT_EQ(symbol_candidates.size(), 1);
  EXPECT_EQ(symbol_candidates[0].value, "彼は天敵です");
  EXPECT_EQ(symbol_candidates[0].accepted_count, 1);
  EXPECT_EQ(symbol_candidates[0].rejected_count, 0);
  EXPECT_EQ(symbol_candidates[0].reason, "feedback_preferred");
}

TEST(ZenzFeedbackStoreTest,
     GetAcceptedCandidatesAggregatesSafeContextClassesByValue) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("かれはてんてきです", "empty", "彼は天敵です");
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");
  store.RecordAccepted("かれはてんてきです", "japanese_with_punctuation",
                       "彼は天敵です");
  store.RecordRejected("かれはてんてきです", "empty", "彼は天敵です",
                       "explicit_reject");

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetAcceptedCandidates("かれはてんてきです", "empty");

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "彼は天敵です");
  EXPECT_EQ(candidates[0].accepted_count, 3);
  EXPECT_EQ(candidates[0].rejected_count, 1);
  EXPECT_EQ(candidates[0].reason, "feedback_preferred");
}

TEST(ZenzFeedbackStoreTest,
     GetAcceptedCandidatesDoesNotShareSensitiveLikeContext) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("secret_key", "sensitive_like", "秘密候補");
  store.RecordAccepted("secret_key", "sensitive_like", "秘密候補");
  store.RecordAccepted("secret_key", "sensitive_like", "秘密候補");

  EXPECT_TRUE(
      store.GetAcceptedCandidates("secret_key", "empty").empty());
  EXPECT_TRUE(
      store.GetAcceptedCandidates("secret_key", "japanese_only").empty());
  EXPECT_TRUE(
      store.GetAcceptedCandidates("secret_key", "symbol_or_other").empty());
}

TEST(ZenzFeedbackStoreTest,
     GetAcceptedCandidatesAllowsSensitiveLikeExactMatch) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted(
      "はげんざいこうですが",
      "sensitive_like",
      "は現在こうですが");

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetAcceptedCandidates(
          "はげんざいこうですが",
          "sensitive_like");

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "は現在こうですが");
  EXPECT_EQ(candidates[0].accepted_count, 1);
  EXPECT_EQ(candidates[0].rejected_count, 0);

  const std::vector<ZenzFeedbackCandidate> normal_candidates =
      store.GetAcceptedCandidates(
          "はげんざいこうですが",
          "empty");

  EXPECT_TRUE(normal_candidates.empty());
}

TEST(ZenzFeedbackStoreTest, GetAcceptedCandidatesAcceptsUtf8Bom) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  // Create %USERPROFILE%\AppData\LocalLow\Mozlumi first.  This test intentionally
  // overwrites the TSV directly to simulate a file saved by tools/editors that
  // write UTF-8 with BOM.
  store.RecordAccepted("__mkdir__", "empty", "__mkdir__");

  {
    std::ofstream file(profile.feedback_path(),
                       std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(file);
    file << "\xEF\xBB\xBF"
         << "v2\taccepted\tかれはてんてきです\tjapanese_only\t彼は天敵です\t\n";
  }

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetAcceptedCandidates("かれはてんてきです", "empty");

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "彼は天敵です");
  EXPECT_EQ(candidates[0].accepted_count, 1);
  EXPECT_EQ(candidates[0].rejected_count, 0);
  EXPECT_EQ(candidates[0].reason, "feedback_preferred");
}

TEST(ZenzFeedbackStoreTest, GetAcceptedCandidatesNormalizesEmptyContextClass) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("empty_context_key", "", "空文脈候補");
  store.RecordAccepted("empty_context_key", "", "空文脈候補");

  const std::vector<ZenzFeedbackCandidate> candidates_from_empty =
      store.GetAcceptedCandidates("empty_context_key", "");
  const std::vector<ZenzFeedbackCandidate> candidates_from_empty_label =
      store.GetAcceptedCandidates("empty_context_key", "empty");

  ASSERT_EQ(candidates_from_empty.size(), 1);
  EXPECT_EQ(candidates_from_empty[0].value, "空文脈候補");
  EXPECT_EQ(candidates_from_empty[0].accepted_count, 2);
  EXPECT_EQ(candidates_from_empty[0].rejected_count, 0);

  ASSERT_EQ(candidates_from_empty_label.size(), 1);
  EXPECT_EQ(candidates_from_empty_label[0].value, "空文脈候補");
  EXPECT_EQ(candidates_from_empty_label[0].accepted_count, 2);
  EXPECT_EQ(candidates_from_empty_label[0].rejected_count, 0);
}

TEST(ZenzFeedbackStoreTest, ListEntriesAggregatesExactEntries) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("b", "empty", "B");
  store.RecordRejected("b", "empty", "B", "explicit_reject");
  store.RecordAccepted("a", "japanese_only", "A");

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();

  ASSERT_EQ(entries.size(), 2);

  EXPECT_EQ(entries[0].key, "a");
  EXPECT_EQ(entries[0].context_class, "japanese_only");
  EXPECT_EQ(entries[0].value, "A");
  EXPECT_EQ(entries[0].accepted_count, 1);
  EXPECT_EQ(entries[0].rejected_count, 0);
  EXPECT_EQ(entries[0].reason, "feedback_preferred");

  EXPECT_EQ(entries[1].key, "b");
  EXPECT_EQ(entries[1].context_class, "empty");
  EXPECT_EQ(entries[1].value, "B");
  EXPECT_EQ(entries[1].accepted_count, 1);
  EXPECT_EQ(entries[1].rejected_count, 1);
  EXPECT_EQ(entries[1].reason, "feedback_preferred");
  EXPECT_GT(store.Decide("b", "empty", "B").total_score, 0);
}

TEST(ZenzFeedbackStoreTest,
     FullSequenceFeedbackDoesNotMatchSegmentLocalLookup) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  // ZenzFeedbackStore is scoped to the complete Zenz reading/correction pair.
  // Recording a full-sequence observation must not implicitly create
  // segment-local or lexical-unit feedback.
  store.RecordAccepted("full_sequence_reading", "japanese_only",
                       "full_sequence_correction");
  store.RecordRejected("full_sequence_reading", "japanese_only",
                       "full_sequence_correction",
                       "space_revert_zenz_to_mozc");

  const std::vector<ZenzFeedbackCandidate> full_candidates =
      store.GetRankedCandidates("full_sequence_reading", "empty");
  ASSERT_EQ(full_candidates.size(), 1);
  EXPECT_EQ(full_candidates[0].value, "full_sequence_correction");
  EXPECT_EQ(full_candidates[0].accepted_count, 1);
  EXPECT_EQ(full_candidates[0].rejected_count, 1);
  EXPECT_GT(full_candidates[0].total_score, 0);

  EXPECT_TRUE(store.GetRankedCandidates("segment_reading", "empty").empty());
  EXPECT_EQ(store.Decide("segment_reading", "empty", "segment_correction")
                .action,
            ZenzFeedbackAction::kNeutral);

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();
  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].key, "full_sequence_reading");
  EXPECT_EQ(entries[0].context_class, "japanese_only");
  EXPECT_EQ(entries[0].value, "full_sequence_correction");
  EXPECT_EQ(entries[0].accepted_count, 1);
  EXPECT_EQ(entries[0].rejected_count, 1);
}

TEST(ZenzFeedbackStoreTest, AcceptedAppendReportsSuccessAndValidationFailure) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  EXPECT_TRUE(store.RecordAccepted("k", "empty", "v"));
  // An unsafe record cannot be appended or later compensated.
  EXPECT_FALSE(store.RecordAccepted("bad\nkey", "empty", "v"));
  const ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.accepted_count, 1);
}

#if defined(_WIN32)
TEST(ZenzFeedbackStoreTest, AcceptedAppendReportsExclusiveFileLockFailure) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("k", "empty", "v"));

  const std::wstring path = DatabasePath(profile).native();
  HANDLE lock = ::CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  ASSERT_NE(lock, INVALID_HANDLE_VALUE);
  EXPECT_FALSE(store.RecordAccepted("k", "empty", "v"));
  ::CloseHandle(lock);

  const ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.accepted_count, 1);
}
#endif  // _WIN32

TEST(ZenzFeedbackStoreTest, AcceptedRollbackCancelsOnlyOneAcceptedObservation) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordAccepted("k", "empty", "v");
  store.RecordAcceptedRollback("k", "empty", "v", "undo_after_commit");

  const ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(decision.accepted_count, 1);
  EXPECT_EQ(decision.rejected_count, 0);
  EXPECT_GT(decision.total_score, 0);
}

TEST(ZenzFeedbackStoreTest, AcceptedRollbackDoesNotCreateNegativeEvidence) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordAcceptedRollback("k", "empty", "v", "backspace_after_commit");

  const ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kNeutral);
  EXPECT_EQ(decision.accepted_count, 0);
  EXPECT_EQ(decision.rejected_count, 0);
  EXPECT_EQ(decision.total_score, 0);
  EXPECT_TRUE(store.ListEntries().empty());

  // A later real acceptance must not be consumed by an older rollback marker.
  store.RecordAccepted("k", "empty", "v");
  const ZenzFeedbackDecision accepted_again =
      store.Decide("k", "empty", "v");
  EXPECT_EQ(accepted_again.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(accepted_again.accepted_count, 1);
  EXPECT_EQ(accepted_again.rejected_count, 0);
}

TEST(ZenzFeedbackStoreTest, DeleteEntryRemovesOnlyMatchingRawRecords) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("k", "empty", "削除対象");
  store.RecordAccepted("k", "empty", "削除対象");
  store.RecordRejected("k", "empty", "削除対象", "explicit_reject");
  store.RecordAccepted("k", "empty", "残す");
  store.RecordAccepted("k", "japanese_only", "削除対象");

  EXPECT_TRUE(store.DeleteEntry("k", "empty", "削除対象"));

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();

  ASSERT_EQ(entries.size(), 2);

  auto find_entry = [&](const char* key,
                        const char* context_class,
                        const char* value) -> const ZenzFeedbackEntry* {
    for (const ZenzFeedbackEntry& entry : entries) {
      if (entry.key == key &&
          entry.context_class == context_class &&
          entry.value == value) {
        return &entry;
      }
    }
    return nullptr;
  };

  EXPECT_EQ(find_entry("k", "empty", "削除対象"), nullptr);

  const ZenzFeedbackEntry* empty_remaining =
      find_entry("k", "empty", "残す");
  ASSERT_NE(empty_remaining, nullptr);
  EXPECT_EQ(empty_remaining->accepted_count, 1);
  EXPECT_EQ(empty_remaining->rejected_count, 0);
  EXPECT_EQ(empty_remaining->reason, "feedback_preferred");

  const ZenzFeedbackEntry* japanese_only_remaining =
      find_entry("k", "japanese_only", "削除対象");
  ASSERT_NE(japanese_only_remaining, nullptr);
  EXPECT_EQ(japanese_only_remaining->accepted_count, 1);
  EXPECT_EQ(japanese_only_remaining->rejected_count, 0);
  EXPECT_EQ(japanese_only_remaining->reason, "feedback_preferred");
}

TEST(ZenzFeedbackStoreTest, ClearAllRemovesAllEntries) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("k", "empty", "v");
  ASSERT_FALSE(store.ListEntries().empty());

  EXPECT_TRUE(store.ClearAll());
  EXPECT_TRUE(store.ListEntries().empty());

  std::ifstream file(profile.feedback_path(), std::ios::binary);
  EXPECT_FALSE(file);
}

TEST(ZenzFeedbackStoreTest, ExportAndImportReplacePreservesRecords) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("k", "empty", "v");
  store.RecordRejected("k", "empty", "v", "explicit_reject");

  const auto export_path = profile.temp_file_path("export.tsv");
  ASSERT_TRUE(store.ExportToFile(export_path));

  ASSERT_TRUE(store.ClearAll());
  ASSERT_TRUE(store.ListEntries().empty());

  ASSERT_TRUE(store.ImportFromFile(
      export_path, ZenzFeedbackImportMode::kReplace));

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();

  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].key, "k");
  EXPECT_EQ(entries[0].context_class, "empty");
  EXPECT_EQ(entries[0].value, "v");
  EXPECT_EQ(entries[0].accepted_count, 1);
  EXPECT_EQ(entries[0].rejected_count, 1);
  EXPECT_EQ(entries[0].reason, "feedback_preferred");
  EXPECT_GT(store.Decide("k", "empty", "v").total_score, 0);
}

TEST(ZenzFeedbackStoreTest, ImportAppendKeepsExistingRecords) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("existing", "empty", "既存");

  const auto import_path = profile.temp_file_path("import_append.tsv");
  {
    std::ofstream file(import_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(file);
    file << "v2\taccepted\timported\tempty\t追加\t\n";
  }

  ASSERT_TRUE(store.ImportFromFile(
      import_path, ZenzFeedbackImportMode::kAppend));

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();

  ASSERT_EQ(entries.size(), 2);
  EXPECT_EQ(entries[0].key, "existing");
  EXPECT_EQ(entries[0].value, "既存");
  EXPECT_EQ(entries[1].key, "imported");
  EXPECT_EQ(entries[1].value, "追加");
}

TEST(ZenzFeedbackStoreTest, ImportRejectsMalformedFileWithoutChangingExisting) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("existing", "empty", "既存");

  const auto import_path =
      profile.temp_file_path("import_malformed.tsv");
  {
    std::ofstream file(import_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(file);
    file << "v2\tunknown_action\tk\tempty\tv\t\n";
  }

  EXPECT_FALSE(store.ImportFromFile(
      import_path, ZenzFeedbackImportMode::kAppend));

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();

  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].key, "existing");
  EXPECT_EQ(entries[0].context_class, "empty");
  EXPECT_EQ(entries[0].value, "既存");
  EXPECT_EQ(entries[0].accepted_count, 1);
  EXPECT_EQ(entries[0].rejected_count, 0);
}

TEST(ZenzFeedbackStoreTest, MinimumKeyLengthExcludesAutomaticButRecordsRemain) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("はし", "japanese_only", "橋");
  store.RecordRejected("はし", "japanese_only", "橋",
                       "space_revert_zenz_to_mozc");
  store.RecordAccepted("おねがいします", "empty", "お願いします");

  ZenzFeedbackReusePolicy policy;
  policy.minimum_key_length_enabled = true;
  policy.minimum_key_length = 7;
  policy.auto_block_policy.enabled = true;
  policy.auto_block_policy.minimum_reject_count = 1;
  policy.auto_block_policy.minimum_reject_percentage = 50;

  const auto short_decision = store.Decide("はし", "japanese_only", "橋", policy);
  EXPECT_EQ(short_decision.action, ZenzFeedbackAction::kNeutral);
  EXPECT_EQ(short_decision.reason, "feedback_key_length_excluded");
  EXPECT_EQ(short_decision.accepted_count, 1);
  EXPECT_EQ(short_decision.rejected_count, 1);
  EXPECT_FALSE(short_decision.auto_blocked);
  EXPECT_TRUE(store.GetRankedCandidates("はし", "empty", policy).empty());
  EXPECT_TRUE(store.GetAcceptedCandidates("はし", "empty", policy).empty());

  const auto long_decision = store.Decide("おねがいします", "empty",
                                          "お願いします", policy);
  EXPECT_EQ(long_decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(store.GetRankedCandidates("おねがいします", "empty", policy).size(), 1);

  const auto entries = store.ListEntries(policy);
  ASSERT_EQ(entries.size(), 2);
  for (const auto& entry : entries) {
    EXPECT_EQ(entry.reuse_excluded, entry.key == "はし");
  }
}

TEST(ZenzFeedbackStoreTest, MinimumKeyLengthBoundarySixAndSeven) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  // Both keys are Unicode kana strings; this must not count UTF-8 bytes.
  store.RecordAccepted("あしたはあめ", "empty", "明日は雨");  // 6 chars
  store.RecordAccepted("おねがいします", "empty", "お願いします");  // 7 chars

  ZenzFeedbackReusePolicy policy;
  policy.minimum_key_length_enabled = true;
  policy.minimum_key_length = 7;

  EXPECT_TRUE(store.GetRankedCandidates("あしたはあめ", "empty", policy).empty());
  EXPECT_EQ(store.Decide("あしたはあめ", "empty", "明日は雨", policy).action,
            ZenzFeedbackAction::kNeutral);
  EXPECT_EQ(store.GetRankedCandidates("おねがいします", "empty", policy).size(),
            1);
  EXPECT_EQ(store.Decide("おねがいします", "empty", "お願いします", policy).action,
            ZenzFeedbackAction::kPrefer);

  // Changing settings immediately reactivates the same persisted observation.
  policy.minimum_key_length = 6;
  EXPECT_EQ(store.GetRankedCandidates("あしたはあめ", "empty", policy).size(), 1);
}

TEST(ZenzFeedbackStoreTest, ManualHardRejectOverridesMinimumKeyLength) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  store.RecordAccepted("はし", "empty", "橋");
  store.RecordRejected("はし", "empty", "橋", "hard_reject");

  ZenzFeedbackReusePolicy policy;
  policy.minimum_key_length_enabled = true;
  policy.minimum_key_length = 7;
  const auto decision = store.Decide("はし", "empty", "橋", policy);
  EXPECT_TRUE(decision.hard_rejected);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kReject);
  EXPECT_EQ(decision.reason, "feedback_hard_rejected");
  EXPECT_TRUE(store.GetRankedCandidates("はし", "empty", policy).empty());
  const auto entries = store.ListEntries(policy);
  ASSERT_EQ(entries.size(), 1);
  EXPECT_FALSE(entries[0].reuse_excluded);
}

TEST(ZenzFeedbackStoreTest, ThresholdCanBeDisabledOrChangedWithoutDataLoss) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  store.RecordAccepted("はし", "empty", "橋");
  ZenzFeedbackReusePolicy policy;
  policy.minimum_key_length_enabled = true;
  policy.minimum_key_length = 7;
  EXPECT_TRUE(store.GetRankedCandidates("はし", "empty", policy).empty());
  policy.minimum_key_length = 2;
  EXPECT_EQ(store.GetRankedCandidates("はし", "empty", policy).size(), 1);
  policy.minimum_key_length = 7;
  policy.minimum_key_length_enabled = false;
  EXPECT_EQ(store.GetRankedCandidates("はし", "empty", policy).size(), 1);
}

#else  // defined(_WIN32) || defined(__APPLE__)

TEST(ZenzFeedbackStoreTest, SkippedOnUnsupportedPlatform) {
  GTEST_SKIP()
      << "ZenzFeedbackStore persistence is supported on Windows and macOS.";
}

#endif  // defined(_WIN32) || defined(__APPLE__)

}  // namespace
}  // namespace session
}  // namespace mozc
