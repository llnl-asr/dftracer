//
// Created by haridev on 10/5/23.
//

#ifndef DFTRACER_DFTRACER_MAIN_H
#define DFTRACER_DFTRACER_MAIN_H

#include <brahma/brahma.h>
#include <cpp-logger/logger.h>
#include <dftracer/core/brahma/posix.h>
#include <dftracer/core/brahma/stdio.h>
#include <dftracer/core/common/constants.h>
#include <dftracer/core/common/cpp_typedefs.h>
#include <dftracer/core/common/datastructure.h>
#include <dftracer/core/common/enumeration.h>
#include <dftracer/core/common/error.h>
#include <dftracer/core/common/logging.h>
#include <dftracer/core/common/module_hooks.h>
#include <dftracer/core/common/singleton.h>
#include <dftracer/core/common/typedef.h>
#include <dftracer/core/df_logger.h>
#include <execinfo.h>

#include <atomic>
#include <csignal>
#include <cstring>
#include <stdexcept>
#include <thread>

namespace dftracer {
class CoreLifecycle;
class DFTracerCore {
 private:
  friend class CoreLifecycle;
  // The shared-init state of CoreLifecycle, kept after the core stops
  // (Singleton::get_stored). Changed under g_core_lock (globals.h), except on
  // the exit and signal paths, which use only these atomics.
  // The holders of the core.
  std::atomic<int> holders{0};
  // References that no finalize drops: 1 while preload holds the core, so a
  // finalize without an init in the app cannot stop tracing under preload.
  std::atomic<int> pinned{0};
  // Claimed by the one caller that stops the core (see claim_shutdown): no
  // init may join the core after that.
  std::atomic<bool> stopping{false};
  std::string log_file;
  std::string log_file_prefix;
  std::string data_dirs;
  std::shared_ptr<dftracer::ConfigurationManager> conf;
  ProcessID process_id;
  bool is_initialized;
  bool bind;
  std::string log_file_suffix;
  std::shared_ptr<DFTLogger> logger;
  void initialize(bool _bind, const char* _log_file = nullptr,
                  const char* _data_dirs = nullptr,
                  const int* _process_id = nullptr);

 public:
  bool include_metadata;
  DFTracerCore(ProfilerStage stage, ProfileType type,
               const char* log_file = nullptr, const char* data_dirs = nullptr,
               const int* process_id = nullptr);

  void reinitialize();
  inline bool is_active() {
    DFTRACER_LOG_DEBUG("DFTracerCore.is_active");
    return conf->enable;
  }

  TimeResolution get_time();

  // Does not take `args`, which may be null.
  void log(std::string_view event_name, std::string_view category,
           TraceEventType type, TimeResolution start_time,
           TimeResolution duration, const dftracer::EventDraft* args);

  void log_metadata(ConstEventNameType key, ConstEventNameType value,
                    TraceEventType type);

  // App-supplied metadata, folded into the "end" event at finalize() (see
  // DFTLogger::add_app_metadata). No-op if tracing isn't enabled.
  inline void set_app_metadata(const char* key, int64_t value) {
    if (!is_active() || logger == nullptr || key == nullptr) return;
    logger->add_app_metadata(key, value);
  }
  inline void set_app_metadata(const char* key, double value) {
    if (!is_active() || logger == nullptr || key == nullptr) return;
    logger->add_app_metadata(key, value);
  }
  inline void set_app_metadata(const char* key, const char* value) {
    if (!is_active() || logger == nullptr || key == nullptr || value == nullptr)
      return;
    logger->add_app_metadata(key, std::string(value));
  }

  // Reports that a named sub-layer/integration was exercised this run,
  // folded into the "end" event's "used" object (see DFTLogger::mark_used).
  // No-op if tracing isn't enabled.
  inline void mark_used(const char* name) {
    if (!is_active() || logger == nullptr || name == nullptr) return;
    logger->mark_used(name);
  }

  // A metadata record whose args are the given fields (see
  // DFTLogger::log_record). Takes ownership of fields; no-op if tracing isn't
  // active.
  inline void log_record(ConstEventNameType record, dftracer::Metadata* fields,
                         TraceEventType type) {
    if (!is_initialized || !is_active() || logger == nullptr) {
      delete fields;
      return;
    }
    logger->log_record(record, fields, type);
  }

  inline int enter_event() {
    return logger != nullptr ? logger->enter_event() : 0;
  }

  inline void exit_event() {
    if (logger != nullptr) logger->exit_event();
  }

  bool finalize();

  /** Write out what is buffered and keep tracing (before exec). */
  void flush() {
    if (is_initialized && logger != nullptr) logger->flush();
  }

  /** True while events are recorded: initialized, enabled, not finalized. */
  bool is_running() const { return is_initialized && conf->enable; }
  /** True when the core intercepts I/O (initialize_main), not only regions. */
  bool binds() const { return bind; }

  void initialize() {}
  ~DFTracerCore() { DFTRACER_LOG_DEBUG("Destructing DFTracerCore"); }
};

}  // namespace dftracer

#define DFTRACER_MAIN_SINGLETON_INIT(stage, type, ...)                   \
  dftracer::Singleton<dftracer::DFTracerCore>::get_instance(stage, type, \
                                                            __VA_ARGS__)

#define DFTRACER_MAIN_SINGLETON(stage, type) \
  dftracer::Singleton<dftracer::DFTracerCore>::get_instance(stage, type)
// The same as a plain pointer, without a shared_ptr copy: for the per-event
// paths of the C/C++ API.
#define DFTRACER_MAIN_SINGLETON_PTR(stage, type) \
  dftracer::Singleton<dftracer::DFTracerCore>::get_instance_ptr(stage, type)
#endif  // DFTRACER_DFTRACER_MAIN_H
