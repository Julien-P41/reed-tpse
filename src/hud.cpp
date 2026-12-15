#include "reed/hud.hpp"

#include <algorithm>
#include <cstdio>

namespace reed {

namespace {

// Non-capturing lambdas so each row keeps a plain function pointer. A metric
// backed by a plain double is always readable; one backed by std::optional is
// readable only where the hardware exposes it.
const std::vector<HudMetric>& table() {
  static const std::vector<HudMetric> t = {
      {"CPU Temperature", "cpu", "temperature", PcInfoType::Integer, "°C", 0,
       [](const SystemMetrics& m) -> std::optional<double> {
         return m.cpu.temperature_c;
       }},
      {"CPU Frequency", "cpu", "speedAverage", PcInfoType::Integer, "MHz", 0,
       [](const SystemMetrics& m) -> std::optional<double> {
         return m.cpu.frequency_mhz;
       }},
      {"CPU Usage", "cpu", "load", PcInfoType::Integer, "%", 0,
       [](const SystemMetrics& m) -> std::optional<double> {
         return m.cpu.usage_percent;
       }},
      {"CPU Voltage", "cpu", "voltage", PcInfoType::Number, "V", 3,
       [](const SystemMetrics& m) { return m.cpu.voltage_v; }},
      {"GPU Temperature", "gpu", "temperature", PcInfoType::String, "°C", 0,
       [](const SystemMetrics& m) -> std::optional<double> {
         return m.gpu.temperature_c;
       }},
      {"GPU Frequency", "gpu", "speed", PcInfoType::Integer, "MHz", 0,
       [](const SystemMetrics& m) -> std::optional<double> {
         return m.gpu.frequency_mhz;
       }},
      {"GPU Usage", "gpu", "load", PcInfoType::Integer, "%", 0,
       [](const SystemMetrics& m) -> std::optional<double> {
         return m.gpu.usage_percent;
       }},
      {"GPU Voltage", "gpu", "voltage", PcInfoType::Number, "V", 3,
       [](const SystemMetrics& m) -> std::optional<double> {
         return m.gpu.voltage_v;
       }},
      {"Motherboard Temperature", "motherboard", "temperature",
       PcInfoType::Integer, "°C", 0,
       [](const SystemMetrics& m) { return m.motherboard.temperature_c; }},
      {"Memory Frequency", "memory", "speed", PcInfoType::Integer, "MHz", 0,
       [](const SystemMetrics& m) { return m.memory.frequency_mhz; }},
      {"Memory Utilization", "memory", "load", PcInfoType::Integer, "%", 0,
       [](const SystemMetrics& m) -> std::optional<double> {
         return m.memory.usage_percent;
       }},
      {"Hard Disk Temperature", "disk", "temperature", PcInfoType::Integer, "°C",
       0, [](const SystemMetrics& m) { return m.disk.temperature_c; }},
      {"CPU Power", "cpu", "power", PcInfoType::Integer, "W", 0,
       [](const SystemMetrics& m) { return m.cpu.power_w; }},
      {"GPU Power", "gpu", "power", PcInfoType::Integer, "W", 0,
       [](const SystemMetrics& m) { return m.gpu.power_w; }},
      {"Memory Temperature", "memory", "temperature", PcInfoType::Integer, "°C",
       0, [](const SystemMetrics& m) { return m.memory.temperature_c; }},
      // The device draws the clock itself; nothing is sent for it.
      {"Date&Time", nullptr, nullptr, PcInfoType::Number, "", 0, nullptr},
  };
  return t;
}

}  // namespace

const std::vector<HudMetric>& hud_metrics() { return table(); }

const HudMetric* find_hud_metric(const std::string& label) {
  for (const auto& m : table()) {
    if (label == m.label) return &m;
  }
  return nullptr;
}

std::vector<SysinfoData> build_sysinfo(const std::vector<std::string>& labels,
                                       const SystemMetrics& m) {
  static const std::string kCpuTemperature = "CPU Temperature";
  std::vector<std::string> wanted = labels;
  if (std::find(wanted.begin(), wanted.end(), kCpuTemperature) == wanted.end()) {
    wanted.push_back(kCpuTemperature);
  }

  std::vector<SysinfoData> out;
  auto fmt = [](double v, int precision) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.*f", precision, v);
    return std::string(buf);
  };
  // Value, unit and precision all come from the one metric table above.
  for (const auto& label : wanted) {
    SysinfoData d;
    d.label = label;
    const HudMetric* metric = find_hud_metric(label);
    if (metric && metric->read) {
      // value_or(0.0): a metric this machine cannot source sends 0 rather than
      // nothing, which is what the firmware expects. `hud configure` warns at
      // the point the user picks it, so a permanent 0 is never a surprise.
      d.value = fmt(metric->read(m).value_or(0.0), metric->precision);
      d.unit = metric->unit;
    } else {
      // Date&Time is drawn from the device's own clock; it needs no value.
      d.value = "0";
    }
    out.push_back(d);
  }
  return out;
}

bool telemetry_safe_for_fan(const SystemMetrics& m, bool fan_is_fixed) {
  return fan_is_fixed || m.cpu.temperature_c > 0.0;
}

}  // namespace reed
