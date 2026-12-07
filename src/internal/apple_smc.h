// Copyright Leon Freist
// Author Leon Freist <freist@informatik.uni-freiburg.de>

// The System Management Controller of Macs, read through the AppleSMC kernel service (no root needed). Its sensor keys
// are undocumented four character codes; on Intel Macs PCPT is the power of the CPU package in watts (an instantaneous
// reading). hwinfo reads no other power keys: their meanings differ between sources.
// Not part of the public API.

#pragma once

#include <hwinfo/platform.h>

#ifdef HWINFO_APPLE

#include <IOKit/IOKitLib.h>
#include <mach/mach.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>
#include <utility>

namespace hwinfo::internal::apple {

namespace smc {

// The parameter block of the AppleSMC user client (SMCParamStruct of the kernel, as used by smcFanControl and others).
struct Version {
  std::uint8_t major;
  std::uint8_t minor;
  std::uint8_t build;
  std::uint8_t reserved;
  std::uint16_t release;
};

struct PLimitData {
  std::uint16_t version;
  std::uint16_t length;
  std::uint32_t cpu_limit;
  std::uint32_t gpu_limit;
  std::uint32_t memory_limit;
};

struct KeyInfo {
  std::uint32_t size;
  std::uint32_t type;  // four character code, e.g. 'flt '
  std::uint8_t attributes;
};

struct Param {
  std::uint32_t key;
  Version version;
  PLimitData limit;
  KeyInfo info;
  std::uint8_t result;
  std::uint8_t status;
  std::uint8_t command;  // data8
  std::uint32_t data32;
  std::uint8_t bytes[32];
};

static_assert(sizeof(Param) == 80);

constexpr std::uint32_t handle_event = 2;  // kSMCHandleYPCEvent: the user client's struct method
constexpr std::uint8_t read_key = 5;       // kSMCReadKey
constexpr std::uint8_t get_key_info = 9;   // kSMCGetKeyInfo

constexpr std::uint32_t four_cc(std::string_view s) {
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    value = value << 8 | static_cast<std::uint8_t>(i < s.size() ? s[i] : ' ');
  }
  return value;
}

// Decodes a value of the SMC's data types: 'flt ' (native float), 'spXY' / 'fpXY' (big endian signed / unsigned fixed
// point with Y fraction bits, hex digit), 'ui8 ' / 'ui16' / 'ui32' (big endian unsigned).
inline std::optional<double> decode(std::uint32_t type, const std::uint8_t* bytes, std::uint32_t size) {
  const auto big_endian = [&](std::uint32_t n) {
    std::uint32_t value = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
      value = value << 8 | bytes[i];
    }
    return value;
  };
  if (type == four_cc("flt ") && size == 4) {
    float value = 0;
    std::memcpy(&value, bytes, sizeof(value));
    return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
  }
  const char prefix[2] = {static_cast<char>(type >> 24), static_cast<char>(type >> 16 & 0xff)};
  const char fraction = static_cast<char>(type & 0xff);
  const auto hex = [](char c) -> int {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
  };
  if (size == 2 && (std::string_view(prefix, 2) == "sp" || std::string_view(prefix, 2) == "fp") && hex(fraction) >= 0) {
    const auto raw = static_cast<std::uint16_t>(big_endian(2));
    const double value = prefix[0] == 's' ? static_cast<double>(static_cast<std::int16_t>(raw)) : raw;
    return value / static_cast<double>(1 << hex(fraction));
  }
  if ((type == four_cc("ui8 ") && size == 1) || (type == four_cc("ui16") && size == 2) ||
      (type == four_cc("ui32") && size == 4)) {
    return static_cast<double>(big_endian(size));
  }
  return std::nullopt;
}

}  // namespace smc

// A connection to the AppleSMC service.
class Smc {
 public:
  Smc() {
    const io_service_t service = IOServiceGetMatchingService(0, IOServiceMatching("AppleSMC"));
    if (service == IO_OBJECT_NULL) {
      return;
    }
    if (IOServiceOpen(service, mach_task_self(), 0, &_connection) != KERN_SUCCESS) {
      _connection = IO_OBJECT_NULL;
    }
    IOObjectRelease(service);
  }
  Smc(const Smc&) = delete;
  Smc& operator=(const Smc&) = delete;
  Smc(Smc&& other) noexcept : _connection(std::exchange(other._connection, IO_OBJECT_NULL)) {}
  Smc& operator=(Smc&& other) noexcept {
    std::swap(_connection, other._connection);
    return *this;
  }
  ~Smc() {
    if (_connection != IO_OBJECT_NULL) {
      IOServiceClose(_connection);
    }
  }

  [[nodiscard]] bool valid() const { return _connection != IO_OBJECT_NULL; }

  // The numeric value of a key; nullopt if the Mac has no such key or its type is unknown.
  [[nodiscard]] std::optional<double> read(std::string_view key) const {
    if (!valid()) {
      return std::nullopt;
    }
    smc::Param input{};
    input.key = smc::four_cc(key);
    input.command = smc::get_key_info;
    smc::Param info{};
    if (!call(input, info) || info.result != 0 || info.info.size == 0 || info.info.size > sizeof(info.bytes)) {
      return std::nullopt;
    }
    input.info.size = info.info.size;
    input.command = smc::read_key;
    smc::Param output{};
    if (!call(input, output) || output.result != 0) {
      return std::nullopt;
    }
    return smc::decode(info.info.type, output.bytes, info.info.size);
  }

  // A power key in watts, if present and plausible (0 W is a valid reading of an idle part).
  [[nodiscard]] std::optional<double> watts(std::string_view key) const {
    const auto value = read(key);
    return value && *value >= 0 && *value < 10000 ? value : std::nullopt;
  }

 private:
  bool call(const smc::Param& input, smc::Param& output) const {
    std::size_t size = sizeof(output);
    return IOConnectCallStructMethod(_connection, smc::handle_event, &input, sizeof(input), &output, &size) ==
           KERN_SUCCESS;
  }

  io_connect_t _connection = IO_OBJECT_NULL;
};

}  // namespace hwinfo::internal::apple

#endif  // HWINFO_APPLE
