// A SIGTERM that lands on a thread while it logs an event must still write
// the trace and end the process with SIGTERM. A finalize in the handler
// would wait for the trace lock that the interrupted thread holds.
// Each round is a child that traces from THREADS threads and gets SIGTERM on
// one of them. With --init-parent the parent traces too, so each child
// inherits its signal setup, and the parent must outlive every child.
// With --hold-lock each event holds its thread's buffer lock for 1 ms, so
// SIGTERM lands while a thread holds it (debug libraries only).
// Usage: test_signal_teardown [--init-parent] [--hold-lock]
#define _GNU_SOURCE
#include <dftracer/dftracer.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"

#ifndef ROUNDS
#define ROUNDS 20
#endif
#define THREADS 4
#define CHILD_TIMEOUT_SECONDS 30

static void* trace_loop(void* arg) {
  (void)arg;
  sigset_t term;
  sigemptyset(&term);
  sigaddset(&term, SIGTERM);
  pthread_sigmask(SIG_UNBLOCK, &term, NULL);
  for (;;) {
    DFTRACER_C_REGION_START(busy);
    DFTRACER_C_REGION_END(busy);
  }
  return NULL;
}

static int parent_traces = 0;

// Set by the debug libraries' test seam (local_buffer_manager.cpp).
extern void (*dftracer_test_append_hook)(void);

static void hold_lock(void) { usleep(1000); }

static void child(void) {
  // A traced parent's child starts tracing in its fork handler.
  if (!parent_traces) DFTRACER_C_INIT(NULL, NULL, NULL);
  // Only the tracing threads take SIGTERM.
  sigset_t term;
  sigemptyset(&term);
  sigaddset(&term, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &term, NULL);
  pthread_t threads[THREADS];
  for (int i = 0; i < THREADS; ++i)
    DFT_CHECK(pthread_create(&threads[i], NULL, trace_loop, NULL) == 0);
  usleep(20000);
  kill(getpid(), SIGTERM);
  for (;;) pause();
}

// The child's wait status, or -1 when it did not end in time.
static int wait_child(pid_t pid) {
  for (int i = 0; i < CHILD_TIMEOUT_SECONDS * 100; ++i) {
    int status = 0;
    if (waitpid(pid, &status, WNOHANG) == pid) return status;
    usleep(10000);
  }
  kill(pid, SIGKILL);
  waitpid(pid, NULL, 0);
  return -1;
}

int main(int argc, char* argv[]) {
  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--init-parent") == 0) parent_traces = 1;
    if (strcmp(argv[i], "--hold-lock") == 0)
      dftracer_test_append_hook = hold_lock;
  }
  if (parent_traces) DFTRACER_C_INIT(NULL, NULL, NULL);
  for (int i = 0; i < ROUNDS; ++i) {
    pid_t pid = fork();
    DFT_CHECK(pid >= 0);
    if (pid == 0) child();
    const int status = wait_child(pid);
    if (status == -1) {
      fprintf(stderr, "round %d of %d: no exit in %d s\n", i + 1, ROUNDS,
              CHILD_TIMEOUT_SECONDS);
      return 1;
    }
    if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGTERM) {
      fprintf(stderr, "round %d of %d: exit code %d, signal %d\n", i + 1,
              ROUNDS, WIFEXITED(status) ? WEXITSTATUS(status) : -1,
              WIFSIGNALED(status) ? WTERMSIG(status) : 0);
      return 1;
    }
  }
  if (parent_traces) DFTRACER_C_FINI();
  return 0;
}
