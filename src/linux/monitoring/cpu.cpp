// Copyright Leon Freist
// Author Leon Freist <freist@informatik.uni-freiburg.de>

#include <hwinfo/platform.h>

#ifdef HWINFO_UNIX

#include <hwinfo/monitoring.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <ranges>
#include <set>
#include <string>
#include <vector>

#include "internal/cpu_ticks.h"
#include "internal/file.h"
#include "internal/procfs.h"
#include "internal/rapl.h"

namespace hwinfo {

namespace {

const std::filesystem::path sysfs_cpu = "/sys/devices/system/cpu";

// Number of "possible" CPUs (online or not), e.g. 16 for "0-15".
result<std::uint32_t> possible_cpus() {
  const auto possible = internal::read_line(sysfs_cpu / "possible");
  if (!possible) {
    return std::unexpected(possible.error());
  }
  return internal::parse<std::uint32_t>(possible->substr(possible->find_last_of("-,") + 1)).transform([](auto last) {
    return last + 1;
  });
}

}  // namespace

result<std::vector<detail::CpuTicks>> internal::read_cpu_ticks() {
  auto ticks = read_file("/proc/stat").and_then(procfs::parse_stat);
  if (const auto possible = possible_cpus(); ticks && possible && ticks->size() < *possible + 1) {
    ticks->resize(*possible + 1);
  }
  return ticks;
}

result<PowerProfile> power_profile() {
  PowerProfile profile{.profile = internal::read_attribute("/sys/firmware/acpi/platform_profile")};
  std::set<std::string, std::less<>> governors;
  std::set<std::string, std::less<>> preferences;
  std::error_code ec;
  for (const auto& policy : std::filesystem::directory_iterator(sysfs_cpu / "cpufreq", ec)) {
    if (!policy.path().filename().string().starts_with("policy")) {
      continue;
    }
    if (auto governor = internal::read_attribute(policy.path() / "scaling_governor")) {
      governors.insert(std::move(*governor));
    }
    if (auto preference = internal::read_attribute(policy.path() / "energy_performance_preference")) {
      preferences.insert(std::move(*preference));
    }
  }
  profile.governors.assign(governors.begin(), governors.end());
  profile.energy_preferences.assign(preferences.begin(), preferences.end());
  return profile;
}

result<std::vector<CpuPowerLimits>> cpu_power_limits() {
  const auto sockets = internal::rapl::socket_power();
  if (sockets.empty()) {
    return std::unexpected(error{errc::not_supported, "no RAPL power limits (powercap)"});
  }
  std::vector<CpuPowerLimits> result;
  for (const auto& [socket, power] : sockets) {
    result.push_back({.socket = socket, .sustained = power.sustained, .burst = power.burst, .peak = power.peak});
  }
  return result;
}

// ----- CpuPowerSampler: RAPL energy counters of the powercap interface ---------------------------------------------

struct CpuPowerSampler::State {
  std::vector<internal::rapl::EnergyMeter> packages;
  std::vector<internal::rapl::EnergyMeter> cores;

  static std::uint64_t now_us() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
  }

  // Sum of the meters' power; nullopt if a meter has no reading yet. Fails if a counter is not readable.
  static result<std::optional<Power>> sample(std::vector<internal::rapl::EnergyMeter>& meters, std::uint64_t now) {
    std::optional<Power> total = meters.empty() ? std::nullopt : std::optional(Power{});
    for (auto& meter : meters) {
      auto power = meter.sample(now);
      if (!power) {
        return std::unexpected(error{power.error().code(), "RAPL energy counters (readable by root only)"});
      }
      if (!*power) {
        total.reset();
      } else if (total) {
        *total += **power;
      }
    }
    return total;
  }
};

CpuPowerSampler::CpuPowerSampler() : _state(std::make_unique<State>()) {
  for (const auto& package : internal::rapl::packages()) {
    _state->packages.emplace_back(package.zone.path);
    for (const auto& subzone : package.subzones) {
      if (subzone.name == "core") {
        _state->cores.emplace_back(subzone.path);
      }
    }
  }
  static_cast<void>(sample());  // baseline
}

CpuPowerSampler::CpuPowerSampler(CpuPowerSampler&&) noexcept = default;
CpuPowerSampler& CpuPowerSampler::operator=(CpuPowerSampler&&) noexcept = default;
CpuPowerSampler::~CpuPowerSampler() = default;

result<CpuPower> CpuPowerSampler::sample() {
  if (!_state) {
    return std::unexpected(error{errc::not_supported, "moved-from CpuPowerSampler"});
  }
  if (_state->packages.empty()) {
    return std::unexpected(error{errc::not_supported, "no RAPL energy counters (powercap)"});
  }
  const auto now = State::now_us();
  auto package = State::sample(_state->packages, now);
  if (!package) {
    return std::unexpected(package.error());
  }
  CpuPower power{.package = *package};
  if (auto cores = State::sample(_state->cores, now)) {
    power.cores = *cores;
  }
  return power;
}

result<std::vector<Hertz>> cpu_frequencies() {
  const auto possible = possible_cpus();
  if (!possible) {
    return std::unexpected(possible.error());
  }
  if (!std::filesystem::exists(sysfs_cpu / "cpu0/cpufreq")) {
    return std::unexpected(error{errc::not_supported, "cpufreq is not available"});
  }
  return std::ranges::to<std::vector>(std::views::iota(0u, *possible) | std::views::transform([](std::uint32_t i) {
                                        const auto khz = internal::read_number_attribute<std::uint64_t>(
                                            sysfs_cpu / std::format("cpu{}/cpufreq/scaling_cur_freq", i));
                                        return khz.value_or(0) * FrequencyUnit::kHz;
                                      }));
}

}  // namespace hwinfo

#endif  // HWINFO_UNIX
