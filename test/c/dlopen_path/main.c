#include <dlfcn.h>
#include <stdio.h>

int dft_dlopen_caller(void);

int main(void) {
  if (dft_dlopen_caller() != 42) {
    const char *err = dlerror();
    fprintf(stderr, "dlopen from a library with its own RUNPATH failed: %s\n",
            err ? err : "no dlerror");
    return 1;
  }
  return 0;
}
