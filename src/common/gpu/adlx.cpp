// Copyright Leon Freist
// Author Leon Freist <freist@informatik.uni-freiburg.de>

// ADLX backend: AMD's driver library on Windows (ships with AMD Software: Adrenalin Edition). Live metrics of AMD GPUs
// (power, temperature, clocks), which Windows itself does not report. ADLX reports the power limit only as a
// percentage of an undisclosed default, so hwinfo reports none.

#include <hwinfo/platform.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "internal/gpu.h"
#include "internal/gpu_backend.h"
#include "internal/gpu_monitor.h"

#ifdef HWINFO_WINDOWS

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

#include "internal/dynamic_library.h"
#include "internal/gpu_api/adlx.h"
#include "internal/strings.h"

namespace hwinfo::internal::gpu {

namespace {

using namespace internal::adlx;

// The process wide ADLX system, initialized on first use and never terminated; nullptr if ADLX is not available.
IADLXSystem* adlx_system() {
  static IADLXSystem* const system = []() -> IADLXSystem* {
#ifdef _WIN64
    const auto lib = DynamicLibrary::open({"amdadlx64.dll"});
#else
    const auto lib = DynamicLibrary::open({"amdadlx32.dll"});
#endif
    ADLXQueryFullVersion_t query_version = nullptr;
    ADLXInitialize_t initialize = nullptr;
    std::uint64_t version = 0;
    // initialize with the version of the installed library: the tables used here exist in every version
    if (!lib.load(query_version, "ADLXQueryFullVersion") || !lib.load(initialize, "ADLXInitialize") ||
        !succeeded(query_version(&version))) {
      return nullptr;
    }
    IADLXSystem* result = nullptr;
    return succeeded(initialize(version, &result)) ? result : nullptr;
  }();
  return system;
}

// Owning reference to an ADLX interface (Release on destruction).
template <typename T>
class Ref {
 public:
  Ref() = default;
  explicit Ref(T* p) : _p(p) {}
  Ref(const Ref&) = delete;
  Ref& operator=(const Ref&) = delete;
  Ref(Ref&& other) noexcept : _p(std::exchange(other._p, nullptr)) {}
  Ref& operator=(Ref&& other) noexcept {
    std::swap(_p, other._p);
    return *this;
  }
  ~Ref() {
    if (_p != nullptr) {
      _p->pVtbl->Release(_p);
    }
  }
  T* get() const { return _p; }
  T** put() { return &_p; }
  explicit operator bool() const { return _p != nullptr; }

 private:
  T* _p = nullptr;
};

std::optional<std::string> string(IADLXGPU* gpu, Get_t<IADLXGPU, const char*> fn) {
  const char* value = nullptr;
  if (fn == nullptr || !succeeded(fn(gpu, &value)) || value == nullptr || *value == '\0') {
    return std::nullopt;
  }
  return std::string(value);
}

// "1002", "0x1002" -> 0x1002
std::optional<std::uint16_t> hex_id(const std::optional<std::string>& s) {
  if (!s) {
    return std::nullopt;
  }
  std::string_view view(*s);
  if (view.starts_with("0x") || view.starts_with("0X")) {
    view.remove_prefix(2);
  }
  const auto value = parse<std::uint16_t>(view, 16);
  return value ? std::optional(*value) : std::nullopt;
}

// The IADLXGPU2 interface of a GPU (same object, extended table), if the driver supports it.
Ref<IADLXGPU> gpu2(IADLXGPU* gpu) {
  Ref<IADLXGPU> result;
  if (!succeeded(gpu->pVtbl->QueryInterface(gpu, IID_IADLXGPU2, reinterpret_cast<void**>(result.put())))) {
    return {};
  }
  return result;
}

std::optional<Power> watts(double w) {
  return std::isfinite(w) && w > 0 ? std::optional(Power{static_cast<std::uint64_t>(w * 1e6)}) : std::nullopt;
}

Ref<IADLXPerformanceMonitoringServices> performance_services(IADLXSystem* system) {
  Ref<IADLXPerformanceMonitoringServices> services;
  if (!succeeded(system->pVtbl->GetPerformanceMonitoringServices(system, services.put()))) {
    return {};
  }
  return services;
}

// Identity of an ADLX GPU (name, PCI ids, type, LUID). Asks the driver's GPU object only, never the GPU itself: no
// call here wakes up a powered-down GPU.
Gpu identify(IADLXGPU* device) {
  Gpu gpu;
  gpu.name = string(device, device->pVtbl->Name).value_or("");
  const auto vendor_id = hex_id(string(device, device->pVtbl->VendorId));
  const auto device_id = hex_id(string(device, device->pVtbl->DeviceId));
  if (vendor_id && device_id) {
    gpu.pci = PciDevice{.vendor_id = *vendor_id, .device_id = *device_id};
  }
  if (int type = 0; succeeded(device->pVtbl->Type(device, &type))) {
    gpu.type = type == GPUTYPE_INTEGRATED ? GpuType::integrated
               : type == GPUTYPE_DISCRETE ? GpuType::discrete
                                          : GpuType::unknown;
  }
  if (const auto extended = gpu2(device)) {
    if (ADLX_LUID luid{}; succeeded(extended.get()->pVtbl->LUID(extended.get(), &luid))) {
      gpu.luid = std::uint64_t{static_cast<std::uint32_t>(luid.highPart)} << 32 | luid.lowPart;
    }
  }
  return gpu;
}

// Calls fn(IADLXGPU*) for every GPU ADLX knows; stops when fn returns true.
template <typename Fn>
void for_each_gpu(IADLXSystem* system, Fn fn) {
  Ref<IADLXGPUList> list;
  if (!succeeded(system->pVtbl->GetGPUs(system, list.put())) || !list) {
    return;
  }
  const unsigned int count = list.get()->pVtbl->Size(list.get());
  for (unsigned int i = 0; i < count; ++i) {
    Ref<IADLXGPU> gpu;
    if (succeeded(list.get()->pVtbl->At_GPUList(list.get(), i, gpu.put())) && gpu && fn(std::move(gpu))) {
      return;
    }
  }
}

// Live metrics of one GPU.
class AdlxSource final : public StatusSource {
 public:
  AdlxSource(IADLXSystem* system, Ref<IADLXGPU> gpu)
      : _gpu(std::move(gpu)), _gpu2(gpu2(_gpu.get())), _services(performance_services(system)) {}

  void sample(GpuStatus& status) override {
    if (!_services) {
      return;
    }
    if (adlx_bool off = false; _gpu2 && succeeded(_gpu2.get()->pVtbl->IsPowerOff(_gpu2.get(), &off)) && off) {
      return;  // powered down (AMD hybrid graphics): asking for metrics would wake it up
    }
    Ref<IADLXGPUMetrics> metrics;
    if (!succeeded(_services.get()->pVtbl->GetCurrentGPUMetrics(_services.get(), _gpu.get(), metrics.put())) ||
        !metrics) {
      return;
    }
    auto* m = metrics.get();
    if (double percent = 0; succeeded(m->pVtbl->GPUUsage(m, &percent)) && percent >= 0) {
      fill(status.utilization, std::optional(std::min(percent, 100.0) / 100.0));
    }
    if (double celsius = 0; succeeded(m->pVtbl->GPUTemperature(m, &celsius)) && celsius > 0) {
      fill(status.temperature, std::optional(celsius));
    }
    // board power if the GPU reports it, else the chip's power (integrated GPUs)
    if (double w = 0; succeeded(m->pVtbl->GPUTotalBoardPower(m, &w)) && watts(w)) {
      fill(status.power, watts(w));
    } else if (succeeded(m->pVtbl->GPUPower(m, &w))) {
      fill(status.power, watts(w));
    }
    if (int mhz = 0; succeeded(m->pVtbl->GPUClockSpeed(m, &mhz)) && mhz > 0) {
      fill(status.frequency, std::optional(static_cast<std::uint64_t>(mhz) * FrequencyUnit::MHz));
    }
    if (int mhz = 0; succeeded(m->pVtbl->GPUVRAMClockSpeed(m, &mhz)) && mhz > 0) {
      fill(status.memory_frequency, std::optional(static_cast<std::uint64_t>(mhz) * FrequencyUnit::MHz));
    }
    if (int mb = 0; succeeded(m->pVtbl->GPUVRAM(m, &mb)) && mb >= 0) {
      fill(status.memory_used, std::optional(static_cast<std::uint64_t>(mb) * ByteUnit::MiB));
    }
  }

 private:
  Ref<IADLXGPU> _gpu;
  Ref<IADLXGPU> _gpu2;
  Ref<IADLXPerformanceMonitoringServices> _services;
};

}  // namespace

BackendResult adlx_devices() {
  IADLXSystem* system = adlx_system();
  if (system == nullptr) {
    return {};
  }
  BackendResult result;
  for_each_gpu(system, [&](Ref<IADLXGPU> gpu) {
    result.push_back(identify(gpu.get()));
    return false;
  });
  return result;
}

std::unique_ptr<StatusSource> adlx_source(const Gpu& gpu) {
  if (!gpu.pci || gpu.pci->vendor_id != pci_vendor::amd) {
    return nullptr;
  }
  IADLXSystem* system = adlx_system();
  if (system == nullptr) {
    return nullptr;
  }
  std::unique_ptr<StatusSource> source;
  std::size_t candidates = 0;
  Ref<IADLXGPU> only_candidate;
  for_each_gpu(system, [&](Ref<IADLXGPU> device) {
    const Gpu identity = identify(device.get());
    if (gpu.luid && identity.luid == gpu.luid) {
      source = std::make_unique<AdlxSource>(system, std::move(device));
      return true;
    }
    // without LUID (drivers before ADLX 1.2): by PCI device id, if unambiguous
    if (!identity.luid && identity.pci && identity.pci->device_id == gpu.pci->device_id) {
      ++candidates;
      only_candidate = std::move(device);
    }
    return false;
  });
  if (!source && candidates == 1) {
    source = std::make_unique<AdlxSource>(system, std::move(only_candidate));
  }
  return source;
}

}  // namespace hwinfo::internal::gpu

#else  // ADLX exists on Windows only

namespace hwinfo::internal::gpu {

BackendResult adlx_devices() { return {}; }

std::unique_ptr<StatusSource> adlx_source(const Gpu&) { return nullptr; }

}  // namespace hwinfo::internal::gpu

#endif
