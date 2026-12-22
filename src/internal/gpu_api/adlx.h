// Copyright Leon Freist
// Author Leon Freist <freist@informatik.uni-freiburg.de>

// The subset of AMD's Device Library eXtra (ADLX) used by hwinfo, for loading amdadlx64.dll at runtime.
// ADLX is a set of COM-like interfaces: each object starts with a pointer to its table of functions. The tables
// below mirror the C declarations (the `#else` branch of `__cplusplus`) of the ADLX SDK headers ISystem.h,
// ISystem2.h and IPerformanceMonitoring.h (adlx_bool aside), up to the last function hwinfo calls; entries hwinfo does
// not call are `void*` placeholders that keep the positions. Interfaces only grow at the end, so this stays valid for
// newer drivers. Windows only. Not part of the public API.

#pragma once

#include <hwinfo/platform.h>

#include <cstddef>
#include <cstdint>

#ifdef HWINFO_WINDOWS
#define HWINFO_ADLX_STD __stdcall
#define HWINFO_ADLX_CDECL __cdecl
#else
#define HWINFO_ADLX_STD
#define HWINFO_ADLX_CDECL
#endif

namespace hwinfo::internal::adlx {

using ADLX_RESULT = int;
// The C declarations use uint8_t, the SDK's C++ declarations bool: both are one byte with 0 / 1 values.
using adlx_bool = bool;

constexpr ADLX_RESULT ADLX_OK = 0;
constexpr ADLX_RESULT ADLX_ALREADY_ENABLED = 1;
constexpr ADLX_RESULT ADLX_ALREADY_INITIALIZED = 2;

inline bool succeeded(ADLX_RESULT result) {
  return result == ADLX_OK || result == ADLX_ALREADY_ENABLED || result == ADLX_ALREADY_INITIALIZED;
}

constexpr int GPUTYPE_INTEGRATED = 1;
constexpr int GPUTYPE_DISCRETE = 2;

constexpr const wchar_t* IID_IADLXGPU2 = L"IADLXGPU2";

struct ADLX_LUID {
  std::uint32_t lowPart;  // adlx_ulong: unsigned long, 32 bits on Windows
  std::int32_t highPart;  // adlx_long
};

struct IADLXGPU;
struct IADLXGPU2;
struct IADLXGPUList;
struct IADLXGPUMetrics;
struct IADLXPerformanceMonitoringServices;
struct IADLXSystem;

template <typename Self>
using Acquire_t = long(HWINFO_ADLX_STD*)(Self* self);
template <typename Self>
using QueryInterface_t = ADLX_RESULT(HWINFO_ADLX_STD*)(Self* self, const wchar_t* interface_id, void** object);
template <typename Self, typename T>
using Get_t = ADLX_RESULT(HWINFO_ADLX_STD*)(Self* self, T* value);

// IADLXSystem is a singleton without reference counting.
struct IADLXSystemVtbl {
  void* GetHybridGraphicsType;
  ADLX_RESULT(HWINFO_ADLX_STD* GetGPUs)(IADLXSystem* self, IADLXGPUList** gpus);
  QueryInterface_t<IADLXSystem> QueryInterface;
  void* GetDisplaysServices;
  void* GetDesktopsServices;
  void* GetGPUsChangedHandling;
  void* EnableLog;
  void* Get3DSettingsServices;
  void* GetGPUTuningServices;
  ADLX_RESULT(HWINFO_ADLX_STD* GetPerformanceMonitoringServices)
  (IADLXSystem* self, IADLXPerformanceMonitoringServices** services);
};

struct IADLXGPUListVtbl {
  Acquire_t<IADLXGPUList> Acquire;
  Acquire_t<IADLXGPUList> Release;
  QueryInterface_t<IADLXGPUList> QueryInterface;
  unsigned int(HWINFO_ADLX_STD* Size)(IADLXGPUList* self);
  void* Empty;
  void* Begin;
  void* End;
  void* At;
  void* Clear;
  void* Remove_Back;
  void* Add_Back;
  ADLX_RESULT(HWINFO_ADLX_STD* At_GPUList)(IADLXGPUList* self, unsigned int location, IADLXGPU** gpu);
};

// IADLXGPU, extended by IADLXGPU1 and IADLXGPU2 (ADLX 1.2+): one table, the interfaces only append to it.
struct IADLXGPU2Vtbl {
  Acquire_t<IADLXGPU> Acquire;
  Acquire_t<IADLXGPU> Release;
  QueryInterface_t<IADLXGPU> QueryInterface;
  Get_t<IADLXGPU, const char*> VendorId;  // "1002"
  void* ASICFamilyType;
  Get_t<IADLXGPU, int> Type;  // ADLX_GPU_TYPE
  void* IsExternal;
  Get_t<IADLXGPU, const char*> Name;
  void* DriverPath;
  Get_t<IADLXGPU, const char*> PNPString;
  void* HasDesktops;
  void* TotalVRAM;
  void* VRAMType;
  void* BIOSInfo;
  Get_t<IADLXGPU, const char*> DeviceId;  // "744C"
  void* RevisionId;
  void* SubSystemId;
  void* SubSystemVendorId;
  void* UniqueId;
  // IADLXGPU1
  void* PCIBusType;
  void* PCIBusLaneWidth;
  void* MultiGPUMode;
  void* ProductName;
  // IADLXGPU2
  Get_t<IADLXGPU, adlx_bool> IsPowerOff;
  void* PowerOn;
  void* StartPowerOff;
  void* AbortPowerOff;
  void* IsSupportedApplicationList;
  void* GetApplications;
  void* AMDSoftwareReleaseDate;
  void* AMDSoftwareEdition;
  void* AMDSoftwareVersion;
  void* DriverVersion;
  void* AMDWindowsDriverVersion;
  Get_t<IADLXGPU, ADLX_LUID> LUID;
};

// Number of functions of IADLXGPU; the entries from there on only exist on objects that support IADLXGPU2.
constexpr std::size_t IADLXGPU_function_count = 19;

struct IADLXPerformanceMonitoringServicesVtbl {
  Acquire_t<IADLXPerformanceMonitoringServices> Acquire;
  Acquire_t<IADLXPerformanceMonitoringServices> Release;
  QueryInterface_t<IADLXPerformanceMonitoringServices> QueryInterface;
  void* GetSamplingIntervalRange;
  void* SetSamplingInterval;
  void* GetSamplingInterval;
  void* GetMaxPerformanceMetricsHistorySizeRange;
  void* SetMaxPerformanceMetricsHistorySize;
  void* GetMaxPerformanceMetricsHistorySize;
  void* ClearPerformanceMetricsHistory;
  void* GetCurrentPerformanceMetricsHistorySize;
  void* StartPerformanceMetricsTracking;
  void* StopPerformanceMetricsTracking;
  void* GetAllMetricsHistory;
  void* GetGPUMetricsHistory;
  void* GetSystemMetricsHistory;
  void* GetFPSHistory;
  void* GetCurrentAllMetrics;
  ADLX_RESULT(HWINFO_ADLX_STD* GetCurrentGPUMetrics)
  (IADLXPerformanceMonitoringServices* self, IADLXGPU* gpu, IADLXGPUMetrics** metrics);
};

struct IADLXGPUMetricsVtbl {
  Acquire_t<IADLXGPUMetrics> Acquire;
  Acquire_t<IADLXGPUMetrics> Release;
  QueryInterface_t<IADLXGPUMetrics> QueryInterface;
  void* TimeStamp;
  Get_t<IADLXGPUMetrics, double> GPUUsage;        // percent
  Get_t<IADLXGPUMetrics, int> GPUClockSpeed;      // MHz
  Get_t<IADLXGPUMetrics, int> GPUVRAMClockSpeed;  // MHz
  Get_t<IADLXGPUMetrics, double> GPUTemperature;  // degrees Celsius
  void* GPUHotspotTemperature;
  Get_t<IADLXGPUMetrics, double> GPUPower;            // W, the GPU chip (ASIC)
  Get_t<IADLXGPUMetrics, double> GPUTotalBoardPower;  // W, the whole board
  void* GPUFanSpeed;
  Get_t<IADLXGPUMetrics, int> GPUVRAM;  // MB in use
};

struct IADLXSystem {
  const IADLXSystemVtbl* pVtbl;
};
struct IADLXGPUList {
  const IADLXGPUListVtbl* pVtbl;
};
struct IADLXGPU {
  const IADLXGPU2Vtbl* pVtbl;  // valid up to IADLXGPU_function_count unless the object supports IADLXGPU2
};
struct IADLXPerformanceMonitoringServices {
  const IADLXPerformanceMonitoringServicesVtbl* pVtbl;
};
struct IADLXGPUMetrics {
  const IADLXGPUMetricsVtbl* pVtbl;
};

using ADLXQueryFullVersion_t = ADLX_RESULT(HWINFO_ADLX_CDECL*)(std::uint64_t* full_version);
using ADLXInitialize_t = ADLX_RESULT(HWINFO_ADLX_CDECL*)(std::uint64_t version, IADLXSystem** system);

// Positions of the used functions in their tables, as in the SDK headers (checked against them).
constexpr std::size_t slot(std::size_t offset) { return offset / sizeof(void*); }
static_assert(slot(offsetof(IADLXSystemVtbl, GetGPUs)) == 1);
static_assert(slot(offsetof(IADLXSystemVtbl, GetPerformanceMonitoringServices)) == 9);
static_assert(slot(offsetof(IADLXGPUListVtbl, Size)) == 3);
static_assert(slot(offsetof(IADLXGPUListVtbl, At_GPUList)) == 11);
static_assert(slot(offsetof(IADLXGPU2Vtbl, VendorId)) == 3);
static_assert(slot(offsetof(IADLXGPU2Vtbl, Type)) == 5);
static_assert(slot(offsetof(IADLXGPU2Vtbl, Name)) == 7);
static_assert(slot(offsetof(IADLXGPU2Vtbl, DeviceId)) == 14);
static_assert(slot(offsetof(IADLXGPU2Vtbl, PCIBusType)) == IADLXGPU_function_count);
static_assert(slot(offsetof(IADLXGPU2Vtbl, IsPowerOff)) == 23);
static_assert(slot(offsetof(IADLXGPU2Vtbl, LUID)) == 34);
static_assert(slot(offsetof(IADLXPerformanceMonitoringServicesVtbl, GetCurrentGPUMetrics)) == 18);
static_assert(slot(offsetof(IADLXGPUMetricsVtbl, GPUUsage)) == 4);
static_assert(slot(offsetof(IADLXGPUMetricsVtbl, GPUTemperature)) == 7);
static_assert(slot(offsetof(IADLXGPUMetricsVtbl, GPUPower)) == 9);
static_assert(slot(offsetof(IADLXGPUMetricsVtbl, GPUTotalBoardPower)) == 10);
static_assert(slot(offsetof(IADLXGPUMetricsVtbl, GPUVRAM)) == 12);
static_assert(sizeof(ADLX_LUID) == 8);

}  // namespace hwinfo::internal::adlx

#undef HWINFO_ADLX_STD
#undef HWINFO_ADLX_CDECL
