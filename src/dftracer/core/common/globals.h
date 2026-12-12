#ifndef DFTRACER_GLOBALS_H
#define DFTRACER_GLOBALS_H

// CAUTION: process-wide state of the core, outside DFTracerCore.
// A variable goes here only when a signal, exit or fork handler reads it, or
// when code reads it while no core exists, such as get_time before init,
// dftracer_is_active without a lock, the wait in _exit and the lock that
// guards the creation of the core. Otherwise make it a member of DFTracerCore.
// Declare each one here with extern and define it once in core_lifecycle.cpp,
// inside libdftracer_core. An inline or static variable here would give each
// library that includes this header its own copy.

#include <atomic>
#include <mutex>

#pragma GCC visibility push(default)
namespace dftracer {
// What dftracer_is_active reports, set by DFTracerCore::initialize and
// cleared by DFTracerCore::finalize.
extern std::atomic<bool> g_core_running;
// Set with g_core_running and never cleared: TscClock is started and stays
// valid after the core stops, so a time taken after finalize is not behind
// one taken before it.
extern std::atomic<bool> g_clock_started;
// Set when the stop that the shutdown claim started has written the trace.
extern std::atomic<bool> g_core_stopped;
// Orders acquire and release. A plain global, so that the fork handler
// reaches it without the guard of a function-local static.
extern std::mutex g_core_lock;
}  // namespace dftracer
#pragma GCC visibility pop

#endif  // DFTRACER_GLOBALS_H
