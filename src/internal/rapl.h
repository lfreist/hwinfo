// Copyright Leon Freist
// Author Leon Freist <freist@informatik.uni-freiburg.de>

// Intel / AMD RAPL (running average power limit) through the Linux powercap sysfs interface.
// The pure functions at the top hold the logic and are unit tested; the rest reads sysfs.
// Not part of the public API.

#pragma once

#include <hwinfo/error.h>
#include <hwinfo/units.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "internal/file.h"

namespace hwinfo::internal::rapl {

// ----- Logic --------------------------------------------------------------------------------------------------------

// Whether a powercap directory is a top level zone of the interface: "intel-rapl:0" with prefix "intel-rapl:", but not
// the subzone "intel-rapl:0:1" or a zone of another interface ("intel-rapl-mmio:0").
inline bool is_top_level(std::string_view filename, std::string_view prefix) {
  if (!filename.starts_with(prefix)) {
    return false;
  }
  const auto rest = filename.substr(prefix.size());
  return !rest.empty() && std::ranges::all_of(rest, [](char c) { return c >= '0' && c <= '9'; });
}

// Socket of a package zone: "package-1" and "package-1-die-0" -> 1.
inline std::optional<std::uint32_t> socket(std::string_view name) {
  if (!name.starts_with("package-")) {
    return std::nullopt;
  }
  name.remove_prefix(8);
  name = name.substr(0, name.find('-'));
  auto value = parse<std::uint32_t>(name);
  return value ? std::optional(*value) : std::nullopt;
}

// Sum of the values of the zones of one socket (one zone per die), or nullopt if any zone lacks the value.
inline std::optional<Power> sum(const std::vector<std::optional<Power>>& values) {
  std::uint64_t total = 0;
  for (const auto& value : values) {
    if (!value) {
      return std::nullopt;
    }
    total += value->value;
  }
  return values.empty() ? std::nullopt : std::optional(Power{total});
}

// A limit set through both MSR and MMIO: the lower one is in effect.
inline std::optional<Power> effective_limit(std::optional<Power> msr, std::optional<Power> mmio) {
  if (msr && mmio) {
    return std::min(*msr, *mmio);
  }
  return msr ? msr : mmio;
}

// Energy (uJ) consumed between two readings of a counter that wraps at `range`; nullopt if it cannot be told.
inline std::optional<std::uint64_t> energy_delta(std::uint64_t last, std::uint64_t now,
                                                 std::optional<std::uint64_t> range) {
  if (now >= last) {
    return now - last;
  }
  if (range && *range >= last) {
    return *range - last + now;  // wrapped around (once)
  }
  return std::nullopt;
}

// Average power of `microjoules` over `microseconds`.
inline std::optional<Power> average_power(std::uint64_t microjoules, std::uint64_t microseconds) {
  if (microseconds == 0) {
    return std::nullopt;
  }
  return Power{microjoules * 1'000'000 / microseconds};  // uJ / us = W -> uW
}

// ----- sysfs --------------------------------------------------------------------------------------------------------

namespace fs = std::filesystem;

inline const fs::path powercap = "/sys/class/powercap";

struct Zone {
  fs::path path;
  std::string name;  // "package-0", "package-0-die-1", "core", "uncore", "dram", "psys"
};

// A package (or die) zone with its subzones ("intel-rapl:N:M").
struct Package {
  Zone zone;
  std::vector<Zone> subzones;
};

// The package zones of an interface ("intel-rapl" = MSR, "intel-rapl-mmio" = MMIO), sorted by path. Platform zones
// ("psys") are skipped.
inline std::vector<Package> packages(std::string_view interface = "intel-rapl") {
  const std::string prefix = std::string(interface) + ":";
  std::vector<Package> result;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(powercap, ec)) {
    const auto filename = entry.path().filename().string();
    if (!is_top_level(filename, prefix)) {
      continue;
    }
    auto name = read_attribute(entry.path() / "name");
    if (!name || !name->starts_with("package")) {
      continue;
    }
    Package package{.zone = {entry.path(), std::move(*name)}, .subzones = {}};
    for (const auto& sub : fs::directory_iterator(entry.path(), ec)) {
      if (sub.path().filename().string().starts_with(filename + ":")) {
        if (auto sub_name = read_attribute(sub.path() / "name")) {
          package.subzones.push_back({sub.path(), std::move(*sub_name)});
        }
      }
    }
    std::ranges::sort(package.subzones, {}, &Zone::path);
    result.push_back(std::move(package));
  }
  std::ranges::sort(result, {}, [](const Package& p) { return p.zone.path; });
  return result;
}

// The constraint of a zone with the given name ("long_term", "short_term", "peak_power"), if set.
inline std::optional<Power> constraint(const fs::path& zone, std::string_view name,
                                       std::string_view attribute = "power_limit_uw") {
  for (int i = 0; i < 8; ++i) {
    const auto prefix = "constraint_" + std::to_string(i) + "_";
    const auto constraint_name = read_attribute(zone / (prefix + "name"));
    if (!constraint_name) {
      break;
    }
    if (*constraint_name == name) {
      const auto value = read_number_attribute<std::uint64_t>(zone / (prefix + std::string(attribute)));
      return value && *value > 0 ? std::optional(Power{*value}) : std::nullopt;
    }
  }
  return std::nullopt;
}

// TDP and power limits of one socket.
struct SocketPower {
  std::optional<Power> tdp;
  std::optional<Power> sustained;  // PL1
  std::optional<Power> burst;      // PL2
  std::optional<Power> peak;       // PL4
};

// TDP and power limits of all sockets with RAPL zones, by socket.
inline std::map<std::uint32_t, SocketPower> socket_power() {
  struct Zones {
    std::vector<const Package*> msr;
    std::vector<const Package*> mmio;
  };
  const auto msr = packages("intel-rapl");
  const auto mmio = packages("intel-rapl-mmio");
  std::map<std::uint32_t, Zones> sockets;
  for (const auto& package : msr) {
    if (const auto id = socket(package.zone.name)) {
      sockets[*id].msr.push_back(&package);
    }
  }
  for (const auto& package : mmio) {
    if (const auto id = socket(package.zone.name)) {
      sockets[*id].mmio.push_back(&package);
    }
  }
  const auto values = [](const std::vector<const Package*>& zones, auto get) {
    std::vector<std::optional<Power>> result;
    for (const auto* zone : zones) {
      result.push_back(get(zone->zone.path));
    }
    return sum(result);
  };
  std::map<std::uint32_t, SocketPower> result;
  for (const auto& [id, zones] : sockets) {
    const auto limit = [&](std::string_view name, bool check_enabled) {
      // `enabled` is the enable bit of PL1; PL2 and PL4 have their own (not exposed) or none
      const auto get = [&](const fs::path& zone) -> std::optional<Power> {
        if (check_enabled && read_attribute(zone / "enabled") != "1") {
          return std::nullopt;
        }
        return constraint(zone, name);
      };
      return effective_limit(values(zones.msr, get), values(zones.mmio, get));
    };
    result[id] = SocketPower{
        // the maximum of the sustained limit is the package's thermal spec power (MSR_PKG_POWER_INFO)
        .tdp = values(zones.msr, [](const fs::path& zone) { return constraint(zone, "long_term", "max_power_uw"); }),
        .sustained = limit("long_term", true),
        .burst = limit("short_term", false),
        .peak = limit("peak_power", false),
    };
  }
  return result;
}

// Average power from the energy counter of a zone (energy_uj, wrapping at max_energy_range_uj).
class EnergyMeter {
 public:
  explicit EnergyMeter(fs::path zone)
      : _counter(zone / "energy_uj"), _range(read_number_attribute<std::uint64_t>(zone / "max_energy_range_uj")) {}

  // Reads the counter. Returns the average power since the previous successful reading (nullopt for the first one),
  // or the error of reading the counter (permission_denied for non-root users).
  result<std::optional<Power>> sample(std::uint64_t now_us) {
    const auto energy = read_number<std::uint64_t>(_counter);
    if (!energy) {
      return std::unexpected(energy.error());
    }
    std::optional<Power> power;
    if (_last && now_us > _last_us) {
      if (const auto delta = energy_delta(*_last, *energy, _range)) {
        power = average_power(*delta, now_us - _last_us);
      }
    }
    _last = *energy;
    _last_us = now_us;
    return power;
  }

 private:
  fs::path _counter;
  std::optional<std::uint64_t> _range;
  std::optional<std::uint64_t> _last;
  std::uint64_t _last_us = 0;
};

}  // namespace hwinfo::internal::rapl
