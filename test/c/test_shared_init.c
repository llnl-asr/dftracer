/* Two libraries in one process share one DFTracer: each pairs its own init
 * with its own finalize, and only the last finalize stops tracing. Each case
 * runs in its own process (argv[1]); test/check_shared_init_trace.py counts
 * the events in its trace.
 *   A: lib1 starts, lib2 joins and leaves, lib1 records 5 "after" events.
 *   B: lib2 starts, lib1 joins with other settings (one warning), leaves a
 *      region open and leaves; lib2 records 5 "after" events, and its
 *      finalize writes the open region.
 *   C: lib1 starts, lib2 does not init but sees DFTracer run and records;
 *      lib3 joins with the same settings and gets no warning.
 *   F: lib1 and lib2 start, then fork: the child holds both references, so
 *      it records until its second finalize; the parent is not touched.
 *   P: under LD_PRELOAD, preload holds DFTracer; the app's finalize leaves it
 *      running, exit stops it, and an atexit callback that ends the region
 *      the app left open after that is safe.
 *   R: P, with a finalize before any init, which does not stop preload's
 *      tracing, and a return from main in place of exit. Neither case writes
 *      the region left open, as before.
 *   T: main holds DFTracer while 16 threads each init, wait until all hold
 *      it, record and finalize; main then records 5 "after" events.
 *   Z: a finalize before any init stops DFTracer for good, as before: the
 *      init after it starts nothing and its events are not written. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L /* getline */
#endif
#include <dftracer/dftracer.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const struct DFTracerEventType R_CALL = {"R", DFTRACER_TRACE_TYPE_R,
                                                DF_DATA_EVENT, 0};
/* Case P: an atexit callback that still uses the region left open, after
 * exit has stopped DFTracer. */
static struct DFTracerData* g_left_open = NULL;
static void end_left_open_at_exit(void) {
  update_metadata_int(g_left_open, "late", 1);
  finalize_region(g_left_open);
}

static const char WARNING[] = "[DFTRACER] an init joined the running DFTracer";

static void regions(const char* name, int n) {
  int i;
  for (i = 0; i < n; ++i)
    finalize_region(initialize_typed_region(name, &R_CALL));
}

enum { T_THREADS = 16, T_REGIONS = 10 };

/* All threads hold a reference before any of them drops one. */
static pthread_barrier_t g_all_hold;

static void* thread_holder(void* arg) {
  (void)arg;
  initialize_no_bind(NULL, NULL, NULL);
  pthread_barrier_wait(&g_all_hold);
  regions("thread", T_REGIONS);
  finalize();
  return NULL;
}

static int expect_active(int want, const char* where) {
  if (dftracer_is_active() == want) return 0;
  fprintf(stderr, "%s: dftracer_is_active() is %d, expected %d\n", where,
          dftracer_is_active(), want);
  return 1;
}

/* Runs a joining init with stderr in a file and counts the warnings. A
 * warning must end with the bind the init asked for (asked_bind); one that
 * does not counts as 100. */
static int join_warnings(int bind, const char* log_file, const char* data_dirs,
                         int asked_bind) {
  char *line = NULL, tail[32];
  int n = 0, saved;
  size_t cap = 0, tail_len;
  ssize_t len;
  snprintf(tail, sizeof tail, "' bind %d\n", asked_bind);
  tail_len = strlen(tail);
  FILE* f = tmpfile();
  if (f == NULL) return -1;
  fflush(stderr);
  saved = dup(fileno(stderr));
  dup2(fileno(f), fileno(stderr));
  if (bind)
    initialize_main(log_file, data_dirs, NULL);
  else
    initialize_no_bind(log_file, data_dirs, NULL);
  fflush(stderr);
  dup2(saved, fileno(stderr));
  close(saved);
  rewind(f);
  while ((len = getline(&line, &cap, f)) != -1) {
    fputs(line, stderr);
    if (strstr(line, WARNING) == NULL) continue;
    n += (size_t)len >= tail_len && strcmp(line + len - tail_len, tail) == 0
             ? 1
             : 100;
  }
  free(line);
  fclose(f);
  return n;
}

static int expect_warnings(int got, int want, const char* where) {
  if (got == want) return 0;
  fprintf(stderr, "%s: %d warnings, expected %d\n", where, got, want);
  return 1;
}

int main(int argc, char** argv) {
  int bad = 0;
  const char* c = argc > 1 ? argv[1] : "";
  /* Under LD_PRELOAD (cases P and R), preload started DFTracer before main. */
  bad |=
      expect_active(strcmp(c, "P") == 0 || strcmp(c, "R") == 0, "before init");
  if (strcmp(c, "A") == 0) {
    initialize_main(NULL, NULL, NULL);
    /* Same log file and data dirs, but only regions: another mode. */
    bad |= expect_warnings(join_warnings(0, NULL, NULL, 0), 1, "lib2 init");
    regions("lib2", 5);
    finalize();
    bad |= expect_active(1, "after lib2 finalize");
    regions("after", 5);
    finalize();
  } else if (strcmp(c, "B") == 0) {
    initialize_no_bind(NULL, NULL, NULL);
    /* Other settings: a warning, and lib2's settings stay. */
    bad |= expect_warnings(join_warnings(0, "/nonexistent/other.pfw", NULL, 0),
                           1, "lib1 init");
    regions("lib1", 5);
    initialize_typed_region("left_open", &R_CALL);
    finalize();
    bad |= expect_active(1, "after lib1 finalize");
    regions("after", 5);
    finalize();
  } else if (strcmp(c, "C") == 0) {
    char same_log[1024];
    const char* env_log = getenv("DFTRACER_LOG_FILE");
    initialize_main(NULL, NULL, NULL);
    bad |= expect_active(1, "after lib1 init");
    if (dftracer_is_active()) regions("after", 5);
    /* The log file that runs, with its extension: the same settings. */
    snprintf(same_log, sizeof same_log, "%s.pfw", env_log ? env_log : "");
    bad |= expect_warnings(join_warnings(1, same_log, NULL, 1), 0, "lib3 init");
    finalize();
    finalize();
  } else if (strcmp(c, "F") == 0) {
    pid_t pid;
    int status = 0;
    initialize_no_bind(NULL, NULL, NULL);
    initialize_no_bind(NULL, NULL, NULL);
    /* The child inherits it, so the checker pairs the traces of one run. */
    set_app_metadata_int("run", (int)getpid());
    regions("parent_before", 5);
    pid = fork();
    if (pid < 0) {
      perror("fork");
      return 1;
    }
    if (pid == 0) {
      /* The child inherits both references: one finalize keeps it tracing. */
      int child_bad = 0;
      regions("child", 5);
      finalize();
      child_bad |= expect_active(1, "child after one finalize");
      regions("child_after", 5);
      finalize();
      child_bad |= expect_active(0, "child after its last finalize");
      _exit(child_bad);
    }
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
        WEXITSTATUS(status) != 0) {
      fprintf(stderr, "child failed, status %d\n", status);
      bad = 1;
    }
    regions("parent_after", 5);
    finalize();
    bad |= expect_active(1, "parent after one finalize");
    finalize();
  } else if (strcmp(c, "P") == 0 || strcmp(c, "R") == 0) {
    /* Preload holds a reference: the app joins and leaves, and tracing goes
     * on until the process ends. */
    if (c[0] == 'R') {
      finalize();
      bad |= expect_active(1, "after a finalize with no init under preload");
    }
    /* Another log file: a warning. initialize_main asks for the mode that
     * runs (no bind of its own) outside FUNCTION mode. */
    bad |= expect_warnings(join_warnings(1, "/nonexistent/other.pfw", NULL, 0),
                           1, "app init");
    regions("app", 5);
    g_left_open = initialize_typed_region("left_open", &R_CALL);
    if (c[0] == 'P') atexit(end_left_open_at_exit);
    finalize();
    bad |= expect_active(1, "after the app finalize under preload");
    regions("after", 5);
    /* exit (P) or a return from main (R) stops DFTracer. */
    if (c[0] == 'P') exit(bad);
    return bad;
  } else if (strcmp(c, "T") == 0) {
    pthread_t threads[T_THREADS];
    int i;
    initialize_no_bind(NULL, NULL, NULL);
    if (pthread_barrier_init(&g_all_hold, NULL, T_THREADS) != 0) {
      fprintf(stderr, "could not make the barrier\n");
      return 1;
    }
    for (i = 0; i < T_THREADS; ++i)
      if (pthread_create(&threads[i], NULL, thread_holder, NULL) != 0) {
        /* The started threads wait at the barrier for good. */
        fprintf(stderr, "could not start thread %d\n", i);
        exit(1);
      }
    for (i = 0; i < T_THREADS; ++i) pthread_join(threads[i], NULL);
    pthread_barrier_destroy(&g_all_hold);
    bad |= expect_active(1, "after the threads' finalize");
    regions("after", 5);
    finalize();
  } else if (strcmp(c, "Z") == 0) {
    finalize();
    initialize_no_bind(NULL, NULL, NULL);
    bad |= expect_active(0, "after an init that follows a finalize first");
    regions("after", 5);
    finalize();
  } else {
    fprintf(stderr, "usage: %s A|B|C|F|P|R|T|Z\n", argv[0]);
    return 2;
  }
  bad |= expect_active(0, "after the last finalize");
  /* More finalize calls than inits do nothing, and no init joins later. */
  finalize();
  initialize_no_bind(NULL, NULL, NULL);
  bad |= expect_active(0, "after an init that follows the last finalize");
  return bad;
}
