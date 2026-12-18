//
// Created by haridev on 10/27/23.
//

#include "configuration_manager.h"

#include <dftracer/core/common/constants.h>
#include <dftracer/core/common/datastructure.h>
#include <dftracer/core/common/module_hooks.h>
#include <dftracer/core/common/singleton.h>
#include <dftracer/core/serialization/line_format.h>
#include <dftracer/core/utils/posix_bypass.h>
#include <fcntl.h>
#include <libgen.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <unistd.h>
#include <yaml-cpp/yaml.h>

#include <dftracer/core/dftracer_config.hpp>
#include <filesystem>
#include <sstream>

#include "utils.h"

#define DFT_YAML_ENABLE "enable"
// TRACER
#define DFT_YAML_TRACER "tracer"
#define DFT_YAML_PROFILER "profiler"
#define DFT_YAML_TRACER_INIT "init"
#define DFT_YAML_TRACER_LOG_FILE "log_file"
#define DFT_YAML_TRACER_DATA_DIRS "data_dirs"
#define DFT_YAML_TRACER_LOG_LEVEL "log_level"
#define DFT_YAML_TRACER_TIME_METRIC "time_metric"
#define DFT_YAML_TRACER_COMPRESSION "compression"
#define DFT_YAML_TRACER_INTERVAL "interval"
#define DFT_YAML_TRACER_LIBUV_THREADS "libuv_threads"
// GOTCHA
#define DFT_YAML_GOTCHA "gotcha"
#define DFT_YAML_GOTCHA_PRIORITY "priority"
// Features
#define DFT_YAML_FEATURES "features"
#define DFT_YAML_FEATURES_METADATA "metadata"
#define DFT_YAML_FEATURES_CORE_AFFINITY "core_affinity"
#define DFT_YAML_FEATURES_FS_METADATA "fs_metadata"
#define DFT_YAML_FEATURES_MIN_DURATION "min_duration_ns"
#define DFT_YAML_FEATURES_IO "io"
#define DFT_YAML_FEATURES_IO_ENABLE "enable"
#define DFT_YAML_FEATURES_IO_POSIX "posix"
#define DFT_YAML_FEATURES_IO_STDIO "stdio"
#define DFT_YAML_FEATURES_TID "tid"
#define DFT_YAML_FEATURES_PAPI "papi"
#define DFT_YAML_FEATURES_PAPI_ENABLE "enable"
#define DFT_YAML_FEATURES_PAPI_EVENTS "events"
#define DFT_YAML_FEATURES_PAPI_INTERVAL "interval"
#define DFT_YAML_FEATURES_PAPI_MULTIPLEX "multiplex"
#define DFT_YAML_FEATURES_VARIORUM "variorum"
#define DFT_YAML_FEATURES_VARIORUM_ENABLE "enable"
#define DFT_YAML_FEATURES_GPU_TEMPERATURE "gpu_temperature"
#define DFT_YAML_FEATURES_GPU_TEMPERATURE_ENABLE "enable"
#define DFT_YAML_FEATURES_AGGREGATION "aggregation"
#define DFT_YAML_FEATURES_AGGREGATION_ENABLE "enable"
#define DFT_YAML_FEATURES_AGGREGATION_TYPE "type"
#define DFT_YAML_FEATURES_AGGREGATION_FILE "file"
#define DFT_YAML_FEATURES_AGGREGATION_INCLUSION_FILTERS "inclusion"
#define DFT_YAML_FEATURES_AGGREGATION_EXCLUSION_FILTERS "exclusion"

// INTERNAL
#define DFT_YAML_INTERNAL "internal"
#define DFT_YAML_INTERNAL_SIGNALS "bind_signals"
#define DFT_YAML_INTERNAL_THROW_ERROR "throw_error"
#define DFT_YAML_INTERNAL_WRITE_BUFFER_SIZE "write_buffer_size"

template <>
std::shared_ptr<dftracer::ConfigurationManager>
    dftracer::Singleton<dftracer::ConfigurationManager>::instance = nullptr;
template <>
bool dftracer::Singleton<
    dftracer::ConfigurationManager>::stop_creating_instances = false;

namespace {

bool env_flag(const char* value) {
  if (value == nullptr) return false;
  return strcmp(value, "1") == 0 || strcasecmp(value, "true") == 0 ||
         strcasecmp(value, "on") == 0 || strcasecmp(value, "yes") == 0;
}

void trim_in_place(std::string& value) {
  auto first = value.find_first_not_of(" \t\n\r");
  if (first == std::string::npos) {
    value.clear();
    return;
  }
  auto last = value.find_last_not_of(" \t\n\r");
  value = value.substr(first, last - first + 1);
}

std::vector<std::string> parse_list_value(const std::string& value) {
  std::vector<std::string> items;
  std::string current;
  for (char ch : value) {
    if (ch == ',' || ch == ';') {
      if (!current.empty()) {
        trim_in_place(current);
        if (!current.empty()) items.push_back(current);
        current.clear();
      }
      continue;
    }
    current.push_back(ch);
  }
  if (!current.empty()) {
    trim_in_place(current);
    if (!current.empty()) items.push_back(current);
  }
  return items;
}

void load_list_value(const YAML::Node& node, std::vector<std::string>& target) {
  if (!node) return;
  target.clear();
  if (node.IsSequence()) {
    for (const auto& item : node) {
      auto value = item.as<std::string>();
      if (!value.empty()) target.push_back(value);
    }
  } else if (node.IsScalar()) {
    target = parse_list_value(node.as<std::string>());
  }
}

}  // namespace

dftracer::ConfigurationManager::ConfigurationManager()
    : enable(false),
      init_type(PROFILER_INIT_FUNCTION),
      log_file(DFTRACER_DEFAULT_LOG_FILE),
      data_dirs("all"),
      metadata(true),
      core_affinity(false),
      fs_metadata(true),
      gotcha_priority(1),
      logger_level(cpplogger::CPP_LOGGER_ERROR),
      time_metric(TimeMetricType::TIME_METRIC_US),
      tsc_clock(TscClockMode::TSC_CLOCK_AUTO),
      io(true),
      posix(true),
      stdio(true),
      trace_all_files(false),
      max_fd(DFT_DEFAULT_MAX_FD),
      tids(true),
      bind_signals(false),
      throw_error(false),
      write_buffer_size(16 * 1024 * 1024),
      trace_interval_ms(10),
      trace_interval_explicit(false),
      min_duration_ns(0),
      libuv_thread_count(1),
      papi_tracing(false),
      papi_multiplex(false),
      papi_sample_interval_ms(0),
      // Empty means "discover what this machine can count" rather than
      // insisting on a fixed list that many CPUs will not support.
      papi_events(),
      gpu_counters(),
      // On unless turned off, unlike papi_tracing: this is a service-side
      // collector like cpu/memory/omnistat, not something a traced process
      // pays for, and a build without variorum ignores it anyway.
      variorum_power(true),
      gpu_temperature(true),
      aggregation_enable(true),
      aggregation_type(AggregationType::AGGREGATION_TYPE_SELECTIVE),
      pc_mode(false),
      service_shm(),
      pc_block_size(DFTRACER_PC_RING_BLOCK_SIZE),
      pc_blocks(DFTRACER_PC_RING_BLOCKS),
      pc_full_wait_us(DFT_SHM_DEFAULT_FULL_WAIT_US),
      pc_consumer_threads(DFT_SHM_DEFAULT_CONSUMER_THREADS),
      pc_consumer_min_threads(DFT_SHM_DEFAULT_CONSUMER_MIN_THREADS),
      pc_consumer_tick_ms(DFT_SHM_DEFAULT_CONSUMER_TICK_MS),
      pc_flush_ms(DFT_SHM_DEFAULT_FLUSH_MS),
      pc_compression_level(DFT_SHM_DEFAULT_COMPRESSION_LEVEL),
      pc_rollover_mb(DFT_SHM_DEFAULT_ROLLOVER_MB),
      pc_service_cpus("auto"),
      aggregation_inclusion_rules(),
      aggregation_exclusion_rules() {
  const char* env_conf = getenv(DFTRACER_CONFIGURATION);
  YAML::Node config;
  if (env_conf != nullptr) {
    config = YAML::LoadFile(env_conf);
    if (config[DFT_YAML_TRACER]) {
      if (config[DFT_YAML_TRACER][DFT_YAML_TRACER_LOG_LEVEL]) {
        convert(config[DFT_YAML_TRACER][DFT_YAML_TRACER_LOG_LEVEL]
                    .as<std::string>(),
                this->logger_level);
      }
    }
  }
  const char* env_log_level = getenv(DFTRACER_LOG_LEVEL);
  if (env_log_level != nullptr) {
    convert(env_log_level, this->logger_level);
  }
  DFTRACER_LOGGER_LEVEL(logger_level);
  DFTRACER_LOG_DEBUG("Enabling logging level %d", logger_level);
  if (env_conf != nullptr) {
    this->enable = config[DFT_YAML_ENABLE].as<bool>();
    DFTRACER_LOG_DEBUG("YAML ConfigurationManager.enable %d", this->enable);
    if (config[DFT_YAML_TRACER]) {
      if (config[DFT_YAML_TRACER][DFT_YAML_TRACER_LOG_LEVEL]) {
        convert(config[DFT_YAML_TRACER][DFT_YAML_TRACER_LOG_LEVEL]
                    .as<std::string>(),
                this->logger_level);
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.logger_level %d",
                         this->logger_level);
      if (config[DFT_YAML_TRACER][DFT_YAML_TRACER_TIME_METRIC]) {
        convert(config[DFT_YAML_TRACER][DFT_YAML_TRACER_TIME_METRIC]
                    .as<std::string>(),
                this->time_metric);
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.time_metric %s",
                         to_string(this->time_metric).c_str());
      if (config[DFT_YAML_TRACER][DFT_YAML_TRACER_INIT]) {
        convert(config[DFT_YAML_TRACER][DFT_YAML_TRACER_INIT].as<std::string>(),
                this->init_type);
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.init_type %d",
                         this->init_type);
      if (config[DFT_YAML_TRACER][DFT_YAML_TRACER_LOG_FILE]) {
        this->log_file =
            config[DFT_YAML_TRACER][DFT_YAML_TRACER_LOG_FILE].as<std::string>();
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.log_file %s",
                         this->log_file.c_str());
      if (config[DFT_YAML_TRACER][DFT_YAML_TRACER_DATA_DIRS]) {
        auto data_dirs_str = config[DFT_YAML_TRACER][DFT_YAML_TRACER_DATA_DIRS]
                                 .as<std::string>();
        if (data_dirs_str == DFTRACER_ALL_FILES) {
          this->trace_all_files = true;
        } else {
          this->data_dirs = data_dirs_str;
        }
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.data_dirs_str %s",
                         this->data_dirs.c_str());
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.trace_all_files %d",
                         this->trace_all_files);

      // Traces are always compressed; the key is accepted and ignored.
      if (config[DFT_YAML_TRACER][DFT_YAML_TRACER_COMPRESSION] &&
          !config[DFT_YAML_TRACER][DFT_YAML_TRACER_COMPRESSION].as<bool>()) {
        DFTRACER_LOG_WARN(
            "YAML tracer.compression: False is ignored: traces are always "
            "compressed",
            "");
      }
      if (config[DFT_YAML_TRACER][DFT_YAML_TRACER_LIBUV_THREADS]) {
        this->libuv_thread_count =
            config[DFT_YAML_TRACER][DFT_YAML_TRACER_LIBUV_THREADS].as<size_t>();
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.libuv_thread_count %zu",
                         this->libuv_thread_count);
    }
    if (config[DFT_YAML_PROFILER] &&
        config[DFT_YAML_PROFILER][DFT_YAML_TRACER_LIBUV_THREADS]) {
      this->libuv_thread_count =
          config[DFT_YAML_PROFILER][DFT_YAML_TRACER_LIBUV_THREADS].as<size_t>();
      DFTRACER_LOG_DEBUG(
          "YAML ConfigurationManager.libuv_thread_count (profiler) %zu",
          this->libuv_thread_count);
    }
    if (config[DFT_YAML_GOTCHA]) {
      if (config[DFT_YAML_GOTCHA][DFT_YAML_GOTCHA_PRIORITY]) {
        this->gotcha_priority =
            config[DFT_YAML_GOTCHA][DFT_YAML_GOTCHA_PRIORITY].as<int>();
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.gotcha_priority %d",
                         this->gotcha_priority);
    }
    if (config[DFT_YAML_FEATURES]) {
      // Metadata is always included; the key is accepted and ignored.
      if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_METADATA] &&
          !config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_METADATA].as<bool>()) {
        DFTRACER_LOG_WARN(
            "YAML features.metadata: False is ignored: metadata is always "
            "included",
            "");
      }
      if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_CORE_AFFINITY]) {
        this->core_affinity =
            config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_CORE_AFFINITY]
                .as<bool>();
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.core_affinity %d",
                         this->core_affinity);
      if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_FS_METADATA]) {
        this->fs_metadata =
            config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_FS_METADATA].as<bool>();
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.fs_metadata %d",
                         this->fs_metadata);
      if (config[DFT_YAML_FEATURES][DFT_YAML_TRACER_INTERVAL]) {
        this->trace_interval_ms =
            config[DFT_YAML_FEATURES][DFT_YAML_TRACER_INTERVAL].as<size_t>();
        this->trace_interval_explicit = true;
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.trace_interval_ms %d",
                         this->trace_interval_ms);
      if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_MIN_DURATION]) {
        this->min_duration_ns =
            config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_MIN_DURATION]
                .as<uint64_t>();
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.min_duration_ns %llu",
                         (unsigned long long)this->min_duration_ns);
      if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_IO] &&
          config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_IO_ENABLE]) {
        this->io = config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_IO]
                         [DFT_YAML_FEATURES_IO_ENABLE]
                             .as<bool>();
        DFTRACER_LOG_DEBUG("YAML ConfigurationManager.io %d", this->io);
        if (this->io) {
          if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_IO]
                    [DFT_YAML_FEATURES_IO_POSIX]) {
            this->posix = config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_IO]
                                [DFT_YAML_FEATURES_IO_POSIX]
                                    .as<bool>();
          }
          DFTRACER_LOG_DEBUG("YAML ConfigurationManager.posix %d", this->posix);
          if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_IO]
                    [DFT_YAML_FEATURES_IO_STDIO]) {
            this->stdio = config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_IO]
                                [DFT_YAML_FEATURES_IO_STDIO]
                                    .as<bool>();
          }
          DFTRACER_LOG_DEBUG("YAML ConfigurationManager.stdio %d", this->stdio);
        }
      }
      if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_TID]) {
        this->tids =
            config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_TID].as<bool>();
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.tids %d", this->tids);
      if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_PAPI]) {
        auto papi_config = config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_PAPI];
        if (papi_config[DFT_YAML_FEATURES_PAPI_ENABLE]) {
          this->papi_tracing =
              papi_config[DFT_YAML_FEATURES_PAPI_ENABLE].as<bool>();
        }
        if (papi_config[DFT_YAML_FEATURES_PAPI_MULTIPLEX]) {
          this->papi_multiplex =
              papi_config[DFT_YAML_FEATURES_PAPI_MULTIPLEX].as<bool>();
        }
        if (papi_config[DFT_YAML_FEATURES_PAPI_INTERVAL]) {
          this->papi_sample_interval_ms =
              papi_config[DFT_YAML_FEATURES_PAPI_INTERVAL].as<size_t>();
        }
        if (papi_config[DFT_YAML_FEATURES_PAPI_EVENTS]) {
          load_list_value(papi_config[DFT_YAML_FEATURES_PAPI_EVENTS],
                          this->papi_events);
        }
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.papi_tracing %d",
                         this->papi_tracing);
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.papi_multiplex %d",
                         this->papi_multiplex);
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.papi_sample_interval_ms %d",
                         this->papi_sample_interval_ms);
      if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_VARIORUM]) {
        auto variorum_config =
            config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_VARIORUM];
        if (variorum_config[DFT_YAML_FEATURES_VARIORUM_ENABLE]) {
          this->variorum_power =
              variorum_config[DFT_YAML_FEATURES_VARIORUM_ENABLE].as<bool>();
        }
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.variorum_power %d",
                         this->variorum_power);
      if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_GPU_TEMPERATURE]) {
        auto thermal_config =
            config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_GPU_TEMPERATURE];
        if (thermal_config[DFT_YAML_FEATURES_GPU_TEMPERATURE_ENABLE]) {
          this->gpu_temperature =
              thermal_config[DFT_YAML_FEATURES_GPU_TEMPERATURE_ENABLE]
                  .as<bool>();
        }
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.gpu_temperature %d",
                         this->gpu_temperature);
      if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_AGGREGATION]) {
        if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_AGGREGATION]
                  [DFT_YAML_FEATURES_AGGREGATION_ENABLE]) {
          this->aggregation_enable =
              config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_AGGREGATION]
                    [DFT_YAML_FEATURES_AGGREGATION_ENABLE]
                        .as<bool>();
          if (this->aggregation_enable) {
            this->aggregation_type = AggregationType::AGGREGATION_TYPE_FULL;
            if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_AGGREGATION]
                      [DFT_YAML_FEATURES_AGGREGATION_TYPE]) {
              convert(config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_AGGREGATION]
                            [DFT_YAML_FEATURES_AGGREGATION_TYPE]
                                .as<std::string>(),
                      this->aggregation_type);
            }
            if (this->aggregation_type ==
                AggregationType::AGGREGATION_TYPE_SELECTIVE) {
              if (config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_AGGREGATION]
                        [DFT_YAML_FEATURES_AGGREGATION_FILE]) {
                this->aggregation_file =
                    config[DFT_YAML_FEATURES][DFT_YAML_FEATURES_AGGREGATION]
                          [DFT_YAML_FEATURES_AGGREGATION_FILE]
                              .as<std::string>();
              }
            }
          }
        }
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.aggregation_enable %d",
                         this->aggregation_enable);
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.aggregation_type %d",
                         this->aggregation_type);
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.aggregation_file %s",
                         this->aggregation_file.c_str());
    }
    if (config[DFT_YAML_INTERNAL]) {
      if (config[DFT_YAML_INTERNAL][DFT_YAML_INTERNAL_SIGNALS]) {
        this->bind_signals =
            config[DFT_YAML_INTERNAL][DFT_YAML_INTERNAL_SIGNALS].as<bool>();
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.bind_signals %d",
                         this->bind_signals);
      if (config[DFT_YAML_INTERNAL][DFT_YAML_INTERNAL_THROW_ERROR]) {
        this->throw_error =
            config[DFT_YAML_INTERNAL][DFT_YAML_INTERNAL_THROW_ERROR].as<bool>();
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.throw_error %d",
                         this->throw_error);
      if (config[DFT_YAML_INTERNAL][DFT_YAML_INTERNAL_WRITE_BUFFER_SIZE]) {
        this->write_buffer_size =
            config[DFT_YAML_INTERNAL][DFT_YAML_INTERNAL_WRITE_BUFFER_SIZE]
                .as<size_t>();
      }
      DFTRACER_LOG_DEBUG("YAML ConfigurationManager.write_buffer_size %d",
                         this->write_buffer_size);
    }
  }
  // ENV variables override any YAML configuration, so this must run after
  // the YAML block above has had a chance to set time_metric.
  const char* env_time_metric = getenv(DFTRACER_TIME_METRIC);
  if (env_time_metric != nullptr) {
    convert(env_time_metric, this->time_metric);
  }
  DFTRACER_LOG_DEBUG("ConfigurationManager.time_metric %s",
                     to_string(this->time_metric).c_str());
  const char* env_tsc_clock = getenv(DFTRACER_TSC_CLOCK);
  if (env_tsc_clock != nullptr) {
    convert(env_tsc_clock, this->tsc_clock);
  }
  DFTRACER_LOG_DEBUG("ConfigurationManager.tsc_clock %s",
                     to_string(this->tsc_clock).c_str());
  const char* env_enable = getenv(DFTRACER_ENABLE);
  if (env_flag(env_enable)) {
    this->enable = true;
  }
  DFTRACER_LOG_DEBUG("ENV ConfigurationManager.enable %d", this->enable);
  if (this->enable) {
    const char* env_trace_interval = getenv(DFTRACER_TRACE_INTERVAL_MS);
    if (env_trace_interval != nullptr) {
      this->trace_interval_ms = atoi(env_trace_interval);
      this->trace_interval_explicit = true;
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.trace_interval_ms %d",
                       this->trace_interval_ms);
    const char* env_min_duration = getenv(DFTRACER_MIN_DURATION_NS);
    if (env_min_duration != nullptr) {
      this->min_duration_ns = strtoull(env_min_duration, nullptr, 10);
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.min_duration_ns %llu",
                       (unsigned long long)this->min_duration_ns);
    const char* env_libuv_threads = getenv(DFTRACER_LIBUV_THREADS);
    if (env_libuv_threads != nullptr) {
      this->libuv_thread_count = atoi(env_libuv_threads);
    }
    if (this->libuv_thread_count == 0) {
      this->libuv_thread_count = 1;
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.libuv_thread_count %zu",
                       this->libuv_thread_count);
    const char* env_pc_mode = getenv(DFTRACER_ENABLE_PC_MODE);
    if (env_pc_mode != nullptr) this->pc_mode = env_flag(env_pc_mode);
    // The rest only means something in producer/consumer mode.
    if (this->pc_mode) {
      const char* env_service_shm = getenv(DFTRACER_SERVICE_SHM);
      if (env_service_shm != nullptr && env_service_shm[0] != '\0')
        this->service_shm = env_service_shm;
      else
        this->service_shm = "/dftracer-" + std::to_string(getuid());
      const char* env_pc_block_size = getenv(DFTRACER_PC_BLOCK_SIZE);
      if (env_pc_block_size != nullptr)
        this->pc_block_size = strtoul(env_pc_block_size, nullptr, 10);
      const char* env_pc_blocks = getenv(DFTRACER_PC_BLOCKS);
      if (env_pc_blocks != nullptr)
        this->pc_blocks = strtoul(env_pc_blocks, nullptr, 10);
      const char* env_pc_full_wait = getenv(DFTRACER_PC_FULL_WAIT_US);
      if (env_pc_full_wait != nullptr)
        this->pc_full_wait_us = strtoull(env_pc_full_wait, nullptr, 10);
      const char* env_pc_consumers = getenv(DFTRACER_PC_CONSUMER_THREADS);
      if (env_pc_consumers != nullptr)
        this->pc_consumer_threads = strtoul(env_pc_consumers, nullptr, 10);
      if (this->pc_consumer_threads == 0) this->pc_consumer_threads = 1;
      const char* env_pc_min_consumers =
          getenv(DFTRACER_PC_CONSUMER_MIN_THREADS);
      if (env_pc_min_consumers != nullptr)
        this->pc_consumer_min_threads =
            strtoul(env_pc_min_consumers, nullptr, 10);
      if (this->pc_consumer_min_threads == 0) this->pc_consumer_min_threads = 1;
      if (this->pc_consumer_min_threads > this->pc_consumer_threads)
        this->pc_consumer_min_threads = this->pc_consumer_threads;
      const char* env_pc_tick = getenv(DFTRACER_PC_CONSUMER_TICK_MS);
      if (env_pc_tick != nullptr)
        this->pc_consumer_tick_ms = strtoul(env_pc_tick, nullptr, 10);
      if (this->pc_consumer_tick_ms == 0) this->pc_consumer_tick_ms = 1;
      const char* env_pc_flush = getenv(DFTRACER_PC_FLUSH_MS);
      if (env_pc_flush != nullptr)
        this->pc_flush_ms = strtoul(env_pc_flush, nullptr, 10);
      if (this->pc_flush_ms == 0) this->pc_flush_ms = 1;
      const char* env_pc_level = getenv(DFTRACER_PC_COMPRESSION_LEVEL);
      if (env_pc_level != nullptr)
        this->pc_compression_level = atoi(env_pc_level);
      if (this->pc_compression_level < 0 || this->pc_compression_level > 9)
        this->pc_compression_level = DFT_SHM_DEFAULT_COMPRESSION_LEVEL;
      const char* env_pc_rollover = getenv(DFTRACER_PC_ROLLOVER_MB);
      if (env_pc_rollover != nullptr)
        this->pc_rollover_mb = strtod(env_pc_rollover, nullptr);
      if (!(this->pc_rollover_mb >= 0)) this->pc_rollover_mb = 0;
      const char* env_pc_cpus = getenv(DFTRACER_PC_SERVICE_CPUS);
      if (env_pc_cpus != nullptr) this->pc_service_cpus = env_pc_cpus;
      DFTRACER_LOG_DEBUG(
          "ENV ConfigurationManager.pc_mode service_shm %s blocks %u x %u "
          "consumers %u..%u",
          this->service_shm.c_str(), this->pc_blocks, this->pc_block_size,
          this->pc_consumer_min_threads, this->pc_consumer_threads);
    }
    const char* env_init_type = getenv(DFTRACER_INIT);
    if (env_init_type != nullptr) {
      convert(env_init_type, this->init_type);
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.init_type %d",
                       this->init_type);
    const char* env_bind_signals = getenv(DFTRACER_BIND_SIGNALS);
    if (env_flag(env_bind_signals)) {
      bind_signals = true;
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.bind_signals %d",
                       this->bind_signals);
    // Metadata is always included; the variable is accepted and ignored.
    const char* env_meta = getenv(DFTRACER_INC_METADATA);
    if (env_meta != nullptr && !env_flag(env_meta)) {
      DFTRACER_LOG_WARN(
          "DFTRACER_INC_METADATA=%s is ignored: metadata is always included",
          env_meta);
    }

    const char* env_core = getenv(DFTRACER_SET_CORE_AFFINITY);
    if (env_flag(env_core)) {
      core_affinity = true;
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.core_affinity %d",
                       this->core_affinity);

    const char* env_fs_metadata = getenv(DFTRACER_ENABLE_FS_METADATA);
    if (env_fs_metadata != nullptr) {
      fs_metadata = env_flag(env_fs_metadata);
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.fs_metadata %d",
                       this->fs_metadata);

    const char* env_gotcha_priority = getenv(DFTRACER_GOTCHA_PRIORITY);
    if (env_gotcha_priority != nullptr) {
      this->gotcha_priority = atoi(env_gotcha_priority);  // GCOV_EXCL_LINE
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.gotcha_priority %d",
                       this->gotcha_priority);
    const char* env_log_file = getenv(DFTRACER_LOG_FILE);
    if (env_log_file != nullptr) {
      this->log_file = env_log_file;
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.log_file %s",
                       this->log_file.c_str());
    const char* env_data_dirs = getenv(DFTRACER_DATA_DIR);
    if (env_data_dirs != nullptr) {
      if (strcmp(env_data_dirs, DFTRACER_ALL_FILES) == 0) {
        this->trace_all_files = true;
      } else {
        this->data_dirs = env_data_dirs;
      }
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.data_dirs %s",
                       this->data_dirs.c_str());
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.trace_all_files %d",
                       this->trace_all_files);
    const char* disable_io = getenv(DFTRACER_DISABLE_IO);
    if (env_flag(disable_io)) {
      this->io = false;
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.io %d", this->io);
    if (this->io) {
      const char* disable_posix = getenv(DFTRACER_DISABLE_POSIX);
      if (env_flag(disable_posix)) {
        this->posix = false;
      }
      DFTRACER_LOG_DEBUG("ENV ConfigurationManager.posix %d", this->posix);
      const char* disable_stdio = getenv(DFTRACER_DISABLE_STDIO);
      if (env_flag(disable_stdio)) {
        this->stdio = false;
      }
      DFTRACER_LOG_DEBUG("ENV ConfigurationManager.stdio %d", this->stdio);
    }
    const char* env_tid = getenv(DFTRACER_DISABLE_TIDS);
    if (env_tid != nullptr) this->tids = !env_flag(env_tid);
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.tids %d", this->tids);
    const char* env_enable_papi = getenv(DFTRACER_ENABLE_PAPI_TRACING);
    if (env_flag(env_enable_papi)) {
      this->papi_tracing = true;
    }
    const char* env_papi_multiplex = getenv(DFTRACER_PAPI_MULTIPLEX);
    if (env_flag(env_papi_multiplex)) {
      this->papi_multiplex = true;
    }
    const char* env_papi_interval = getenv(DFTRACER_PAPI_SAMPLE_INTERVAL_MS);
    if (env_papi_interval != nullptr) {
      this->papi_sample_interval_ms = atoi(env_papi_interval);
    }
    const char* env_papi_events = getenv(DFTRACER_PAPI_EVENTS);
    if (env_papi_events != nullptr) {
      this->papi_events = parse_list_value(env_papi_events);
    }
    const char* env_gpu_counters = getenv(DFTRACER_GPU_COUNTERS);
    if (env_gpu_counters != nullptr) {
      this->gpu_counters = parse_list_value(env_gpu_counters);
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.papi_tracing %d",
                       this->papi_tracing);
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.papi_multiplex %d",
                       this->papi_multiplex);
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.papi_sample_interval_ms %d",
                       this->papi_sample_interval_ms);
    const char* env_disable_variorum = getenv(DFTRACER_DISABLE_VARIORUM_POWER);
    if (env_flag(env_disable_variorum)) {
      this->variorum_power = false;
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.variorum_power %d",
                       this->variorum_power);
    if (env_flag(getenv(DFTRACER_DISABLE_GPU_TEMPERATURE))) {
      this->gpu_temperature = false;
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.gpu_temperature %d",
                       this->gpu_temperature);
    const char* env_enable_aggregation = getenv(DFTRACER_ENABLE_AGGREGATION);
    if (env_enable_aggregation != nullptr) {
      this->aggregation_enable = env_flag(env_enable_aggregation);
      if (this->aggregation_enable) {
        this->aggregation_type = AggregationType::AGGREGATION_TYPE_FULL;
        const char* env_aggregation_type = getenv(DFTRACER_AGGREGATION_TYPE);
        if (env_aggregation_type != nullptr) {
          convert(env_aggregation_type, this->aggregation_type);
        }
        if (this->aggregation_type ==
            AggregationType::AGGREGATION_TYPE_SELECTIVE) {
          const char* env_aggregation_file = getenv(DFTRACER_AGGREGATION_FILE);
          if (env_aggregation_file != nullptr) {
            this->aggregation_file = env_aggregation_file;
          }
        }
      }
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.enable_aggregation %s",
                       this->aggregation_enable ? "true" : "false");
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.aggregation_type %d",
                       to_string(this->aggregation_type).c_str());
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.aggregation_file %s",
                       this->aggregation_file.c_str());
    const char* env_throw_error = getenv(DFTRACER_ERROR);
    if (env_flag(env_throw_error)) {
      this->throw_error = true;  // GCOVR_EXCL_LINE
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.throw_error %d",
                       this->throw_error);
    // Traces are always compressed; the variable is accepted and ignored.
    const char* env_compression = getenv(DFTRACER_TRACE_COMPRESSION);
    if (env_compression != nullptr && !env_flag(env_compression)) {
      DFTRACER_LOG_WARN(
          "DFTRACER_TRACE_COMPRESSION=%s is ignored: traces are always "
          "compressed",
          env_compression);
    }
    const char* env_write_buf_size = getenv(DFTRACER_WRITE_BUFFER_SIZE);
    if (env_write_buf_size != nullptr) {
      this->write_buffer_size = atoi(env_write_buf_size);
    }
    DFTRACER_LOG_DEBUG("ENV ConfigurationManager.write_buffer_size %d",
                       this->write_buffer_size);
  }
  derive_configurations();
  DFTRACER_LOG_DEBUG("ENV ConfigurationManager finished");
}

void dftracer::ConfigurationManager::set_log_file(const char* path) {
  if (path == nullptr || path[0] == '\0') return;
  this->log_file = log_file_stem(path);
}

std::string dftracer::ConfigurationManager::log_file_stem(const char* path) {
  std::string file = path;
  // Strip the extension from the basename only. Handles compound .pfw[.gz]
  // and skips a parent-dir '.' or a dotfile, which would empty the base.
  size_t sep_pos = file.find_last_of("/\\");
  size_t base_start = (sep_pos == std::string::npos) ? 0 : sep_pos + 1;
  std::string basename = file.substr(base_start);
  size_t strip = std::string::npos;
  if (basename.size() > 7 &&
      basename.compare(basename.size() - 7, 7, ".pfw.gz") == 0) {
    strip = basename.size() - 7;
  } else if (basename.size() > 4 &&
             basename.compare(basename.size() - 4, 4, ".pfw") == 0) {
    strip = basename.size() - 4;
  } else {
    size_t dot = basename.find_last_of(".");
    if (dot != std::string::npos && dot != 0) strip = dot;
  }
  if (strip != std::string::npos) file = file.substr(0, base_start + strip);
  return file;
}

void dftracer::ConfigurationManager::set_data_dirs(const char* dirs) {
  if (dirs == nullptr || dirs[0] == '\0') return;
  if (strcmp(dirs, DFTRACER_ALL_FILES) == 0) {
    this->trace_all_files = true;
  } else {
    this->data_dirs = dirs;
    this->trace_all_files = false;
  }
}

void dftracer::ConfigurationManager::resolve_defaults() {
  if (this->log_file.empty()) this->log_file = DFTRACER_DEFAULT_LOG_FILE;
  if (this->data_dirs.empty() || this->data_dirs == DFTRACER_ALL_FILES) {
    this->trace_all_files = true;
  }
}

dftracer::ExecInfo dftracer::ConfigurationManager::parse_cmdline(
    const char* data, ssize_t size) {
  char exec_name[128] = "DEFAULT";
  char exec_cmd[DFT_PATH_MAX] = "DEFAULT";
  if (size > 0) {
    if (size > DFT_PATH_MAX) size = DFT_PATH_MAX;
    memcpy(exec_cmd, data, size);
    ssize_t index = 0;
    size_t last_index = 0;
    bool has_extracted = false;
    while (index < size && index < DFT_PATH_MAX - 2) {
      if (exec_cmd[index] == '\0') {
        if (!has_extracted) {
          strncpy(exec_name, basename(exec_cmd + last_index),
                  sizeof(exec_name) - 1);
          exec_name[sizeof(exec_name) - 1] = '\0';
          if (exec_name[0] != '-' && strstr(exec_name, "python") == NULL &&
              strstr(exec_name, "env") == NULL &&
              strstr(exec_name, "multiprocessing") == NULL) {
            has_extracted = true;
          }
        }
        if (index < size - 1) exec_cmd[index] = SEPARATOR;
        last_index = index + 1;
      }
      index++;
    }
    if (!has_extracted) {
      if (strstr(exec_name, "multiprocessing") != NULL) {
        strcpy(exec_name, "DEFAULT-spawn");
      } else {
        strcpy(exec_name, "DEFAULT");
      }
    }
    exec_cmd[DFT_PATH_MAX - 1] = '\0';
  }
  return ExecInfo{exec_name, exec_cmd};
}

const dftracer::ExecInfo& dftracer::ConfigurationManager::exec_info() {
  if (exec_info_ready_) return exec_info_;
  char cmd[128];
  dftracer_logging_real_sprintf()(cmd, "/proc/%d/cmdline", df_getpid());
  auto& posix_bypass = dftracer::POSIXBypass::get_instance();
  int fd = posix_bypass.open(cmd, O_RDONLY);
  char data[DFT_PATH_MAX];
  ssize_t read_bytes = 0;
  if (fd != -1) {
    read_bytes = posix_bypass.read(fd, data, DFT_PATH_MAX);
    posix_bypass.close(fd);
  }
  exec_info_ = parse_cmdline(data, read_bytes);
  DFTRACER_LOG_INFO("Extracted process_name %s", exec_info_.name.c_str());
  DFTRACER_LOG_DEBUG("Exec command line %s", exec_info_.cmd.c_str());
  exec_info_ready_ = true;
  return exec_info_;
}

std::string dftracer::ConfigurationManager::make_log_file(
    const char* hash, const std::string& suffix) const {
  return this->log_file + "-" + hash + "-" + suffix + ".pfw.gz";
}

void dftracer::ConfigurationManager::derive_configurations() {
  struct rlimit nofile;
  if (getrlimit(RLIMIT_NOFILE, &nofile) == 0) {
    if (nofile.rlim_cur == RLIM_INFINITY ||
        nofile.rlim_cur > DFT_MAX_TRACKED_FD) {
      DFTRACER_LOG_WARN(
          "Open-file soft limit is above %zu, so descriptors from %zu up are "
          "not traced",
          DFT_MAX_TRACKED_FD, DFT_MAX_TRACKED_FD);
      this->max_fd = DFT_MAX_TRACKED_FD;
    } else {
      this->max_fd = nofile.rlim_cur;
    }
  }
  DFTRACER_LOG_DEBUG("Derived ConfigurationManager.max_fd %zu", this->max_fd);
  if (this->papi_sample_interval_ms == 0) {
    this->papi_sample_interval_ms = this->trace_interval_ms;
  }
  DFTRACER_LOG_DEBUG("Derived ConfigurationManager.papi_sample_interval_ms %d",
                     this->papi_sample_interval_ms);
  // Derive configurations based on the current settings
  if (this->aggregation_type == AggregationType::AGGREGATION_TYPE_SELECTIVE &&
      this->aggregation_file.empty()) {
    this->aggregation_inclusion_rules.push_back(
        DFTRACER_DEFAULT_AGGREGATION_RULE);
  } else if (this->aggregation_type ==
             AggregationType::AGGREGATION_TYPE_SELECTIVE) {
    if (!this->aggregation_file.empty() &&
        std::filesystem::exists(this->aggregation_file)) {
      // Load aggregation rules from the specified file
      YAML::Node agg_config = YAML::LoadFile(this->aggregation_file);
      if (agg_config[DFT_YAML_FEATURES_AGGREGATION_INCLUSION_FILTERS]) {
        const auto& inclusion =
            agg_config[DFT_YAML_FEATURES_AGGREGATION_INCLUSION_FILTERS];
        if (inclusion.IsSequence()) {
          for (const auto& item : inclusion) {
            this->aggregation_inclusion_rules.push_back(item.as<std::string>());
          }
        }
      }
      if (agg_config[DFT_YAML_FEATURES_AGGREGATION_EXCLUSION_FILTERS]) {
        const auto& exclusion =
            agg_config[DFT_YAML_FEATURES_AGGREGATION_EXCLUSION_FILTERS];
        if (exclusion.IsSequence()) {
          for (const auto& item : exclusion) {
            this->aggregation_exclusion_rules.push_back(item.as<std::string>());
          }
        }
      }
      DFTRACER_LOG_DEBUG("Aggregation inclusion rules");
      for (const auto& rule : this->aggregation_inclusion_rules) {
        (void)rule;
        DFTRACER_LOG_DEBUG(" - %s", rule.c_str());
      }
      DFTRACER_LOG_DEBUG("Aggregation exclusion rules");
      for (const auto& rule : this->aggregation_exclusion_rules) {
        (void)rule;
        DFTRACER_LOG_DEBUG(" - %s", rule.c_str());
      }
    } else {
      DFTRACER_LOG_WARN("Aggregation configuration file %s not found",
                        this->aggregation_file.c_str());
    }
  }
  DFTRACER_LOG_DEBUG("ConfigurationManager::derive_configurations finished",
                     "");
}

void dftracer::ConfigurationManager::populate_metadata(
    dftracer::Metadata* meta, bool bind, const std::string& log_file) const {
  std::ostringstream cfg;
  cfg << "{"
      << "\"enable\":" << (int)this->enable << ","
      << "\"metadata\":" << (int)this->metadata << ","
      << "\"core_affinity\":" << (int)this->core_affinity << ","
      << "\"fs_metadata\":" << (int)this->fs_metadata << ","
      << "\"time_metric\":\"" << to_string(this->time_metric) << "\","
      << "\"io\":" << (int)this->io << ","
      << "\"posix\":" << (int)this->posix << ","
      << "\"stdio\":" << (int)this->stdio << ","
      << "\"trace_all_files\":" << (int)this->trace_all_files << ","
      << "\"tids\":" << (int)this->tids << ","
      << "\"bind_signals\":" << (int)this->bind_signals << ","
      << "\"write_buffer_size\":" << this->write_buffer_size << ","
      << "\"trace_interval_ms\":" << this->trace_interval_ms << ","
      << "\"min_duration_ns\":" << this->min_duration_ns << ","
      << "\"libuv_thread_count\":" << this->libuv_thread_count << ","
      << "\"variorum_power\":" << (int)this->variorum_power << ","
      << "\"gpu_temperature\":" << (int)this->gpu_temperature << ","
      << "\"aggregation_enable\":" << (int)this->aggregation_enable << ","
      << "\"pc_mode\":" << (int)this->pc_mode << ","
      << "\"aggregation_type\":\"" << to_string(this->aggregation_type)
      << "\","
      // Whether GOTCHA interception was actually bound this run (i.e.
      // initialize_main vs initialize_no_bind), and the fully-resolved trace
      // log file path (configured prefix + hostname/exec hash + suffix +
      // extension) — both runtime facts from DFTracerCore, not settable via
      // env/YAML, but important for reconstructing how a trace was produced.
      << "\"bind\":" << (int)bind << ","
      << "\"log_file\":" << line_format::quoted(log_file) << "}";
  meta->insert_or_assign("cfg", dftracer::RawJson(cfg.str()));

  // Layer availability: what this build supports, regardless of whether it
  // was exercised this run (see DFTLogger's used-layer bitmask for that). The
  // optional modules come from the composition the library was linked with.
  std::ostringstream build;
  build << "{"
        << "\"mpi\":" << (int)dftracer_module_composed("mpi")
        << ",\"hdf5\":" << (int)dftracer_module_composed("hdf5")
        << ",\"hip\":" << (int)dftracer_module_composed("hip")
        << ",\"cuda\":" << (int)dftracer_module_composed("cuda")
        << ",\"finstrument\":"
#ifdef DFTRACER_FTRACING_ENABLE
        << 1
#else
        << 0
#endif
        << ",\"variorum\":" << (int)dftracer_module_composed("variorum") << "}";
  meta->insert_or_assign("build", dftracer::RawJson(build.str()));
}