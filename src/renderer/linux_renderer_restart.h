// Linux only. Access under the launcher's mutex.
#ifndef MOZC_RENDERER_LINUX_RENDERER_RESTART_H_
#define MOZC_RENDERER_LINUX_RENDERER_RESTART_H_

#include <poll.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>

#include "absl/time/time.h"

namespace mozc::renderer {
class LinuxRendererRestart {
 public:
  LinuxRendererRestart() = default;
  LinuxRendererRestart(const LinuxRendererRestart&) = delete;
  LinuxRendererRestart& operator=(const LinuxRendererRestart&) = delete;
  ~LinuxRendererRestart() {
    if (fd_ >= 0) close(fd_);
  }

  // Follow the spawned process, or the peer when attaching to an existing
  // renderer. A pidfd remains valid across package replacement and PID reuse.
  void Track(pid_t pid) {
    if (pid <= 0 || (pid == pid_ && Alive())) return;
    if (fd_ >= 0) close(fd_);
    pid_ = pid;
#ifdef SYS_pidfd_open
    fd_ = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
#else
    fd_ = -1;
#endif
  }

  bool Alive() const {
    if (pid_ <= 0) return false;
    if (fd_ < 0) return kill(pid_, 0) == 0 || errno != ESRCH;
    pollfd p = {fd_, POLLIN, 0};
    return poll(&p, 1, 0) <= 0 || !(p.revents & (POLLIN | POLLHUP));
  }

  // The first recovery after READY is immediate. READY alone isn't proof
  // of stability: a renderer can crash just after signalling readiness.
  bool TryRestart(absl::Time now, absl::Duration interval, size_t limit) {
    if (Alive() || retries_ >= limit || now - last_ < interval) return false;
    ++retries_;
    last_ = now;
    return true;
  }

  void Connected(absl::Time now, absl::Duration interval) {
    if (now - last_ >= interval) retries_ = 0;
  }

 private:
  int fd_ = -1;
  pid_t pid_ = 0;
  size_t retries_ = 0;
  absl::Time last_ = absl::InfinitePast();
};
}  // namespace mozc::renderer
#endif
