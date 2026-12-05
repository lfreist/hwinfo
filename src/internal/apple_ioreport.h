// Copyright Leon Freist
// Author Leon Freist <freist@informatik.uni-freiburg.de>

// Energy counters of Apple Silicon from IOReport, the private framework behind powermetrics and Activity Monitor's
// energy figures (readable without root). libIOReport.dylib is loaded at runtime: it has no public header, and Apple
// may change it, in which case EnergyModel silently reports nothing.
// Not part of the public API.

#pragma once

#include <hwinfo/platform.h>

#ifdef HWINFO_APPLE

#include <CoreFoundation/CoreFoundation.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "apple_cf.h"
#include "dynamic_library.h"

namespace hwinfo::internal::apple {

namespace ioreport {

using IOReportSubscriptionRef = CFTypeRef;  // a CF object, released with CFRelease

struct Api {
  CFDictionaryRef (*copy_channels_in_group)(CFStringRef group, CFStringRef subgroup, std::uint64_t, std::uint64_t,
                                            std::uint64_t) = nullptr;
  IOReportSubscriptionRef (*create_subscription)(void*, CFMutableDictionaryRef channels,
                                                 CFMutableDictionaryRef* subscribed, std::uint64_t,
                                                 CFTypeRef) = nullptr;
  CFDictionaryRef (*create_samples)(IOReportSubscriptionRef, CFMutableDictionaryRef subscribed, CFTypeRef) = nullptr;
  CFDictionaryRef (*create_samples_delta)(CFDictionaryRef previous, CFDictionaryRef current, CFTypeRef) = nullptr;
  CFStringRef (*channel_get_channel_name)(CFDictionaryRef channel) = nullptr;
  CFStringRef (*channel_get_unit_label)(CFDictionaryRef channel) = nullptr;
  std::int64_t (*simple_get_integer_value)(CFDictionaryRef channel, std::int32_t) = nullptr;
};

inline const Api* api() {
  static const std::optional<Api> loaded = []() -> std::optional<Api> {
    const auto lib = DynamicLibrary::open({"/usr/lib/libIOReport.dylib", "libIOReport.dylib"});
    Api api;
    if (!lib.load(api.copy_channels_in_group, "IOReportCopyChannelsInGroup") ||
        !lib.load(api.create_subscription, "IOReportCreateSubscription") ||
        !lib.load(api.create_samples, "IOReportCreateSamples") ||
        !lib.load(api.create_samples_delta, "IOReportCreateSamplesDelta") ||
        !lib.load(api.channel_get_channel_name, "IOReportChannelGetChannelName") ||
        !lib.load(api.channel_get_unit_label, "IOReportChannelGetUnitLabel") ||
        !lib.load(api.simple_get_integer_value, "IOReportSimpleGetIntegerValue")) {
      return std::nullopt;
    }
    return api;  // never unloaded
  }();
  return loaded ? &*loaded : nullptr;
}

// Joules per unit of an energy channel: "mJ", "uJ", "nJ".
inline std::optional<double> joules_per_unit(std::string_view unit) {
  if (unit == "mJ") {
    return 1e-3;
  }
  if (unit == "uJ" || unit == "µJ") {
    return 1e-6;
  }
  if (unit == "nJ") {
    return 1e-9;
  }
  return std::nullopt;
}

}  // namespace ioreport

// Average power of the CPU clusters and the GPU from the "Energy Model" channels of IOReport.
class EnergyModel {
 public:
  struct Power {
    std::optional<double> cpu;  // watts
    std::optional<double> gpu;
  };

  // Subscribes to the channels and takes the baseline. Without IOReport or energy channels (Intel Macs), valid() is
  // false.
  EnergyModel() {
    const auto* api = ioreport::api();
    if (api == nullptr) {
      return;
    }
    const cf_ptr<CFDictionaryRef> channels(api->copy_channels_in_group(CFSTR("Energy Model"), nullptr, 0, 0, 0));
    if (!channels) {
      return;
    }
    _channels.reset(
        CFDictionaryCreateMutableCopy(kCFAllocatorDefault, CFDictionaryGetCount(channels.get()), channels.get()));
    CFMutableDictionaryRef subscribed = nullptr;
    if (_channels) {
      _subscription.reset(api->create_subscription(nullptr, _channels.get(), &subscribed, 0, nullptr));
    }
    _subscribed.reset(subscribed);
    if (_subscription && _subscribed) {
      _last.reset(api->create_samples(_subscription.get(), _subscribed.get(), nullptr));
      _last_time = std::chrono::steady_clock::now();
    }
  }

  [[nodiscard]] bool valid() const { return _last != nullptr; }

  // Average power since the previous call (or construction).
  Power sample() {
    Power power;
    const auto* api = ioreport::api();
    if (!valid() || api == nullptr) {
      return power;
    }
    cf_ptr<CFDictionaryRef> current(api->create_samples(_subscription.get(), _subscribed.get(), nullptr));
    const auto now = std::chrono::steady_clock::now();
    if (!current) {
      return power;
    }
    const cf_ptr<CFDictionaryRef> delta(api->create_samples_delta(_last.get(), current.get(), nullptr));
    const double seconds = std::chrono::duration<double>(now - _last_time).count();
    _last = std::move(current);
    _last_time = now;
    if (!delta || seconds <= 0) {
      return power;
    }
    const auto* entries = static_cast<CFArrayRef>(dictionary_value(delta.get(), CFSTR("IOReportChannels")));
    if (entries == nullptr || CFGetTypeID(entries) != CFArrayGetTypeID()) {
      return power;
    }
    for (CFIndex i = 0; i < CFArrayGetCount(entries); ++i) {
      const auto* channel = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(entries, i));
      const auto name = to_string(api->channel_get_channel_name(channel)).value_or("");
      const auto unit = to_string(api->channel_get_unit_label(channel)).and_then(ioreport::joules_per_unit);
      if (!unit) {
        continue;
      }
      const double watts = static_cast<double>(api->simple_get_integer_value(channel, 0)) * *unit / seconds;
      // "CPU Energy" is the sum of the clusters ("DIE_1_CPU Energy" on multi-die chips); cluster channels
      // ("ECPU", "PCPU", "EACC_CPU", ...) would count twice
      if (std::string_view(name).ends_with("CPU Energy")) {
        power.cpu = power.cpu.value_or(0) + watts;
      } else if (std::string_view(name).ends_with("GPU Energy")) {
        power.gpu = power.gpu.value_or(0) + watts;
      }
    }
    return power;
  }

 private:
  cf_ptr<CFMutableDictionaryRef> _channels;
  cf_ptr<CFMutableDictionaryRef> _subscribed;
  cf_ptr<CFTypeRef> _subscription;
  cf_ptr<CFDictionaryRef> _last;
  std::chrono::steady_clock::time_point _last_time;
};

}  // namespace hwinfo::internal::apple

#endif  // HWINFO_APPLE
