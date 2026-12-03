#include <dftracer/core/function/hip/record_check.h>

#include <cstdint>

#include "check.h"

using dftracer::hip_record_times_ok;

// Timestamps of records seen in a 16-rank run on Tuolumne (ROCm 6.3), where
// they put HIP events 35 days before the run.
static constexpr uint64_t kTraceStart = 3014433000000000ULL;

int main() {
  const uint64_t start = kTraceStart + 1000;
  DFT_CHECK(hip_record_times_ok(start, start + 50, kTraceStart));
  DFT_CHECK(hip_record_times_ok(kTraceStart, kTraceStart, kTraceStart));
  // A point event, such as a KFD record with one timestamp.
  DFT_CHECK(hip_record_times_ok(start, start, kTraceStart));

  DFT_CHECK(!hip_record_times_ok(0, 0, kTraceStart));
  // "hipApiName": starts 7.5 ms after boot and lasts 2^32 ns.
  DFT_CHECK(!hip_record_times_ok(7559000, 7559000 + (1ULL << 32), kTraceStart));
  DFT_CHECK(!hip_record_times_ok(start, start - 1, kTraceStart));
  return 0;
}
