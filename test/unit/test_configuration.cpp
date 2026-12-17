#include <dftracer/core/common/datastructure.h>
#include <dftracer/core/common/enumeration.h>
#include <dftracer/core/utils/configuration_manager.h>
#include <dftracer/core/utils/posix_bypass.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#include "check.h"

using namespace dftracer;

namespace {

void clear_papi_environment() {
  unsetenv("DFTRACER_ENABLE");
  unsetenv("DFTRACER_CONFIGURATION");
  unsetenv("DFTRACER_TRACE_INTERVAL_MS");
  unsetenv("DFTRACER_ENABLE_PAPI_TRACING");
  unsetenv("DFTRACER_PAPI_MULTIPLEX");
  unsetenv("DFTRACER_PAPI_SAMPLE_INTERVAL_MS");
  unsetenv("DFTRACER_PAPI_EVENTS");
}

}  // namespace

void test_default_configuration() {
  std::cout << "Testing default configuration..." << std::endl;

  // Clear all DFTRACER environment variables to test defaults
  unsetenv("DFTRACER_ENABLE");
  unsetenv("DFTRACER_ENABLE_AGGREGATION");
  unsetenv("DFTRACER_LOG_LEVEL");
  unsetenv("DFTRACER_AGGREGATION_TYPE");
  unsetenv("DFTRACER_TRACE_COMPRESSION");
  unsetenv("DFTRACER_INC_METADATA");

  // Create a fresh configuration instance
  auto config = std::make_shared<ConfigurationManager>();

  // Check defaults
  DFT_CHECK(config->enable ==
            false);  // Defaults to false, only true if DFTRACER_ENABLE=1
  DFT_CHECK(config->aggregation_enable == true);
  DFT_CHECK(config->aggregation_type ==
            AggregationType::AGGREGATION_TYPE_SELECTIVE);
  DFT_CHECK(config->aggregation_inclusion_rules.size() == 1);
  DFT_CHECK(config->aggregation_inclusion_rules[0] == "dur < 100");
  DFT_CHECK(config->metadata == true);
  DFT_CHECK(config->trace_interval_ms == 10);
  DFT_CHECK(config->log_file == "./trace");
  DFT_CHECK(config->data_dirs == "all");
  DFT_CHECK(config->libuv_thread_count == 1);

  std::cout << "✓ Default configuration tests passed" << std::endl;
}

void test_environment_variables() {
  std::cout << "Testing environment variable configuration..." << std::endl;

  // Test DFTRACER_ENABLE
  setenv("DFTRACER_ENABLE", "0", 1);
  auto config1 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config1->enable == false);
  unsetenv("DFTRACER_ENABLE");

  // Test DFTRACER_ENABLE_AGGREGATION (requires DFTRACER_ENABLE=1)
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_ENABLE_AGGREGATION", "1", 1);
  auto config2 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config2->enable == true);
  DFT_CHECK(config2->aggregation_enable == true);
  DFT_CHECK(config2->aggregation_type ==
            AggregationType::AGGREGATION_TYPE_FULL);
  unsetenv("DFTRACER_ENABLE_AGGREGATION");
  unsetenv("DFTRACER_ENABLE");

  // Test DFTRACER_AGGREGATION_TYPE (requires DFTRACER_ENABLE=1 and
  // DFTRACER_ENABLE_AGGREGATION=1)
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_ENABLE_AGGREGATION", "1", 1);
  setenv("DFTRACER_AGGREGATION_TYPE", "SELECTIVE", 1);
  auto config3 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config3->aggregation_enable == true);
  DFT_CHECK(config3->aggregation_type ==
            AggregationType::AGGREGATION_TYPE_SELECTIVE);
  unsetenv("DFTRACER_ENABLE_AGGREGATION");
  unsetenv("DFTRACER_AGGREGATION_TYPE");
  unsetenv("DFTRACER_ENABLE");

  // Boolean switches accept 1, true, on and yes (any case)
  for (const char* truthy : {"1", "true", "TRUE", "on", "Yes"}) {
    setenv("DFTRACER_ENABLE", "1", 1);
    setenv("DFTRACER_ENABLE_AGGREGATION", truthy, 1);
    auto cfg = std::make_shared<ConfigurationManager>();
    DFT_CHECK(cfg->aggregation_enable == true);
  }
  for (const char* falsy : {"0", "false", "off", "no", ""}) {
    setenv("DFTRACER_ENABLE", "1", 1);
    setenv("DFTRACER_ENABLE_AGGREGATION", falsy, 1);
    auto cfg = std::make_shared<ConfigurationManager>();
    DFT_CHECK(cfg->aggregation_enable == false);
  }
  unsetenv("DFTRACER_ENABLE_AGGREGATION");
  unsetenv("DFTRACER_ENABLE");

  // DFTRACER_DISABLE_TIDS=1 turns thread ids off; 0 leaves them on.
  for (const char* value : {"1", "true", "0", ""}) {
    setenv("DFTRACER_ENABLE", "1", 1);
    setenv("DFTRACER_DISABLE_TIDS", value, 1);
    auto cfg = std::make_shared<ConfigurationManager>();
    const bool off = value[0] == '1' || value[0] == 't';
    DFT_CHECK(cfg->tids == !off);
  }
  unsetenv("DFTRACER_DISABLE_TIDS");
  // ... and overrides features.tid in the YAML both ways.
  const std::string tid_yaml = "/tmp/test_tid_override.yaml";
  for (const char* yaml_tid : {"True", "False"}) {
    std::ofstream(tid_yaml)
        << "enable: True\nfeatures:\n  tid: " << yaml_tid << "\n";
    setenv("DFTRACER_CONFIGURATION", tid_yaml.c_str(), 1);
    DFT_CHECK(std::make_shared<ConfigurationManager>()->tids ==
              (yaml_tid[0] == 'T'));
    setenv("DFTRACER_DISABLE_TIDS", "0", 1);
    DFT_CHECK(std::make_shared<ConfigurationManager>()->tids == true);
    setenv("DFTRACER_DISABLE_TIDS", "1", 1);
    DFT_CHECK(std::make_shared<ConfigurationManager>()->tids == false);
    unsetenv("DFTRACER_DISABLE_TIDS");
  }
  unsetenv("DFTRACER_CONFIGURATION");
  std::filesystem::remove(tid_yaml);
  unsetenv("DFTRACER_ENABLE");

  // Traces are always compressed and always carry metadata: turning either
  // off is ignored (requires DFTRACER_ENABLE=1 to be read at all).
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_TRACE_COMPRESSION", "0", 1);
  setenv("DFTRACER_INC_METADATA", "0", 1);
  auto config4 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config4->make_log_file("h", "app").size() > 7 &&
            config4->make_log_file("h", "app")
                    .substr(config4->make_log_file("h", "app").size() - 7) ==
                ".pfw.gz");
  DFT_CHECK(config4->metadata == true);
  unsetenv("DFTRACER_TRACE_COMPRESSION");
  unsetenv("DFTRACER_INC_METADATA");
  unsetenv("DFTRACER_ENABLE");

  // Test metadata (requires DFTRACER_ENABLE=1)
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_INC_METADATA", "1", 1);
  auto config5 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config5->metadata == true);
  unsetenv("DFTRACER_INC_METADATA");
  unsetenv("DFTRACER_ENABLE");

  // Test trace interval (requires DFTRACER_ENABLE=1)
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_TRACE_INTERVAL_MS", "2000", 1);
  auto config6 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config6->trace_interval_ms == 2000);
  unsetenv("DFTRACER_TRACE_INTERVAL_MS");
  unsetenv("DFTRACER_ENABLE");

  // Test libuv thread count (requires DFTRACER_ENABLE=1)
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_LIBUV_THREADS", "8", 1);
  auto config7 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config7->libuv_thread_count == 8);
  unsetenv("DFTRACER_LIBUV_THREADS");
  unsetenv("DFTRACER_ENABLE");

  std::cout << "✓ Environment variable configuration tests passed" << std::endl;
}

void test_aggregation_rules_from_file() {
  std::cout << "Testing aggregation rules from file..." << std::endl;

  // Create a temporary YAML file with rules
  // Note: Keys are "inclusion" and "exclusion" at the root level
  std::string yaml_path = "/tmp/test_rules.yaml";
  std::ofstream yaml_file(yaml_path);
  yaml_file << "inclusion:\n";
  yaml_file << "  - \"cat == 'posix'\"\n";
  yaml_file << "  - \"name LIKE 'read%'\"\n";
  yaml_file << "exclusion:\n";
  yaml_file << "  - \"name == 'stat'\"\n";
  yaml_file.close();

  // Set environment variables (requires DFTRACER_ENABLE=1)
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_ENABLE_AGGREGATION", "1", 1);
  setenv("DFTRACER_AGGREGATION_TYPE", "SELECTIVE", 1);
  setenv("DFTRACER_AGGREGATION_FILE", yaml_path.c_str(), 1);

  auto config = std::make_shared<ConfigurationManager>();

  // Check that rules were loaded
  DFT_CHECK(config->aggregation_inclusion_rules.size() == 2);
  DFT_CHECK(config->aggregation_exclusion_rules.size() == 1);
  DFT_CHECK(config->aggregation_inclusion_rules[0] == "cat == 'posix'");
  DFT_CHECK(config->aggregation_inclusion_rules[1] == "name LIKE 'read%'");
  DFT_CHECK(config->aggregation_exclusion_rules[0] == "name == 'stat'");

  // Cleanup
  std::filesystem::remove(yaml_path);
  unsetenv("DFTRACER_ENABLE");
  unsetenv("DFTRACER_ENABLE_AGGREGATION");
  unsetenv("DFTRACER_AGGREGATION_TYPE");
  unsetenv("DFTRACER_AGGREGATION_FILE");

  std::cout << "✓ Aggregation rules from file tests passed" << std::endl;
}

void test_log_file_configuration() {
  std::cout << "Testing log file configuration..." << std::endl;

  const char* test_log_file = "/tmp/test_trace.pfw";
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_LOG_FILE", test_log_file, 1);

  auto config = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config->log_file == test_log_file);

  unsetenv("DFTRACER_ENABLE");
  unsetenv("DFTRACER_LOG_FILE");

  std::cout << "✓ Log file configuration tests passed" << std::endl;
}

void test_data_dirs_configuration() {
  std::cout << "Testing data dirs configuration..." << std::endl;

  const char* test_dirs = "/data1:/data2:/data3";
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_DATA_DIR", test_dirs, 1);

  auto config = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config->data_dirs == test_dirs);

  unsetenv("DFTRACER_ENABLE");
  unsetenv("DFTRACER_DATA_DIR");

  std::cout << "✓ Data dirs configuration tests passed" << std::endl;
}

void test_caller_supplied_paths() {
  std::cout << "Testing caller-supplied log file and data dirs..." << std::endl;
  unsetenv("DFTRACER_LOG_FILE");
  unsetenv("DFTRACER_DATA_DIR");
  setenv("DFTRACER_ENABLE", "1", 1);

  auto config = std::make_shared<ConfigurationManager>();
  config->set_log_file(nullptr);
  config->set_data_dirs("");
  config->resolve_defaults();
  DFT_CHECK(config->log_file == "./trace");
  DFT_CHECK(config->trace_all_files == true);
  DFT_CHECK(config->make_log_file("abc", "app") == "./trace-abc-app.pfw.gz");

  config->set_log_file("/tmp/run.pfw.gz");
  config->set_data_dirs("/data:/scratch");
  DFT_CHECK(config->log_file == "/tmp/run");
  DFT_CHECK(config->data_dirs == "/data:/scratch");
  DFT_CHECK(config->trace_all_files == false);

  config->set_data_dirs("all");
  DFT_CHECK(config->trace_all_files == true);

  // Every argument is followed by a NUL, as in /proc/<pid>/cmdline
  auto parse = [](const std::vector<std::string>& argv) {
    std::string raw;
    for (const auto& arg : argv) raw += arg + '\0';
    return ConfigurationManager::parse_cmdline(raw.data(), raw.size());
  };
  auto one = parse({"./prog"});
  DFT_CHECK(one.name == "prog");
  DFT_CHECK(one.cmd == "./prog");
  auto args = parse({"/bin/prog", "--size", "4"});
  DFT_CHECK(args.name == "prog");
  DFT_CHECK(args.cmd == "/bin/prog;--size;4");
  auto py = parse({"python3", "train.py", "--lr", "0.1"});
  DFT_CHECK(py.name == "train.py");
  auto py_opts = parse({"python", "-u", "train.py"});
  DFT_CHECK(py_opts.name == "train.py");
  auto env = parse({"/usr/bin/env", "python3", "run.py"});
  DFT_CHECK(env.name == "run.py");
  auto spawn =
      parse({"python", "-c", "from multiprocessing.spawn import spawn_main"});
  DFT_CHECK(spawn.name == "DEFAULT-spawn");
  auto empty = ConfigurationManager::parse_cmdline("", 0);
  DFT_CHECK(empty.name == "DEFAULT");
  DFT_CHECK(empty.cmd == "DEFAULT");

  dftracer::POSIXBypass::get_instance().initialize();
  const auto& exec = config->exec_info();
  DFT_CHECK(exec.name == "test_configuration");
  DFT_CHECK(exec.cmd.find("test_configuration") != std::string::npos);
  DFT_CHECK(&config->exec_info() == &exec);

  unsetenv("DFTRACER_ENABLE");
  std::cout << "OK caller-supplied path tests passed" << std::endl;
}

void test_io_flags() {
  std::cout << "Testing I/O flags configuration..." << std::endl;

  // Test POSIX disabled (default is true)
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_DISABLE_POSIX", "1", 1);
  auto config1 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config1->posix == false);
  unsetenv("DFTRACER_DISABLE_POSIX");
  unsetenv("DFTRACER_ENABLE");

  // Test STDIO disabled (default is true)
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_DISABLE_STDIO", "1", 1);
  auto config2 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config2->stdio == false);
  unsetenv("DFTRACER_DISABLE_STDIO");
  unsetenv("DFTRACER_ENABLE");

  // Test generic IO disabled (default is true)
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_DISABLE_IO", "1", 1);
  auto config3 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config3->io == false);
  unsetenv("DFTRACER_DISABLE_IO");
  unsetenv("DFTRACER_ENABLE");

  std::cout << "✓ I/O flags configuration tests passed" << std::endl;
}

void test_buffer_size_configuration() {
  std::cout << "Testing buffer size configuration..." << std::endl;

  const size_t test_size = 1024 * 1024;  // 1MB
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_WRITE_BUFFER_SIZE", "1048576", 1);

  auto config = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config->write_buffer_size == test_size);

  unsetenv("DFTRACER_ENABLE");
  unsetenv("DFTRACER_WRITE_BUFFER_SIZE");

  std::cout << "✓ Buffer size configuration tests passed" << std::endl;
}

void test_logger_level() {
  std::cout << "Testing logger level configuration..." << std::endl;

  // Test DEBUG level
  setenv("DFTRACER_LOG_LEVEL", "DEBUG", 1);
  auto config1 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config1->logger_level == cpplogger::LoggerType::CPP_LOGGER_DEBUG);
  unsetenv("DFTRACER_LOG_LEVEL");

  // Test INFO level
  setenv("DFTRACER_LOG_LEVEL", "INFO", 1);
  auto config2 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config2->logger_level == cpplogger::LoggerType::CPP_LOGGER_INFO);
  unsetenv("DFTRACER_LOG_LEVEL");

  // Test ERROR level
  setenv("DFTRACER_LOG_LEVEL", "ERROR", 1);
  auto config3 = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config3->logger_level == cpplogger::LoggerType::CPP_LOGGER_ERROR);
  unsetenv("DFTRACER_LOG_LEVEL");

  std::cout << "✓ Logger level configuration tests passed" << std::endl;
}

void test_time_metric() {
  std::cout << "Testing time metric configuration..." << std::endl;

  // Default (no env, no yaml) is US
  unsetenv("DFTRACER_TIME_METRIC");
  auto config_default = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_default->time_metric == TimeMetricType::TIME_METRIC_US);

  // Test each valid ENV value
  setenv("DFTRACER_TIME_METRIC", "NS", 1);
  auto config_ns = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_ns->time_metric == TimeMetricType::TIME_METRIC_NS);
  unsetenv("DFTRACER_TIME_METRIC");

  setenv("DFTRACER_TIME_METRIC", "MS", 1);
  auto config_ms = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_ms->time_metric == TimeMetricType::TIME_METRIC_MS);
  unsetenv("DFTRACER_TIME_METRIC");

  setenv("DFTRACER_TIME_METRIC", "SEC", 1);
  auto config_sec = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_sec->time_metric == TimeMetricType::TIME_METRIC_SEC);
  unsetenv("DFTRACER_TIME_METRIC");

  setenv("DFTRACER_TIME_METRIC", "US", 1);
  auto config_us = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_us->time_metric == TimeMetricType::TIME_METRIC_US);
  unsetenv("DFTRACER_TIME_METRIC");

  // Invalid ENV value falls back to the default (US)
  setenv("DFTRACER_TIME_METRIC", "BOGUS", 1);
  auto config_invalid = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_invalid->time_metric == TimeMetricType::TIME_METRIC_US);
  unsetenv("DFTRACER_TIME_METRIC");

  // Test YAML tracer.time_metric
  std::string yaml_path = "/tmp/test_time_metric.yaml";
  {
    std::ofstream yaml_file(yaml_path);
    yaml_file << "enable: True\n";
    yaml_file << "tracer:\n";
    yaml_file << "  time_metric: NS\n";
    yaml_file.close();
  }
  setenv("DFTRACER_CONFIGURATION", yaml_path.c_str(), 1);
  auto config_yaml = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_yaml->time_metric == TimeMetricType::TIME_METRIC_NS);
  unsetenv("DFTRACER_CONFIGURATION");
  std::filesystem::remove(yaml_path);

  // ENV var overrides YAML value
  {
    std::ofstream yaml_file(yaml_path);
    yaml_file << "enable: True\n";
    yaml_file << "tracer:\n";
    yaml_file << "  time_metric: NS\n";
    yaml_file.close();
  }
  setenv("DFTRACER_CONFIGURATION", yaml_path.c_str(), 1);
  setenv("DFTRACER_TIME_METRIC", "SEC", 1);
  auto config_override = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_override->time_metric == TimeMetricType::TIME_METRIC_SEC);
  unsetenv("DFTRACER_CONFIGURATION");
  unsetenv("DFTRACER_TIME_METRIC");
  std::filesystem::remove(yaml_path);

  // Invalid YAML value falls back to the default (US)
  {
    std::ofstream yaml_file(yaml_path);
    yaml_file << "enable: True\n";
    yaml_file << "tracer:\n";
    yaml_file << "  time_metric: NOT_A_UNIT\n";
    yaml_file.close();
  }
  setenv("DFTRACER_CONFIGURATION", yaml_path.c_str(), 1);
  auto config_yaml_invalid = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_yaml_invalid->time_metric == TimeMetricType::TIME_METRIC_US);
  unsetenv("DFTRACER_CONFIGURATION");
  std::filesystem::remove(yaml_path);

  std::cout << "✓ Time metric configuration tests passed" << std::endl;
}

void test_papi_environment_configuration() {
  std::cout << "Testing PAPI environment configuration..." << std::endl;

  clear_papi_environment();
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_ENABLE_PAPI_TRACING", "1", 1);
  setenv("DFTRACER_PAPI_MULTIPLEX", "1", 1);
  setenv("DFTRACER_TRACE_INTERVAL_MS", "2500", 1);
  setenv("DFTRACER_PAPI_EVENTS", "PAPI_TOT_CYC,PAPI_TOT_INS", 1);

  auto inherited_interval = std::make_shared<ConfigurationManager>();
  DFT_CHECK(inherited_interval->papi_tracing == true);
  DFT_CHECK(inherited_interval->papi_multiplex == true);
  DFT_CHECK(inherited_interval->papi_sample_interval_ms == 2500);
  DFT_CHECK(inherited_interval->papi_events.size() == 2);
  DFT_CHECK(inherited_interval->papi_events[0] == "PAPI_TOT_CYC");
  DFT_CHECK(inherited_interval->papi_events[1] == "PAPI_TOT_INS");

  setenv("DFTRACER_PAPI_SAMPLE_INTERVAL_MS", "125", 1);
  auto explicit_interval = std::make_shared<ConfigurationManager>();
  DFT_CHECK(explicit_interval->papi_sample_interval_ms == 125);

  clear_papi_environment();

  std::cout << "✓ PAPI environment configuration tests passed" << std::endl;
}

void test_gpu_counters_environment_configuration() {
  std::cout << "Testing GPU counters environment configuration..." << std::endl;

  unsetenv("DFTRACER_GPU_COUNTERS");
  setenv("DFTRACER_ENABLE", "1", 1);
  auto unset = std::make_shared<ConfigurationManager>();
  DFT_CHECK(unset->gpu_counters.empty());

  setenv("DFTRACER_GPU_COUNTERS", " SQ_WAVES, SQ_INSTS_VALU ,TCC_HIT_sum", 1);
  auto listed = std::make_shared<ConfigurationManager>();
  DFT_CHECK(listed->gpu_counters.size() == 3);
  DFT_CHECK(listed->gpu_counters[0] == "SQ_WAVES");
  DFT_CHECK(listed->gpu_counters[1] == "SQ_INSTS_VALU");
  DFT_CHECK(listed->gpu_counters[2] == "TCC_HIT_sum");

  unsetenv("DFTRACER_GPU_COUNTERS");
  unsetenv("DFTRACER_ENABLE");

  std::cout << "✓ GPU counters environment configuration tests passed"
            << std::endl;
}

void test_papi_yaml_configuration() {
  std::cout << "Testing PAPI YAML configuration..." << std::endl;

  clear_papi_environment();

  std::string yaml_path = "/tmp/test_papi_configuration.yaml";
  std::ofstream yaml_file(yaml_path);
  yaml_file << "enable: true\n";
  yaml_file << "features:\n";
  yaml_file << "  interval: 2000\n";
  yaml_file << "  papi:\n";
  yaml_file << "    enable: true\n";
  yaml_file << "    multiplex: true\n";
  yaml_file << "    interval: 333\n";
  yaml_file << "    events:\n";
  yaml_file << "      - PAPI_TOT_CYC\n";
  yaml_file << "      - PAPI_L3_TCM\n";
  yaml_file.close();

  setenv("DFTRACER_CONFIGURATION", yaml_path.c_str(), 1);
  auto config = std::make_shared<ConfigurationManager>();

  DFT_CHECK(config->enable == true);
  DFT_CHECK(config->trace_interval_ms == 2000);
  DFT_CHECK(config->papi_tracing == true);
  DFT_CHECK(config->papi_multiplex == true);
  DFT_CHECK(config->papi_sample_interval_ms == 333);
  DFT_CHECK(config->papi_events.size() == 2);
  DFT_CHECK(config->papi_events[0] == "PAPI_TOT_CYC");
  DFT_CHECK(config->papi_events[1] == "PAPI_L3_TCM");

  std::filesystem::remove(yaml_path);
  clear_papi_environment();

  std::cout << "✓ PAPI YAML configuration tests passed" << std::endl;
}

void test_gpu_temperature_configuration() {
  std::cout << "Testing GPU temperature configuration..." << std::endl;

  clear_papi_environment();
  unsetenv("DFTRACER_DISABLE_GPU_TEMPERATURE");
  DFT_CHECK(std::make_shared<ConfigurationManager>()->gpu_temperature);

  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_DISABLE_GPU_TEMPERATURE", "1", 1);
  DFT_CHECK(!std::make_shared<ConfigurationManager>()->gpu_temperature);
  unsetenv("DFTRACER_DISABLE_GPU_TEMPERATURE");
  clear_papi_environment();

  std::string yaml_path = "/tmp/test_gpu_temperature.yaml";
  {
    std::ofstream yaml_file(yaml_path);
    yaml_file << "enable: true\n";
    yaml_file << "features:\n";
    yaml_file << "  gpu_temperature:\n";
    yaml_file << "    enable: false\n";
  }
  setenv("DFTRACER_CONFIGURATION", yaml_path.c_str(), 1);
  DFT_CHECK(!std::make_shared<ConfigurationManager>()->gpu_temperature);
  std::filesystem::remove(yaml_path);
  clear_papi_environment();

  std::cout << "GPU temperature configuration tests passed" << std::endl;
}

// DFTRACER_MIN_DURATION_NS / features.min_duration_ns: events shorter than
// it are skipped (DFTLogger::log). Off (0) by default; ENV overrides YAML.
void test_min_duration() {
  std::cout << "Testing min_duration_ns..." << std::endl;
  unsetenv("DFTRACER_MIN_DURATION_NS");
  unsetenv("DFTRACER_CONFIGURATION");
  setenv("DFTRACER_ENABLE", "1", 1);
  auto config_default = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_default->min_duration_ns == 0);

  std::string yaml_path =
      "/tmp/test_min_duration_" + std::to_string(getpid()) + ".yaml";
  {
    std::ofstream yaml_file(yaml_path);
    yaml_file << "enable: True\n";
    yaml_file << "features:\n";
    yaml_file << "  min_duration_ns: 2500\n";
  }
  setenv("DFTRACER_CONFIGURATION", yaml_path.c_str(), 1);
  auto config_yaml = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_yaml->min_duration_ns == 2500);

  setenv("DFTRACER_MIN_DURATION_NS", "1000000", 1);
  auto config_env = std::make_shared<ConfigurationManager>();
  DFT_CHECK(config_env->min_duration_ns == 1000000);

  // Reported with the rest of the configuration in the end event.
  Metadata meta;
  config_env->populate_metadata(&meta, false, "");
  const auto& cfg = std::get<RawJson>(std::get<1>(meta.at("cfg")));
  DFT_CHECK(cfg.value.find("\"min_duration_ns\":1000000") != std::string::npos);

  unsetenv("DFTRACER_MIN_DURATION_NS");
  unsetenv("DFTRACER_CONFIGURATION");
  unsetenv("DFTRACER_ENABLE");
  std::filesystem::remove(yaml_path);
  std::cout << "✓ min_duration_ns configuration tests passed" << std::endl;
}

int main(int argc, char* argv[]) {
  std::cout << "=== Running Configuration Manager Unit Tests ===" << std::endl;

  try {
    test_default_configuration();
    test_caller_supplied_paths();
    test_environment_variables();
    test_aggregation_rules_from_file();
    test_log_file_configuration();
    test_data_dirs_configuration();
    test_io_flags();
    test_buffer_size_configuration();
    test_logger_level();
    test_time_metric();
    test_papi_environment_configuration();
    test_gpu_counters_environment_configuration();
    test_papi_yaml_configuration();
    test_gpu_temperature_configuration();
    test_min_duration();

    std::cout << "\n✓ All Configuration Manager tests passed!" << std::endl;
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "✗ Test failed with exception: " << e.what() << std::endl;
    return 1;
  }
}
