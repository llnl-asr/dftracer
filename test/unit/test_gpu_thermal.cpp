#include <dftracer/core/buffer/buffer_manager.h>
#include <dftracer/core/common/singleton.h>
#include <dftracer/core/utils/configuration_manager.h>
#include <dftracer/service/telemetry/gpu_thermal_collector.h>
#include <dftracer/service/telemetry/telemetry_factory.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "test_files.h"

using dftracer::GpuThermalTelemetryCollector;
using dftracer::Metadata;
namespace fs = std::filesystem;

namespace {

struct CounterEvent {
  int index;
  std::string name;
  std::string category;
  TraceEventType type;
  TimeResolution timestamp;
  ProcessID pid;
  ThreadID tid;
  std::vector<std::pair<std::string, double>> readings;
};

class RecordingBufferManager : public dftracer::BufferManager {
 public:
  std::vector<CounterEvent> counters;

  int initialize(const char*, HashType) override { return 0; }
  int finalize(int, ProcessID) override { return 0; }
  bool log_data_event(int, std::string_view, std::string_view, TraceEventType,
                      TimeResolution, TimeResolution,
                      const dftracer::EventDraft*, ProcessID,
                      ThreadID) override {
    return true;
  }
  void log_record(ConstEventNameType, const Metadata*, TraceEventType,
                  ProcessID, ThreadID) override {}
  void log_metadata_event(ConstEventNameType, ConstEventNameType,
                          ConstEventNameType, TraceEventType, ProcessID,
                          ThreadID, bool) override {}
  void log_counter_event(int index, ConstEventNameType name,
                         ConstEventNameType category, TraceEventType type,
                         TimeResolution timestamp, ProcessID pid, ThreadID tid,
                         Metadata* metadata) override {
    CounterEvent event{index, name, category, type, timestamp, pid, tid, {}};
    for (const auto& entry : *metadata) {
      event.readings.emplace_back(std::string(entry.first.view()),
                                  std::get<double>(std::get<1>(entry.second)));
    }
    counters.push_back(std::move(event));
    Metadata::release(metadata);
  }
};

void write_file(const std::string& path, const std::string& text) {
  FILE* file = std::fopen(path.c_str(), "w");
  DFT_CHECK(file != nullptr);
  std::fputs(text.c_str(), file);
  std::fclose(file);
}

// One hwmon entry as amdgpu writes it: a name file, a device link whose last
// part is the PCI bus id and a temp*_input file per sensor.
void add_hwmon(const std::string& root, const std::string& hwmon,
               const std::string& name, const std::string& bus_id) {
  const std::string dir = root + "/class/hwmon/" + hwmon;
  fs::create_directories(dir);
  fs::create_directories(root + "/devices/pci/" + bus_id);
  write_file(dir + "/name", name + "\n");
  fs::create_directory_symlink("../../../devices/pci/" + bus_id,
                               dir + "/device");
}

void add_sensor(const std::string& root, const std::string& hwmon, int number,
                const std::string& millidegrees, const std::string& label) {
  const std::string base =
      root + "/class/hwmon/" + hwmon + "/temp" + std::to_string(number);
  write_file(base + "_input", millidegrees + "\n");
  if (!label.empty()) write_file(base + "_label", label + "\n");
}

void add_cpu(const std::string& root, int cpu, int package) {
  const std::string dir =
      root + "/devices/system/cpu/cpu" + std::to_string(cpu) + "/topology";
  fs::create_directories(dir);
  write_file(dir + "/physical_package_id", std::to_string(package) + "\n");
}

size_t open_fds() {
  return static_cast<size_t>(
      std::distance(fs::directory_iterator("/proc/self/fd"), {}));
}

// Two GPUs on two sockets, with hwmon0 not first in PCI order, and a NIC
// hwmon whose sensors must be left out.
std::string two_gpu_root(bool with_cpus) {
  const std::string root = make_temp_dir("dft_thermal_");
  add_hwmon(root, "hwmon0", "amdgpu", "0001:02:00.0");
  add_sensor(root, "hwmon0", 2, "46000", "junction");
  add_sensor(root, "hwmon0", 3, "42000", "mem");
  add_hwmon(root, "hwmon1", "cxi0", "0000:05:00.0");
  add_sensor(root, "hwmon1", 1, "30000", "uC Temperature");
  add_hwmon(root, "hwmon2", "amdgpu", "0000:02:00.0");
  add_sensor(root, "hwmon2", 1, "50500", "");
  if (with_cpus) {
    add_cpu(root, 0, 0);
    add_cpu(root, 1, 0);
    add_cpu(root, 2, 1);
    add_cpu(root, 3, 1);
  }
  return root;
}

// GPUs with one junction sensor each, on CPUs whose package ids are given.
// hwmon N holds PCI domain N^1 (N for the last of an odd count), so neither
// creation order nor its reverse is PCI order. GPU_N reads 40 + N degrees.
std::string gpu_root(int gpus, const std::vector<int>& packages) {
  const std::string root = make_temp_dir("dft_thermal_");
  for (int index = 0; index < gpus; index++) {
    const int bus = (index ^ 1) < gpus ? index ^ 1 : index;
    const std::string hwmon = "hwmon" + std::to_string(index);
    add_hwmon(root, hwmon, "amdgpu", "000" + std::to_string(bus) + ":02:00.0");
    add_sensor(root, hwmon, 2, std::to_string(40000 + bus * 1000), "junction");
  }
  for (size_t cpu = 0; cpu < packages.size(); cpu++) {
    add_cpu(root, static_cast<int>(cpu), packages[cpu]);
  }
  return root;
}

bool has_reading(const CounterEvent& event, const std::string& key) {
  for (const auto& entry : event.readings) {
    if (entry.first == key) return true;
  }
  return false;
}

double reading(const CounterEvent& event, const std::string& key) {
  for (const auto& entry : event.readings) {
    if (entry.first == key) return entry.second;
  }
  std::cerr << "no reading " << key << std::endl;
  std::exit(1);
}

std::vector<CounterEvent> capture_once(GpuThermalTelemetryCollector& collector,
                                       TimeResolution timestamp = 1000) {
  auto buffer = std::make_shared<RecordingBufferManager>();
  std::atomic<int> index{0};
  collector.capture(buffer, nullptr, index, timestamp);
  return buffer->counters;
}

void test_writes_one_record_per_tick() {
  std::cout << "Testing GPU temperature record..." << std::endl;
  const std::string root = two_gpu_root(true);
  GpuThermalTelemetryCollector collector(root);
  collector.initialize();
  DFT_CHECK(collector.sensor_count() == 3);

  auto buffer = std::make_shared<RecordingBufferManager>();
  std::atomic<int> index{7};
  collector.capture(buffer, nullptr, index, 123456);
  DFT_CHECK(buffer->counters.size() == 1);
  DFT_CHECK(index.load() == 8);
  const CounterEvent& event = buffer->counters.front();
  DFT_CHECK(event.index == 7);
  DFT_CHECK(event.timestamp == 123456);
  DFT_CHECK(event.name == "temperature");
  DFT_CHECK(event.category == "gpu");
  DFT_CHECK(event.type == TraceEventType::TRACE_TYPE_PSUTIL);
  DFT_CHECK(event.pid == 0 && event.tid == 0);
  DFT_CHECK(event.readings.size() == 3);
  // PCI order, not hwmon order: 0000:02:00.0 is GPU_0 on socket 0.
  DFT_CHECK(reading(event, "socket_0.GPU_0.temp1") == 50.5);
  DFT_CHECK(reading(event, "socket_1.GPU_1.junction") == 46.0);
  DFT_CHECK(reading(event, "socket_1.GPU_1.mem") == 42.0);

  add_sensor(root, "hwmon0", 2, "71250", "junction");
  auto events = capture_once(collector);
  DFT_CHECK(events.size() == 1);
  DFT_CHECK(reading(events.front(), "socket_1.GPU_1.junction") == 71.25);
  fs::remove_all(root);
}

void test_files_open_once_and_close() {
  std::cout << "Testing GPU temperature file lifetime..." << std::endl;
  const size_t before = open_fds();
  const std::string root = two_gpu_root(true);
  {
    GpuThermalTelemetryCollector collector(root);
    collector.initialize();
    collector.initialize();
    DFT_CHECK(collector.sensor_count() == 3);
    DFT_CHECK(open_fds() == before + 3);

    // The files stay open: a tree that is gone by now still reads.
    const std::string moved = root + "_moved";
    fs::rename(root, moved);
    auto events = capture_once(collector);
    DFT_CHECK(events.size() == 1);
    DFT_CHECK(reading(events.front(), "socket_1.GPU_1.junction") == 46.0);
    fs::rename(moved, root);

    collector.finalize();
    DFT_CHECK(collector.sensor_count() == 0);
    DFT_CHECK(open_fds() == before);
    DFT_CHECK(capture_once(collector).empty());

    collector.initialize();
    DFT_CHECK(open_fds() == before + 3);
  }
  DFT_CHECK(open_fds() == before);
  fs::remove_all(root);
}

void test_sockets_follow_variorum() {
  std::cout << "Testing GPU temperature socket numbers..." << std::endl;
  // 4 GPUs on 2 sockets: 2 per socket, as Variorum numbers them.
  std::string root = gpu_root(4, {0, 0, 1, 1});
  {
    GpuThermalTelemetryCollector collector(root);
    collector.initialize();
    auto events = capture_once(collector);
    DFT_CHECK(events.size() == 1);
    DFT_CHECK(reading(events.front(), "socket_0.GPU_0.junction") == 40.0);
    DFT_CHECK(reading(events.front(), "socket_0.GPU_1.junction") == 41.0);
    DFT_CHECK(reading(events.front(), "socket_1.GPU_2.junction") == 42.0);
    DFT_CHECK(reading(events.front(), "socket_1.GPU_3.junction") == 43.0);
  }
  fs::remove_all(root);

  // 3 GPUs on 2 sockets, and an offline CPU with package -1: no socket_2.
  root = gpu_root(3, {0, 1, -1});
  {
    GpuThermalTelemetryCollector collector(root);
    collector.initialize();
    auto events = capture_once(collector);
    DFT_CHECK(events.size() == 1);
    DFT_CHECK(reading(events.front(), "socket_0.GPU_0.junction") == 40.0);
    DFT_CHECK(reading(events.front(), "socket_1.GPU_1.junction") == 41.0);
    DFT_CHECK(reading(events.front(), "socket_1.GPU_2.junction") == 42.0);
  }
  fs::remove_all(root);

  // 1 GPU on 2 sockets: fewer GPUs than sockets must not divide by zero.
  root = gpu_root(1, {0, 1});
  {
    GpuThermalTelemetryCollector collector(root);
    collector.initialize();
    auto events = capture_once(collector);
    DFT_CHECK(events.size() == 1);
    DFT_CHECK(reading(events.front(), "socket_0.GPU_0.junction") == 40.0);
  }
  fs::remove_all(root);

  // No CPU topology: every GPU on socket 0.
  root = two_gpu_root(false);
  {
    GpuThermalTelemetryCollector collector(root);
    collector.initialize();
    auto events = capture_once(collector);
    DFT_CHECK(events.size() == 1);
    DFT_CHECK(reading(events.front(), "socket_0.GPU_0.temp1") == 50.5);
    DFT_CHECK(reading(events.front(), "socket_0.GPU_1.junction") == 46.0);
  }
  fs::remove_all(root);
}

void test_no_amdgpu_writes_nothing() {
  std::cout << "Testing GPU temperature on a node with no GPU..." << std::endl;
  const std::string root = make_temp_dir("dft_thermal_");
  add_hwmon(root, "hwmon0", "cxi0", "0000:05:00.0");
  add_sensor(root, "hwmon0", 1, "30000", "uC Temperature");
  GpuThermalTelemetryCollector collector(root);
  collector.initialize();
  DFT_CHECK(collector.sensor_count() == 0);
  DFT_CHECK(capture_once(collector).empty());
  fs::remove_all(root);

  GpuThermalTelemetryCollector missing("/nonexistent/sysfs");
  missing.initialize();
  DFT_CHECK(missing.sensor_count() == 0);
}

void test_bad_sensors_are_left_out() {
  std::cout << "Testing unreadable GPU sensors..." << std::endl;
  const std::string root = make_temp_dir("dft_thermal_");
  add_hwmon(root, "hwmon0", "amdgpu", "0000:02:00.0");
  // A directory opens but cannot be read, as a sensor that errors does.
  fs::create_directories(root + "/class/hwmon/hwmon0/temp1_input");
  add_sensor(root, "hwmon0", 2, "N/A", "junction");
  add_sensor(root, "hwmon0", 3, "45000", "mem");
  GpuThermalTelemetryCollector collector(root);
  collector.initialize();
  DFT_CHECK(collector.sensor_count() == 3);
  auto events = capture_once(collector);
  DFT_CHECK(events.size() == 1);
  DFT_CHECK(events.front().readings.size() == 1);
  DFT_CHECK(reading(events.front(), "socket_0.GPU_0.mem") == 45.0);
  DFT_CHECK(!has_reading(events.front(), "socket_0.GPU_0.junction"));

  // With no sensor read at all, no record: an empty one would read as no GPU.
  add_sensor(root, "hwmon0", 3, "N/A", "mem");
  DFT_CHECK(capture_once(collector).empty());
  fs::remove_all(root);
}

void test_disabled_by_configuration() {
  std::cout << "Testing GPU temperature turned off..." << std::endl;
  auto conf =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  DFT_CHECK(conf->gpu_temperature);
  conf->gpu_temperature = false;
  const std::string root = two_gpu_root(true);
  GpuThermalTelemetryCollector collector(root);
  collector.initialize();
  DFT_CHECK(collector.sensor_count() == 0);
  DFT_CHECK(capture_once(collector).empty());
  conf->gpu_temperature = true;
  fs::remove_all(root);
}

void test_factory_makes_thermal() {
  std::cout << "Testing the thermal collector factory entry..." << std::endl;
  DFT_CHECK(dftracer::TelemetryCollectorFactory::is_supported("thermal"));
  auto collector = dftracer::TelemetryCollectorFactory::create("thermal");
  DFT_CHECK(collector->name() == "thermal");
}

}  // namespace

int main() {
  test_writes_one_record_per_tick();
  test_files_open_once_and_close();
  test_sockets_follow_variorum();
  test_no_amdgpu_writes_nothing();
  test_bad_sensors_are_left_out();
  test_disabled_by_configuration();
  test_factory_makes_thermal();
  std::cout << "All GPU temperature tests passed" << std::endl;
  return 0;
}
