#include <gtest/gtest.h>
#include "internal/adlx_match.h"

#include <vector>

using hwinfo::PciDevice;
using hwinfo::internal::gpu::match_adlx_gpu;

TEST(AdlxMatch, IdenticalCardsMatchByLocationRegardlessOfOrder) {
  const PciDevice first{0x1002, 0x1234, "0000:01:00.0"};
  const PciDevice second{0x1002, 0x1234, "0000:02:00.0"};
  const std::vector candidates{second, first};
  EXPECT_EQ(match_adlx_gpu(first, candidates), 1);
  EXPECT_EQ(match_adlx_gpu(second, candidates), 0);
}

TEST(AdlxMatch, AmbiguousOrConflictingLocationsAreNotGuessed) {
  const PciDevice first{0x1002, 0x1234, "0000:01:00.0"};
  const PciDevice second{0x1002, 0x1234, "0000:02:00.0"};
  const PciDevice unknown{0x1002, 0x1234};
  EXPECT_FALSE(match_adlx_gpu(unknown, std::vector{first, second}));
  EXPECT_FALSE(match_adlx_gpu(first, std::vector{second}));
  EXPECT_FALSE(match_adlx_gpu(first, std::vector{first, first}));
  EXPECT_FALSE(match_adlx_gpu(first, std::vector{unknown, unknown}));
}

TEST(AdlxMatch, MissingLocationDoesNotGuessEvenWithOneCandidate) {
  const PciDevice known{0x1002, 0x1234, "0000:01:00.0"};
  const PciDevice unknown{0x1002, 0x1234};
  const PciDevice other_vendor{0x10de, 0x1234};
  EXPECT_FALSE(match_adlx_gpu(known, std::vector{unknown}));
  EXPECT_FALSE(match_adlx_gpu(unknown, std::vector{known}));
  EXPECT_FALSE(match_adlx_gpu(known, std::vector{other_vendor}));
}
