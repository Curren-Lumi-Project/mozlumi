// Disposable Debian test harness only. Never staged in the package.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

int listen(int fd, int backlog) {
  int (*real_listen)(int, int) = dlsym(RTLD_NEXT, "listen");
  struct sockaddr_un addr = {0};
  socklen_t len = sizeof(addr);
  const char *delay = getenv("PROBE_DELAY");
  if (!delay || getsockname(fd, (struct sockaddr *)&addr, &len) ||
      addr.sun_family != AF_UNIX || len > sizeof(addr) ||
      !memmem(&addr, len, ".renderer.", 10)) return real_listen(fd, backlog);
  struct timespec start, ready;
  clock_gettime(CLOCK_MONOTONIC, &start);
  sleep(atoi(delay));
  int result = real_listen(fd, backlog);
  clock_gettime(CLOCK_MONOTONIC, &ready);
  if (!result) {
    FILE *stream = fopen("/home/ime-test/listen.time", "w");
    if (!stream) _exit(2);
    fprintf(stream, "%d %ld.%09ld %ld.%09ld\n", getpid(), start.tv_sec,
            start.tv_nsec, ready.tv_sec, ready.tv_nsec);
    fclose(stream);
  }
  return result;
}
