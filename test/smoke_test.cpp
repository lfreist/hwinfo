// Copyright Leon Freist
// Authored by Claude (Sonnet 5.5)

// Runs every query on the machine executing the tests. Hardware differs between machines (CI runners are VMs without
// batteries or GPUs), so these tests only check invariants: a query either succeeds with plausible values or reports
// a well-formed error. They never crash.

#include <gtest/gtest.h>
#include <hwinfo/hwinfo.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <thread>

#ifdef __linux__
#include <sched.h>
#endif

using namespace std::chrono_literals;

namespace {

template <typename T>
void expect_value_or_error(const hwinfo::result<T>& r) {
  if (!r) {
    EXPECT_FALSE(r.error().message().empty());
    std::cout << "[          ] query failed: " << r.error().message() << '\n';
  }
}

}  // namespace

#ifdef HWINFO_HAS_CPU
TEST(Smoke, Cpus) {
  const auto cpus = hwinfo::cpus();
  ASSERT_TRUE(cpus) << cpus.error().message();
  ASSERT_FALSE(cpus->empty());
  for (const auto& cpu : *cpus) {
    EXPECT_GT(cpu.physical_cores, 0u);
    EXPECT_GE(cpu.logical_cores, cpu.physical_cores);
    EXPECT_EQ(cpu.cores.size(), cpu.physical_cores);
    EXPECT_FALSE(std::format("{}", cpu).empty());
    for (const auto& core : cpu.cores) {
      if (!core.logical_ids.empty()) {  // empty on macOS
        EXPECT_EQ(core.logical_ids.size(), core.threads);
        EXPECT_TRUE(std::ranges::is_sorted(core.logical_ids));
      }
      // Either all cores of a CPU have a type or none.
      EXPECT_EQ(core.type == hwinfo::CoreType::unknown, cpu.cores.front().type == hwinfo::CoreType::unknown);
      EXPECT_EQ(core.efficiency_class.has_value(), core.type != hwinfo::CoreType::unknown);
    }
    if (cpu.tdp) {
      EXPECT_LT(*cpu.tdp, hwinfo::Power{10'000'000'000});  // 10 kW: anything above is a misread unit
    }
  }
}

TEST(Smoke, CpuPowerLimits) {
  const auto limits = hwinfo::cpu_power_limits();
  if (!limits) {
    EXPECT_EQ(limits.error(), hwinfo::errc::not_supported) << limits.error().message();
    return;
  }
  EXPECT_FALSE(limits->empty());
  for (const auto& socket : *limits) {
    // no order between the limits is guaranteed: firmware may set PL2 below PL1
    for (const auto& power : {socket.sustained, socket.burst, socket.peak}) {
      if (power) {
        EXPECT_LT(*power, hwinfo::Power{10'000'000'000});
      }
    }
  }
}

TEST(Smoke, CpuPowerSampler) {
  hwinfo::CpuPowerSampler sampler;
  std::this_thread::sleep_for(100ms);
  const auto power = sampler.sample();
  if (!power) {
    // no counters (VMs, most ARM boards), or counters for root only (Linux)
    EXPECT_TRUE(power.error() == hwinfo::errc::not_supported || power.error() == hwinfo::errc::permission_denied)
        << power.error().message();
    return;
  }
  if (power->package) {
    EXPECT_LT(*power->package, hwinfo::Power{2'000'000'000});  // 2 kW
  }
  if (power->package && power->cores) {
    EXPECT_LE(*power->cores, *power->package);
  }
  hwinfo::CpuPowerSampler moved = std::move(sampler);
  EXPECT_TRUE(moved.sample());
}

#ifdef __linux__
// logical_ids are the numbers sched_setaffinity takes: a thread pinned to one of them runs on exactly that CPU.
TEST(Smoke, LogicalIdsArePinnable) {
  const auto cpus = hwinfo::cpus();
  ASSERT_TRUE(cpus) << cpus.error().message();
  cpu_set_t allowed;
  ASSERT_EQ(sched_getaffinity(0, sizeof(allowed), &allowed), 0);
  std::thread([&] {
    for (const auto& cpu : *cpus) {
      for (const auto& core : cpu.cores) {
        for (const std::uint32_t id : core.logical_ids) {
          if (!CPU_ISSET(id, &allowed)) {
            continue;  // e.g. restricted by a container's cpuset
          }
          cpu_set_t set;
          CPU_ZERO(&set);
          CPU_SET(id, &set);
          ASSERT_EQ(sched_setaffinity(0, sizeof(set), &set), 0) << "cpu " << id;
          EXPECT_EQ(sched_getcpu(), static_cast<int>(id));
        }
      }
    }
  }).join();
}
#endif

TEST(Smoke, CpuVulnerabilities) {
  const auto vulnerabilities = hwinfo::cpu_vulnerabilities();
#ifdef HWINFO_APPLE
  ASSERT_FALSE(vulnerabilities);
  EXPECT_EQ(vulnerabilities.error(), hwinfo::errc::not_supported);
#else
  expect_value_or_error(vulnerabilities);
  for (const auto& vulnerability : vulnerabilities.value_or(std::vector<hwinfo::CpuVulnerability>{})) {
    EXPECT_FALSE(vulnerability.name.empty());
  }
  EXPECT_TRUE(std::ranges::is_sorted(vulnerabilities.value_or(std::vector<hwinfo::CpuVulnerability>{}), {},
                                     &hwinfo::CpuVulnerability::name));
#endif
}

TEST(Smoke, PowerProfile) {
  const auto profile = hwinfo::power_profile();
  ASSERT_TRUE(profile) << profile.error().message();
  EXPECT_TRUE(std::ranges::is_sorted(profile->governors));
  EXPECT_TRUE(std::ranges::is_sorted(profile->energy_preferences));
}

TEST(Smoke, CpuSampler) {
  hwinfo::CpuSampler sampler;
  std::this_thread::sleep_for(50ms);
  const auto load = sampler.sample();
  ASSERT_TRUE(load) << load.error().message();
  EXPECT_GE(load->total, 0.0);
  EXPECT_LE(load->total, 1.0);
  EXPECT_FALSE(load->per_thread.empty());
  for (const double u : load->per_thread) {
    EXPECT_GE(u, 0.0);
    EXPECT_LE(u, 1.0);
  }
  const auto frequencies = hwinfo::cpu_frequencies();
  expect_value_or_error(frequencies);
#ifdef __linux__
  if (frequencies) {
    EXPECT_EQ(frequencies->size(), load->per_thread.size());  // both indexed by OS CPU number
  }
#endif
}
#endif

#ifdef HWINFO_HAS_RAM
TEST(Smoke, Memory) {
  const auto memory = hwinfo::memory();
  ASSERT_TRUE(memory) << memory.error().message();
  EXPECT_GT(memory->total.value, 0u);

  const auto usage = hwinfo::memory_usage();
  ASSERT_TRUE(usage) << usage.error().message();
  EXPECT_LE(usage->free, usage->total);
  EXPECT_LE(usage->available, usage->total);
}
#endif

#ifdef HWINFO_HAS_OS
TEST(Smoke, Os) {
  const auto os = hwinfo::os();
  ASSERT_TRUE(os) << os.error().message();
  EXPECT_FALSE(os->name.empty());
  EXPECT_TRUE(os->bits == 32 || os->bits == 64);
#if defined(HWINFO_WINDOWS)
  EXPECT_EQ(os->family, hwinfo::OsFamily::windows);
#elif defined(HWINFO_APPLE)
  EXPECT_EQ(os->family, hwinfo::OsFamily::macos);
#elif defined(__linux__)
  EXPECT_EQ(os->family, hwinfo::OsFamily::linux_);
#endif
}

TEST(Smoke, Virtualization) {
  const auto virtualization = hwinfo::virtualization();
  ASSERT_TRUE(virtualization) << virtualization.error().message();
}

TEST(Smoke, ResourceLimits) {
  const auto limits = hwinfo::resource_limits();
  ASSERT_TRUE(limits) << limits.error().message();
  EXPECT_FALSE(limits->allowed_cpus.empty());
  EXPECT_TRUE(std::ranges::is_sorted(limits->allowed_cpus));
  if (limits->cpu_quota) {
    EXPECT_GT(*limits->cpu_quota, 0.0);
  }
}
#endif

#ifdef HWINFO_HAS_DISK
TEST(Smoke, Disks) {
  const auto disks = hwinfo::disks();
  expect_value_or_error(disks);
  for (const auto& disk : disks.value_or(std::vector<hwinfo::Disk>{})) {
    for (const auto& mount_point : disk.mount_points) {
      expect_value_or_error(hwinfo::disk_space(mount_point.path));
    }
  }
}

TEST(Smoke, MountPointOf) {
  const auto here = hwinfo::mount_point_of(std::filesystem::current_path());
  ASSERT_TRUE(here) << here.error().message();
  EXPECT_FALSE(here->path.empty());
  EXPECT_TRUE(here->space_id);
  // the mount point is contained in itself
  const auto self = hwinfo::mount_point_of(here->path);
  ASSERT_TRUE(self) << self.error().message();
  EXPECT_EQ(self->path, here->path);
  EXPECT_EQ(self->space_id, here->space_id);

  const auto missing = hwinfo::mount_point_of("/this/path/does/not/exist");
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error(), hwinfo::errc::not_found);
}
#endif

TEST(Smoke, DiskSpaceOfMissingPathIsAnError) {
  const auto space = hwinfo::disk_space("/this/path/does/not/exist");
  ASSERT_FALSE(space);
  EXPECT_EQ(space.error(), hwinfo::errc::not_found);
}

#ifdef HWINFO_HAS_GPU
TEST(Smoke, GpusWithoutVendorLibraries) {
  const auto gpus = hwinfo::gpus(hwinfo::GpuQuery::os_only());
  expect_value_or_error(gpus);
  if (gpus) {
    for (const auto& gpu : *gpus) {
      EXPECT_TRUE(gpu.compute_apis.empty());
#ifdef __linux__
      if (gpu.driver) {  // module version, or the kernel release for in-tree drivers
        EXPECT_TRUE(gpu.driver_version) << *gpu.driver;
      }
#endif
    }
    // DRM cards and PCI display controllers without a card are enumerated separately: no GPU twice
    for (auto a = gpus->begin(); a != gpus->end(); ++a) {
      for (auto b = std::next(a); b != gpus->end(); ++b) {
        if (a->pci && b->pci && a->pci->address) {
          EXPECT_NE(a->pci->address, b->pci->address);
        }
      }
    }
  }
}

#ifdef __linux__
TEST(Smoke, NvmlSamplerMatchesUuidWithoutPci) {
  if (!std::filesystem::exists("/sys/class/drm")) {
    const auto os_only = hwinfo::gpus(hwinfo::GpuQuery::os_only());
    ASSERT_TRUE(os_only) << os_only.error().message();
    EXPECT_TRUE(os_only->empty());
  }
  const auto gpus = hwinfo::gpus({.nvml = true, .cuda = false, .level_zero = false, .opencl = false});
  ASSERT_TRUE(gpus) << gpus.error().message();
  const auto it = std::ranges::find_if(*gpus, [](const hwinfo::Gpu& gpu) {
    return gpu.uuid && (gpu.vendor == "NVIDIA" || (gpu.pci && gpu.pci->vendor_id == 0x10de));
  });
  if (it == gpus->end()) {
    GTEST_SKIP() << "No NVML GPU with a UUID available";
  }
  auto gpu = *it;
  gpu.vendor = "NVIDIA";
  gpu.pci.reset();
  hwinfo::GpuSampler sampler(gpu, {.nvml = true, .cuda = false, .level_zero = false, .opencl = false});
  const auto status = sampler.sample();
  EXPECT_TRUE(status) << (status ? "" : status.error().message());
}
#endif

TEST(Smoke, GpuSampler) {
  const auto gpus = hwinfo::gpus();
  if (!gpus) {
    GTEST_SKIP() << gpus.error().message();
  }
  for (const auto& gpu : *gpus) {
    hwinfo::GpuSampler sampler(gpu);
    std::this_thread::sleep_for(50ms);
    const auto status = sampler.sample();
    if (!status) {
      EXPECT_EQ(status.error(), hwinfo::errc::not_supported) << status.error().message();
      continue;
    }
    for (const auto& fraction :
         {status->utilization, status->memory_utilization, status->video_utilization, status->fan_speed}) {
      if (fraction) {
        EXPECT_GE(*fraction, 0.0);
        EXPECT_LE(*fraction, 1.0);
      }
    }
    if (status->memory_used && status->memory_total) {
      EXPECT_LE(*status->memory_used, *status->memory_total);
    }
    if (status->power_limit) {
      EXPECT_GT(*status->power_limit, hwinfo::Power{0});
      if (gpu.max_power_limit) {
        EXPECT_LE(*status->power_limit, *gpu.max_power_limit);
      }
    }
  }
}

TEST(Smoke, Gpus) {
  const auto gpus = hwinfo::gpus();
  expect_value_or_error(gpus);
  if (!gpus) {
    return;
  }
  for (const auto& gpu : *gpus) {
    // A PCI device that pci.ids does not name has no name (e.g. the VGA device 1d0f:1111 of Amazon EC2 instances,
    // as on GitHub Actions runners); it is formatted by its ids, as lspci does
    EXPECT_TRUE(!gpu.name.empty() || gpu.pci) << std::format("{}, driver: {}", gpu, gpu.driver.value_or("none"));
    EXPECT_FALSE(std::format("{} ({})", gpu, gpu.type).empty());
    if (gpu.unified_memory) {
      EXPECT_EQ(*gpu.unified_memory, gpu.type == hwinfo::GpuType::integrated);
    }
    if (gpu.pci && gpu.pci->address) {
      EXPECT_EQ(gpu.pci->address->size(), 12u) << *gpu.pci->address;  // "0000:01:00.0"
    }
    if (gpu.cores && gpu.compute_units) {
      EXPECT_GE(*gpu.cores, *gpu.compute_units);
    }
    for (const auto& api : gpu.compute_apis) {
      EXPECT_FALSE(api.name.empty());
    }
    if (gpu.power_limit && gpu.max_power_limit) {
      EXPECT_LE(*gpu.power_limit, *gpu.max_power_limit);
    }
  }
}
#endif

#ifdef HWINFO_HAS_COMPUTER
TEST(Smoke, Computer) {
  const auto computer = hwinfo::computer();
  expect_value_or_error(computer);
  if (computer) {
    EXPECT_FALSE(std::format("{} ({})", *computer, computer->chassis).empty());
    const auto uptime = hwinfo::Computer::uptime();
    ASSERT_TRUE(uptime) << uptime.error().message();
    if (computer->boot_time) {
      // both include time asleep: they add up to now (minus clock adjustments since boot)
      const auto drift = std::chrono::system_clock::now() - (*computer->boot_time + *uptime);
      EXPECT_LT(std::chrono::abs(drift), 5min)
          << computer->boot_time->time_since_epoch().count() << " + " << uptime->count() << " s";
    }
  }
}
#endif

#if defined(HWINFO_HAS_COMPUTER) && defined(HWINFO_HAS_OS)
TEST(Smoke, ComputerForwardsToComponents) {
  const auto computer = hwinfo::computer();
  if (!computer) {
    GTEST_SKIP() << computer.error().message();
  }
  const auto via_computer = computer->os();
  const auto direct = hwinfo::os();
  ASSERT_EQ(via_computer.has_value(), direct.has_value());
  if (direct) {
    EXPECT_EQ(*via_computer, *direct);
  }
}
#endif

#ifdef HWINFO_HAS_MAINBOARD
TEST(Smoke, Mainboard) { expect_value_or_error(hwinfo::mainboard()); }
#endif

#ifdef HWINFO_HAS_BATTERY
TEST(Smoke, Batteries) {
  const auto batteries = hwinfo::batteries();
  expect_value_or_error(batteries);
  for (const auto& battery : batteries.value_or(std::vector<hwinfo::Battery>{})) {
    const auto status = hwinfo::battery_status(battery.index);
    expect_value_or_error(status);
    if (status && status->charge) {
      EXPECT_GE(*status->charge, 0.0);
      EXPECT_LE(*status->charge, 1.0);
    }
  }
  const auto missing = hwinfo::battery_status(1000);
  ASSERT_FALSE(missing);

  const auto source = hwinfo::power_source();
  expect_value_or_error(source);
  if (source && batteries && batteries->empty()) {
    EXPECT_EQ(*source, hwinfo::PowerSource::mains);
  }
}
#endif

#ifdef HWINFO_HAS_NETWORK
TEST(Smoke, NetworkInterfaces) {
  const auto nics = hwinfo::network_interfaces();
  ASSERT_TRUE(nics) << nics.error().message();
  for (const auto& nic : *nics) {
    EXPECT_FALSE(nic.name.empty());
  }
}
#endif
