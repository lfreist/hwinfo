// Copyright Leon Freist
// Author Leon Freist <freist@informatik.uni-freiburg.de>

#include <hwinfo/platform.h>

#ifdef HWINFO_APPLE

#include <hwinfo/monitoring.h>
#include <mach/mach.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "internal/apple_ioreport.h"
#include "internal/apple_mach.h"
#include "internal/apple_smc.h"
#include "internal/cpu_ticks.h"
#include "internal/sysctl.h"

namespace hwinfo {

result<std::vector<detail::CpuTicks>> internal::read_cpu_ticks() {
  const apple::host_port host;
  natural_t cpu_count = 0;
  processor_info_array_t info = nullptr;
  mach_msg_type_number_t info_count = 0;
  const kern_return_t code = host_processor_info(host.get(), PROCESSOR_CPU_LOAD_INFO, &cpu_count, &info, &info_count);
  if (code != KERN_SUCCESS) {
    return std::unexpected(apple::kern_error(code, "host_processor_info"));
  }
  const auto* load = reinterpret_cast<const processor_cpu_load_info_data_t*>(info);

  std::vector<detail::CpuTicks> ticks(cpu_count + 1);
  for (natural_t i = 0; i < cpu_count; ++i) {
    const auto& cpu = load[i].cpu_ticks;
    const std::uint64_t busy =
        std::uint64_t{cpu[CPU_STATE_USER]} + std::uint64_t{cpu[CPU_STATE_SYSTEM]} + std::uint64_t{cpu[CPU_STATE_NICE]};
    const std::uint64_t total = busy + std::uint64_t{cpu[CPU_STATE_IDLE]};
    ticks[i + 1] = {.busy = busy, .total = total};
    ticks[0].busy += busy;
    ticks[0].total += total;
  }
  // the array is allocated in our address space by the kernel; info_count is given in integer_t
  vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(info),
                static_cast<vm_size_t>(info_count) * sizeof(integer_t));
  return ticks;
}

// TODO: Low Power Mode (pmset "powermode" / "lowpowermode") has no public C API.
result<PowerProfile> power_profile() { return PowerProfile{}; }

// macOS has no API for the power limits of the CPU.
result<std::vector<CpuPowerLimits>> cpu_power_limits() {
  return std::unexpected(error{errc::not_supported, "macOS does not report CPU power limits"});
}

// ----- CpuPowerSampler: IOReport (Apple Silicon) or SMC (Intel) ----------------------------------------------------

struct CpuPowerSampler::State {
  internal::apple::EnergyModel energy;
  std::optional<internal::apple::Smc> smc;  // only opened if there is no energy model (Intel Macs)
};

namespace {

std::optional<Power> microwatts(std::optional<double> watts) {
  return watts && *watts >= 0 ? std::optional(Power{static_cast<std::uint64_t>(*watts * 1e6)}) : std::nullopt;
}

}  // namespace

CpuPowerSampler::CpuPowerSampler() : _state(std::make_unique<State>()) {
  if (!_state->energy.valid()) {
    _state->smc.emplace();
  }
}

CpuPowerSampler::CpuPowerSampler(CpuPowerSampler&&) noexcept = default;
CpuPowerSampler& CpuPowerSampler::operator=(CpuPowerSampler&&) noexcept = default;
CpuPowerSampler::~CpuPowerSampler() = default;

result<CpuPower> CpuPowerSampler::sample() {
  if (!_state) {
    return std::unexpected(error{errc::not_supported, "moved-from CpuPowerSampler"});
  }
  CpuPower power;
  if (_state->energy.valid()) {
    // the CPU clusters only: IOReport reports no package power
    power.cores = microwatts(_state->energy.sample().cpu);
    return power;
  }
  // Intel Macs: the SMC's instantaneous reading of the package power (RAPL)
  power.package = microwatts(_state->smc->watts("PCPT"));
  if (!power.package) {
    return std::unexpected(error{errc::not_supported, "no CPU energy counters (IOReport) or power sensor (SMC)"});
  }
  return power;
}

result<std::vector<Hertz>> cpu_frequencies() {
  const auto logical = internal::sysctl_value<std::uint32_t>("hw.logicalcpu");
  if (!logical) {
    return std::unexpected(logical.error());
  }
  const auto hz = internal::sysctl_number<std::uint64_t>("hw.cpufrequency");
  if (!hz || *hz == 0) {
    return std::unexpected(error{errc::not_supported, "sysctl hw.cpufrequency is not available"});
  }
  return std::vector<Hertz>(*logical, Hertz{*hz});
}

}  // namespace hwinfo

#endif  // HWINFO_APPLE
