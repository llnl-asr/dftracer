#ifndef DFTRACER_HIP_RECORD_CHECK_H
#define DFTRACER_HIP_RECORD_CHECK_H

#include <cstdint>

namespace dftracer {

/**
 * @brief Whether the times of a rocprofiler buffer record are real.
 *
 * A record that starts before @p not_before_ns, the rocprofiler time at which
 * tracing began, or ends before it starts has garbage timestamps. All times
 * are rocprofiler nanoseconds.
 */
inline bool hip_record_times_ok(uint64_t start_ns, uint64_t end_ns,
                                uint64_t not_before_ns) {
  return start_ns >= not_before_ns && end_ns >= start_ns;
}

}  // namespace dftracer

#endif  // DFTRACER_HIP_RECORD_CHECK_H
