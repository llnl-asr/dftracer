#include <dftracer/core/common/logging.h>
#include <dftracer/core/common/singleton.h>
#include <dftracer/core/utils/configuration_manager.h>
#include <dftracer/core/utils/posix_bypass.h>
#include <dftracer/service/telemetry/gpu_thermal_collector.h>
#include <dirent.h>
#include <fcntl.h>

#include <algorithm>
#include <cstdlib>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace dftracer {

namespace {

constexpr double kMillidegreesPerDegree = 1000.0;

std::vector<std::string> list_dir(const std::string& path) {
  std::vector<std::string> names;
  DIR* dir = opendir(path.c_str());
  if (dir == nullptr) return names;
  while (const struct dirent* entry = readdir(dir)) {
    if (entry->d_name[0] != '.') names.emplace_back(entry->d_name);
  }
  closedir(dir);
  return names;
}

// The first line of a small sysfs file, or empty when it cannot be read.
std::string read_line(const std::string& path) {
  auto& posix = POSIXBypass::get_instance();
  const int fd = posix.open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return std::string();
  char buf[256];
  const ssize_t got = posix.read(fd, buf, sizeof(buf));
  posix.close(fd);
  if (got <= 0) return std::string();
  std::string line(buf, static_cast<size_t>(got));
  const size_t end = line.find('\n');
  if (end != std::string::npos) line.resize(end);
  return line;
}

// The N of a name such as "cpu12" or "temp3_input"; -1 when it has none.
int number_after(const std::string& name, const std::string& prefix) {
  if (name.compare(0, prefix.size(), prefix) != 0) return -1;
  size_t end = prefix.size();
  while (end < name.size() && name[end] >= '0' && name[end] <= '9') end++;
  if (end == prefix.size()) return -1;
  return std::atoi(name.c_str() + prefix.size());
}

// CPU packages on the node, as Variorum counts the sockets it numbers the
// GPUs by.
size_t count_sockets(const std::string& root) {
  const std::string cpus = root + "/devices/system/cpu";
  std::set<std::string> packages;
  for (const auto& name : list_dir(cpus)) {
    if (number_after(name, "cpu") < 0) continue;
    const std::string id =
        read_line(cpus + "/" + name + "/topology/physical_package_id");
    if (!id.empty() && id != "-1") packages.insert(id);
  }
  return packages.size();
}

struct GpuDevice {
  std::string bus_id;
  std::string hwmon;
};

}  // namespace

GpuThermalTelemetryCollector::GpuThermalTelemetryCollector(
    std::string sysfs_root)
    : root(std::move(sysfs_root)) {}

GpuThermalTelemetryCollector::~GpuThermalTelemetryCollector() {
  close_sensors();
}

void GpuThermalTelemetryCollector::close_sensors() {
  auto& posix = POSIXBypass::get_instance();
  for (const auto& sensor : sensors) posix.close(sensor.fd);
  sensors.clear();
}

void GpuThermalTelemetryCollector::initialize() {
  close_sensors();
  auto conf =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  if (conf != nullptr && !conf->gpu_temperature) {
    DFTRACER_LOG_INFO("GPU temperature telemetry disabled by configuration");
    return;
  }
  auto& posix = POSIXBypass::get_instance();
  posix.initialize();

  const std::string hwmon_dir = root + "/class/hwmon";
  std::vector<GpuDevice> gpus;
  for (const auto& name : list_dir(hwmon_dir)) {
    const std::string hwmon = hwmon_dir + "/" + name;
    if (read_line(hwmon + "/name") != "amdgpu") continue;
    char link[1024];
    const ssize_t got =
        posix.readlink((hwmon + "/device").c_str(), link, sizeof(link) - 1);
    if (got <= 0) continue;
    std::string target(link, static_cast<size_t>(got));
    const size_t slash = target.rfind('/');
    if (slash != std::string::npos) target.erase(0, slash + 1);
    gpus.push_back({target, hwmon});
  }
  if (gpus.empty()) return;

  // Variorum's rocm_smi numbers GPUs in PCI bus order, so this gives the same
  // GPU_N, except when rocm_smi skips a GPU with no KFD node or lists each TPX
  // or CPX partition. Its hwloc socket count also hides packages outside the
  // process cpuset, which this counts.
  std::sort(gpus.begin(), gpus.end(),
            [](const GpuDevice& a, const GpuDevice& b) {
              return a.bus_id < b.bus_id;
            });
  const size_t sockets = count_sockets(root);
  const size_t gpus_per_socket = sockets == 0 || gpus.size() < sockets
                                     ? gpus.size()
                                     : gpus.size() / sockets;

  for (size_t gpu = 0; gpu < gpus.size(); gpu++) {
    std::vector<int> inputs;
    for (const auto& name : list_dir(gpus[gpu].hwmon)) {
      const int number = number_after(name, "temp");
      if (number >= 0 && name == "temp" + std::to_string(number) + "_input") {
        inputs.push_back(number);
      }
    }
    std::sort(inputs.begin(), inputs.end());

    // Variorum's socket is gpu / gpus_per_socket; the clamp keeps a node with
    // an uneven GPU count from naming a socket it does not have.
    const size_t socket =
        sockets == 0 ? 0 : std::min(gpu / gpus_per_socket, sockets - 1);
    const std::string prefix = "socket_" + std::to_string(socket) + ".GPU_" +
                               std::to_string(gpu) + ".";
    for (const int number : inputs) {
      const std::string base =
          gpus[gpu].hwmon + "/temp" + std::to_string(number);
      const int fd =
          posix.open((base + "_input").c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) continue;
      std::string label = read_line(base + "_label");
      if (label.empty()) label = "temp" + std::to_string(number);
      sensors.push_back({prefix + label, fd});
    }
  }
  if (sensors.empty()) return;
  DFTRACER_LOG_INFO(
      "GPU temperature telemetry active with %zu sensors on %zu "
      "GPUs",
      sensors.size(), gpus.size());
}

void GpuThermalTelemetryCollector::capture(
    std::shared_ptr<BufferManager> buffer_manager,
    std::shared_ptr<DFTLogger> /*logger*/, std::atomic<int>& index,
    TimeResolution timestamp) {
  if (sensors.empty()) return;

  auto& posix = POSIXBypass::get_instance();
  auto* metadata = Metadata::acquire();
  for (const auto& sensor : sensors) {
    // A sysfs attribute is regenerated on each read from offset 0, so one
    // pread per tick gives a fresh value without a reopen.
    char buf[32];
    const ssize_t got = posix.pread(sensor.fd, buf, sizeof(buf) - 1, 0);
    if (got <= 0) continue;
    buf[got] = '\0';
    char* end = nullptr;
    const long millidegrees = std::strtol(buf, &end, 10);
    if (end == buf) continue;
    metadata->insert_or_assign(sensor.key,
                               millidegrees / kMillidegreesPerDegree);
  }
  // No record at all rather than an empty one, which would read as no GPU.
  if (metadata->empty()) {
    Metadata::release(metadata);
    return;
  }

  const int current_index = index.fetch_add(1, std::memory_order_relaxed);
  buffer_manager->log_counter_event(current_index, "temperature", "gpu",
                                    TraceEventType::TRACE_TYPE_PSUTIL,
                                    timestamp, 0, 0, metadata);
}

void GpuThermalTelemetryCollector::finalize() { close_sensors(); }

}  // namespace dftracer
