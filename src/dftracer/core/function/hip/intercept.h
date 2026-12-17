// Created by druva on 6/9/25

#ifndef DFTRACER_HIP_INTERCEPT_H
#define DFTRACER_HIP_INTERCEPT_H

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>

#ifdef DFTRACER_DEBUG
#include <dftracer/core/dftracer_config_dbg.hpp>
#else
#include <dftracer/core/dftracer_config.hpp>
#endif
#ifdef DFTRACER_HIP_TRACING_ENABLE

#include <dftracer/core/common/logging.h>
#include <dftracer/core/common/tracer_scope.h>
#include <dftracer/core/function/generic_function.h>
#include <dftracer/core/utils/posix_bypass.h>
#include <rocprofiler-sdk/buffer.h>
#include <rocprofiler-sdk/buffer_tracing.h>
#include <rocprofiler-sdk/registration.h>
#include <rocprofiler-sdk/rocprofiler.h>

#include <rocprofiler-sdk/cxx/name_info.hpp>
#include <vector>

// Dispatch counting: the API was renamed twice.
//   SDK 0.4 (ROCm 6.2):       dispatch_profile.h,
//   *_dispatch_profile_counting_*,
//                             no kernel timestamps in the callback data.
//   SDK 0.5-0.6 (ROCm 6.3-6.4): dispatch_counting_service.h, profile config.
//   SDK 1.x (ROCm 7):         counter config, rocprofiler_counter_record_t.
#include <rocprofiler-sdk/agent.h>
#include <rocprofiler-sdk/counters.h>
#if ROCPROFILER_VERSION_MAJOR >= 1
#include <rocprofiler-sdk/counter_config.h>
#include <rocprofiler-sdk/dispatch_counting_service.h>
using dft_counting_data_t = rocprofiler_dispatch_counting_service_data_t;
using dft_counter_config_t = rocprofiler_counter_config_id_t;
using dft_counter_record_t = rocprofiler_counter_record_t;
#define DFT_COUNTING_HAS_TIMESTAMPS 1
#elif ROCPROFILER_VERSION_MINOR >= 5
#include <rocprofiler-sdk/dispatch_counting_service.h>
#include <rocprofiler-sdk/profile_config.h>
using dft_counting_data_t = rocprofiler_dispatch_counting_service_data_t;
using dft_counter_config_t = rocprofiler_profile_config_id_t;
using dft_counter_record_t = rocprofiler_record_counter_t;
#define DFT_COUNTING_HAS_TIMESTAMPS 1
#else
#include <rocprofiler-sdk/dispatch_profile.h>
#include <rocprofiler-sdk/profile_config.h>
using dft_counting_data_t = rocprofiler_profile_counting_dispatch_data_t;
using dft_counter_config_t = rocprofiler_profile_config_id_t;
using dft_counter_record_t = rocprofiler_record_counter_t;
#define DFT_COUNTING_HAS_TIMESTAMPS 0
#endif

namespace conf {

extern "C" rocprofiler_tool_configure_result_t* roc_conf(
    uint32_t version, const char* runtime_version, uint32_t priority,
    rocprofiler_client_id_t* id);
}

namespace dftracer {

using kernel_symbol_data_t =
    rocprofiler_callback_tracing_code_object_kernel_symbol_register_data_t;

// Used to trace AMD GPU APIS - HIP, HSA, RCCL, and the memory APIS - counters
// not implemented
class HIPFunction : public dftracer::GenericFunction {
 private:
  rocprofiler::sdk::buffer_name_info client_name_info;
  // Zero-initialised on purpose. rocprofiler defers tool_init() (which is what
  // actually creates these) until the HSA runtime is loaded, so both ids are
  // read before they are assigned whenever the application has not touched the
  // GPU yet. Leaving them indeterminate meant initialize() handed a garbage
  // handle to rocprofiler_start_context().
  rocprofiler_buffer_id_t client_buffer = {0};
  rocprofiler_context_id_t client_ctx = {0};
  // Makes finalize() run its teardown once; see finalize().
  std::atomic<bool> finalize_started{false};
  // Closes tool_tracing_callback once finalize() has flushed the last records.
  // ATOMIC: read from rocprofiler's own PTL thread-pool threads (which run the
  // buffer-flush tracing callback), written by the thread running finalize().
  // A plain bool here is a data race and, worse, lets a late callback sail past
  // the guard into a destroyed logger.
  std::atomic<bool> finalized{false};
  // Kernel names by id, kept until exit: rocprofiler flushes dispatch records
  // after it unregisters their kernels, and an id is never reused in a process.
  // A copy, as the registered name points into the code object, which may be
  // unloaded by then. Written from the code-object callback, read from the
  // buffer callback.
  std::mutex client_kernels_mutex;
  std::unordered_map<rocprofiler_kernel_id_t, std::string> client_kernels;

  // rocprofiler time at which tool_init began. Read from rocprofiler's
  // buffer-flush threads.
  std::atomic<rocprofiler_timestamp_t> trace_start{0};
  // Counter mode (DFTRACER_GPU_COUNTERS set). Filled in tool_init before the
  // context starts and only read after, so the SDK callback threads need no
  // lock for them.
  bool counter_mode = false;
  std::unordered_map<uint64_t, dft_counter_config_t> counter_configs;
  std::unordered_map<uint64_t, std::string> counter_names;
  // Agent handle to the GPU's KFD node id, which stays the same from run to
  // run; the handle does not.
  std::unordered_map<uint64_t, uint32_t> agent_nodes;
  // Launches given a counter config, launches on a skipped GPU, records
  // that arrived and records the buffer took, so finalize can wait for the
  // records on the way and tell how many launches have no event.
  std::atomic<uint64_t> counting_dispatches{0};
  std::atomic<uint64_t> uncounted_dispatches{0};
  std::atomic<uint64_t> arrived_dispatches{0};
  std::atomic<uint64_t> counted_dispatches{0};
  // Record callbacks that run now; finalize waits for them before the
  // logger goes away.
  std::atomic<uint32_t> records_in_flight{0};
  // Loss counts that finalize reports.
  std::atomic<uint64_t> sdk_dropped_records{0};
  std::atomic<uint64_t> wrong_kind_records{0};
  std::atomic<uint64_t> bad_time_records{0};
  // rocprofiler numbers dispatches 1, 2, 3 ... but its buffer tracing does not
  // hand over every dispatch record (ROCm 6.4.2, Laghos: 0 to 10 of 1.5M per
  // run), so the highest id against the records seen gives the lost ones.
  std::atomic<uint64_t> dispatch_records{0};
  std::atomic<uint64_t> max_dispatch_id{0};
  // Dispatch records that arrived but were not written (no payload, another
  // kind's bytes or bad times), so "never sent" leaves them out.
  std::atomic<uint64_t> unreadable_dispatches{0};
  std::atomic<uint64_t> unwritten_records{0};
  // The process that started tracing. Only it reports the counts.
  std::atomic<pid_t> owner_pid{0};
  // finalize and tool_fini take turns on the SDK. rocprofiler frees its
  // threads after tool_fini, so finalize leaves the SDK alone after it.
  std::timed_mutex sdk_mutex;
  bool sdk_closed = false;
  // Events the KFD driver reports it dropped (DROPPED_EVENT records).
  std::atomic<uint64_t> driver_dropped_events{0};

  bool setup_dispatch_counting(const std::vector<std::string>& names);
  void finish_dispatch_counting();
  void wait_for_record_callbacks();
  void flush_client_buffer();
  void report_missing_dispatches();
  void report_skipped_records();

  // Set once, by the first record: the SDK may run callbacks on more than
  // one thread at a time.
  std::once_flag time_diff_once;
  TimeResolution time_diff;
  TimeResolution transform_timestamp(rocprofiler_timestamp_t timestamp);
  TimeResolution transform_time(rocprofiler_timestamp_t end_time,
                                rocprofiler_timestamp_t start_time);

 public:
  HIPFunction() : dftracer::GenericFunction() {
    DFTRACER_LOG_DEBUG("Creating HIPFunction instance",
                       "");  // Initialize parent
    time_diff = 0;
  }

  static void tool_code_object_callback(
      rocprofiler_callback_tracing_record_t record,
      rocprofiler_user_data_t* user_data, void* callback_data);
  static void tool_tracing_callback(rocprofiler_context_id_t context,
                                    rocprofiler_buffer_id_t buffer_id,
                                    rocprofiler_record_header_t** headers,
                                    size_t num_headers, void* user_data,
                                    uint64_t drop_count);

  static void dispatch_counting_callback(dft_counting_data_t dispatch_data,
                                         dft_counter_config_t* config,
                                         rocprofiler_user_data_t* user_data,
                                         void* callback_data);
  static void counter_record_callback(dft_counting_data_t dispatch_data,
                                      dft_counter_record_t* records,
                                      size_t record_count,
                                      rocprofiler_user_data_t user_data,
                                      void* callback_data);

  static void thread_precreate(rocprofiler_runtime_library_t lib,
                               void* tool_data);

  static void thread_postcreate(rocprofiler_runtime_library_t lib,
                                void* tool_data);

  static int tool_init(rocprofiler_client_finalize_t fini_func,
                       void* tool_data);
  static void tool_fini(void* tool_data);

  // Whether this node has an AMD GPU driver to trace. rocprofiler-sdk opens
  // /dev/kfd while it sets up the KFD (page migration) services and aborts
  // the whole process when it cannot, so a HIP-enabled DFTracer has to leave
  // rocprofiler alone on a node without one -- a CPU-only node, or a
  // container started without the device. Checked through POSIXBypass: brahma
  // intercepts access(), and this check is DFTracer's own, not the
  // application's I/O.
  static bool device_present() {
    return dftracer::POSIXBypass::get_instance().access("/dev/kfd",
                                                        R_OK | W_OK) == 0;
  }

  void initialize() override {
    // rocprofiler-sdk starts up inside force_configure (getcwd, sysconf,
    // pipe2); that is DFTracer's I/O, not the application's.
    dftracer::TracerScope scope;
    DFTRACER_LOG_DEBUG("Initializing HIPFunction instance");
    if (!device_present()) {
      if (dftracer::POSIXBypass::get_instance().access("/dev/kfd", F_OK) == 0) {
        // The GPU is here but this process cannot open it: HIP tracing was
        // asked for and would produce nothing, so say why where it is seen
        // (the log macros are compiled out of the release library).
        dftracer_logging_real_fprintf()(
            stderr,
            "[DFTRACER] HIP tracing off: no read and write access to "
            "/dev/kfd (on most systems, membership of its group, e.g. "
            "video or render)\n");
      } else {
        // A node without an AMD GPU: nothing to trace, nothing to report.
        DFTRACER_LOG_INFO("HIP tracing off: no /dev/kfd on this node");
      }
      return;
    }

    // Late-registration fallback. The PRIMARY path is the global
    // `rocprofiler_configure` symbol exported from intercept.cpp, which
    // rocprofiler finds and calls itself at the right moment. This
    // force_configure only matters for the case where rocprofiler had not yet
    // scanned for clients.
    //
    // CONFIGURATION_LOCKED here is normal, not a failure: on Cray PE + ROCm the
    // load-time constructors of librocprofiler-register / libamdhip64 / the
    // MPICH GTL bring rocprofiler up before main() runs, so configuration is
    // always already locked by the time any application code executes. It is
    // only a real problem if we ALSO never got registered via
    // rocprofiler_configure, which shows up as tool_init never running.
    rocprofiler_status_t cfg_status =
        rocprofiler_force_configure(&conf::roc_conf);
    if (cfg_status != ROCPROFILER_STATUS_SUCCESS &&
        cfg_status != ROCPROFILER_STATUS_ERROR_CONFIGURATION_LOCKED) {
      DFTRACER_LOG_ERROR(
          "HIP Intercept rocprofiler_force_configure failed: status %d (%s)\n",
          cfg_status, rocprofiler_get_status_name(cfg_status));
    } else if (cfg_status == ROCPROFILER_STATUS_ERROR_CONFIGURATION_LOCKED) {
      DFTRACER_LOG_DEBUG(
          "HIP Intercept: rocprofiler configuration already locked (expected); "
          "relying on the exported rocprofiler_configure registration");
    }

    // Do NOT unconditionally start the context here. rocprofiler calls
    // tool_init() -- which creates the context AND starts it -- lazily, when
    // the HSA runtime comes up. When the application has not touched the GPU
    // yet (e.g. DFTRACER_CPP_INIT at the top of main, before MFEM configures
    // its device) tool_init has not run at this point, client_ctx is still 0,
    // and starting it fails with ROCPROFILER_STATUS_ERROR_CONTEXT_NOT_FOUND
    // (2). That is the expected, healthy ordering, so treating it as an error
    // produced a scary log line on every correct run while the real tracing
    // was set up later by tool_init.
    if (client_ctx.handle == 0) {
      DFTRACER_LOG_DEBUG(
          "HIP Intercept: context not created yet; rocprofiler will start it "
          "from tool_init once the HSA runtime initialises");
      return;
    }

    // If tool_init already ran it also already started the context; starting a
    // second time is redundant.
    int is_active = 0;
    if (rocprofiler_context_is_active(client_ctx, &is_active) ==
            ROCPROFILER_STATUS_SUCCESS &&
        is_active != 0) {
      DFTRACER_LOG_DEBUG("HIP Intercept context already active");
      return;
    }

    rocprofiler_status_t status = rocprofiler_start_context(client_ctx);
    if (status != ROCPROFILER_STATUS_SUCCESS) {
      DFTRACER_LOG_ERROR(
          "HIP Intercept context start failed in initialize(): status %d "
          "(%s)\n",
          status, rocprofiler_get_status_name(status));
    }
  }

  void finalize() override {
    DFTRACER_LOG_DEBUG("Finalizing HIPFunction instance");

    // Only ever tear down once. Now that dftracer registers through the
    // exported rocprofiler_configure symbol, rocprofiler owns the tool lifetime
    // and calls tool_fini() during its own atexit shutdown -- while the
    // application ALSO reaches here via DFTRACER_*_FINI. Running the teardown
    // twice double-frees rocprofiler-side state and segfaults at exit, which
    // truncates the gzip trace stream mid-write (measured: 11 of 16 ranks left
    // unreadable "Compressed file ended before the end-of-stream marker").
    if (finalize_started.exchange(true)) {
      DFTRACER_LOG_DEBUG("HIP Intercept already finalized; skipping");
      return;
    }
    // A forked child has the parent's rocprofiler state but not its threads,
    // so a flush there can wait for ever.
    const pid_t owner = owner_pid.load(std::memory_order_relaxed);
    if (owner != 0 && owner != getpid()) {
      finalized.store(true, std::memory_order_seq_cst);
      return;
    }

    // Once rocprofiler finalizes, its context/buffer objects go away and
    // touching them is a use-after-free. tool_fini then flushes, and the
    // callback reports the records that come after this finalize. The lock
    // wait is capped, as a signal can stop tool_fini while it holds the lock.
    std::unique_lock<std::timed_mutex> sdk_lock(sdk_mutex,
                                                std::chrono::seconds(5));
    int roc_finalized = 0;
    if (!sdk_lock.owns_lock() || sdk_closed ||
        (rocprofiler_is_finalized(&roc_finalized) ==
             ROCPROFILER_STATUS_SUCCESS &&
         roc_finalized != 0)) {
      const bool flushed = sdk_lock.owns_lock() && sdk_closed;
      if (sdk_lock.owns_lock()) sdk_lock.unlock();
      // A signal can end the process before tool_fini flushes.
      if (!flushed && client_buffer.handle != 0)
        DFTRACER_LOG_LOSS(
            "HIP: rocprofiler is shutting down, so the records still in its "
            "buffer are written only if its own finalize runs");
      finalized.store(true, std::memory_order_seq_cst);
      // A record callback can still run while rocprofiler finalizes.
      wait_for_record_callbacks();
      if (counter_mode) report_missing_dispatches();
      report_skipped_records();
      return;
    }

    // As in initialize(): a zero id means tool_init never ran (no GPU touched).
    // Flush before closing the callback, or it drops the run's last kernels and
    // API calls that are still in the buffer. The logger is still alive here.
    if (counter_mode) {
      finish_dispatch_counting();
      report_skipped_records();
      return;
    }
    // Stop first, as a record made after the flush would reach a closed
    // callback.
    if (client_ctx.handle != 0) {
      rocprofiler_stop_context(client_ctx);
    }
    if (client_buffer.handle != 0) flush_client_buffer();
    sdk_lock.unlock();
    finalized.store(true, std::memory_order_seq_cst);
    wait_for_record_callbacks();
    report_skipped_records();
  }
};

}  // namespace dftracer

#endif
#endif
