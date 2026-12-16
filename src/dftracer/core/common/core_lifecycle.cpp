#include <dftracer/core/common/constants.h>
#include <dftracer/core/common/core_lifecycle.h>
#include <dftracer/core/common/dftracer_main.h>
#include <dftracer/core/common/globals.h>
#include <dftracer/core/utils/configuration_manager.h>
#include <dftracer/core/utils/tsc_clock.h>
#include <dftracer/core/utils/utils.h>
#include <pthread.h>
#include <time.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <new>
#include <string>

// See globals.h.
std::atomic<bool> dftracer::g_core_running{false};
std::atomic<bool> dftracer::g_clock_started{false};
std::atomic<bool> dftracer::g_core_stopped{false};
std::mutex dftracer::g_core_lock;

namespace {
using dftracer::g_clock_started;
using dftracer::g_core_lock;
using dftracer::g_core_running;
using dftracer::g_core_stopped;

std::string resolved_data_dirs(const dftracer::ConfigurationManager& conf) {
  return conf.trace_all_files ? DFTRACER_ALL_FILES : conf.data_dirs;
}
}  // namespace

// Registered at load, before any thread can hold the lock (get_time takes it
// before the first init).
const int dftracer::CoreLifecycle::fork_hook =
    pthread_atfork(nullptr, nullptr, CoreLifecycle::child_after_fork);

// The core with its shared-init state, also after it stops; null until
// get_instance publishes it. Reads the storage only after that, so a fork,
// exit or signal handler never runs its first initialization.
dftracer::DFTracerCore* dftracer::CoreLifecycle::stored() {
  return Singleton<DFTracerCore>::is_published()
             ? Singleton<DFTracerCore>::get_stored()
             : nullptr;
}

void dftracer::CoreLifecycle::child_after_fork() {
  // The child has only the forking thread: a lock another thread held stays
  // locked, so start a fresh one.
  new (&g_core_lock) std::mutex();
  // A stop that another thread had started does not go on in the child, so
  // the child's own finalize or exit stops the core it copied.
  auto* core = stored();
  if (core != nullptr && core->stopping.load() && !g_core_stopped.load())
    core->stopping.store(false);
}

// True for the one caller that may stop the core.
bool dftracer::CoreLifecycle::claim_shutdown(DFTracerCore* core) {
  return !core->stopping.exchange(true);
}

std::shared_ptr<dftracer::DFTracerCore> dftracer::CoreLifecycle::acquire(
    ProfilerStage stage, ProfileType type, const char* log_file,
    const char* data_dirs, const int* process_id) {
  std::shared_ptr<DFTracerCore> core;
  std::string warning;
  int count = 0;
  {
    std::lock_guard<std::mutex> guard(g_core_lock);
    auto* existing = stored();
    // No re-init after finalize. With no core yet, nothing is stopping.
    if (existing != nullptr && existing->stopping.load()) return nullptr;
    bool joins = Singleton<DFTracerCore>::get_existing() != nullptr;
    core = Singleton<DFTracerCore>::get_instance(stage, type, log_file,
                                                 data_dirs, process_id);
    if (core == nullptr) return core;
    if (joins && running()) {  // a disabled core joins quietly
      // Compared with the settings the core runs with now, which a forked
      // child may have changed (see reinitialize).
      auto conf = Singleton<ConfigurationManager>::get_instance();
      std::string run_dirs = resolved_data_dirs(*conf);
      // initialize_no_bind asks for no I/O interception. initialize_main asks
      // for it only in FUNCTION mode; otherwise (such as under LD_PRELOAD) it
      // takes the mode that runs, as on a core it creates.
      bool bind = stage == ProfilerStage::PROFILER_INIT &&
                  conf->init_type == ProfileInitType::PROFILER_INIT_FUNCTION;
      bool other_mode = stage == ProfilerStage::PROFILER_INIT
                            ? bind && !core->binds()
                            : core->binds();
      bool other_log =
          log_file != nullptr && log_file[0] != '\0' &&
          ConfigurationManager::log_file_stem(log_file) != conf->log_file;
      bool other_dirs =
          data_dirs != nullptr && data_dirs[0] != '\0' && run_dirs != data_dirs;
      if (other_log || other_dirs || other_mode) {
        warning =
            "[DFTRACER] an init joined the running DFTracer and keeps "
            "its settings (log_file '" +
            conf->log_file + "' data_dirs '" + run_dirs + "' bind " +
            std::to_string(core->binds()) + "); it asked for log_file '" +
            (log_file != nullptr ? log_file : "") + "' data_dirs '" +
            (data_dirs != nullptr ? data_dirs : "") + "' bind " +
            std::to_string(bind) + "\n";
      }
    }
    count = ++core->holders;
    if (stage == ProfilerStage::PROFILER_INIT &&
        type == ProfileType::PROFILER_PRELOAD)
      core->pinned.store(1);
  }
  // Logged and printed outside the lock, which a thread that holds stderr may
  // wait for. Not a DFTRACER_LOG_WARN: those are compiled out of release
  // builds.
  DFTRACER_LOG_DEBUG("CoreLifecycle::acquire: %d holders", count);
  if (!warning.empty()) std::fputs(warning.c_str(), stderr);
  return core;
}

std::shared_ptr<dftracer::DFTracerCore> dftracer::CoreLifecycle::instance(
    ProfilerStage stage, ProfileType type) {
  if (Singleton<DFTracerCore>::is_published())
    return Singleton<DFTracerCore>::get_instance(stage, type);
  // The first use may create the core: the lock orders it with an init in
  // another thread.
  std::lock_guard<std::mutex> guard(g_core_lock);
  return Singleton<DFTracerCore>::get_instance(stage, type);
}

bool dftracer::CoreLifecycle::exists() {
  return Singleton<DFTracerCore>::get_existing() != nullptr;
}

TimeResolution dftracer::CoreLifecycle::clock_now() {
  // The clock and unit the logger reads (see DFTLogger::get_time), without
  // touching the core, which another thread may be starting or stopping.
  // Until a core runs, TscClock may not be started: read the wall clock it
  // anchors to.
  TimeResolution us;
  TimeMetricType metric;
  if (g_clock_started.load()) {
    us = TscClock::now_us();
    metric = Singleton<ConfigurationManager>::get_instance()->time_metric;
  } else {
    // The lock orders this first use of the configuration with an init in
    // another thread, which may be creating it.
    std::lock_guard<std::mutex> guard(g_core_lock);
    struct timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    us = static_cast<TimeResolution>(ts.tv_sec) * 1000000ULL +
         static_cast<TimeResolution>(ts.tv_nsec) / 1000ULL;
    metric = Singleton<ConfigurationManager>::get_instance()->time_metric;
  }
  switch (metric) {
    case TimeMetricType::TIME_METRIC_NS:
      return us * 1000ULL;
    case TimeMetricType::TIME_METRIC_MS:
      return us / 1000ULL;
    case TimeMetricType::TIME_METRIC_SEC:
      return us / 1000000ULL;
    default:
      return us;
  }
}

// True when the caller must stop the core: it held the last reference, or no
// init took one, and no other caller stops the core.
bool dftracer::CoreLifecycle::release() {
  int count;
  bool last;
  {
    std::lock_guard<std::mutex> guard(g_core_lock);
    auto* core = stored();
    // A finalize before any init: create here the core that shutdown creates
    // and stops, so the claim marks it and no init joins it.
    if (core == nullptr)
      core = Singleton<DFTracerCore>::get_instance(ProfilerStage::PROFILER_FINI,
                                                   ProfileType::PROFILER_C_APP)
                 .get();
    // None after a stop at exit or by a signal: nothing is left to stop.
    if (core == nullptr) return false;
    count = core->holders.load();
    if (count > core->pinned.load()) core->holders.store(--count);
    last = count == 0 && claim_shutdown(core);
  }
  DFTRACER_LOG_DEBUG("CoreLifecycle::release: %d holders", count);
  return last;
}

void dftracer::CoreLifecycle::finalize() {
  if (release()) shutdown();
}

// Drops every reference. True when the caller must stop the core: no one
// else stops it.
bool dftracer::CoreLifecycle::release_all() {
  auto* core = stored();
  // With no core, each caller runs stop_at_exit, which finds none and only
  // blocks a later init.
  if (core == nullptr) return true;
  core->holders.store(0);
  return claim_shutdown(core);
}

void dftracer::CoreLifecycle::mark_stopped() { g_core_stopped.store(true); }

bool dftracer::CoreLifecycle::running() {
  // Published: get_instance has stored the core that set g_core_running, so a
  // region opened now finds it rather than making another.
  return g_core_running.load() && Singleton<DFTracerCore>::is_published() &&
         !stored()->stopping.load();
}

// Stops the core and leaves the C regions still open as they are: another
// thread may still use them.
void dftracer::CoreLifecycle::stop_at_exit() {
  // Does not create a core: a handler may run while none exists.
  auto* core = Singleton<DFTracerCore>::is_published()
                   ? Singleton<DFTracerCore>::get_existing()
                   : nullptr;
  if (core != nullptr) core->finalize();
  Singleton<DFTracerCore>::finalize();
  mark_stopped();
}

// Another thread runs the last finalize: give it time to write the trace
// before the process ends, but do not hang if it never ends (it may be this
// thread, stopped by a signal). Only nanosleep, so a signal handler may call
// it.
void dftracer::CoreLifecycle::wait_for_stop() {
  constexpr int kWaitMs = 2000;
  for (int i = 0; i < kWaitMs && !g_core_stopped.load(); ++i) {
    struct timespec ms{0, 1000000};
    nanosleep(&ms, nullptr);
  }
}

void dftracer::CoreLifecycle::finalize_forced() {
  if (release_all()) {
    stop_at_exit();
    return;
  }
  // _exit and signal handlers end the process right after this.
  wait_for_stop();
}

void dftracer::CoreLifecycle::finalize_at_exit() {
  if (exists()) finalize_forced();
}

void dft_finalize(bool force) {
  DFTRACER_LOG_DEBUG("DFTracerCore.dft_finalize");
  if (force ||
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance()
              ->init_type == ProfileInitType::PROFILER_INIT_FUNCTION)
    dftracer::CoreLifecycle::finalize_forced();
}
