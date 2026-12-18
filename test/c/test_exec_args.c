#define _GNU_SOURCE
#include <errno.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"

int main(void) {
  const char* missing = "/nonexistent_dftracer_exec_args_target";
  char* const envp[] = {"DFTRACER_EXEC_TEST=1", NULL};

  char* const argv_v[] = {"v_arg0",  "v_arg1",  "v_arg2", "v_arg3", "v_arg4",
                          "v_arg5",  "v_arg6",  "v_arg7", "v_arg8", "v_arg9",
                          "v_arg10", "v_arg11", NULL};
  DFT_CHECK(execv(missing, argv_v) == -1 && errno == ENOENT);

  char* const argv_vp[] = {"vp_arg0", "vp_arg1", "vp_arg2",  "vp_arg3",
                           "vp_arg4", "vp_arg5", "vp_arg6",  "vp_arg7",
                           "vp_arg8", "vp_arg9", "vp_arg10", "vp_arg11",
                           NULL};
  DFT_CHECK(execvp(missing, argv_vp) == -1 && errno == ENOENT);

  char* const argv_vpe[] = {"vpe_arg0", "vpe_arg1", "vpe_arg2",  "vpe_arg3",
                            "vpe_arg4", "vpe_arg5", "vpe_arg6",  "vpe_arg7",
                            "vpe_arg8", "vpe_arg9", "vpe_arg10", "vpe_arg11",
                            NULL};
  DFT_CHECK(execvpe(missing, argv_vpe, envp) == -1 && errno == ENOENT);

  char* const argv_ve[] = {"ve_arg0", "ve_arg1", "ve_arg2",  "ve_arg3",
                           "ve_arg4", "ve_arg5", "ve_arg6",  "ve_arg7",
                           "ve_arg8", "ve_arg9", "ve_arg10", "ve_arg11",
                           NULL};
  DFT_CHECK(execve(missing, argv_ve, envp) == -1 && errno == ENOENT);

  DFT_CHECK(execl(missing, "l_arg0", "l_arg1", (char*)NULL) == -1 &&
            errno == ENOENT);

  DFT_CHECK(execlp(missing, "lp_arg0", "lp_arg1", (char*)NULL) == -1 &&
            errno == ENOENT);

  return 0;
}
