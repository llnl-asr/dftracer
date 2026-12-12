#ifndef DFTRACER_CORE_LIFECYCLE_H
#define DFTRACER_CORE_LIFECYCLE_H

#include <dftracer/core/common/enumeration.h>
#include <dftracer/core/common/typedef.h>

#include <memory>

namespace dftracer {
class DFTracerCore;

// Init, finalize, fork, exit and signals of the one core of the process; only
// the last of several finalize calls stops it. Static members only, defined
// once in libdftracer_core: a Singleton<T> gives each library its own copy,
// as the build hides inline functions. Process-wide flags are in globals.h.
#pragma GCC visibility push(default)
class CoreLifecycle {
 public:
  // Takes a reference. Creates the core with the first caller's settings, or
  // joins the running one and warns on stderr if the caller asked for other
  // settings. Null after the last finalize.
  static std::shared_ptr<DFTracerCore> acquire(ProfilerStage stage,
                                               ProfileType type,
                                               const char* log_file,
                                               const char* data_dirs,
                                               const int* process_id);
  // Drops a reference. The last one writes the C regions still open and
  // stops the core for good.
  static void finalize();
  // A forced finalize for exit, _exit and signals: drops every reference.
  // Lock free. Waits a short time if another thread stops the core.
  static void finalize_forced();
  // finalize_forced for exit(), only when a core exists, so an exit before
  // any init blocks no later init.
  static void finalize_at_exit();
  // The core, created on first use. Other libraries, such as the Python
  // module, must take it from here and not from Singleton<DFTracerCore>.
  static std::shared_ptr<DFTracerCore> instance(ProfilerStage stage,
                                                ProfileType type);
  // True when a core was created and not finalized. Does not create one.
  static bool exists();
  // True while the core records events; what dftracer_is_active reports.
  static bool running();
  // The time in the configured unit, from the clock the core reads. Does not
  // start a core or read its state.
  static TimeResolution clock_now();

 private:
  static DFTracerCore* stored();
  static bool release();
  static bool release_all();
  static bool claim_shutdown(DFTracerCore* core);
  // Writes the C regions still open and stops the core. Defined with the C
  // API (dftracer.cpp).
  static void shutdown();
  static void stop_at_exit();
  static void wait_for_stop();
  static void mark_stopped();
  static void child_after_fork();
  static const int fork_hook;
};
#pragma GCC visibility pop
}  // namespace dftracer

#endif  // DFTRACER_CORE_LIFECYCLE_H
