/* A forked child inherits the regions its parent has open. Only the parent
 * may write them: the child's finalize and its finalize_region on an
 * inherited region must not write a copy. Checked by
 * test/check_fork_regions_trace.py. */
#include <dftracer/dftracer.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static const struct DFTracerEventType R_CALL = {"R", DFTRACER_TRACE_TYPE_R,
                                                DF_DATA_EVENT, 0};

static void regions(const char* name, int n) {
  int i;
  for (i = 0; i < n; ++i)
    finalize_region(initialize_typed_region(name, &R_CALL));
}

int main(void) {
  struct DFTracerData *open_in_parent, *closed_in_child;
  pid_t pid;
  int status = 0;
  DFTRACER_C_INIT_NO_BIND(NULL, NULL, NULL);
  /* The child inherits it, so the checker pairs the traces of one run. */
  set_app_metadata_int("run", (int)getpid());
  open_in_parent = initialize_typed_region("open_in_parent", &R_CALL);
  closed_in_child = initialize_typed_region("closed_in_child", &R_CALL);
  regions("parent_before", 5);

  pid = fork();
  if (pid < 0) {
    perror("fork");
    return 1;
  }
  if (pid == 0) {
    regions("child", 5);
    finalize_region(closed_in_child);
    finalize();
    _exit(0);
  }
  if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
      WEXITSTATUS(status) != 0) {
    fprintf(stderr, "child failed, status %d\n", status);
    return 1;
  }
  finalize_region(closed_in_child);
  finalize_region(open_in_parent);
  DFTRACER_C_FINI();
  return 0;
}
