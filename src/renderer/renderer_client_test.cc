// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "renderer/renderer_client.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/clock_mock.h"
#include "base/number_util.h"
#include "base/version.h"
#include "ipc/ipc.h"
#include "protocol/commands.pb.h"
#include "protocol/renderer_command.pb.h"
#include "testing/gunit.h"

#if defined(_WIN32)
#include <windows.h>

#include "base/process.h"
#elif defined(__APPLE__)
#include <unistd.h>
#endif

#if defined(__linux__) && !defined(__ANDROID__)
#include <unistd.h>
#include "renderer/linux_renderer_restart.h"
#endif

namespace mozc {
namespace renderer {
namespace {

#if defined(__linux__) && !defined(__ANDROID__)
TEST(LinuxRendererRestartTest, SlowProcessIsNotRestarted) {
  LinuxRendererRestart guard;
  guard.Track(getpid());
  EXPECT_FALSE(guard.TryRestart(absl::UnixEpoch(), absl::Seconds(30), 5));
}

TEST(LinuxRendererRestartTest, RapidDeathsEvenAfterReady) {
  LinuxRendererRestart guard;
  auto now = absl::UnixEpoch();
  const auto interval = absl::Seconds(30);
  for (int i = 0; i < 5; ++i) {
    EXPECT_TRUE(guard.TryRestart(now, interval, 5));
    guard.Connected(now + absl::Seconds(1), interval);
    EXPECT_FALSE(guard.TryRestart(now + interval - absl::Milliseconds(1), interval, 5));
    now += interval;
  }
  EXPECT_FALSE(guard.TryRestart(now, interval, 5));
  guard.Connected(now, interval);
  EXPECT_TRUE(guard.TryRestart(now, interval, 5));
}
#endif

constexpr char kTestServiceName[] = "renderer_test";

std::string UpdateVersion(int diff) {
  std::vector<std::string> tokens =
      absl::StrSplit(Version::GetMozcVersion(), '.', absl::SkipEmpty());
  EXPECT_EQ(tokens.size(), 4);
  tokens[3] = absl::StrCat(NumberUtil::SimpleAtoi(tokens[3]) + diff);
  return absl::StrJoin(tokens, ".");
}

struct IPCClientParams {
  int counter = 0;
  int failures = 0;
  uint32_t pid = 0;
  std::vector<bool> visible;
  bool connected = false;
  IPCErrorType error = IPC_NO_ERROR;
  uint32_t server_protocol_version = IPC_PROTOCOL_VERSION;
  std::string server_product_version = Version::GetMozcVersion();
};

class TestIPCClient : public IPCClientInterface {
 public:
  explicit TestIPCClient(IPCClientParams& params) : params_(params) {}

  bool Connected() const override { return params_.connected; }

  uint32_t GetServerProtocolVersion() const override {
    return params_.server_protocol_version;
  }

  absl::string_view GetServerProductVersion() const override {
    return params_.server_product_version;
  }

  uint32_t GetServerProcessId() const override { return params_.pid; }

  bool Call(absl::string_view request, std::string* response,
            absl::Duration timeout) override {
    ++params_.counter;
    commands::RendererCommand command;
    if (!command.ParseFromString(request)) {
      return false;
    }
    params_.visible.push_back(command.visible());
    if (params_.failures > 0) {
      --params_.failures;
      return false;
    }
    return true;
  }

  IPCErrorType GetLastIPCError() const override { return params_.error; }

 protected:
  IPCClientParams& params_;
};

class TestIPCClientFactory : public IPCClientFactoryInterface {
 public:
  explicit TestIPCClientFactory(IPCClientParams& client_params)
      : client_params_(client_params) {}

  std::unique_ptr<IPCClientInterface> NewClient(
      absl::string_view name, absl::string_view path_name) override {
    return std::make_unique<TestIPCClient>(client_params_);
  }

  std::unique_ptr<IPCClientInterface> NewClient(
      absl::string_view name) override {
    return std::make_unique<TestIPCClient>(client_params_);
  }

 private:
  IPCClientParams& client_params_;
};

class TestRendererLauncher : public RendererLauncherInterface {
 public:
  TestRendererLauncher()
      : start_renderer_called_(false),
        force_terminate_renderer_called_(false),
        available_(false),
        can_connect_(false) {}

  // implement StartServer.
  // return true if server can launched successfully.
  void StartRenderer(
      absl::string_view name, absl::string_view renderer_path,
      bool disable_renderer_path_check,
      IPCClientFactoryInterface* ipc_client_factory_interface) override {
    start_renderer_called_ = true;
    LOG(INFO) << name << " " << renderer_path;
  }

  bool ForceTerminateRenderer(absl::string_view name) override {
    force_terminate_renderer_called_ = true;
    return true;
  }

  void OnFatal(RendererErrorType type) override {
    LOG(ERROR) << static_cast<int>(type);
  }

  // return true if the renderer is running
  bool IsAvailable() const override { return available_; }

  // return true if client can make a IPC connection.
  bool CanConnect() const override { return can_connect_; }

  void SetPendingCommand(const commands::RendererCommand& command) override {
    set_pending_command_called_ = true;
  }

  void set_suppress_error_dialog(bool suppress) override {}

  void Reset() {
    start_renderer_called_ = false;
    force_terminate_renderer_called_ = false;
    available_ = false;
    can_connect_ = false;
    set_pending_command_called_ = false;
  }

  void set_available(bool available) { available_ = available; }

  void set_can_connect(bool can_connect) { can_connect_ = can_connect; }

  bool is_start_renderer_called() const { return start_renderer_called_; }

  bool is_force_terminate_renderer_called() const {
    return force_terminate_renderer_called_;
  }

  bool is_set_pending_command_called() const {
    return set_pending_command_called_;
  }

 private:
  bool start_renderer_called_;
  bool force_terminate_renderer_called_;
  bool available_;
  bool can_connect_;
  bool set_pending_command_called_;
};

class RendererClientTest : public ::testing::Test {
 protected:
  RendererClientTest() : factory_(client_params_) {}

  std::unique_ptr<RendererClient> NewClient() {
    return RendererClient::CreateForTesting(
        kTestServiceName, &factory_, &launcher_,
        RendererClient::RendererPathCheckMode::ENABLED);
  }

  void Reset() { client_params_.counter = 0; }

  IPCClientParams client_params_;
  TestIPCClientFactory factory_;
  TestRendererLauncher launcher_;
};

commands::RendererCommand Update(bool visible) {
  commands::RendererCommand command;
  command.set_type(commands::RendererCommand::UPDATE);
  command.set_visible(visible);
  if (visible) {
    command.mutable_output()->set_id(1);
  }
  return command;
}

#if defined(_WIN32) || defined(__APPLE__)
TEST_F(RendererClientTest, DesktopRestartAfterReadyDeliversOnlyLatestUpdate) {
  auto client = RendererClient::CreateForTesting(
      kTestServiceName, &factory_, nullptr,
      RendererClient::RendererPathCheckMode::DISABLED);
  client->SetLaunchingForTesting(true);
  client_params_.connected = true;
  client->SetLaunchingForTesting(false);
  ASSERT_TRUE(client->IsAvailable());
  client_params_.connected = false;
  ASSERT_TRUE(client->ExecCommand(Update(true)));
  ASSERT_FALSE(client->IsAvailable());
  EXPECT_TRUE(client->ExecCommand(Update(false)));
  client_params_.connected = true;
  client->SetLaunchingForTesting(false);
  EXPECT_EQ(client_params_.visible, std::vector<bool>({false}));
  EXPECT_TRUE(client->IsAvailable());
}

TEST_F(RendererClientTest, DesktopRestartWaitsForStabilityAndRespectsLimit) {
  ScopedClockMock clock(absl::UnixEpoch());
  auto client = RendererClient::CreateForTesting(
      kTestServiceName, &factory_, nullptr,
      RendererClient::RendererPathCheckMode::DISABLED);
  client->SetLaunchingForTesting(true);
  client_params_.connected = true;
  client->SetLaunchingForTesting(false);
  for (int i = 0; i < 5; ++i) {
    client_params_.connected = false;
    EXPECT_TRUE(client->ExecCommand(Update(true)));
    ASSERT_FALSE(client->IsAvailable());
    client_params_.connected = true;
    client->SetLaunchingForTesting(false);
    ASSERT_TRUE(client->IsAvailable());
    EXPECT_EQ(client_params_.counter, i + 1);
    client_params_.connected = false;
    clock->Advance(absl::Seconds(29));
    EXPECT_TRUE(client->ExecCommand(Update(true)));
    EXPECT_TRUE(client->IsAvailable());  // No new startup during cooldown.
    clock->Advance(absl::Seconds(1));
  }
  EXPECT_TRUE(client->ExecCommand(Update(true)));
  EXPECT_TRUE(client->IsAvailable());  // Budget exhausted.
  client_params_.connected = true;
  EXPECT_TRUE(client->ExecCommand(Update(false)));
  client_params_.connected = false;
  EXPECT_TRUE(client->ExecCommand(Update(true)));
  EXPECT_FALSE(client->IsAvailable());  // Stable connection reset the budget.
}

TEST_F(RendererClientTest, DesktopRestartDoesNotDuplicateLivingProcess) {
  auto client = RendererClient::CreateForTesting(
      kTestServiceName, &factory_, nullptr,
      RendererClient::RendererPathCheckMode::DISABLED);
#if defined(_WIN32)
  client_params_.pid = ::GetCurrentProcessId();
#else
  client_params_.pid = getpid();
#endif
  client->SetLaunchingForTesting(true);
  client_params_.connected = true;
  EXPECT_TRUE(client->ExecCommand(Update(true)));
  client->SetLaunchingForTesting(false);
  client_params_.connected = false;
  EXPECT_TRUE(client->ExecCommand(Update(true)));
  EXPECT_TRUE(client->IsAvailable());
  client_params_.connected = true;
  EXPECT_TRUE(client->ExecCommand(Update(false)));
  EXPECT_EQ(client_params_.visible, std::vector<bool>({true, false}));
}

#if defined(_WIN32)
TEST_F(RendererClientTest, RestartAfterExitWithOpenProcessHandle) {
  wchar_t exe[32768] = {};
  const DWORD n = ::GetModuleFileNameW(nullptr, exe, 32768);
  ASSERT_GT(n, 0u);
  ASSERT_LT(n, 32768u);
  std::wstring command = L"\"" + std::wstring(exe) +
      L"\" --gtest_filter=RendererClientTest.InitialState --gtest_output=";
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
  const BOOL started = ::CreateProcessW(exe, command.data(), nullptr, nullptr,
                                        FALSE, 0, nullptr, nullptr,
                                        &startup, &process);
  if (size != 0) {
    EXPECT_TRUE(::SetEnvironmentVariableW(kExitMarker, marker_path));
  }
  ASSERT_TRUE(started);
  ::CloseHandle(process.hThread);
  // Keep the process object alive so OpenProcess can still succeed.
  std::unique_ptr<void, decltype(&::CloseHandle)> child(process.hProcess,
                                                       ::CloseHandle);
  ASSERT_EQ(::WaitForSingleObject(child.get(), 30000), WAIT_OBJECT_0);
  DWORD code = 0;
  ASSERT_TRUE(::GetExitCodeProcess(child.get(), &code));
  ASSERT_EQ(code, 0u);
  EXPECT_FALSE(Process::IsProcessAlive(process.dwProcessId, true));

  auto client = RendererClient::CreateForTesting(
      kTestServiceName, &factory_, nullptr,
      RendererClient::RendererPathCheckMode::DISABLED);
  client_params_.pid = process.dwProcessId;
  client->SetLaunchingForTesting(true);
  client_params_.connected = true;
  ASSERT_TRUE(client->ExecCommand(Update(true)));
  client->SetLaunchingForTesting(false);
  ASSERT_TRUE(client->IsAvailable());
  client_params_.connected = false;
  ASSERT_TRUE(client->ExecCommand(Update(true)));
  EXPECT_FALSE(client->IsAvailable());  // Restart has begun.
}
#endif

TEST_F(RendererClientTest, DesktopActivationDropsStaleShowAfterFailure) {
  ScopedClockMock clock(absl::UnixEpoch());
  auto client = RendererClient::CreateForTesting(
      kTestServiceName, &factory_, nullptr,
      RendererClient::RendererPathCheckMode::DISABLED);
  client->SetLaunchingForTesting(true);
  ASSERT_TRUE(client->ExecCommand(Update(true)));
  client_params_.connected = false;
  client->SetLaunchingForTesting(false);
  ASSERT_FALSE(client->IsAvailable());
  clock->Advance(absl::Seconds(30));
  ASSERT_TRUE(client->Activate());
  client_params_.connected = true;
  client->SetLaunchingForTesting(false);
  EXPECT_TRUE(client->IsAvailable());
  EXPECT_TRUE(client_params_.visible.empty());
}

TEST_F(RendererClientTest, DesktopActivationDoesNotResendFailedShow) {
  ScopedClockMock clock(absl::UnixEpoch());
  auto client = RendererClient::CreateForTesting(
      kTestServiceName, &factory_, nullptr,
      RendererClient::RendererPathCheckMode::DISABLED);
  client->SetLaunchingForTesting(true);
  ASSERT_TRUE(client->ExecCommand(Update(true)));
  client_params_.connected = true;
  client_params_.failures = 1;
  client->SetLaunchingForTesting(false);
  ASSERT_FALSE(client->IsAvailable());
  clock->Advance(absl::Seconds(30));
  client_params_.connected = false;
  ASSERT_TRUE(client->Activate());
  client_params_.connected = true;
  client->SetLaunchingForTesting(false);
  EXPECT_TRUE(client->IsAvailable());
  EXPECT_EQ(client_params_.visible, std::vector<bool>({true}));
}

TEST_F(RendererClientTest, DesktopRestartFailureRetainsHide) {
  ScopedClockMock clock(absl::UnixEpoch());
  auto client = RendererClient::CreateForTesting(
      kTestServiceName, &factory_, nullptr,
      RendererClient::RendererPathCheckMode::DISABLED);
  client->SetLaunchingForTesting(true);
  EXPECT_TRUE(client->ExecCommand(Update(true)));
  EXPECT_TRUE(client->ExecCommand(Update(false)));
  client_params_.connected = true;
  client_params_.failures = 1;
  client->SetLaunchingForTesting(false);
  EXPECT_FALSE(client->IsAvailable());
  clock->Advance(absl::Seconds(30));
  client_params_.connected = false;
  EXPECT_TRUE(client->Activate());
  client_params_.connected = true;
  client->SetLaunchingForTesting(false);
  EXPECT_TRUE(client->IsAvailable());
  EXPECT_EQ(client_params_.visible, std::vector<bool>({false, false}));
}

TEST_F(RendererClientTest, DesktopRestartMissedReadyCanRetry) {
  ScopedClockMock clock(absl::UnixEpoch());
  auto client = RendererClient::CreateForTesting(
      kTestServiceName, &factory_, nullptr,
      RendererClient::RendererPathCheckMode::DISABLED);
  client->SetLaunchingForTesting(true);
  EXPECT_TRUE(client->ExecCommand(Update(true)));
  client->SetLaunchingForTesting(false);
  ASSERT_FALSE(client->IsAvailable());
  EXPECT_EQ(client_params_.counter, 0);
  clock->Advance(absl::Seconds(30));
  EXPECT_TRUE(client->ExecCommand(Update(true)));
  client_params_.connected = true;
  client->SetLaunchingForTesting(false);
  EXPECT_EQ(client_params_.visible, std::vector<bool>({true}));
}
#endif

TEST_F(RendererClientTest, HideSupersedesShowDuringLaunch) {
  auto client = RendererClient::CreateForTesting(
      kTestServiceName, &factory_, nullptr,
      RendererClient::RendererPathCheckMode::DISABLED);
  client->SetLaunchingForTesting(true);
  EXPECT_TRUE(client->ExecCommand(Update(true)));
  EXPECT_TRUE(client->ExecCommand(Update(false)));
  EXPECT_EQ(client_params_.counter, 0);
  client_params_.connected = true;
  client->SetLaunchingForTesting(false);
  EXPECT_EQ(client_params_.visible, std::vector<bool>({false}));
}

TEST_F(RendererClientTest, DisconnectedHideReplacesPendingUpdate) {
  auto client = NewClient();
  launcher_.set_can_connect(true);
  EXPECT_TRUE(client->ExecCommand(Update(false)));
  EXPECT_TRUE(launcher_.is_set_pending_command_called());
  EXPECT_FALSE(launcher_.is_start_renderer_called());
}

TEST_F(RendererClientTest, SenderRetriesHideAfterConnectionFailure) {
  for (const auto error : {IPC_NO_ERROR, IPC_TIMEOUT_ERROR}) {
    auto client = NewClient();
    launcher_.set_can_connect(true);
    client_params_.connected = false;
    client_params_.error = error;
    client_params_.visible.clear();
    int waits = 0;
    EXPECT_TRUE(client->ExecCommandForSender(Update(false), [&] {
      ++waits;
      client_params_.connected = true;
      client_params_.error = IPC_NO_ERROR;
      return true;
    }));
    EXPECT_EQ(waits, 1);
    EXPECT_EQ(client_params_.visible, std::vector<bool>({false}));
    EXPECT_FALSE(launcher_.is_start_renderer_called());
  }
}

TEST_F(RendererClientTest, SenderRetriesFailedHide) {
  auto client = NewClient();
  launcher_.set_can_connect(true);
  client_params_.connected = true;
  client_params_.failures = 1;
  EXPECT_TRUE(client->ExecCommandForSender(Update(false), [] { return true; }));
  EXPECT_EQ(client_params_.visible, std::vector<bool>({false, false}));
}

TEST_F(RendererClientTest, NewShowInterruptsHideRetry) {
  auto client = NewClient();
  launcher_.set_can_connect(true);
  client_params_.connected = true;
  client_params_.failures = 1;
  bool new_show = false;
  client->ExecCommandForSender(Update(false), [&] {
    new_show = true;
    return false;
  });
  ASSERT_TRUE(new_show);
  EXPECT_TRUE(client->ExecCommandForSender(Update(true), [] { return true; }));
  EXPECT_EQ(client_params_.visible, std::vector<bool>({false, true}));
}

TEST_F(RendererClientTest, SenderStopsAfterTwoHideRetries) {
  auto client = NewClient();
  launcher_.set_can_connect(true);
  client_params_.connected = true;
  client_params_.failures = 5;
  EXPECT_FALSE(client->ExecCommandForSender(Update(false), [] { return true; }));
  EXPECT_EQ(client_params_.counter, 3);
}

TEST_F(RendererClientTest, QuitInterruptsHideRetry) {
  auto client = NewClient();
  launcher_.set_can_connect(true);
  client_params_.connected = true;
  client_params_.failures = 1;
  int waits = 0;
  client->ExecCommandForSender(Update(false), [&] {
    ++waits;
    return false;
  });
  EXPECT_EQ(waits, 1);
  EXPECT_EQ(client_params_.counter, 1);
}

TEST_F(RendererClientTest, RegularCallerDoesNotRetryOnSendFailure) {
  auto client = NewClient();
  launcher_.set_can_connect(true);
  client_params_.connected = true;
  client_params_.failures = 1;
  EXPECT_TRUE(client->ExecCommand(Update(false)));
  EXPECT_EQ(client_params_.counter, 1);
}

TEST_F(RendererClientTest, NoRetryForShowOrNonUpdate) {
  auto client = NewClient();
  launcher_.set_can_connect(true);
  client_params_.connected = true;
  client_params_.failures = 2;
  int waits = 0;
  auto wait = [&] {
    ++waits;
    return true;
  };
  client->ExecCommandForSender(Update(true), wait);
  commands::RendererCommand noop;
  noop.set_type(commands::RendererCommand::NOOP);
  client->ExecCommandForSender(noop, wait);
  EXPECT_EQ(waits, 0);
  EXPECT_EQ(client_params_.counter, 2);
}

TEST_F(RendererClientTest, InitialState) {
  std::unique_ptr<RendererClient> client = NewClient();
  EXPECT_FALSE(client->IsAvailable());
}

TEST_F(RendererClientTest, ActivateTest) {
  std::unique_ptr<RendererClient> client = NewClient();
  {
    launcher_.set_available(true);
    EXPECT_TRUE(client->IsAvailable());
    launcher_.set_available(false);
    EXPECT_FALSE(client->IsAvailable());
  }

  {
    // No connection may happen if can_connect is false
    launcher_.set_available(false);
    launcher_.set_can_connect(false);
    Reset();
    EXPECT_TRUE(client->Activate());
    EXPECT_EQ(client_params_.counter, 0);
  }

  {
    // No connection may happen if connected return false
    launcher_.set_available(false);
    launcher_.set_can_connect(true);
    client_params_.connected = false;
    Reset();
    EXPECT_TRUE(client->Activate());
    EXPECT_EQ(client_params_.counter, 0);
  }

  {
    // one IPC call happens
    launcher_.set_available(false);
    launcher_.set_can_connect(true);
    client_params_.connected = true;
    Reset();
    EXPECT_TRUE(client->Activate());
    EXPECT_EQ(client_params_.counter, 1);
  }

  {
    // once launcher is available, no IPC call happens
    // with Activate()
    launcher_.set_available(true);
    Reset();
    EXPECT_TRUE(client->Activate());
    EXPECT_TRUE(client->Activate());
    EXPECT_TRUE(client->Activate());
    EXPECT_EQ(client_params_.counter, 0);
  }
}

TEST_F(RendererClientTest, LaunchTest) {
  std::unique_ptr<RendererClient> client = NewClient();

  commands::RendererCommand command;
  command.mutable_output()->set_id(0);
  command.set_type(commands::RendererCommand::NOOP);

  {
    // if can connect is false,
    // renderer is not launched
    launcher_.Reset();
    launcher_.set_can_connect(false);
    client_params_.connected = false;
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_FALSE(launcher_.is_start_renderer_called());
  }

  {
    // if connection is not available, start renderer process
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = false;
    command.set_visible(true);
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(launcher_.is_start_renderer_called());
  }

  {
    // if connection is not available,
    // but the command type is HIDE, renderer is not launched
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = false;
    command.set_visible(false);
    command.set_type(commands::RendererCommand::UPDATE);
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_FALSE(launcher_.is_start_renderer_called());
  }

  {
    command.set_type(commands::RendererCommand::NOOP);
    // if every state is OK, renderer is not launched
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = true;
    command.set_visible(true);
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_FALSE(launcher_.is_start_renderer_called());
  }
}

TEST_F(RendererClientTest, ConnectionTest) {
  std::unique_ptr<RendererClient> client = NewClient();

  commands::RendererCommand command;
  command.set_type(commands::RendererCommand::NOOP);

  {
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = true;
    Reset();
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(client->ExecCommand(command));

    // IPC should be called three times
    EXPECT_EQ(client_params_.counter, 3);
  }

  {
    // launcher denies connection
    launcher_.Reset();
    launcher_.set_can_connect(false);
    client_params_.connected = true;
    Reset();
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_EQ(client_params_.counter, 0);
  }

  {
    // IPC connection is lost.
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = false;
    Reset();
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_EQ(client_params_.counter, 0);
  }
}

TEST_F(RendererClientTest, ShutdownTest) {
  std::unique_ptr<RendererClient> client = NewClient();

  {
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = true;
    Reset();

    // Shutdown with commands::RendererCommand::SHUTDOWN command
    EXPECT_TRUE(client->Shutdown(false));
    EXPECT_FALSE(launcher_.is_force_terminate_renderer_called());
    EXPECT_EQ(client_params_.counter, 1);
  }

  {
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = true;
    Reset();

    // Shutdown with ForceTerminateRenderer
    EXPECT_TRUE(client->Shutdown(true));
    EXPECT_TRUE(launcher_.is_force_terminate_renderer_called());
    EXPECT_EQ(client_params_.counter, 0);
  }

  {
    launcher_.Reset();
    launcher_.set_can_connect(false);
    client_params_.connected = false;
    Reset();

    EXPECT_TRUE(client->Shutdown(false));
    EXPECT_FALSE(launcher_.is_force_terminate_renderer_called());
    EXPECT_EQ(client_params_.counter, 0);
  }

  {
    launcher_.Reset();
    launcher_.set_can_connect(false);
    client_params_.connected = false;
    Reset();

    EXPECT_TRUE(client->Shutdown(true));
    EXPECT_FALSE(launcher_.is_force_terminate_renderer_called());
    EXPECT_EQ(client_params_.counter, 0);
  }
}

TEST_F(RendererClientTest, ProtocolVersionMismatchNewer) {
  std::unique_ptr<RendererClient> client = NewClient();

  commands::RendererCommand command;
  command.set_type(commands::RendererCommand::NOOP);

  {
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = true;
    Reset();
    client_params_.server_protocol_version = IPC_PROTOCOL_VERSION - 1;
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(launcher_.is_force_terminate_renderer_called());
    EXPECT_EQ(client_params_.counter, 0);
  }
}

TEST_F(RendererClientTest, ProtocolVersionMismatchOlder) {
  std::unique_ptr<RendererClient> client = NewClient();

  commands::RendererCommand command;
  command.set_type(commands::RendererCommand::NOOP);

  {
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = true;
    Reset();
    client_params_.server_protocol_version = IPC_PROTOCOL_VERSION + 1;
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_FALSE(launcher_.is_force_terminate_renderer_called());
    EXPECT_EQ(client_params_.counter, 0);
  }
}

TEST_F(RendererClientTest, MozcVersionMismatchNewer) {
  std::unique_ptr<RendererClient> client = NewClient();

  commands::RendererCommand command;
  command.set_type(commands::RendererCommand::NOOP);
  client_params_.server_product_version = UpdateVersion(-1);

  {
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = true;
    Reset();
    client_params_.server_protocol_version = IPC_PROTOCOL_VERSION;
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_FALSE(launcher_.is_force_terminate_renderer_called());
    EXPECT_EQ(client_params_.counter, 1);
  }
}

TEST_F(RendererClientTest, MozcVersionMismatchOlder) {
  std::unique_ptr<RendererClient> client = NewClient();

  commands::RendererCommand command;
  command.set_type(commands::RendererCommand::NOOP);
  client_params_.server_product_version = UpdateVersion(1);

  {
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = true;
    Reset();
    client_params_.server_protocol_version = IPC_PROTOCOL_VERSION;
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_FALSE(launcher_.is_force_terminate_renderer_called());
    EXPECT_EQ(client_params_.counter, 1);
  }
}

TEST_F(RendererClientTest, SetPendingCommandTest) {
  std::unique_ptr<RendererClient> client = NewClient();

  commands::RendererCommand command;
  command.set_type(commands::RendererCommand::NOOP);

  {
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = false;
    command.set_visible(true);
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(launcher_.is_start_renderer_called());
    EXPECT_TRUE(launcher_.is_set_pending_command_called());
  }

  {
    launcher_.Reset();
    launcher_.set_can_connect(false);
    client_params_.connected = false;
    command.set_visible(true);
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_TRUE(launcher_.is_set_pending_command_called());
  }

  {
    launcher_.Reset();
    launcher_.set_can_connect(true);
    client_params_.connected = true;
    command.set_visible(true);
    EXPECT_TRUE(client->ExecCommand(command));
    EXPECT_FALSE(launcher_.is_set_pending_command_called());
  }
}

}  // namespace
}  // namespace renderer
}  // namespace mozc
