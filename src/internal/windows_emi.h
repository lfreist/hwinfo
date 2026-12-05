// Copyright Leon Freist
// Author Leon Freist <freist@informatik.uni-freiburg.de>

// The Energy Meter Interface (EMI) of Windows 10+: energy counters of the platform's power meters (e.g. Intel RAPL),
// read with DeviceIoControl from devices of the GUID_DEVICE_ENERGY_METER interface class.
// Mirrors emi.h of the Windows SDK, which older SDKs and MinGW only declare for some NTDDI_VERSION values.
// Not part of the public API.

#pragma once

#include <hwinfo/platform.h>

#ifdef HWINFO_WINDOWS

#include <windows.h>
#include <winioctl.h>

#include <cstddef>

namespace hwinfo::internal::emi {

// {45BD8344-7ED6-49CF-A440-C276C933B053}
inline constexpr GUID device_energy_meter{0x45bd8344, 0x7ed6, 0x49cf, {0xa4, 0x40, 0xc2, 0x76, 0xc9, 0x33, 0xb0, 0x53}};

inline constexpr DWORD ioctl_get_version = CTL_CODE(FILE_DEVICE_UNKNOWN, 0, METHOD_BUFFERED, FILE_READ_ACCESS);
inline constexpr DWORD ioctl_get_metadata_size = CTL_CODE(FILE_DEVICE_UNKNOWN, 1, METHOD_BUFFERED, FILE_READ_ACCESS);
inline constexpr DWORD ioctl_get_metadata = CTL_CODE(FILE_DEVICE_UNKNOWN, 2, METHOD_BUFFERED, FILE_READ_ACCESS);
inline constexpr DWORD ioctl_get_measurement = CTL_CODE(FILE_DEVICE_UNKNOWN, 3, METHOD_BUFFERED, FILE_READ_ACCESS);

inline constexpr USHORT version_v1 = 1;
inline constexpr USHORT version_v2 = 2;
inline constexpr std::size_t name_max = 16;
inline constexpr int unit_picowatt_hours = 0;  // EmiMeasurementUnitPicowattHours

struct Version {
  USHORT EmiVersion;
};

struct MetadataSize {
  ULONG MetadataSize;
};

struct ChannelMeasurementData {
  ULONGLONG AbsoluteEnergy;  // picowatt-hours, arbitrary zero point
  ULONGLONG AbsoluteTime;    // 100 ns units
};

struct MetadataV1 {
  int MeasurementUnit;  // EMI_MEASUREMENT_UNIT
  WCHAR HardwareOEM[name_max];
  WCHAR HardwareModel[name_max];
  USHORT HardwareRevision;
  USHORT MeteredHardwareNameSize;  // bytes
  WCHAR MeteredHardwareName[1];
};

struct ChannelV2 {
  int MeasurementUnit;     // EMI_MEASUREMENT_UNIT
  USHORT ChannelNameSize;  // bytes
  WCHAR ChannelName[1];
};

struct MetadataV2 {
  WCHAR HardwareOEM[name_max];
  WCHAR HardwareModel[name_max];
  USHORT HardwareRevision;
  USHORT ChannelCount;
  ChannelV2 Channels[1];  // variable size: the next one starts after ChannelName
};

// Size of a ChannelV2 with its name (EMI_CHANNEL_V2_LENGTH).
constexpr std::size_t channel_v2_length(USHORT name_size) { return offsetof(ChannelV2, ChannelName) + name_size; }

static_assert(sizeof(ChannelMeasurementData) == 16);
static_assert(offsetof(MetadataV1, MeteredHardwareName) == 72);
static_assert(offsetof(ChannelV2, ChannelName) == 6);
static_assert(offsetof(MetadataV2, Channels) == 68);

}  // namespace hwinfo::internal::emi

#endif  // HWINFO_WINDOWS
