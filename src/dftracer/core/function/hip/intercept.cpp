#include <dftracer/core/function/hip/intercept.h>
#ifdef DFTRACER_HIP_TRACING_ENABLE

#include <dftracer/core/common/event_types.h>
#include <dftracer/core/common/logging.h>
#include <dftracer/core/function/hip/record_check.h>
#include <rocprofiler-sdk/buffer.h>
#include <rocprofiler-sdk/buffer_tracing.h>
#include <rocprofiler-sdk/external_correlation.h>
#include <rocprofiler-sdk/fwd.h>
#include <rocprofiler-sdk/internal_threading.h>
#include <rocprofiler-sdk/registration.h>
#include <rocprofiler-sdk/rocprofiler.h>
#include <rocprofiler-sdk/version.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

// Compute the numeric API version we are compiling against.
// ROCPROFILER_VERSION_MAJOR/MINOR/PATCH exist in all supported SDK versions:
//   0.4.0 (ROCm 6.2) through 1.x.x (ROCm 7.x).
#if defined(ROCPROFILER_VERSION_MAJOR) && \
    defined(ROCPROFILER_VERSION_MINOR) && defined(ROCPROFILER_VERSION_PATCH)
#define DFTRACER_ROCPROFILER_API_VERSION                                     \
  DFTRACER_GET_VERSION(ROCPROFILER_VERSION_MAJOR, ROCPROFILER_VERSION_MINOR, \
                       ROCPROFILER_VERSION_PATCH)
#else
// Fallback: use the version baked into the dftracer config header at cmake
// time.
#define DFTRACER_ROCPROFILER_API_VERSION DFTRACER_ROCPROFILER_VERSION
#endif

// SDK 1.0.0+ (ROCm 7.0+) ships the KFD event tracing header.
#if DFTRACER_ROCPROFILER_API_VERSION >= DFTRACER_GET_VERSION(1, 0, 0)
#include <rocprofiler-sdk/kfd/kfd_id.h>
#endif

namespace conf {
extern "C" rocprofiler_tool_configure_result_t* roc_conf(
    uint32_t version, const char* runtime_version, uint32_t priority,
    rocprofiler_client_id_t* id) {
  DFTRACER_LOG_DEBUG("HIPFunction configured");
  void* client_tool_data = nullptr;
  rocprofiler_at_internal_thread_create(
      dftracer::HIPFunction::thread_precreate,
      dftracer::HIPFunction::thread_postcreate,
      ROCPROFILER_LIBRARY | ROCPROFILER_HSA_LIBRARY | ROCPROFILER_HIP_LIBRARY |
          ROCPROFILER_MARKER_LIBRARY,
      static_cast<void*>(client_tool_data));

  // create configure data
  static auto cfg = rocprofiler_tool_configure_result_t{
      sizeof(rocprofiler_tool_configure_result_t),
      &dftracer::HIPFunction::tool_init, &dftracer::HIPFunction::tool_fini,
      static_cast<void*>(client_tool_data)};

  // return pointer to configure data
  return &cfg;
}

}  // namespace conf

// rocprofiler-sdk's SUPPORTED tool-registration entry point.
//
// Why this exists in addition to the rocprofiler_force_configure() call in
// HIPFunction::initialize(): force_configure only works if it runs before
// rocprofiler locks its configuration, and on a Cray PE + ROCm system it never
// does. librocprofiler-register / libamdhip64 / the Cray MPICH GTL are pulled
// in as link-time dependencies, and their load-time constructors bring
// rocprofiler up before main() is entered -- so by the time ANY application
// code runs, including DFTRACER_CPP_INIT as the very first statement of main(),
// force_configure returns ROCPROFILER_STATUS_ERROR_CONFIGURATION_LOCKED (16)
// and no GPU tracing is ever configured. Measured on Tuolumne (MI300A,
// ROCm 6.4.2, rocprofiler-sdk 0.6.0) with Laghos/MFEM.
//
// rocprofiler instead SCANS the loaded libraries for a symbol named exactly
// `rocprofiler_configure` and calls it at the correct point in its own
// initialisation, which removes the race entirely. Defining it here means
// libdftracer_core.so is discovered as a rocprofiler client no matter when the
// application gets around to calling DFTRACER_*_INIT.
//
// Because this runs for EVERY process that merely links libdftracer_core (not
// just traced ones), decline politely unless dftracer is actually switched on.
// Returning nullptr is the documented way for a client to say "not interested".
// getenv is used rather than the ConfigurationManager singleton because this
// can be called before any dftracer object has been constructed.
extern "C" __attribute__((visibility("default")))
rocprofiler_tool_configure_result_t*
rocprofiler_configure(uint32_t version, const char* runtime_version,
                      uint32_t priority, rocprofiler_client_id_t* id) {
  const char* enabled = getenv("DFTRACER_ENABLE");
  if (enabled == nullptr || enabled[0] == '0' || enabled[0] == '\0') {
    return nullptr;
  }
  // No AMD GPU driver: rocprofiler would abort opening /dev/kfd in tool_init.
  if (!dftracer::HIPFunction::device_present()) {
    return nullptr;
  }
  if (id != nullptr) {
    id->name = "dftracer";
  }
  DFTRACER_LOG_DEBUG(
      "dftracer registered with rocprofiler via rocprofiler_configure");
  return conf::roc_conf(version, runtime_version, priority, id);
}

template <>
std::shared_ptr<dftracer::HIPFunction>
    dftracer::Singleton<dftracer::HIPFunction>::instance = nullptr;
template <>
bool dftracer::Singleton<dftracer::HIPFunction>::stop_creating_instances =
    false;
namespace dftracer {

// rocprofiler timestamps are always nanoseconds; scale them into whatever
// unit DFTLogger::get_time()/config->time_metric is currently using so GPU
// events line up with CPU-side events in the same trace.
static double roc_ns_to_time_metric_factor() {
  auto config =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  return time_metric_units_per_second(config->time_metric) / 1e9;
}

TimeResolution HIPFunction::transform_time(rocprofiler_timestamp_t end_time,
                                           rocprofiler_timestamp_t start_time) {
  double factor = roc_ns_to_time_metric_factor();
  return std::floor(end_time * factor) - std::floor(start_time * factor);
}

TimeResolution HIPFunction::transform_timestamp(
    rocprofiler_timestamp_t timestamp) {
  double factor = roc_ns_to_time_metric_factor();
  std::call_once(time_diff_once, [&] {
    rocprofiler_timestamp_t roctime;
    rocprofiler_get_timestamp(&roctime);
    time_diff = logger->get_time() - std::floor(roctime * factor);
  });
  return std::floor(timestamp * factor) + time_diff;
}

void HIPFunction::tool_code_object_callback(
    rocprofiler_callback_tracing_record_t record,
    rocprofiler_user_data_t* user_data, void* callback_data) {
  // A crash signal here must not finalize. The flush would wait for a record
  // callback that needs the kernel lock that this call can hold.
  dftracer::TracerScope scope;
  DFTRACER_LOG_DEBUG("HIPFunction::tool_code_object_callback");
  auto function = dftracer::Singleton<dftracer::HIPFunction>::get_instance();
  if (record.kind == ROCPROFILER_CALLBACK_TRACING_CODE_OBJECT &&
      record.operation == ROCPROFILER_CODE_OBJECT_LOAD) {
    if (record.phase == ROCPROFILER_CALLBACK_PHASE_UNLOAD &&
        function->client_buffer.handle != 0) {
      auto flush_status = rocprofiler_flush_buffer(function->client_buffer);
      if (flush_status != ROCPROFILER_STATUS_SUCCESS)
        DFTRACER_LOG_ERROR(
            "HIPFunction::tool_code_object_callback flush failed status: %d",
            flush_status);
    }
  } else if (record.kind == ROCPROFILER_CALLBACK_TRACING_CODE_OBJECT &&
             record.operation ==
                 ROCPROFILER_CODE_OBJECT_DEVICE_KERNEL_SYMBOL_REGISTER) {
    auto* data = static_cast<kernel_symbol_data_t*>(record.payload);
    if (record.phase == ROCPROFILER_CALLBACK_PHASE_LOAD) {
      // The symbol is the kernel descriptor, "<mangled name>.kd"; keep only
      // the mangled name so readers can demangle it.
      std::string name = data->kernel_name != nullptr ? data->kernel_name : "";
      constexpr std::string_view kDescriptorSuffix = ".kd";
      if (name.size() > kDescriptorSuffix.size() &&
          name.compare(name.size() - kDescriptorSuffix.size(),
                       kDescriptorSuffix.size(), kDescriptorSuffix) == 0)
        name.resize(name.size() - kDescriptorSuffix.size());
      std::lock_guard<std::mutex> lock(function->client_kernels_mutex);
      function->client_kernels.emplace(data->kernel_id, std::move(name));
    }
  }

  (void)user_data;
  (void)callback_data;
}

// Counted before the finalized check, so finalize either sees this call in
// flight or this call sees finalized. Both sides must be seq_cst.
struct RecordCallScope {
  explicit RecordCallScope(std::atomic<uint32_t>& count) : count(count) {
    count.fetch_add(1, std::memory_order_seq_cst);
  }
  ~RecordCallScope() { count.fetch_sub(1, std::memory_order_acq_rel); }
  RecordCallScope(const RecordCallScope&) = delete;
  RecordCallScope& operator=(const RecordCallScope&) = delete;
  std::atomic<uint32_t>& count;
};

static void store_max(std::atomic<uint64_t>& target, uint64_t value) {
  uint64_t seen = target.load(std::memory_order_relaxed);
  while (seen < value && !target.compare_exchange_weak(
                             seen, value, std::memory_order_relaxed)) {
  }
}

// The dispatch counts of one batch, added to the totals once at its end.
struct DispatchTally {
  DispatchTally(std::atomic<uint64_t>& written,
                std::atomic<uint64_t>& unwritten, std::atomic<uint64_t>& max_id)
      : written(written), unwritten(unwritten), max_id(max_id) {}
  ~DispatchTally() {
    if (batch_written != 0)
      written.fetch_add(batch_written, std::memory_order_relaxed);
    if (batch_unwritten != 0)
      unwritten.fetch_add(batch_unwritten, std::memory_order_relaxed);
    if (batch_max_id != 0) store_max(max_id, batch_max_id);
  }
  DispatchTally(const DispatchTally&) = delete;
  DispatchTally& operator=(const DispatchTally&) = delete;
  std::atomic<uint64_t>& written;
  std::atomic<uint64_t>& unwritten;
  std::atomic<uint64_t>& max_id;
  uint64_t batch_written = 0;
  uint64_t batch_unwritten = 0;
  uint64_t batch_max_id = 0;
};

// Dispatch callback: all registered buffer tracing kinds funnel here.
void HIPFunction::tool_tracing_callback(rocprofiler_context_id_t context,
                                        rocprofiler_buffer_id_t buffer_id,
                                        rocprofiler_record_header_t** headers,
                                        size_t num_headers, void* user_data,
                                        uint64_t drop_count) {
  // A crash signal here must not finalize, as the flush waits for this call.
  dftracer::TracerScope scope;
  DFTRACER_LOG_DEBUG("HIPFunction::tool_tracing_callback");
  auto function = dftracer::Singleton<dftracer::HIPFunction>::get_instance();

  // TEARDOWN GUARD.
  //
  // rocprofiler flushes its buffers from its OWN thread pool (PTL::ThreadPool),
  // and it also flushes once more from its atexit tool_fini() -- by which point
  // DFTracerCore::finalize() has already destroyed the DFTLogger and its
  // BufferManager. The late callback then walked into freed memory and died:
  //
  //   #0 dftracer::BufferManager::log_data_event()
  //   buffer/local_buffer_manager.cpp:100
  //        this->config->aggregation_enable    <-- config on a freed manager
  //   #1 DFTLogger::log()                      core/df_logger.h
  //   #2 dftracer::HIPFunction::tool_tracing_callback()
  //   #3 rocprofiler::buffer::flush()          librocprofiler-sdk
  //   #7 PTL::ThreadPool::execute_thread()     rocprofiler's thread pool
  //
  // The freed logger reads back as garbage rather than null, so neither a
  // nullptr check nor DFTLogger::is_active() catches it (is_init is garbage
  // non-zero). The only reliable interlock is HIPFunction's own flag, since the
  // HIPFunction singleton outlives the logger.
  //
  // Rank-count sensitive purely because it is a race: more ranks -> more GPU
  // activity -> records still buffered at exit -> the late flush overlaps
  // teardown. Measured on MI250X: clean at 1-2 ranks, SIGSEGV 3/3 at >=3 ranks,
  // and invisible under gdb because the slowdown closes the window. The dropped
  // -event record (PAGE_MIGRATION_DROPPED_EVENT) in the crashing batch confirms
  // the buffers were under pressure.
  if (function == nullptr) return;
  RecordCallScope in_flight{function->records_in_flight};
  // rocprofiler can still flush after finalize, such as from its atexit.
  if (function->finalized.load(std::memory_order_seq_cst)) {
    if (num_headers != 0)
      DFTRACER_LOG_LOSS(
          "HIP: %lu trace records came after finalize, not written",
          static_cast<unsigned long>(num_headers));
    return;
  }
  if (function->logger == nullptr) return;

  auto client_name_info = function->client_name_info;
  (void)user_data;
  // A running total in the SDK, so keep the largest.
  store_max(function->sdk_dropped_records, drop_count);

  if (num_headers == 0 || headers == nullptr) return;

  // An exception here makes rocprofiler drop the whole batch of records.
  auto name_of = [&client_name_info](auto kind, auto operation) -> std::string {
    try {
      return std::string(client_name_info.at(kind, operation));
    } catch (const std::out_of_range&) {
      return {};
    }
  };

  auto emit = [&function](
                  std::optional<ThreadID> tid, const std::string& event_name,
                  const std::string& kind_name, rocprofiler_timestamp_t start,
                  rocprofiler_timestamp_t end, EventDraft* metadata) {
    if (event_name.empty()) {
      function->unwritten_records.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    const rocprofiler_timestamp_t not_before =
        function->trace_start.load(std::memory_order_acquire);
    if (!hip_record_times_ok(start, end, not_before)) {
      // The first few say which times were wrong, and finalize gives the total.
      if (function->bad_time_records.fetch_add(1, std::memory_order_relaxed) <
          5)
        DFTRACER_LOG_LOSS(
            "HIP: %s record not written, start %lu end %lu (trace start %lu)",
            event_name.c_str(), static_cast<unsigned long>(start),
            static_cast<unsigned long>(end),
            static_cast<unsigned long>(not_before));
      return;
    }
    if (tid) {
      function->logger->log_on(*tid, event_name, kind_name,
                               TraceEventType::TRACE_TYPE_HIP,
                               function->transform_timestamp(start),
                               function->transform_time(end, start), metadata);
    } else {
      function->logger->log(event_name, kind_name,
                            TraceEventType::TRACE_TYPE_HIP,
                            function->transform_timestamp(start),
                            function->transform_time(end, start), metadata);
    }
  };

  DispatchTally tally{function->dispatch_records,
                      function->unreadable_dispatches,
                      function->max_dispatch_id};
  for (size_t i = 0; i < num_headers; ++i) {
    auto* header = headers[i];

    auto kind_name = std::string{};
    if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING) {
      // Every buffer tracing record starts with its size and kind. rocprofiler
      // can hand over a record whose kind is not its header's: it holds the
      // bytes of another record, with timestamps weeks before the run.
      if (header->payload == nullptr) {
        function->unwritten_records.fetch_add(1, std::memory_order_relaxed);
        if (header->kind == ROCPROFILER_BUFFER_TRACING_KERNEL_DISPATCH)
          ++tally.batch_unwritten;
        continue;
      }
      rocprofiler_buffer_tracing_kind_t record_kind{};
      std::memcpy(
          &record_kind,
          static_cast<const char*>(header->payload) +
              offsetof(rocprofiler_buffer_tracing_hip_api_record_t, kind),
          sizeof(record_kind));
      if (record_kind != header->kind) {
        function->wrong_kind_records.fetch_add(1, std::memory_order_relaxed);
        if (header->kind == ROCPROFILER_BUFFER_TRACING_KERNEL_DISPATCH ||
            record_kind == ROCPROFILER_BUFFER_TRACING_KERNEL_DISPATCH)
          ++tally.batch_unwritten;
        continue;
      }
      const char* _name = nullptr;
      auto _kind = static_cast<rocprofiler_buffer_tracing_kind_t>(header->kind);
      rocprofiler_query_buffer_tracing_kind_name(_kind, &_name, nullptr);
      if (_name) kind_name = std::string{_name};
    }

    // ── HSA core / extension APIs ─────────────────────────────────────────
    if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
        (header->kind == ROCPROFILER_BUFFER_TRACING_HSA_CORE_API ||
         header->kind == ROCPROFILER_BUFFER_TRACING_HSA_AMD_EXT_API ||
         header->kind == ROCPROFILER_BUFFER_TRACING_HSA_IMAGE_EXT_API ||
         header->kind == ROCPROFILER_BUFFER_TRACING_HSA_FINALIZE_EXT_API)) {
      auto* record = static_cast<rocprofiler_buffer_tracing_hsa_api_record_t*>(
          header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("context", context.handle);
      metadata->set("buffer_id", buffer_id.handle);
      metadata->set("extern_cid", record->correlation_id.external.value);
      metadata->set("kind", record->kind);
      metadata->set("operation", record->operation);
      const ThreadID event_tid = static_cast<ThreadID>(record->thread_id);

      std::string event_name = name_of(record->kind, record->operation);
      emit(event_tid, event_name, kind_name, record->start_timestamp,
           record->end_timestamp, metadata);

      // ── HIP runtime API ───────────────────────────────────────────────────
    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind == ROCPROFILER_BUFFER_TRACING_HIP_RUNTIME_API) {
      auto* record = static_cast<rocprofiler_buffer_tracing_hip_api_record_t*>(
          header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("context", context.handle);
      metadata->set("buffer_id", buffer_id.handle);
      metadata->set("extern_cid", record->correlation_id.external.value);
      metadata->set("kind", record->kind);
      metadata->set("operation", record->operation);
      const ThreadID event_tid = static_cast<ThreadID>(record->thread_id);

      std::string event_name = name_of(record->kind, record->operation);
      emit(event_tid, event_name, kind_name, record->start_timestamp,
           record->end_timestamp, metadata);

      // ── Kernel dispatch ───────────────────────────────────────────────────
    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind == ROCPROFILER_BUFFER_TRACING_KERNEL_DISPATCH) {
      auto* record =
          static_cast<rocprofiler_buffer_tracing_kernel_dispatch_record_t*>(
              header->payload);

      // Only a record with sane times counts and can raise the top id, so a
      // record of garbage bytes cannot make this run look lossy. A record that
      // a filter such as DFTRACER_MIN_DURATION_NS skips still counts.
      if (hip_record_times_ok(
              record->start_timestamp, record->end_timestamp,
              function->trace_start.load(std::memory_order_acquire))) {
        ++tally.batch_written;
        tally.batch_max_id =
            std::max(tally.batch_max_id, record->dispatch_info.dispatch_id);
      } else {
        ++tally.batch_unwritten;
      }

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      const ThreadID event_tid = static_cast<ThreadID>(record->thread_id);
      metadata->set("correlation_id", record->correlation_id.external.value);
      metadata->set("kernel_id", record->dispatch_info.kernel_id);
      metadata->set("dispatch_id", record->dispatch_info.dispatch_id);
      metadata->set("grid_x", record->dispatch_info.grid_size.x);
      metadata->set("grid_y", record->dispatch_info.grid_size.y);
      metadata->set("grid_z", record->dispatch_info.grid_size.z);
      metadata->set("workgroup_x", record->dispatch_info.workgroup_size.x);
      metadata->set("workgroup_y", record->dispatch_info.workgroup_size.y);
      metadata->set("workgroup_z", record->dispatch_info.workgroup_size.z);
      // An exception here makes rocprofiler drop the whole batch of records.
      std::string event_name;
      {
        std::lock_guard<std::mutex> lock(function->client_kernels_mutex);
        auto kernel =
            function->client_kernels.find(record->dispatch_info.kernel_id);
        if (kernel != function->client_kernels.end())
          event_name = kernel->second;
      }
      if (event_name.empty()) event_name = "kernel";
      emit(event_tid, event_name, kind_name, record->start_timestamp,
           record->end_timestamp, metadata);

      // ── Memory copy───────────────────────────────────────────────────────
    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind == ROCPROFILER_BUFFER_TRACING_MEMORY_COPY) {
      auto* record =
          static_cast<rocprofiler_buffer_tracing_memory_copy_record_t*>(
              header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("context", context.handle);
      metadata->set("buffer_id", buffer_id.handle);
      metadata->set("extern_cid", record->correlation_id.external.value);
      metadata->set("kind", record->kind);
      metadata->set("operation", record->operation);
      metadata->set("src_agent_id", record->src_agent_id.handle);
      metadata->set("dst_agent_id", record->dst_agent_id.handle);
      const ThreadID event_tid = static_cast<ThreadID>(record->thread_id);

      std::string event_name = name_of(record->kind, record->operation);
      emit(event_tid, event_name, kind_name, record->start_timestamp,
           record->end_timestamp, metadata);

      // ── Scratch memory────────────────────────────────────────────────────
    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind == ROCPROFILER_BUFFER_TRACING_SCRATCH_MEMORY) {
      auto* record =
          static_cast<rocprofiler_buffer_tracing_scratch_memory_record_t*>(
              header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("context", context.handle);
      metadata->set("buffer_id", buffer_id.handle);
      metadata->set("extern_cid", record->correlation_id.external.value);
      metadata->set("kind", record->kind);
      metadata->set("operation", record->operation);
      metadata->set("agent_id", record->agent_id.handle);
      metadata->set("queue_id", record->queue_id.handle);
      metadata->set("flags", record->flags);
      const ThreadID event_tid = static_cast<ThreadID>(record->thread_id);
      std::string event_name = name_of(record->kind, record->operation);
      emit(event_tid, event_name, kind_name, record->start_timestamp,
           record->end_timestamp, metadata);

      // ── Page migration
      // ────────────────────────────────────────────────────────
      //
      // SDK 0.4.0–0.5.0 (ROCm 6.2–6.3): one enum
      // ROCPROFILER_BUFFER_TRACING_PAGE_MIGRATION,
      //   record union with PAGE_MIGRATE / PAGE_FAULT / QUEUE_SUSPEND /
      //   UNMAP_FROM_GPU ops.
      //
      // SDK 0.6.0       (ROCm 6.4): same enum, but struct redesigned to use
      // args union,
      //   renamed ops (split MIGRATE→START/END, FAULT→START/END,
      //   SUSPEND→EVICTION/RESTORE), single timestamp (not start/end).
      //
      // SDK 1.0.0+      (ROCm 7.0+): ROCPROFILER_BUFFER_TRACING_PAGE_MIGRATION
      // removed;
      //   replaced by per-kind KFD event enums and dedicated record structs.

#if DFTRACER_ROCPROFILER_API_VERSION < DFTRACER_GET_VERSION(1, 0, 0)
      // ── SDK 0.4.0–0.6.x: unified PAGE_MIGRATION kind ─────────────────────
    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind == ROCPROFILER_BUFFER_TRACING_PAGE_MIGRATION) {
      auto* record =
          static_cast<rocprofiler_buffer_tracing_page_migration_record_t*>(
              header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("kind", record->kind);
      metadata->set("operation", record->operation);

#if DFTRACER_ROCPROFILER_API_VERSION >= DFTRACER_GET_VERSION(0, 6, 0)
      // SDK 0.6.0: redesigned args union, renamed ops, single timestamp.
      switch (record->operation) {
        case ROCPROFILER_PAGE_MIGRATION_PAGE_MIGRATE_START: {
          metadata->set("start_addr",
                        record->args.page_migrate_start.start_addr);
          metadata->set("end_addr", record->args.page_migrate_start.end_addr);
          metadata->set("from_agent",
                        record->args.page_migrate_start.from_agent.handle);
          metadata->set("to_agent",
                        record->args.page_migrate_start.to_agent.handle);
          metadata->set("prefetch_agent",
                        record->args.page_migrate_start.prefetch_agent.handle);
          metadata->set("preferred_agent",
                        record->args.page_migrate_start.preferred_agent.handle);
          metadata->set("trigger", record->args.page_migrate_start.trigger);
          break;
        }
        case ROCPROFILER_PAGE_MIGRATION_PAGE_MIGRATE_END: {
          metadata->set("start_addr", record->args.page_migrate_end.start_addr);
          metadata->set("end_addr", record->args.page_migrate_end.end_addr);
          metadata->set("from_agent",
                        record->args.page_migrate_end.from_agent.handle);
          metadata->set("to_agent",
                        record->args.page_migrate_end.to_agent.handle);
          metadata->set("trigger", record->args.page_migrate_end.trigger);
          metadata->set("error_code", record->args.page_migrate_end.error_code);
          break;
        }
        case ROCPROFILER_PAGE_MIGRATION_PAGE_FAULT_START: {
          metadata->set("agent_id",
                        record->args.page_fault_start.agent_id.handle);
          metadata->set(
              "read_fault",
              static_cast<uint32_t>(record->args.page_fault_start.read_fault));
          metadata->set("address", record->args.page_fault_start.address);
          break;
        }
        case ROCPROFILER_PAGE_MIGRATION_PAGE_FAULT_END: {
          metadata->set("agent_id",
                        record->args.page_fault_end.agent_id.handle);
          metadata->set("migrated", static_cast<uint32_t>(
                                        record->args.page_fault_end.migrated));
          metadata->set("address", record->args.page_fault_end.address);
          break;
        }
        case ROCPROFILER_PAGE_MIGRATION_QUEUE_EVICTION: {
          metadata->set("agent_id",
                        record->args.queue_eviction.agent_id.handle);
          metadata->set("trigger", record->args.queue_eviction.trigger);
          break;
        }
        case ROCPROFILER_PAGE_MIGRATION_QUEUE_RESTORE: {
          metadata->set("agent_id", record->args.queue_restore.agent_id.handle);
          metadata->set(
              "rescheduled",
              static_cast<uint32_t>(record->args.queue_restore.rescheduled));
          break;
        }
        case ROCPROFILER_PAGE_MIGRATION_UNMAP_FROM_GPU: {
          metadata->set("agent_id",
                        record->args.unmap_from_gpu.agent_id.handle);
          metadata->set("start_addr", record->args.unmap_from_gpu.start_addr);
          metadata->set("end_addr", record->args.unmap_from_gpu.end_addr);
          metadata->set("trigger", record->args.unmap_from_gpu.trigger);
          break;
        }
        case ROCPROFILER_PAGE_MIGRATION_DROPPED_EVENT: {
          function->driver_dropped_events.fetch_add(
              record->args.dropped_event.dropped_events_count,
              std::memory_order_relaxed);
          // Its timestamp can be a placeholder (7). Finalize reports the
          // count, so such a record is no loss of its own.
          if (!hip_record_times_ok(
                  record->timestamp, record->timestamp,
                  function->trace_start.load(std::memory_order_acquire)))
            continue;
          metadata->set("dropped_events_count",
                        record->args.dropped_event.dropped_events_count);
          break;
        }
        default:
          continue;
      }

      std::string event_name = name_of(record->kind, record->operation);
      emit(std::nullopt, event_name, kind_name, record->timestamp,
           record->timestamp, metadata);

#else
      // SDK 0.4.0–0.5.0: original union layout, start/end timestamps.
      switch (record->operation) {
        case ROCPROFILER_PAGE_MIGRATION_PAGE_MIGRATE: {
          metadata->set("start_addr", record->page_migrate.start_addr);
          metadata->set("end_addr", record->page_migrate.end_addr);
          metadata->set("from_node", record->page_migrate.from_node);
          metadata->set("to_node", record->page_migrate.to_node);
          metadata->set("prefetch_node", record->page_migrate.prefetch_node);
          metadata->set("preferred_node", record->page_migrate.preferred_node);
          metadata->set("trigger", record->page_migrate.trigger);
          break;
        }
        case ROCPROFILER_PAGE_MIGRATION_PAGE_FAULT: {
          metadata->set("node_id", record->page_fault.node_id);
          metadata->set("address", record->page_fault.address);
          break;
        }
        case ROCPROFILER_PAGE_MIGRATION_QUEUE_SUSPEND: {
          metadata->set("node_id", record->queue_suspend.node_id);
          metadata->set("trigger", record->queue_suspend.trigger);
          break;
        }
        case ROCPROFILER_PAGE_MIGRATION_UNMAP_FROM_GPU: {
          metadata->set("node_id", record->unmap_from_gpu.node_id);
          metadata->set("start_addr", record->unmap_from_gpu.start_addr);
          metadata->set("end_addr", record->unmap_from_gpu.end_addr);
          metadata->set("trigger", record->unmap_from_gpu.trigger);
          break;
        }
        default:
          continue;
      }

      // An end event with no matching start has a start of 0.
      const auto start = record->start_timestamp != 0 ? record->start_timestamp
                                                      : record->end_timestamp;
      std::string event_name = name_of(record->kind, record->operation);
      emit(std::nullopt, event_name, kind_name, start, record->end_timestamp,
           metadata);
#endif  // SDK < 1.0.0 inner split

#else  // DFTRACER_ROCPROFILER_API_VERSION >= 1.0.0
      // ── SDK 1.0.0+ (ROCm 7.0+): per-kind KFD event records ──────────────

    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind ==
                   ROCPROFILER_BUFFER_TRACING_KFD_EVENT_PAGE_MIGRATE) {
      auto* record = static_cast<
          rocprofiler_buffer_tracing_kfd_event_page_migrate_record_t*>(
          header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("operation", record->operation);
      metadata->set("pid", record->pid);
      metadata->set("start_address", record->start_address.handle);
      metadata->set("end_address", record->end_address.handle);
      metadata->set("src_agent", record->src_agent.handle);
      metadata->set("dst_agent", record->dst_agent.handle);
      metadata->set("prefetch_agent", record->prefetch_agent.handle);
      metadata->set("preferred_agent", record->preferred_agent.handle);
      metadata->set("error_code", record->error_code);

      std::string event_name = name_of(record->kind, record->operation);
      emit(std::nullopt, event_name, kind_name, record->timestamp,
           record->timestamp, metadata);

    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind ==
                   ROCPROFILER_BUFFER_TRACING_KFD_EVENT_PAGE_FAULT) {
      auto* record = static_cast<
          rocprofiler_buffer_tracing_kfd_event_page_fault_record_t*>(
          header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("operation", record->operation);
      metadata->set("pid", record->pid);
      metadata->set("agent_id", record->agent_id.handle);
      metadata->set("address", record->address.handle);

      std::string event_name = name_of(record->kind, record->operation);
      emit(std::nullopt, event_name, kind_name, record->timestamp,
           record->timestamp, metadata);

    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind == ROCPROFILER_BUFFER_TRACING_KFD_EVENT_QUEUE) {
      auto* record =
          static_cast<rocprofiler_buffer_tracing_kfd_event_queue_record_t*>(
              header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("operation", record->operation);
      metadata->set("pid", record->pid);
      metadata->set("agent_id", record->agent_id.handle);

      std::string event_name = name_of(record->kind, record->operation);
      emit(std::nullopt, event_name, kind_name, record->timestamp,
           record->timestamp, metadata);

    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind ==
                   ROCPROFILER_BUFFER_TRACING_KFD_EVENT_UNMAP_FROM_GPU) {
      auto* record = static_cast<
          rocprofiler_buffer_tracing_kfd_event_unmap_from_gpu_record_t*>(
          header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("operation", record->operation);
      metadata->set("pid", record->pid);
      metadata->set("agent_id", record->agent_id.handle);
      metadata->set("start_address", record->start_address.handle);
      metadata->set("end_address", record->end_address.handle);

      std::string event_name = name_of(record->kind, record->operation);
      emit(std::nullopt, event_name, kind_name, record->timestamp,
           record->timestamp, metadata);

    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind ==
                   ROCPROFILER_BUFFER_TRACING_KFD_EVENT_DROPPED_EVENTS) {
      auto* record = static_cast<
          rocprofiler_buffer_tracing_kfd_event_dropped_events_record_t*>(
          header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("operation", record->operation);
      metadata->set("pid", record->pid);
      metadata->set("dropped_events_count", record->count);
      function->driver_dropped_events.fetch_add(record->count,
                                                std::memory_order_relaxed);
      // As for PAGE_MIGRATION_DROPPED_EVENT, finalize reports the count.
      if (!hip_record_times_ok(
              record->timestamp, record->timestamp,
              function->trace_start.load(std::memory_order_acquire)))
        continue;

      std::string event_name = name_of(record->kind, record->operation);
      emit(std::nullopt, event_name, kind_name, record->timestamp,
           record->timestamp, metadata);

#endif  // page migration version split

// ── RCCL API (added in SDK 0.5.0 / ROCm 6.3) ────────────────────────────
#if DFTRACER_ROCPROFILER_API_VERSION >= DFTRACER_GET_VERSION(0, 5, 0)
    } else if (header->category == ROCPROFILER_BUFFER_CATEGORY_TRACING &&
               header->kind == ROCPROFILER_BUFFER_TRACING_RCCL_API) {
      auto* record = static_cast<rocprofiler_buffer_tracing_rccl_api_record_t*>(
          header->payload);

      DraftScope draft(true);
      EventDraft* metadata = draft.get();
      metadata->set("operation", record->operation);
      const ThreadID event_tid = static_cast<ThreadID>(record->thread_id);
      metadata->set("correlation_id", record->correlation_id.external.value);

      std::string event_name = name_of(record->kind, record->operation);
      emit(event_tid, event_name, kind_name, record->start_timestamp,
           record->end_timestamp, metadata);
#endif  // SDK >= 0.5.0

    } else {
      continue;
    }
  }
}

void HIPFunction::thread_precreate(rocprofiler_runtime_library_t lib,
                                   void* tool_data) {
  DFTRACER_LOG_DEBUG(
      "internal thread about to be created by rocprofiler: lib=%u",
      static_cast<unsigned int>(lib));
}

void HIPFunction::thread_postcreate(rocprofiler_runtime_library_t lib,
                                    void* tool_data) {
  DFTRACER_LOG_DEBUG("internal thread was created by rocprofiler: lib=%u",
                     static_cast<unsigned int>(lib));
}

bool HIPFunction::setup_dispatch_counting(
    const std::vector<std::string>& names) {
  std::vector<std::pair<rocprofiler_agent_id_t, uint32_t>> found_gpus;
  rocprofiler_query_available_agents(
      ROCPROFILER_AGENT_INFO_VERSION_0,
      [](rocprofiler_agent_version_t, const void** agents, size_t num_agents,
         void* user_data) {
        auto* out = static_cast<
            std::vector<std::pair<rocprofiler_agent_id_t, uint32_t>>*>(
            user_data);
        for (size_t i = 0; i < num_agents; ++i) {
          const auto* agent =
              static_cast<const rocprofiler_agent_t*>(agents[i]);
          if (agent->type == ROCPROFILER_AGENT_TYPE_GPU)
            out->emplace_back(agent->id, agent->node_id);
        }
        return ROCPROFILER_STATUS_SUCCESS;
      },
      sizeof(rocprofiler_agent_t), &found_gpus);

  std::vector<rocprofiler_agent_id_t> gpus;
  for (const auto& [id, node] : found_gpus) {
    gpus.push_back(id);
    agent_nodes.emplace(id.handle, node);
  }

  for (const auto& gpu : gpus) {
    std::vector<rocprofiler_counter_id_t> supported;
    rocprofiler_iterate_agent_supported_counters(
        gpu,
        [](rocprofiler_agent_id_t, rocprofiler_counter_id_t* counters,
           size_t num_counters, void* user_data) {
          auto* out =
              static_cast<std::vector<rocprofiler_counter_id_t>*>(user_data);
          out->insert(out->end(), counters, counters + num_counters);
          return ROCPROFILER_STATUS_SUCCESS;
        },
        &supported);

    std::unordered_map<std::string, rocprofiler_counter_id_t> by_name;
    for (const auto& id : supported) {
      rocprofiler_counter_info_v0_t info{};
      if (rocprofiler_query_counter_info(id, ROCPROFILER_COUNTER_INFO_VERSION_0,
                                         &info) == ROCPROFILER_STATUS_SUCCESS &&
          info.name != nullptr)
        by_name.emplace(info.name, id);
    }

    // An agent that lacks a counter is skipped, not the whole run: the SDK
    // also lists GPUs that this process cannot see, such as under
    // ROCR_VISIBLE_DEVICES.
    std::vector<rocprofiler_counter_id_t> wanted;
    const std::string* missing = nullptr;
    for (const auto& name : names) {
      auto found = by_name.find(name);
      if (found == by_name.end()) {
        missing = &name;
        break;
      }
      wanted.push_back(found->second);
    }
    if (missing != nullptr) {
      dftracer_logging_real_fprintf()(
          stderr, "[DFTRACER] GPU counters: agent %lu skipped, no counter %s\n",
          static_cast<unsigned long>(gpu.handle), missing->c_str());
      continue;
    }

    dft_counter_config_t counter_config{};
#if ROCPROFILER_VERSION_MAJOR >= 1
    auto status = rocprofiler_create_counter_config(
        gpu, wanted.data(), wanted.size(), &counter_config);
#else
    auto status = rocprofiler_create_profile_config(
        gpu, wanted.data(), wanted.size(), &counter_config);
#endif
    if (status != ROCPROFILER_STATUS_SUCCESS) {
      // Most often ROCPROFILER_STATUS_ERROR_EXCEEDS_HW_LIMIT: the names need
      // more than one hardware pass.
      dftracer_logging_real_fprintf()(
          stderr,
          "[DFTRACER] GPU counters: agent %lu skipped, the counter set does "
          "not fit in one pass: %s\n",
          static_cast<unsigned long>(gpu.handle),
          rocprofiler_get_status_name(status));
      continue;
    }
    for (size_t i = 0; i < wanted.size(); ++i)
      counter_names.emplace(wanted[i].handle, names[i]);
    counter_configs.emplace(gpu.handle, counter_config);
  }

  if (counter_configs.empty()) {
    dftracer_logging_real_fprintf()(
        stderr,
        "[DFTRACER] GPU counters off: no GPU agent has all the counters\n");
    return false;
  }

#if ROCPROFILER_VERSION_MAJOR >= 1 || ROCPROFILER_VERSION_MINOR >= 5
  auto status = rocprofiler_configure_callback_dispatch_counting_service(
      client_ctx, dispatch_counting_callback, nullptr, counter_record_callback,
      nullptr);
#else
  auto status =
      rocprofiler_configure_callback_dispatch_profile_counting_service(
          client_ctx, dispatch_counting_callback, nullptr,
          counter_record_callback, nullptr);
#endif
  if (status != ROCPROFILER_STATUS_SUCCESS) {
    dftracer_logging_real_fprintf()(
        stderr, "[DFTRACER] GPU counters off: dispatch counting failed: %s\n",
        rocprofiler_get_status_name(status));
    return false;
  }
  return true;
}

void HIPFunction::dispatch_counting_callback(dft_counting_data_t dispatch_data,
                                             dft_counter_config_t* config,
                                             rocprofiler_user_data_t* user_data,
                                             void* callback_data) {
  // The SDK calls this on the launching thread, as the kernel is enqueued,
  // and hands user_data to counter_record_callback. Every SDK client shares
  // this user_data, so this assumes no other client in the process writes it.
  if (user_data != nullptr) user_data->value = df_gettid();
  auto function = dftracer::Singleton<dftracer::HIPFunction>::get_instance();
  auto found = function->counter_configs.find(
      dispatch_data.dispatch_info.agent_id.handle);
  if (found == function->counter_configs.end()) {
    function->uncounted_dispatches.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  *config = found->second;
  function->counting_dispatches.fetch_add(1, std::memory_order_relaxed);
  (void)callback_data;
}

// rocprofiler-sdk may run this on more than one thread at once. Each call
// writes its own event through the logger, which takes concurrent writers,
// so no record waits in a shared buffer that a race could drop.
void HIPFunction::counter_record_callback(dft_counting_data_t dispatch_data,
                                          dft_counter_record_t* records,
                                          size_t record_count,
                                          rocprofiler_user_data_t user_data,
                                          void* callback_data) {
  // A crash signal here must not finalize, as finalize waits for this call.
  dftracer::TracerScope scope;
  (void)callback_data;
  auto function = dftracer::Singleton<dftracer::HIPFunction>::get_instance();
  if (function == nullptr) return;
  RecordCallScope in_flight{function->records_in_flight};
  if (function->finalized.load(std::memory_order_seq_cst)) return;
  if (function->logger == nullptr) return;

  const auto& info = dispatch_data.dispatch_info;
  function->arrived_dispatches.fetch_add(1, std::memory_order_release);

  // One record per counter instance, such as one per XCC on MI300A. The
  // event holds the sum over instances, as rocprofv3 reports it.
  std::vector<std::pair<uint64_t, double>> totals;
  totals.reserve(function->counter_names.size());
  for (size_t i = 0; i < record_count; ++i) {
    rocprofiler_counter_id_t counter_id{};
    if (rocprofiler_query_record_counter_id(records[i].id, &counter_id) !=
        ROCPROFILER_STATUS_SUCCESS)
      continue;
    auto total = std::find_if(totals.begin(), totals.end(), [&](const auto& t) {
      return t.first == counter_id.handle;
    });
    if (total == totals.end())
      totals.emplace_back(counter_id.handle, records[i].counter_value);
    else
      total->second += records[i].counter_value;
  }

  DraftScope draft(true);
  EventDraft* metadata = draft.get();
  metadata->set("dispatch_id", info.dispatch_id);
  metadata->set("kernel_id", info.kernel_id);
  auto node = function->agent_nodes.find(info.agent_id.handle);
  if (node != function->agent_nodes.end())
    metadata->set("node_id", node->second);
  metadata->set("queue_id", info.queue_id.handle);
  metadata->set("correlation_id", dispatch_data.correlation_id.internal);
  metadata->set("grid_x", info.grid_size.x);
  metadata->set("grid_y", info.grid_size.y);
  metadata->set("grid_z", info.grid_size.z);
  metadata->set("workgroup_x", info.workgroup_size.x);
  metadata->set("workgroup_y", info.workgroup_size.y);
  metadata->set("workgroup_z", info.workgroup_size.z);
  for (const auto& [counter_id, value] : totals) {
    auto name = function->counter_names.find(counter_id);
    if (name != function->counter_names.end())
      metadata->set(name->second, value);
  }

  std::string event_name;
  {
    std::lock_guard<std::mutex> lock(function->client_kernels_mutex);
    auto kernel = function->client_kernels.find(info.kernel_id);
    if (kernel != function->client_kernels.end()) event_name = kernel->second;
  }
  if (event_name.empty()) event_name = "kernel";

#if DFT_COUNTING_HAS_TIMESTAMPS
  const TimeResolution start =
      function->transform_timestamp(dispatch_data.start_timestamp);
  const TimeResolution duration = function->transform_time(
      dispatch_data.end_timestamp, dispatch_data.start_timestamp);
#else
  const TimeResolution start = function->logger->get_time();
  const TimeResolution duration = 0;
#endif
  // The SDK runs this on its own thread, so the event goes on the launching
  // thread that dispatch_counting_callback saved. log_draft_on, not log_on:
  // DFTRACER_MIN_DURATION_NS must not drop a launch.
  const ThreadID launch_tid = user_data.value != 0
                                  ? static_cast<ThreadID>(user_data.value)
                                  : df_gettid();
  if (function->logger->log_draft_on(launch_tid, event_name, "GPU_COUNTER",
                                     TraceEventType::TRACE_TYPE_HIP, start,
                                     duration, metadata))
    function->counted_dispatches.fetch_add(1, std::memory_order_relaxed);
}

// The SDK hands finished records to its own thread, so some can still be on
// the way when the app exits. Wait a bounded time for them, then close the
// callback and wait for the calls that already run, as the logger goes away
// after this.
void HIPFunction::finish_dispatch_counting() {
  using clock = std::chrono::steady_clock;
  constexpr auto kDrainTimeout = std::chrono::seconds(2);
  constexpr auto kPoll = std::chrono::milliseconds(1);
  if (client_ctx.handle != 0) rocprofiler_stop_context(client_ctx);
  const auto deadline = clock::now() + kDrainTimeout;
  while (arrived_dispatches.load(std::memory_order_acquire) <
             counting_dispatches.load(std::memory_order_acquire) &&
         clock::now() < deadline)
    std::this_thread::sleep_for(kPoll);
  finalized.store(true, std::memory_order_seq_cst);
  wait_for_record_callbacks();
  report_missing_dispatches();
}

// Bounded: a crash signal (SIGSEGV, SIGABRT) finalizes in its handler, which
// can interrupt a record callback that then never ends.
void HIPFunction::wait_for_record_callbacks() {
  using clock = std::chrono::steady_clock;
  const auto deadline = clock::now() + std::chrono::seconds(5);
  while (records_in_flight.load(std::memory_order_seq_cst) != 0) {
    if (clock::now() >= deadline) {
      DFTRACER_LOG_LOSS("HIP: finalize stops waiting for %u record callbacks",
                        static_cast<unsigned>(records_in_flight.load()));
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

// rocprofiler_flush_buffer waits for a flush that is still running, so it
// does not answer busy. Any other failure leaves records in the buffer.
void HIPFunction::flush_client_buffer() {
  const rocprofiler_status_t status = rocprofiler_flush_buffer(client_buffer);
  if (status != ROCPROFILER_STATUS_SUCCESS)
    DFTRACER_LOG_LOSS("HIP: the last buffer flush failed (status %d)",
                      static_cast<int>(status));
}

void HIPFunction::report_missing_dispatches() {
  const uint64_t counted = counted_dispatches.load(std::memory_order_relaxed);
  const uint64_t launched = counting_dispatches.load(std::memory_order_relaxed);
  const uint64_t skipped = uncounted_dispatches.load(std::memory_order_relaxed);
  if (counted < launched)
    DFTRACER_LOG_LOSS(
        "GPU counters: %lu of %lu kernel launches have no counter record",
        static_cast<unsigned long>(launched - counted),
        static_cast<unsigned long>(launched));
  if (skipped != 0)
    DFTRACER_LOG_LOSS("GPU counters: %lu kernel launches ran on a skipped GPU",
                      static_cast<unsigned long>(skipped));
}

void HIPFunction::report_skipped_records() {
  // A forked child holds the parent's counts but gets none of its records.
  if (owner_pid.load(std::memory_order_relaxed) != getpid()) return;
  const uint64_t unwritten = unwritten_records.load(std::memory_order_relaxed);
  if (unwritten != 0)
    DFTRACER_LOG_LOSS("HIP: %lu trace records had no payload or no name",
                      static_cast<unsigned long>(unwritten));
  const uint64_t dropped = sdk_dropped_records.load(std::memory_order_relaxed);
  const uint64_t wrong = wrong_kind_records.load(std::memory_order_relaxed);
  const uint64_t bad = bad_time_records.load(std::memory_order_relaxed);
  if (dropped != 0)
    DFTRACER_LOG_LOSS("HIP: rocprofiler dropped %lu trace records",
                      static_cast<unsigned long>(dropped));
  if (wrong != 0)
    DFTRACER_LOG_LOSS("HIP: %lu trace records held another kind, not written",
                      static_cast<unsigned long>(wrong));
  if (bad != 0)
    DFTRACER_LOG_LOSS("HIP: %lu trace records had bad times, not written",
                      static_cast<unsigned long>(bad));
  const uint64_t driver = driver_dropped_events.load(std::memory_order_relaxed);
  if (driver != 0)
    DFTRACER_LOG_LOSS("HIP: the GPU driver dropped %lu KFD events",
                      static_cast<unsigned long>(driver));
  // Each written dispatch fills one id up to the highest written id. An
  // unwritten record, already counted above, can fill at most one more, so
  // the rest of the gaps were never sent. A loss after that id is not seen.
  const uint64_t written = dispatch_records.load(std::memory_order_relaxed);
  const uint64_t max_id = max_dispatch_id.load(std::memory_order_relaxed);
  if (max_id > written) {
    const uint64_t gaps = max_id - written;
    const uint64_t unread =
        unreadable_dispatches.load(std::memory_order_relaxed);
    if (unread == 0)
      DFTRACER_LOG_LOSS(
          "HIP: rocprofiler did not send %lu of kernel dispatch ids 1 to %lu "
          "before finalize",
          static_cast<unsigned long>(gaps), static_cast<unsigned long>(max_id));
    else
      DFTRACER_LOG_LOSS(
          "HIP: %lu of kernel dispatch ids 1 to %lu came with no usable record "
          "(at most %lu are in the counts above, rocprofiler did not send the "
          "rest before finalize)",
          static_cast<unsigned long>(gaps), static_cast<unsigned long>(max_id),
          static_cast<unsigned long>(std::min(gaps, unread)));
  }
}

// Register all buffer tracing services and start the context.
int HIPFunction::tool_init(rocprofiler_client_finalize_t fini_func,
                           void* tool_data) {
  dftracer::TracerScope scope;
  DFTRACER_LOG_DEBUG("HIP Intercept class initialized");
  // dftracer registers twice when rocprofiler is not up yet as it loads:
  // rocprofiler_force_configure in initialize() and the exported
  // rocprofiler_configure symbol both succeed, and rocprofiler-sdk 0.4
  // (ROCm 6.2) then runs tool_init once per registration. A second run would
  // replace client_ctx with a context whose buffer cannot be created
  // (rocprofiler_create_buffer: "buffer (handle=N) already allocated"),
  // so the first registration's context is the one that traces.
  static std::atomic<bool> initialized{false};
  if (initialized.exchange(true)) {
    DFTRACER_LOG_DEBUG("HIP Intercept already initialized; second client idle");
    return 0;
  }
  auto function = dftracer::Singleton<dftracer::HIPFunction>::get_instance();
  function->owner_pid.store(getpid(), std::memory_order_relaxed);
  // Before the context exists, as initialize() may start it from now on.
  rocprofiler_timestamp_t now = 0;
  rocprofiler_get_timestamp(&now);
  function->trace_start.store(now, std::memory_order_release);
  function->client_ctx = {0};
  function->client_name_info = rocprofiler::sdk::get_buffer_tracing_names();

  rocprofiler_status_t status =
      rocprofiler_create_context(&function->client_ctx);
  if (status != ROCPROFILER_STATUS_SUCCESS) {
    DFTRACER_LOG_ERROR("HIP Intercept context creation failed: status, %d\n",
                       status);
    return -1;
  }

  auto code_object_ops = std::vector<rocprofiler_tracing_operation_t>{
      ROCPROFILER_CODE_OBJECT_DEVICE_KERNEL_SYMBOL_REGISTER};

  rocprofiler_configure_callback_tracing_service(
      function->client_ctx, ROCPROFILER_CALLBACK_TRACING_CODE_OBJECT,
      code_object_ops.data(), code_object_ops.size(), tool_code_object_callback,
      nullptr);

  // Counter mode reads counters for each launch and traces nothing else:
  // dispatch counting runs one kernel at a time, so the kernel and API times
  // of this run are not the app's own times.
  auto config =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  if (!config->gpu_counters.empty()) {
    // On failure, clear the context so initialize() does not start it.
    if (!function->setup_dispatch_counting(config->gpu_counters)) {
      function->client_ctx = {};
      return -1;
    }
    // Each event is one launch; merging them would lose the launch.
    dftracer::set_event_type_not_aggregatable(TraceEventType::TRACE_TYPE_HIP);
    status = rocprofiler_start_context(function->client_ctx);
    if (status != ROCPROFILER_STATUS_SUCCESS) {
      DFTRACER_LOG_ERROR(
          "HIP Intercept context start failed in tool_init(): status %d (%s)\n",
          status, rocprofiler_get_status_name(status));
      function->client_ctx = {};
      return -1;
    }
    function->counter_mode = true;
    return 0;
  }

  constexpr auto buffer_size_bytes = 4096;
  constexpr auto buffer_watermark_bytes =
      buffer_size_bytes - (buffer_size_bytes / 8);

  status = rocprofiler_create_buffer(
      function->client_ctx, buffer_size_bytes, buffer_watermark_bytes,
      ROCPROFILER_BUFFER_POLICY_LOSSLESS,
      dftracer::HIPFunction::tool_tracing_callback, tool_data,
      &function->client_buffer);
  if (status != ROCPROFILER_STATUS_SUCCESS) {
    DFTRACER_LOG_ERROR("HIP Intercept buffer creation failed: status %d (%s)\n",
                       status, rocprofiler_get_status_name(status));
    return -1;
  }

  rocprofiler_configure_buffer_tracing_service(
      function->client_ctx, ROCPROFILER_BUFFER_TRACING_HIP_RUNTIME_API, nullptr,
      0, function->client_buffer);

  rocprofiler_configure_buffer_tracing_service(
      function->client_ctx, ROCPROFILER_BUFFER_TRACING_KERNEL_DISPATCH, nullptr,
      0, function->client_buffer);

  rocprofiler_configure_buffer_tracing_service(
      function->client_ctx, ROCPROFILER_BUFFER_TRACING_MEMORY_COPY, nullptr, 0,
      function->client_buffer);

  rocprofiler_configure_buffer_tracing_service(
      function->client_ctx, ROCPROFILER_BUFFER_TRACING_SCRATCH_MEMORY, nullptr,
      0, function->client_buffer);

  // Page migration service registration differs by SDK version.
#if DFTRACER_ROCPROFILER_API_VERSION < DFTRACER_GET_VERSION(1, 0, 0)
  // SDK 0.4.0–0.6.x: single PAGE_MIGRATION kind covers all sub-events.
  rocprofiler_configure_buffer_tracing_service(
      function->client_ctx, ROCPROFILER_BUFFER_TRACING_PAGE_MIGRATION, nullptr,
      0, function->client_buffer);
#else
  // SDK 1.0.0+ (ROCm 7.0+): each KFD event kind is registered separately.
  for (auto kfd_kind : {ROCPROFILER_BUFFER_TRACING_KFD_EVENT_PAGE_MIGRATE,
                        ROCPROFILER_BUFFER_TRACING_KFD_EVENT_PAGE_FAULT,
                        ROCPROFILER_BUFFER_TRACING_KFD_EVENT_QUEUE,
                        ROCPROFILER_BUFFER_TRACING_KFD_EVENT_UNMAP_FROM_GPU,
                        ROCPROFILER_BUFFER_TRACING_KFD_EVENT_DROPPED_EVENTS}) {
    rocprofiler_configure_buffer_tracing_service(
        function->client_ctx, kfd_kind, nullptr, 0, function->client_buffer);
  }
#endif

  // RCCL tracing was added in SDK 0.5.0 (ROCm 6.3).
#if DFTRACER_ROCPROFILER_API_VERSION >= DFTRACER_GET_VERSION(0, 5, 0)
  rocprofiler_configure_buffer_tracing_service(
      function->client_ctx, ROCPROFILER_BUFFER_TRACING_RCCL_API, nullptr, 0,
      function->client_buffer);
#endif

  auto client_thread = rocprofiler_callback_thread_t{};
  rocprofiler_create_callback_thread(&client_thread);
  rocprofiler_assign_callback_thread(function->client_buffer, client_thread);

  int valid_ctx = 0;
  rocprofiler_context_is_valid(function->client_ctx, &valid_ctx);
  if (valid_ctx == 0) {
    DFTRACER_LOG_DEBUG("HIP Intercept initialization failed");
    return -1;
  }

  status = rocprofiler_start_context(function->client_ctx);
  if (status != ROCPROFILER_STATUS_SUCCESS) {
    DFTRACER_LOG_ERROR(
        "HIP Intercept context start failed in tool_init(): status %d (%s)\n",
        status, rocprofiler_get_status_name(status));
    return -1;
  }
  DFTRACER_LOG_DEBUG("HIP Intercept context started from tool_init");
  return 0;
}

void HIPFunction::tool_fini(void* tool_data) {
  // A crash signal here must not finalize, as this call holds sdk_mutex.
  dftracer::TracerScope scope;
  DFTRACER_LOG_DEBUG("HIP Intercept class finalized");
  // rocprofiler's own shutdown does not flush client buffers, and once it has
  // run finalize() cannot, so the records still buffered would be lost.
  // tool_fini flushes also after finalize, as a dispatch still running then
  // can finish later, and the callback reports such records.
  auto function = dftracer::Singleton<dftracer::HIPFunction>::get_instance();
  // A forked child can inherit sdk_mutex locked, so it stops before the lock.
  if (function == nullptr ||
      function->owner_pid.load(std::memory_order_relaxed) != getpid())
    return;
  std::lock_guard<std::timed_mutex> sdk_lock(function->sdk_mutex);
  if (function->client_buffer.handle != 0) function->flush_client_buffer();
  function->sdk_closed = true;
}

}  // namespace dftracer

#endif
