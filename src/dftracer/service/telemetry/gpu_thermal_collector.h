#ifndef DFTRACER_GPU_THERMAL_TELEMETRY_COLLECTOR_H
#define DFTRACER_GPU_THERMAL_TELEMETRY_COLLECTOR_H

#include <dftracer/service/telemetry/telemetry_interface.h>

#include <string>
#include <vector>

namespace dftracer {

/**
 * @brief Samples AMD GPU temperatures from the amdgpu hwmon sysfs files.
 *
 * Each tick writes one "temperature" counter with cat "gpu" and one key per
 * sensor in degrees Celsius, such as "socket_3.GPU_3.junction". The keys match
 * the Variorum gpu power record. A node with no amdgpu sensor writes nothing.
 */
class GpuThermalTelemetryCollector : public TelemetryCollector {
 public:
  /** @p sysfs_root is the folder that stands for /sys, set by tests. */
  explicit GpuThermalTelemetryCollector(std::string sysfs_root = "/sys");
  ~GpuThermalTelemetryCollector() override;
  GpuThermalTelemetryCollector(const GpuThermalTelemetryCollector&) = delete;
  GpuThermalTelemetryCollector& operator=(const GpuThermalTelemetryCollector&) =
      delete;

  void initialize() override;
  void capture(std::shared_ptr<BufferManager> buffer_manager,
               std::shared_ptr<DFTLogger> logger, std::atomic<int>& index,
               TimeResolution timestamp) override;
  void finalize() override;
  std::string name() const override { return "thermal"; }

  /** @brief The number of sensors found by initialize(). */
  size_t sensor_count() const { return sensors.size(); }

 private:
  struct Sensor {
    std::string key;
    int fd;
  };

  std::string root;
  std::vector<Sensor> sensors;

  void close_sensors();
};

}  // namespace dftracer

#endif  // DFTRACER_GPU_THERMAL_TELEMETRY_COLLECTOR_H
