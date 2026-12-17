#include <dlfcn.h>
#include <stddef.h>

/* Opens the target by its bare name, found only through this library's
 * RUNPATH ($ORIGIN/sub). */
int dft_dlopen_caller(void) {
  void *handle = dlopen("libdft_dlopen_target.so", RTLD_NOW);
  if (handle == NULL) return -1;
  int (*fn)(void) = (int (*)(void))dlsym(handle, "dft_dlopen_target");
  return fn == NULL ? -1 : fn();
}
