// A SIGTERM under LD_PRELOAD (DFTRACER_INIT=PRELOAD) with
// DFTRACER_BIND_SIGNALS=1 must force finalize so buffered events reach disk
// before the process ends with SIGTERM.
// Usage: test_signal_teardown_preload <preload.so> <data_dir>
#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "child.h"

#define CHILD_TIMEOUT_SECONDS 30

static int run_child(const char* data_dir) {
  char path[4096];
  int n = snprintf(path, sizeof(path), "%s/signal_teardown_preload_%d.dat",
                   data_dir, (int)getpid());
  DFT_CHECK(n > 0 && (size_t)n < sizeof(path));

  int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0600);
  DFT_CHECK(fd >= 0);
  const char payload[] = "signal_preload_payload";
  DFT_CHECK(write(fd, payload, sizeof(payload) - 1) ==
            (ssize_t)(sizeof(payload) - 1));
  DFT_CHECK(close(fd) == 0);
  DFT_CHECK(unlink(path) == 0);

  kill(getpid(), SIGTERM);
  for (;;) pause();
}

int main(int argc, char* argv[]) {
  DFT_CHECK(argc == 3);
  if (strcmp(argv[1], "--child") == 0) return run_child(argv[2]);

  pid_t pid = fork();
  DFT_CHECK(pid >= 0);
  if (pid == 0) {
    DFT_CHECK(setenv("LD_PRELOAD", argv[1], 1) == 0);
    execl(argv[0], argv[0], "--child", argv[2], (char*)NULL);
    perror("execl");
    _exit(127);
  }

  const int status = dft_wait_child(pid, CHILD_TIMEOUT_SECONDS);
  if (status == -1) {
    fprintf(stderr, "child did not exit in %d s\n", CHILD_TIMEOUT_SECONDS);
    return 1;
  }
  if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGTERM) {
    fprintf(stderr, "unexpected child status: exit=%d sig=%d\n",
            WIFEXITED(status) ? WEXITSTATUS(status) : -1,
            WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    return 1;
  }
  return 0;
}
