// Copyright Leon Freist
// Author Leon Freist <freist@informatik.uni-freiburg.de>

#include <hwinfo/platform.h>

#ifdef HWINFO_WINDOWS

// clang-format off
#include <windows.h>
#include <winternl.h>
#include <cfgmgr32.h>
// clang-format on
#include <hwinfo/monitoring.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "internal/cpu_ticks.h"
#include "internal/strings.h"
#include "internal/windows_emi.h"
#include "internal/windows_error.h"
#include "internal/windows_power.h"
#include "internal/windows_strings.h"

#ifdef _MSC_VER
#pragma comment(lib, "ntdll.lib")
#pragma comment(lib, "cfgmgr32.lib")
#endif

namespace hwinfo {

result<std::vector<detail::CpuTicks>> internal::read_cpu_ticks() {
  SYSTEM_INFO info{};
  GetSystemInfo(&info);
  std::vector<SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION> performance(info.dwNumberOfProcessors);
  ULONG length = 0;
  const NTSTATUS status =
      NtQuerySystemInformation(SystemProcessorPerformanceInformation, performance.data(),
                               static_cast<ULONG>(performance.size() * sizeof(performance.front())), &length);
  if (status != 0) {
    return std::unexpected(error{errc::platform_error, std::format("NtQuerySystemInformation: NTSTATUS {:#010x}",
                                                                   static_cast<unsigned long>(status))});
  }
  performance.resize(length / sizeof(performance.front()));

  // KernelTime includes IdleTime
  std::vector<detail::CpuTicks> ticks(1);  // [0]: aggregate over all cores
  ticks.reserve(performance.size() + 1);
  for (const auto& p : performance) {
    const auto total = static_cast<std::uint64_t>(p.KernelTime.QuadPart + p.UserTime.QuadPart);
    const auto idle = static_cast<std::uint64_t>(p.IdleTime.QuadPart);
    const detail::CpuTicks core{.busy = total >= idle ? total - idle : 0, .total = total};
    ticks.front().busy += core.busy;
    ticks.front().total += core.total;
    ticks.push_back(core);
  }
  return ticks;
}

namespace {

// Name of the active power plan, e.g. "Balanced".
std::optional<std::string> power_plan() {
  GUID* scheme = nullptr;
  if (PowerGetActiveScheme(nullptr, &scheme) != ERROR_SUCCESS) {
    return std::nullopt;
  }
  std::optional<std::string> name;
  DWORD size = 0;
  if (PowerReadFriendlyName(nullptr, scheme, nullptr, nullptr, nullptr, &size) == ERROR_SUCCESS && size > 0) {
    std::wstring buffer(size / sizeof(wchar_t), L'\0');
    if (PowerReadFriendlyName(nullptr, scheme, nullptr, nullptr, reinterpret_cast<UCHAR*>(buffer.data()), &size) ==
        ERROR_SUCCESS) {
      name = internal::non_empty(internal::to_utf8(buffer.c_str()));
    }
  }
  LocalFree(scheme);
  return name;
}

// The power mode of Windows 10 1709+ (the slider of the battery flyout / the "Power mode" setting): an overlay over
// the power plan, read with PowerGetEffectiveOverlayScheme (not declared by MinGW).
std::optional<std::string> power_mode() {
  using GetOverlay = DWORD(WINAPI*)(GUID*);
  const HMODULE powrprof = GetModuleHandleW(L"powrprof.dll");
  const auto get = powrprof ? reinterpret_cast<GetOverlay>(
                                  reinterpret_cast<void*>(GetProcAddress(powrprof, "PowerGetEffectiveOverlayScheme")))
                            : nullptr;
  GUID overlay{};
  if (!get || get(&overlay) != ERROR_SUCCESS) {
    return std::nullopt;
  }
  constexpr GUID best_power_efficiency{0x961cc777, 0x2547, 0x4f9d, {0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a}};
  constexpr GUID better_performance{0x3af9b8d9, 0x7c97, 0x431d, {0xad, 0x78, 0x34, 0xa8, 0xbf, 0xea, 0x43, 0x9f}};
  constexpr GUID best_performance{0xded574b5, 0x45a0, 0x4f42, {0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38}};
  if (IsEqualGUID(overlay, GUID{})) {
    return "balanced";
  }
  if (IsEqualGUID(overlay, best_power_efficiency)) {
    return "best power efficiency";
  }
  if (IsEqualGUID(overlay, better_performance)) {
    return "better performance";
  }
  if (IsEqualGUID(overlay, best_performance)) {
    return "best performance";
  }
  return std::nullopt;
}

}  // namespace

result<PowerProfile> power_profile() { return PowerProfile{.profile = power_mode(), .power_plan = power_plan()}; }

// Windows has no API for the power limits of the CPU.
result<std::vector<CpuPowerLimits>> cpu_power_limits() {
  return std::unexpected(error{errc::not_supported, "Windows does not report CPU power limits"});
}

// ----- CpuPowerSampler: Energy Meter Interface ----------------------------------------------------------------------

namespace {

namespace emi = internal::emi;

enum class ChannelKind { other, package, cores };

// Intel's RAPL meter names its channels "RAPL_Package0_PKG", "RAPL_Package0_PP0" (cores), "RAPL_Package0_PP1"
// (integrated GPU), "RAPL_Package0_DRAM".
ChannelKind classify(std::wstring_view name) {
  std::wstring upper(name);
  std::ranges::transform(upper, upper.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
  if (upper.starts_with(L"RAPL_") && upper.ends_with(L"_PKG")) {
    return ChannelKind::package;
  }
  if (upper.starts_with(L"RAPL_") && upper.ends_with(L"_PP0")) {
    return ChannelKind::cores;
  }
  return ChannelKind::other;
}

struct HandleCloser {
  void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
using unique_handle = std::unique_ptr<void, HandleCloser>;

template <typename T>
bool ioctl(HANDLE device, DWORD code, T* out, DWORD size = sizeof(T)) {
  DWORD returned = 0;
  return DeviceIoControl(device, code, nullptr, 0, out, size, &returned, nullptr) != 0 && returned >= size;
}

// One energy meter device and the kinds of its channels.
struct Meter {
  unique_handle device;
  std::vector<ChannelKind> channels;
  std::vector<emi::ChannelMeasurementData> last;

  // Reads all channels; false on failure.
  bool read(std::vector<emi::ChannelMeasurementData>& data) const {
    data.assign(channels.size(), {});
    const auto size = static_cast<DWORD>(data.size() * sizeof(emi::ChannelMeasurementData));
    DWORD returned = 0;
    return DeviceIoControl(device.get(), emi::ioctl_get_measurement, nullptr, 0, data.data(), size, &returned,
                           nullptr) != 0 &&
           returned >= size;
  }
};

// Channel names of a meter, or nothing if its unit is not picowatt-hours.
std::vector<std::wstring> channel_names(HANDLE device) {
  emi::Version version{};
  emi::MetadataSize size{};
  if (!ioctl(device, emi::ioctl_get_version, &version) || !ioctl(device, emi::ioctl_get_metadata_size, &size) ||
      size.MetadataSize == 0) {
    return {};
  }
  std::vector<std::byte> buffer(size.MetadataSize);
  if (!ioctl(device, emi::ioctl_get_metadata, buffer.data(), size.MetadataSize)) {
    return {};
  }
  const auto name = [](const WCHAR* chars, USHORT bytes) {
    std::wstring_view view(chars, bytes / sizeof(WCHAR));
    return std::wstring(view.substr(0, view.find(L'\0')));
  };
  std::vector<std::wstring> names;
  if (version.EmiVersion == emi::version_v1 && buffer.size() >= offsetof(emi::MetadataV1, MeteredHardwareName)) {
    const auto* metadata = reinterpret_cast<const emi::MetadataV1*>(buffer.data());
    if (metadata->MeasurementUnit == emi::unit_picowatt_hours &&
        offsetof(emi::MetadataV1, MeteredHardwareName) + metadata->MeteredHardwareNameSize <= buffer.size()) {
      names.push_back(name(metadata->MeteredHardwareName, metadata->MeteredHardwareNameSize));
    }
  } else if (version.EmiVersion >= emi::version_v2 && buffer.size() >= offsetof(emi::MetadataV2, Channels)) {
    const auto* metadata = reinterpret_cast<const emi::MetadataV2*>(buffer.data());
    std::size_t offset = offsetof(emi::MetadataV2, Channels);
    for (USHORT i = 0; i < metadata->ChannelCount; ++i) {
      if (offset + offsetof(emi::ChannelV2, ChannelName) > buffer.size()) {
        return {};
      }
      const auto* channel = reinterpret_cast<const emi::ChannelV2*>(buffer.data() + offset);
      if (offset + emi::channel_v2_length(channel->ChannelNameSize) > buffer.size()) {
        return {};
      }
      // a channel in another unit keeps its slot in the measurement data, but is not used
      names.push_back(channel->MeasurementUnit == emi::unit_picowatt_hours
                          ? name(channel->ChannelName, channel->ChannelNameSize)
                          : std::wstring{});
      offset += emi::channel_v2_length(channel->ChannelNameSize);
    }
  }
  return names;
}

// Device paths of all present energy meters.
std::vector<std::wstring> meter_paths() {
  GUID guid = emi::device_energy_meter;
  ULONG length = 0;
  if (CM_Get_Device_Interface_List_SizeW(&length, &guid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS ||
      length <= 1) {
    return {};
  }
  std::vector<WCHAR> list(length);
  if (CM_Get_Device_Interface_ListW(&guid, nullptr, list.data(), length, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) !=
      CR_SUCCESS) {
    return {};
  }
  std::vector<std::wstring> paths;
  for (const WCHAR* path = list.data(); *path != L'\0'; path += std::wcslen(path) + 1) {
    paths.emplace_back(path);
  }
  return paths;
}

}  // namespace

struct CpuPowerSampler::State {
  std::vector<Meter> meters;
  std::optional<error> open_error;  // why a meter could not be opened

  static void add(std::optional<Power>& total, std::optional<Power> power) {
    if (power) {
      total = Power{total.value_or(Power{}).value + power->value};
    }
  }
};

CpuPowerSampler::CpuPowerSampler() : _state(std::make_unique<State>()) {
  for (const auto& path : meter_paths()) {
    unique_handle device(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (device.get() == INVALID_HANDLE_VALUE) {
      device.release();
      _state->open_error = internal::last_error("energy meter device");
      continue;
    }
    Meter meter{.device = std::move(device), .channels = {}, .last = {}};
    for (const auto& name : channel_names(meter.device.get())) {
      meter.channels.push_back(classify(name));
    }
    if (std::ranges::any_of(meter.channels, [](ChannelKind kind) { return kind != ChannelKind::other; }) &&
        meter.read(meter.last)) {
      _state->meters.push_back(std::move(meter));
    }
  }
}

CpuPowerSampler::CpuPowerSampler(CpuPowerSampler&&) noexcept = default;
CpuPowerSampler& CpuPowerSampler::operator=(CpuPowerSampler&&) noexcept = default;
CpuPowerSampler::~CpuPowerSampler() = default;

result<CpuPower> CpuPowerSampler::sample() {
  if (!_state) {
    return std::unexpected(error{errc::not_supported, "moved-from CpuPowerSampler"});
  }
  if (_state->meters.empty()) {
    if (_state->open_error) {
      return std::unexpected(*_state->open_error);
    }
    return std::unexpected(error{errc::not_supported, "no CPU energy meter (Energy Meter Interface)"});
  }
  CpuPower power;
  std::vector<emi::ChannelMeasurementData> data;
  for (auto& meter : _state->meters) {
    if (!meter.read(data)) {
      return std::unexpected(internal::last_error("energy meter measurement"));
    }
    for (std::size_t i = 0; i < meter.channels.size(); ++i) {
      const auto& before = meter.last[i];
      const auto& after = data[i];
      if (meter.channels[i] == ChannelKind::other || after.AbsoluteTime <= before.AbsoluteTime ||
          after.AbsoluteEnergy < before.AbsoluteEnergy) {
        continue;
      }
      // pWh per 100 ns: 1 pWh = 3.6e-9 J, 100 ns = 1e-7 s -> W = 0.036 * pWh / ticks; uW = 36000 * pWh / ticks
      const double microwatts = 36000.0 * static_cast<double>(after.AbsoluteEnergy - before.AbsoluteEnergy) /
                                static_cast<double>(after.AbsoluteTime - before.AbsoluteTime);
      const Power value{static_cast<std::uint64_t>(microwatts)};
      State::add(meter.channels[i] == ChannelKind::package ? power.package : power.cores, value);
    }
    meter.last = data;
  }
  return power;
}

result<std::vector<Hertz>> cpu_frequencies() {
  return internal::processor_power_information().transform([](const auto& processors) {
    return std::ranges::to<std::vector>(processors |
                                        std::views::transform([](const internal::ProcessorPowerInformation& p) {
                                          return std::uint64_t{p.current_mhz} * FrequencyUnit::MHz;
                                        }));
  });
}

}  // namespace hwinfo

#endif  // HWINFO_WINDOWS
