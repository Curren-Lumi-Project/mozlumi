#include "zenz/zenz_cpu.h"

#include "testing/gunit.h"

namespace mozc::zenz {
TEST(ZenzCpuTest, AllRequiredFeaturesAndOsState) {
  constexpr uint32_t c = 0x38101000;
  constexpr uint32_t b = 0x120;
  EXPECT_TRUE(SupportsWindowsZenz(c, b, 6));
  EXPECT_TRUE(SupportsWindowsZenz(0xffffffffu, 0xffffffffu, 0xe7));
  for (int bit : {12, 20, 27, 28, 29})
    EXPECT_FALSE(SupportsWindowsZenz(c ^ (1u << bit), b, 6));
  for (int bit : {5, 8})
    EXPECT_FALSE(SupportsWindowsZenz(c, b ^ (1u << bit), 6));
  for (int state : {0, 1, 3, 5})
    EXPECT_FALSE(SupportsWindowsZenz(c, b, state));
}
}  // namespace mozc::zenz
