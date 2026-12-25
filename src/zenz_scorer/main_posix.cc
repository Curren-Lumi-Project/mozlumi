#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include <limits.h>
#if defined(__linux__)
#include <sched.h>
#include <unistd.h>
#include <fstream>
#include <set>
#include "zenz/zenz_cpu.h"
#else
#include <mach-o/dyld.h>
#endif

#include "zenz/zenz_unix_socket_path.h"
#include "zenz_scorer/posix_runtime.h"

namespace {

constexpr int kDefaultContextSize = 512;
#if defined(__linux__)
int PhysicalThreads() {
  cpu_set_t cpus;
  if (sched_getaffinity(0, sizeof(cpus), &cpus) != 0) return 1;
  std::set<std::string> cores;
  for (int i = 0; i < CPU_SETSIZE && cores.size() < 4; ++i) {
    if (!CPU_ISSET(i, &cpus)) continue;
    std::ifstream topology("/sys/devices/system/cpu/cpu" +
                           std::to_string(i) + "/topology/thread_siblings_list");
    std::string siblings;
    if (topology >> siblings) cores.insert(siblings);
  }
  return cores.empty() ? 1 : static_cast<int>(cores.size());
}
#else
constexpr int kDefaultThreads = 4;
#endif
constexpr int kDefaultNPredict = 128;
#ifdef __APPLE__
constexpr char kModelFileName[] = "curren-v2-small-Q5_K_M.gguf";
#else
constexpr char kModelFileName[] = "zenz-v3.2-small-Q5_K_M.gguf";
#endif

volatile std::sig_atomic_t g_shutdown_requested = 0;

void HandleSignal(int) { g_shutdown_requested = 1; }

std::string JoinPath(std::string_view directory, std::string_view name) {
  if (directory.empty()) {
    return std::string(name);
  }
  if (directory.back() == '/') {
    return std::string(directory) + std::string(name);
  }
  return std::string(directory) + "/" + std::string(name);
}

std::string GetExecutablePath() {
#if defined(__linux__)
  char path[PATH_MAX];
  const ssize_t length = readlink("/proc/self/exe", path, sizeof(path));
  if (length <= 0 || length == sizeof(path)) std::exit(1);
  return std::string(path, length);
#else
  uint32_t size = PATH_MAX;
  std::vector<char> buffer(size, '\0');
  if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
    buffer.assign(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
      return "";
    }
  }

  char resolved[PATH_MAX] = {};
  if (::realpath(buffer.data(), resolved) != nullptr) {
    return resolved;
  }
  return buffer.data();
#endif
}

std::string DirectoryName(std::string_view path) {
  const size_t separator = path.find_last_of('/');
  if (separator == std::string_view::npos) {
    return ".";
  }
  if (separator == 0) {
    return "/";
  }
  return std::string(path.substr(0, separator));
}

mozc::zenz_scorer::PosixScorerRuntimeOptions LoadRuntimeOptions() {
  const std::string executable_directory = DirectoryName(GetExecutablePath());

  mozc::zenz_scorer::PosixScorerRuntimeOptions options;
  options.socket_path = mozc::zenz::GetZenzUnixSocketPath();
  options.llama_server.executable_path =
      JoinPath(executable_directory, "llama-server");
  options.llama_server.guard_executable_path =
      JoinPath(executable_directory, "mozc_zenz_guard");
  options.llama_server.model_path =
      JoinPath(JoinPath(executable_directory, "models"), kModelFileName);
  options.llama_server.context_size = kDefaultContextSize;
#if defined(__linux__)
  options.llama_server.threads = PhysicalThreads();
#else
  options.llama_server.threads = kDefaultThreads;
#endif
  // Mozkey uses one local scorer client. Retaining historical prompt states in
  // llama-server's global RAM cache causes memory growth during continuous IME
  // use. Request-level cache_prompt remains enabled for current-prefix reuse.
  options.llama_server.disable_global_prompt_cache = true;
  options.n_predict = kDefaultNPredict;
  return options;
}

}  // namespace

#if defined(__linux__)
int main(int argc, char** argv) {
  std::signal(SIGCHLD, SIG_DFL);
  if (!mozc::zenz::HasZenzCpu() || argc != 2) return 1;
  // Watch the process, not the short-lived thread which launched us.
  const pid_t converter = getppid();
  if (converter <= 1 || std::to_string(converter) != argv[1]) return 1;
#else
int main() {
#endif
  std::signal(SIGINT, HandleSignal);
  std::signal(SIGTERM, HandleSignal);

  mozc::zenz_scorer::PosixScorerRuntime runtime(LoadRuntimeOptions());
  std::string error;
  if (!runtime.Start(&error)) {
    std::cerr << "[mozc-zenz-scorer] start failed: " << error << '\n';
    return 1;
  }

  while (g_shutdown_requested == 0) {
#if defined(__linux__)
    if (getppid() != converter) break;
#endif
    if (!runtime.ServeOne(250, &error)) {
      std::cerr << "[mozc-zenz-scorer] serve failed: " << error << '\n';
      return 1;
    }
  }

  runtime.Stop();
  return 0;
}
