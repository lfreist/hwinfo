// Copyright Leon Freist
// Author Leon Freist <freist@informatik.uni-freiburg.de>

#include <gtest/gtest.h>
#include <hwinfo/platform.h>
#include <hwinfo/units.h>

#include <cstdint>
#include <cstring>
#include <optional>

#include "internal/rapl.h"

#ifdef HWINFO_APPLE
#include "internal/apple_ioreport.h"
#include "internal/apple_smc.h"
#endif

namespace rapl = hwinfo::internal::rapl;
using namespace hwinfo::literals;

TEST(Rapl, TopLevelZones) {
  EXPECT_TRUE(rapl::is_top_level("intel-rapl:0", "intel-rapl:"));
  EXPECT_TRUE(rapl::is_top_level("intel-rapl:12", "intel-rapl:"));
  EXPECT_FALSE(rapl::is_top_level("intel-rapl:0:1", "intel-rapl:"));     // subzone
  EXPECT_FALSE(rapl::is_top_level("intel-rapl-mmio:0", "intel-rapl:"));  // other interface
  EXPECT_TRUE(rapl::is_top_level("intel-rapl-mmio:0", "intel-rapl-mmio:"));
  EXPECT_FALSE(rapl::is_top_level("intel-rapl", "intel-rapl:"));
  EXPECT_FALSE(rapl::is_top_level("intel-rapl:", "intel-rapl:"));
}

TEST(Rapl, Socket) {
  EXPECT_EQ(rapl::socket("package-0"), 0u);
  EXPECT_EQ(rapl::socket("package-1-die-0"), 1u);
  EXPECT_FALSE(rapl::socket("psys"));
  EXPECT_FALSE(rapl::socket("core"));
  EXPECT_FALSE(rapl::socket("package-"));
}

TEST(Rapl, SumOverDies) {
  EXPECT_EQ(rapl::sum({45_W}), 45_W);
  EXPECT_EQ(rapl::sum({100_W, 100_W}), 200_W);     // two dies of one socket
  EXPECT_FALSE(rapl::sum({100_W, std::nullopt}));  // a partial sum would be wrong
  EXPECT_FALSE(rapl::sum({}));
}

TEST(Rapl, EffectiveLimitIsTheLowerOne) {
  EXPECT_EQ(rapl::effective_limit(98_W, 140_W), 98_W);  // MSR below MMIO (seen on an i7-13700H laptop)
  EXPECT_EQ(rapl::effective_limit(140_W, 98_W), 98_W);
  EXPECT_EQ(rapl::effective_limit(98_W, std::nullopt), 98_W);  // no MMIO interface
  EXPECT_EQ(rapl::effective_limit(std::nullopt, 140_W), 140_W);
  EXPECT_FALSE(rapl::effective_limit(std::nullopt, std::nullopt));
}

TEST(Rapl, EnergyDelta) {
  EXPECT_EQ(rapl::energy_delta(1000, 2500, 1'000'000), 1500u);
  EXPECT_EQ(rapl::energy_delta(999'000, 500, 1'000'000), 1500u);  // wrapped around once
  EXPECT_FALSE(rapl::energy_delta(999'000, 500, std::nullopt));   // wrapped, range unknown
  EXPECT_FALSE(rapl::energy_delta(999'000, 500, 900'000));        // inconsistent range
}

TEST(Rapl, AveragePower) {
  EXPECT_EQ(rapl::average_power(1'500'000, 500'000), 3_W);  // 1.5 J in 0.5 s
  EXPECT_EQ(rapl::average_power(0, 1'000'000), 0_W);
  EXPECT_FALSE(rapl::average_power(1000, 0));
  // an hour at 250 W does not overflow
  EXPECT_EQ(rapl::average_power(900'000'000'000, 3'600'000'000), 250_W);
}

#ifdef HWINFO_APPLE
TEST(AppleSmc, Decode) {
  namespace smc = hwinfo::internal::apple::smc;
  const float watts = 12.5F;
  std::uint8_t bytes[4]{};
  std::memcpy(bytes, &watts, sizeof(watts));
  EXPECT_EQ(smc::decode(smc::four_cc("flt "), bytes, 4), 12.5);

  const std::uint8_t sp78[2] = {0x1a, 0x80};  // 26.5
  EXPECT_EQ(smc::decode(smc::four_cc("sp78"), sp78, 2), 26.5);
  const std::uint8_t negative[2] = {0xff, 0x00};  // -1.0
  EXPECT_EQ(smc::decode(smc::four_cc("sp78"), negative, 2), -1.0);
  const std::uint8_t fpe2[2] = {0x00, 0x0a};  // 2.5
  EXPECT_EQ(smc::decode(smc::four_cc("fpe2"), fpe2, 2), 2.5);
  const std::uint8_t ui16[2] = {0x01, 0x02};
  EXPECT_EQ(smc::decode(smc::four_cc("ui16"), ui16, 2), 258.0);
  EXPECT_FALSE(smc::decode(smc::four_cc("ch8*"), ui16, 2));
}

TEST(AppleIoReport, Units) {
  namespace ioreport = hwinfo::internal::apple::ioreport;
  EXPECT_EQ(ioreport::joules_per_unit("mJ"), 1e-3);
  EXPECT_EQ(ioreport::joules_per_unit("nJ"), 1e-9);
  EXPECT_FALSE(ioreport::joules_per_unit("W"));
}
#endif
