#ifndef DFTRACER_TEST_C_CHILD_H
#define DFTRACER_TEST_C_CHILD_H

#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* The wait status of child `pid`, or -1 after it ran past `timeout_s`
   seconds (it is then killed and reaped). */
static inline int dft_wait_child(pid_t pid, int timeout_s) {
  for (int i = 0; i < timeout_s * 100; ++i) {
    int status = 0;
    if (waitpid(pid, &status, WNOHANG) == pid) return status;
    usleep(10000);
  }
  kill(pid, SIGKILL);
  waitpid(pid, NULL, 0);
  return -1;
}

#endif /* DFTRACER_TEST_C_CHILD_H */
