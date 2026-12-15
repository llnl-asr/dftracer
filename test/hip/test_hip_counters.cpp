//
// HIP counter mode test.
//
// Runs kLaunches device memsets, each of which the HIP runtime runs as one
// fill kernel, with DFTRACER_GPU_COUNTERS set by CTest. check_hip_counters.py
// then expects one GPU_COUNTER event for each launch.
//
// Uses the HIP runtime API only, so the host C++ compiler builds it.
// Exits 77 (the CTest skip code) when no usable AMD GPU is present. It
// writes "ran <pid>" or "skipped" to .<name>.status beside the trace
// <dir>/<name> of DFTRACER_LOG_FILE before it starts, so the check skips too
// and reads only the trace of this process. It first removes the app traces
// of earlier runs, so a retry (ctest --repeat) starts clean.

#include <dftracer/dftracer.h>
#include <glob.h>
#include <hip/hip_runtime_api.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#define DFT_TEST_SKIP 77

#define HIP_CHECK(call)                                                    \
  do {                                                                     \
    hipError_t _err = (call);                                              \
    if (_err != hipSuccess) {                                              \
      fprintf(stderr, "%s:%d: %s failed: %s\n", __FILE__, __LINE__, #call, \
              hipGetErrorString(_err));                                    \
      return EXIT_FAILURE;                                                 \
    }                                                                      \
  } while (0)

static const int kLaunches = 200;
static const size_t kBytes = 1 << 20;

int main() {
  // A hidden name: the pc twin reads every file that starts with the trace
  // name, and it runs with its own DFTRACER_LOG_FILE, so it never writes ours.
  std::string status_file;
  if (const char* log_file = getenv("DFTRACER_LOG_FILE")) {
    const std::string path = log_file;
    const size_t slash = path.rfind('/');
    const size_t base = slash == std::string::npos ? 0 : slash + 1;
    status_file = path.substr(0, base) + "." + path.substr(base) + ".status";
    // Only app traces: a pc service writes its spill files under this name.
    glob_t old{};
    if (glob((path + "-*-app.pfw*").c_str(), 0, nullptr, &old) == 0) {
      for (size_t i = 0; i < old.gl_pathc; ++i) unlink(old.gl_pathv[i]);
    }
    globfree(&old);
  }

  int device_count = 0;
  hipError_t status = hipGetDeviceCount(&device_count);
  const bool skip = status != hipSuccess || device_count == 0;
  FILE* marker =
      status_file.empty() ? nullptr : fopen(status_file.c_str(), "w");
  if (marker != nullptr) {
    if (skip)
      fputs("skipped\n", marker);
    else
      fprintf(marker, "ran %d\n", static_cast<int>(getpid()));
    fclose(marker);
  }
  if (skip) {
    fprintf(stderr, "No usable AMD GPU (%s); skipping HIP counter test.\n",
            hipGetErrorString(status));
    return DFT_TEST_SKIP;
  }
  HIP_CHECK(hipSetDevice(0));

  DFTRACER_CPP_INIT(nullptr, nullptr, nullptr);

  void* buffer = nullptr;
  HIP_CHECK(hipMalloc(&buffer, kBytes));
  for (int i = 0; i < kLaunches; ++i) {
    HIP_CHECK(hipMemsetAsync(buffer, i & 0xff, kBytes, nullptr));
  }
  HIP_CHECK(hipDeviceSynchronize());
  HIP_CHECK(hipFree(buffer));

  printf("HIP counter workload: %d memsets on device 0\n", kLaunches);
  DFTRACER_CPP_FINI();
  return EXIT_SUCCESS;
}
