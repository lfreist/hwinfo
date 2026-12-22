#pragma once

#include <hwinfo/gpu.h>

#include <cstddef>
#include <optional>
#include <span>

namespace hwinfo::internal::gpu {

// A PCI model ID can be shared by multiple cards. Only use a unique location
// for telemetry, so missing or incomplete enumeration cannot misattribute it.
inline std::optional<std::size_t> match_adlx_gpu(const PciDevice& target,
                                                std::span<const PciDevice> candidates) {
  if (!target.address) return std::nullopt;
  std::optional<std::size_t> address_match;
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    const auto& candidate = candidates[i];
    if (candidate.vendor_id != target.vendor_id || candidate.device_id != target.device_id) continue;
    if (candidate.address && *target.address == *candidate.address) {
      if (address_match) return std::nullopt;
      address_match = i;
    }
  }
  return address_match;
}

}  // namespace hwinfo::internal::gpu
