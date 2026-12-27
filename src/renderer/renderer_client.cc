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

#include <atomic>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "base/clock.h"
#include "base/process.h"
#include "base/system_util.h"
#include "base/thread.h"
#include "base/version.h"
#include "base/vlog.h"
#include "ipc/ipc.h"
#include "ipc/named_event.h"
#include "protocol/renderer_command.pb.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include "renderer/linux_renderer_restart.h"
#endif

#ifdef __APPLE__
#include "base/mac/mac_util.h"
#endif  // __APPLE__

#ifdef _WIN32
#include "base/win32/win_sandbox.h"
#endif  // _WIN32

namespace mozc {
namespace renderer {
namespace {

constexpr absl::Duration kIpcTimeout = absl::Milliseconds(100);
#if !defined(__linux__) || defined(__ANDROID__)
constexpr absl::Duration kRendererWaitTimeout = absl::Seconds(30);
constexpr absl::Duration kRendererWaitSleepTime = absl::Seconds(10);
#endif
constexpr size_t kMaxErrorTimes = 5;
constexpr absl::Duration kRetryIntervalTime = absl::Seconds(30);
constexpr char kServiceName[] = "renderer";

bool CallCommand(IPCClientInterface* client,
                 const commands::RendererCommand& command) {
  std::string buf;
  if (!command.SerializeToString(&buf)) {
    LOG(ERROR) << "SerializeToString failed";
    return false;
  }

  // basically, we don't need to get the result
  std::string result;

  if (!client->Call(buf, &result, kIpcTimeout)) {
    LOG(ERROR) << "Cannot send the request: ";
    return false;
  }
  return true;
}
}  // namespace

class RendererLauncher : public RendererLauncherInterface {
 public:
  RendererLauncher() = default;

  ~RendererLauncher() override {
    if (!launcher_.has_value()) {
      // StartRenderer has never been called.
      return;
    }

#if defined(__linux__) && !defined(__ANDROID__)
    stopping_ = true;
#endif
    if (!launcher_->Ready()) {
      NamedEventNotifier notify(name_.c_str());
      notify.Notify();
    }
    launcher_->Wait();
  }

  void StartRenderer(
      absl::string_view name, absl::string_view path,
      bool disable_renderer_path_check,
      IPCClientFactoryInterface* ipc_client_factory_interface) override {
#if defined(__linux__) && !defined(__ANDROID__)
    {
      absl::MutexLock l(mu_);
      if (renderer_status_ == RendererStatus::RENDERER_LAUNCHING ||
          renderer_status_ == RendererStatus::RENDERER_FATAL) return;
      if (renderer_status_ != RendererStatus::RENDERER_UNKNOWN &&
          !restart_.TryRestart(Clock::GetAbslTime(), kRetryIntervalTime,
                               kMaxErrorTimes)) return;
      renderer_status_ = RendererStatus::RENDERER_LAUNCHING;
    }
#elif defined(_WIN32) || defined(__APPLE__)
    {
      absl::MutexLock l(mu_);
      if (renderer_status_ == RendererStatus::RENDERER_LAUNCHING ||
          renderer_status_ == RendererStatus::RENDERER_FATAL) {
        return;
      }
      const absl::Time now = Clock::GetAbslTime();
      // Losing one IPC connection is not evidence that the peer exited.
      if (pid_ != 0 && Process::IsProcessAlive(pid_, /*default_result=*/true)) {
        return;
      }
      if (renderer_status_ != RendererStatus::RENDERER_UNKNOWN) {
        if (retries_ >= kMaxErrorTimes || now - last_retry_ < kRetryIntervalTime) {
          return;
        }
        last_retry_ = now;
        ++retries_;
      }
      ready_since_ = absl::InfiniteFuture();
      renderer_status_ = RendererStatus::RENDERER_LAUNCHING;
      if (simulate_launch_) return;
    }
#else
    if (Status() == RendererStatus::RENDERER_LAUNCHING ||
        Status() == RendererStatus::RENDERER_READY ||
        Status() == RendererStatus::RENDERER_TIMEOUT) {
      // Renderer is already launching.
      // The renderer is still up and running when in the pending command state.
      return;
    }
    SetStatus(RendererStatus::RENDERER_LAUNCHING);
#endif
    name_ = name;
    path_ = path;
    disable_renderer_path_check_ = disable_renderer_path_check;
    ipc_client_factory_interface_ = ipc_client_factory_interface;
    if (launcher_.has_value()) {
      launcher_->Wait();
    }
    launcher_.emplace([this] { ThreadMain(); });
  }

#if defined(__linux__) && !defined(__ANDROID__)
  void OnConnected(uint32_t pid) override ABSL_LOCKS_EXCLUDED(mu_) {
    absl::MutexLock l(mu_);
    restart_.Track(pid);
    restart_.Connected(Clock::GetAbslTime(), kRetryIntervalTime);
    pending_command_.reset();
    renderer_status_ = RendererStatus::RENDERER_READY;
  }
#elif defined(_WIN32) || defined(__APPLE__)
  void OnConnected(uint32_t pid) override ABSL_LOCKS_EXCLUDED(mu_) {
    absl::MutexLock l(mu_);
    ConnectedLocked(pid);
  }

  // Enqueue and decide ownership atomically. Testing CanConnect again after
  // queueing could send the very same update twice as startup completes.
  bool QueueWhileLaunching(const commands::RendererCommand& command)
      ABSL_LOCKS_EXCLUDED(mu_) {
    absl::MutexLock l(mu_);
    if (renderer_status_ != RendererStatus::RENDERER_LAUNCHING) return false;
    if (command.type() == commands::RendererCommand::UPDATE) {
      pending_command_ = command;
    }
    return true;
  }

#endif

  bool ForceTerminateRenderer(absl::string_view name) override {
    return IPCClient::TerminateServer(name);
  }

  void OnFatal(RendererErrorType type) override {
    LOG(ERROR) << "OnFatal is called: " << static_cast<int>(type);

    std::string error_type;
    switch (type) {
      case RendererLauncherInterface::RENDERER_VERSION_MISMATCH:
        error_type = "renderer_version_mismatch";
        break;
      case RendererLauncherInterface::RENDERER_FATAL:
        error_type = "renderer_fatal";
        break;
      default:
        LOG(ERROR) << "Unknown error: " << type;
        return;
    }

    if (!suppress_error_dialog_) {
      Process::LaunchErrorMessageDialog(error_type);
    }
  }

  bool IsAvailable() const override {
    return (Status() == RendererStatus::RENDERER_READY);
  }

  bool CanConnect() const override {
    switch (Status()) {
      case RendererStatus::RENDERER_UNKNOWN:
      case RendererStatus::RENDERER_READY:
        return true;
      case RendererStatus::RENDERER_LAUNCHING:
        MOZC_VLOG(1) << "now starting renderer";
        return false;
      case RendererStatus::RENDERER_TIMEOUT:
      case RendererStatus::RENDERER_TERMINATED:
#if defined(_WIN32) || defined(__APPLE__)
        // Probe a late or independently restarted renderer. StartRenderer
        // limits actual process creation, not successful reconnections.
        return true;
#else
        if (error_times_ <= kMaxErrorTimes &&
            Clock::GetAbslTime() - last_launch_time_ >= kRetryIntervalTime) {
          return true;
        }
        MOZC_VLOG(1) << "never re-launch renderer";
        return false;
#endif
      case RendererStatus::RENDERER_FATAL:
        MOZC_VLOG(1) << "never re-launch renderer";
        return false;
      default:
        LOG(ERROR) << "Unknown status";
        return false;
    }

    return false;
  }

  void SetPendingCommand(const commands::RendererCommand& command) override
      ABSL_LOCKS_EXCLUDED(mu_) {
    // ignore NOOP|SHUTDOWN
    if (command.type() == commands::RendererCommand::UPDATE) {
      absl::MutexLock l(mu_);
      // A hide must supersede a show queued while the renderer was starting.
      pending_command_ = command;
    }
  }

  void set_suppress_error_dialog(bool suppress) override {
    suppress_error_dialog_ = suppress;
  }

 private:
  friend class RendererClient;

  enum class RendererStatus {
    RENDERER_UNKNOWN = 0,
    RENDERER_LAUNCHING = 1,
    RENDERER_READY = 2,
    RENDERER_TIMEOUT = 3,
    RENDERER_TERMINATED = 4,
    RENDERER_FATAL = 5,
  };

  RendererStatus Status() const ABSL_LOCKS_EXCLUDED(mu_) {
    absl::MutexLock l(mu_);
    return renderer_status_;
  }

  void SetStatus(RendererStatus status) ABSL_LOCKS_EXCLUDED(mu_) {
    absl::MutexLock l(mu_);
    renderer_status_ = status;
  }

#if defined(_WIN32) || defined(__APPLE__)
  void ConnectedLocked(uint32_t pid) ABSL_EXCLUSIVE_LOCKS_REQUIRED(mu_) {
    if (pid != 0) pid_ = pid;
    if (renderer_status_ == RendererStatus::RENDERER_LAUNCHING ||
        ready_since_ == absl::InfiniteFuture()) {
      ready_since_ = Clock::GetAbslTime();
    }
    if (Clock::GetAbslTime() - ready_since_ >= kRetryIntervalTime) {
      retries_ = 0;
      last_retry_ = absl::InfinitePast();
    }
    pending_command_.reset();
    renderer_status_ = RendererStatus::RENDERER_READY;
  }

  void DiscardStaleShowLocked() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mu_) {
    // A later Activate has no fresh candidates. Only a hide stays valid.
    if (pending_command_ && pending_command_->visible()) {
      pending_command_.reset();
    }
  }

  void FlushDesktopClient(IPCClientInterface* client) ABSL_LOCKS_EXCLUDED(mu_) {
    absl::MutexLock l(mu_);
    if (!client || !client->Connected() ||
        client->GetServerProtocolVersion() != IPC_PROTOCOL_VERSION ||
        Version::CompareVersion(client->GetServerProductVersion(),
                                Version::GetMozcVersion()) ||
        (pending_command_ && !CallCommand(client, *pending_command_))) {
      DiscardStaleShowLocked();
      if (last_retry_ == absl::InfinitePast()) last_retry_ = Clock::GetAbslTime();
      renderer_status_ = RendererStatus::RENDERER_TIMEOUT;
      ready_since_ = absl::InfiniteFuture();
      return;
    }
    ConnectedLocked(client->GetServerProcessId());
  }

  void LaunchFailed(RendererStatus status) ABSL_LOCKS_EXCLUDED(mu_) {
    absl::MutexLock l(mu_);
    DiscardStaleShowLocked();
    // Failed initial launches also have a cooldown.
    if (last_retry_ == absl::InfinitePast()) last_retry_ = Clock::GetAbslTime();
    renderer_status_ = status;
  }
#endif

  void ThreadMain() {
#if defined(_WIN32) || defined(__APPLE__)
    // Another client may have started the renderer while we were queued.
    if (auto client = CreateIPCClient(); client) {
      if (client->Connected()) {
        // Reuse the connection: opening another pipe may itself time out.
        FlushDesktopClient(client.get());
        return;
      }
      if (client->GetLastIPCError() == IPC_TIMEOUT_ERROR) {
        LaunchFailed(RendererStatus::RENDERER_TIMEOUT);
        return;
      }
    }
#else
    last_launch_time_ = Clock::GetAbslTime();
#endif

    NamedEventListener listener(name_.c_str());
    const bool listener_is_available = listener.IsAvailable();

#ifdef _WIN32
    DWORD pid = 0;

    WinSandbox::SecurityInfo info;
    info.primary_level = WinSandbox::USER_INTERACTIVE;
    info.impersonation_level = WinSandbox::USER_RESTRICTED_SAME_ACCESS;
    info.integrity_level = WinSandbox::INTEGRITY_LEVEL_LOW;
    info.use_locked_down_job = true;
    info.allow_ui_operation = true;  // skip UI protection
    info.in_system_dir = true;  // use system dir not to lock current directory
    info.creation_flags = CREATE_DEFAULT_ERROR_MODE;

    // start renderer process
    const bool result =
        WinSandbox::SpawnSandboxedProcess(path_, "", info, &pid);
#elif defined(__APPLE__)  // _WIN32
    // Start renderer process by using launch_msg API.
    pid_t pid = 0;
    const bool result = MacUtil::StartLaunchdService("Renderer", &pid);
#else                     // _WIN32, __APPLE__
    size_t tmp = 0;
    const bool result = Process::SpawnProcess(path_, "", &tmp);
    uint32_t pid = static_cast<uint32_t>(tmp);
#endif                    // _WIN32, __APPLE__

    if (!result) {
      LOG(ERROR) << "Can't start process";
#if defined(_WIN32) || defined(__APPLE__)
      LaunchFailed(RendererStatus::RENDERER_TERMINATED);
#else
      SetStatus(RendererStatus::RENDERER_FATAL);
#endif
      return;
    }

#if defined(_WIN32) || defined(__APPLE__)
    {
      absl::MutexLock l(mu_);
      pid_ = pid;
    }
#endif
#if defined(__linux__) && !defined(__ANDROID__)
    {
      absl::MutexLock l(mu_);
      restart_.Track(pid);
    }
#endif
#if defined(__linux__) && !defined(__ANDROID__)
    // The worker owns startup, including slow desktops and older renderers
    // which may signal too early. A missed event must not stall input.
    if (listener_is_available) {
      listener.WaitEventOrProcess(absl::Milliseconds(200), pid);
    }
    FlushPendingCommand();
#else
    if (listener_is_available) {
      const int ret = listener.WaitEventOrProcess(kRendererWaitTimeout, pid);
      switch (ret) {
        case NamedEventListener::TIMEOUT:
          LOG(ERROR) << "seems that mozc_renderer is not ready within "
                     << kRendererWaitTimeout << " msec";
#if defined(_WIN32) || defined(__APPLE__)
          // A missed notification need not mean the IPC peer is down.
          FlushPendingCommand();
#else
          SetStatus(RendererStatus::RENDERER_TIMEOUT);
          ++error_times_;
#endif
          break;
        case NamedEventListener::EVENT_SIGNALED:
          MOZC_VLOG(1) << "mozc_renderer is launched successfully within "
                       << kRendererWaitTimeout << " msec";
          FlushPendingCommand();
          error_times_ = 0;
          break;
        case NamedEventListener::PROCESS_SIGNALED:
          LOG(ERROR) << "Mozc renderer is terminated";
#if defined(_WIN32) || defined(__APPLE__)
          LaunchFailed(RendererStatus::RENDERER_TERMINATED);
#else
          SetStatus(RendererStatus::RENDERER_TERMINATED);
          ++error_times_;
#endif
          break;
        default:
          LOG(ERROR) << "Unknown status";
          SetStatus(RendererStatus::RENDERER_FATAL);
          ++error_times_;
      }
    } else {
      LOG(ERROR) << "cannot make NamedEventListener ";
      absl::SleepFor(kRendererWaitSleepTime);
      FlushPendingCommand();
      error_times_ = 0;
    }

    if (Status() == RendererStatus::RENDERER_FATAL) {
      OnFatal(RendererLauncherInterface::RENDERER_FATAL);
    }
#endif
  }

  void FlushPendingCommand() ABSL_LOCKS_EXCLUDED(mu_) {
#if defined(__linux__) && !defined(__ANDROID__)
    // Keep one worker while this process is alive. Never sleep or perform
    // IPC under the pending-update mutex. Drain replacements before READY.
    while (!stopping_) {
      auto client = CreateIPCClient();
      std::optional<commands::RendererCommand> next;
      {
        absl::MutexLock l(mu_);
        if (client && client->Connected()) {
          restart_.Track(client->GetServerProcessId());
          if (!pending_command_) {
            error_times_ = 0;
            renderer_status_ = RendererStatus::RENDERER_READY;
            return;
          }
          next.swap(pending_command_);
        } else if (!restart_.Alive()) {
          ++error_times_;
          renderer_status_ = RendererStatus::RENDERER_TERMINATED;
          return;
        }
      }
      if (!next) {
        absl::SleepFor(absl::Milliseconds(20));
        continue;
      }
      CallCommand(client.get(), *next);
      absl::MutexLock l(mu_);
      if (!pending_command_) {
        error_times_ = 0;
        renderer_status_ = RendererStatus::RENDERER_READY;
        return;
      }
    }
#elif defined(_WIN32) || defined(__APPLE__)
    FlushDesktopClient(CreateIPCClient().get());
#else
    absl::MutexLock l(mu_);
    if (ipc_client_factory_interface_ != nullptr &&
        pending_command_.has_value()) {
      std::unique_ptr<IPCClientInterface> client(CreateIPCClient());
      if (client != nullptr) {
        CallCommand(client.get(), *pending_command_);
      }
    }
    pending_command_.reset();

    // |renderer_status_| is also protected by mutex.
    // Until this method finishes, SetPendingCommand is blocked.
    // RendererClint checks the status AGAIN after SetPendingCommand.
    renderer_status_ = RendererStatus::RENDERER_READY;
    error_times_ = 0;
#endif
  }

  std::unique_ptr<IPCClientInterface> CreateIPCClient() const {
    if (ipc_client_factory_interface_ == nullptr) {
      return nullptr;
    }
    if (disable_renderer_path_check_) {
      return ipc_client_factory_interface_->NewClient(name_, "");
    }
    return ipc_client_factory_interface_->NewClient(name_, path_);
  }

#if defined(__linux__) && !defined(__ANDROID__)
  std::atomic<bool> stopping_ = false;
  LinuxRendererRestart restart_ ABSL_GUARDED_BY(mu_);
#elif defined(_WIN32) || defined(__APPLE__)
  uint32_t pid_ ABSL_GUARDED_BY(mu_) = 0;
  size_t retries_ ABSL_GUARDED_BY(mu_) = 0;
  absl::Time last_retry_ ABSL_GUARDED_BY(mu_) = absl::InfinitePast();
  absl::Time ready_since_ ABSL_GUARDED_BY(mu_) = absl::InfiniteFuture();
  bool simulate_launch_ = false;
#endif
  std::string name_;
  std::string path_;
#if !defined(_WIN32) && !defined(__APPLE__)
  absl::Time last_launch_time_ = absl::UnixEpoch();
#endif
  std::atomic<size_t> error_times_ = 0;
  IPCClientFactoryInterface* ipc_client_factory_interface_ = nullptr;
  mutable absl::Mutex mu_;
  std::optional<commands::RendererCommand> pending_command_
      ABSL_GUARDED_BY(mu_);
  RendererStatus renderer_status_ ABSL_GUARDED_BY(mu_) =
      RendererStatus::RENDERER_UNKNOWN;
  bool disable_renderer_path_check_ = false;
  bool suppress_error_dialog_ = false;
  std::optional<BackgroundFuture<void>> launcher_;
};

RendererClient::RendererClient(
    absl::string_view name,
    IPCClientFactoryInterface* absl_nullable ipc_client_factory_for_testing,
    RendererLauncherInterface* absl_nullable renderer_launcher_for_testing,
    bool disable_renderer_path_check_for_testing)
    : is_window_visible_(false),
      version_mismatch_nums_(0),
      name_(name),
      default_renderer_launcher_(std::make_unique<RendererLauncher>()),
      ipc_client_factory_for_testing_(ipc_client_factory_for_testing),
      renderer_launcher_for_testing_(renderer_launcher_for_testing),
      disable_renderer_path_check_for_testing_(
          disable_renderer_path_check_for_testing) {}

RendererClient::~RendererClient() {
  if (!IsAvailable() || !is_window_visible_) {
    return;
  }
  commands::RendererCommand command;
  command.set_visible(false);
  command.set_type(commands::RendererCommand::UPDATE);
  ExecCommand(command);
}

void RendererClient::SetLaunchingForTesting(bool launching) {
  CHECK(ipc_client_factory_for_testing_ != nullptr);
  CHECK(renderer_launcher_for_testing_ == nullptr);
  auto* launcher =
      static_cast<RendererLauncher*>(default_renderer_launcher_.get());
  if (launching) {
    launcher->ipc_client_factory_interface_ = ipc_client_factory_for_testing_;
#if defined(_WIN32) || defined(__APPLE__)
    launcher->simulate_launch_ = true;
#endif
    launcher->SetStatus(RendererLauncher::RendererStatus::RENDERER_LAUNCHING);
  } else {
    launcher->FlushPendingCommand();
  }
}

bool RendererClient::ExecCommandForSender(
    const commands::RendererCommand& command,
    const std::function<bool()>& wait_to_retry) {
  constexpr int kMaxHideRetries = 2;
  const bool hide = command.type() == commands::RendererCommand::UPDATE &&
                    !command.visible();
  for (int retry = 0;; ++retry) {
    if (ExecCommandInternal(command, /*report_send_failure=*/true)) {
      return true;
    }
    if (!hide || retry == kMaxHideRetries) {
      return false;
    }
    if (!wait_to_retry()) {
      // The failed update has been superseded, or the sender is stopping.
      return true;
    }
  }
}

bool RendererClient::Activate() {
  if (IsAvailable()) {  // already running
    return true;
  }
  commands::RendererCommand command;
  command.set_type(commands::RendererCommand::NOOP);
  return ExecCommand(command);
}

bool RendererClient::IsAvailable() const {
  return GetRendererLauncher()->IsAvailable();
}

bool RendererClient::Shutdown(bool force) {
  std::unique_ptr<IPCClientInterface> client(CreateIPCClient());

  if (!client) {
    LOG(ERROR) << "Cannot make client object";
    return false;
  }

  if (!client->Connected()) {
    MOZC_VLOG(1) << "renderer is not running.";
    return true;
  }

  if (force) {
    if (!GetRendererLauncher()->ForceTerminateRenderer(name_)) {
      LOG(ERROR) << "ForceTerminateServer failed";
      return false;
    }
  } else {
    commands::RendererCommand command;
    command.set_type(commands::RendererCommand::SHUTDOWN);
    return ExecCommand(command);
  }

  return true;
}

void RendererClient::set_suppress_error_dialog(bool suppress) {
  GetRendererLauncher()->set_suppress_error_dialog(suppress);
}

bool RendererClient::ExecCommand(const commands::RendererCommand& command) {
  return ExecCommandInternal(command, /*report_send_failure=*/false);
}

bool RendererClient::ExecCommandInternal(
    const commands::RendererCommand& command, bool report_send_failure) {
  RendererLauncherInterface* absl_nonnull renderer_launcher =
      GetRendererLauncher();

#if defined(_WIN32) || defined(__APPLE__)
  if (renderer_launcher_for_testing_ == nullptr &&
      static_cast<RendererLauncher*>(renderer_launcher)->QueueWhileLaunching(
          command)) {
    return true;
  }
#endif
  if (!renderer_launcher->CanConnect()) {
    renderer_launcher->SetPendingCommand(command);
    // Check CanConnect() again, as the status might be changed
    // after SetPendingCommand().
    if (!renderer_launcher->CanConnect()) {
      MOZC_VLOG(1) << "renderer_launcher::CanConnect() return false";
      return true;
    }
  }

  // Drop the current request if version mismatch happens.
  constexpr int kMaxVersionMismatchNums = 3;
  if (version_mismatch_nums_ >= kMaxVersionMismatchNums) {
    return true;
  }

  MOZC_VLOG(2) << "Sending: " << command;

  std::unique_ptr<IPCClientInterface> client(CreateIPCClient());

  // In case IPCClient::Init fails with timeout error, the last error should be
  // checked here.  See also b/3264926.
  // TODO(yukawa): Check any other error.
  if (client->GetLastIPCError() == IPC_TIMEOUT_ERROR) {
#if defined(_WIN32) || defined(__APPLE__)
    if (command.type() == commands::RendererCommand::UPDATE &&
        !command.visible()) {
      renderer_launcher->SetPendingCommand(command);
    }
#endif
    return false;
  }

  is_window_visible_ = command.visible();

  if (!client->Connected()) {
    // We don't need to send HIDE if the renderer is not running
    if (command.type() == commands::RendererCommand::UPDATE &&
        (!is_window_visible_ || !command.has_output())) {
      // Invalidate a pending show without launching a renderer just to hide it.
      renderer_launcher->SetPendingCommand(command);
      // A transient disconnect can also leave an existing window visible.
      // Only the Windows sender retries, without starting a new renderer.
      return !report_send_failure || is_window_visible_;
    }
#if defined(__linux__) && !defined(__ANDROID__)
    if (client->GetLastIPCError() == IPC_INVALID_SERVER) return false;
#endif
    LOG(WARNING) << "cannot connect to renderer. restarting";
    renderer_launcher->SetPendingCommand(command);
    renderer_launcher->StartRenderer(name_, SystemUtil::GetRendererPath(),
                                     disable_renderer_path_check_for_testing_,
                                     GetIPCClientFactory());
    return true;
  }

  if (IPC_PROTOCOL_VERSION > client->GetServerProtocolVersion()) {
    LOG(WARNING) << "Protocol version mismatch: "
                 << static_cast<int>(IPC_PROTOCOL_VERSION) << " "
                 << client->GetServerProtocolVersion();
    if (!renderer_launcher->ForceTerminateRenderer(name_)) {
      LOG(ERROR) << "ForceTerminateServer failed";
    }
    ++version_mismatch_nums_;
    renderer_launcher->SetPendingCommand(command);
    return true;
  } else if (IPC_PROTOCOL_VERSION < client->GetServerProtocolVersion()) {
    version_mismatch_nums_ = INT_MAX;
    renderer_launcher->OnFatal(
        RendererLauncherInterface::RENDERER_VERSION_MISMATCH);
    LOG(ERROR) << "client protocol version is older than "
               << "renderer protocol version.";
    return true;
  }

  if (Version::CompareVersion(client->GetServerProductVersion(),
                              Version::GetMozcVersion())) {
    LOG(WARNING) << "Version mismatch: " << client->GetServerProductVersion()
                 << " " << Version::GetMozcVersion();
    renderer_launcher->SetPendingCommand(command);
    commands::RendererCommand shutdown_command;
    shutdown_command.set_type(commands::RendererCommand::SHUTDOWN);
    CallCommand(client.get(), shutdown_command);
    ++version_mismatch_nums_;
    return true;
  }

#if defined(__linux__) && !defined(__ANDROID__)
  renderer_launcher->OnConnected(client->GetServerProcessId());
#endif
  const bool sent = CallCommand(client.get(), command);
#if defined(_WIN32) || defined(__APPLE__)
  if (sent) renderer_launcher->OnConnected(client->GetServerProcessId());
#endif
  return sent || !report_send_failure;
}

IPCClientFactoryInterface* absl_nonnull RendererClient::GetIPCClientFactory()
    const {
  if (ipc_client_factory_for_testing_ != nullptr) {
    return ipc_client_factory_for_testing_;
  }
  return IPCClientFactory::GetIPCClientFactory();  // This is singleton
}

RendererLauncherInterface* absl_nonnull RendererClient::GetRendererLauncher()
    const {
  if (renderer_launcher_for_testing_ != nullptr) {
    return renderer_launcher_for_testing_;
  }
  return default_renderer_launcher_.get();
}

std::unique_ptr<IPCClientInterface> RendererClient::CreateIPCClient() const {
  return GetIPCClientFactory()->NewClient(
      name_, disable_renderer_path_check_for_testing_
                 ? ""
                 : SystemUtil::GetRendererPath());
}

std::unique_ptr<RendererClient> RendererClient::Create() {
  std::string name = kServiceName;
  const std::string desktop_name = SystemUtil::GetDesktopNameAsString();
  if (!desktop_name.empty()) {
    absl::StrAppend(&name, ".", desktop_name);
  }
  return std::unique_ptr<RendererClient>(
      new RendererClient(name, nullptr, nullptr, false));
}

std::unique_ptr<RendererClient> RendererClient::CreateForTesting(
    absl::string_view name,
    IPCClientFactoryInterface* absl_nullable ipc_client_factory_for_testing,
    RendererLauncherInterface* absl_nullable renderer_launcher_for_testing,
    RendererPathCheckMode renderer_path_check_mode) {
  const bool disable_renderer_path_check_for_testing =
      (renderer_path_check_mode == RendererPathCheckMode::DISABLED);
  return std::unique_ptr<RendererClient>(new RendererClient(
      name, ipc_client_factory_for_testing, renderer_launcher_for_testing,
      disable_renderer_path_check_for_testing));
}

}  // namespace renderer
}  // namespace mozc
