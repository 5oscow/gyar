#include "aim/common/ui_scale.h"

#include <gtest/gtest.h>

namespace aim {
namespace {

TEST(UiScaleTest, FillingTheDisplayIsFullSize) {
  EXPECT_FLOAT_EQ(ComputeUiScale(1512, 945, 1512, 945), 1);
  // Fullscreen is larger than the usable area (no menu bar or dock).
  EXPECT_FLOAT_EQ(ComputeUiScale(1512, 982, 1512, 945), 1);
}

TEST(UiScaleTest, SmallerWindowsShrinkByTheTighterSide) {
  // 1280/1512 = 0.85, 720/945 = 0.76, in steps of 0.025.
  EXPECT_FLOAT_EQ(ComputeUiScale(1280, 720, 1512, 945), 0.75f);
  EXPECT_FLOAT_EQ(ComputeUiScale(756, 945, 1512, 945), 0.5f);
}

TEST(UiScaleTest, NeverBelowTheMinimum) {
  EXPECT_FLOAT_EQ(ComputeUiScale(320, 240, 1512, 945), kMinUiScale);
}

TEST(UiScaleTest, UnknownSizesAreFullSize) {
  EXPECT_FLOAT_EQ(ComputeUiScale(1280, 720, 0, 0), 1);
  EXPECT_FLOAT_EQ(ComputeUiScale(0, 0, 1512, 945), 1);
}

}  // namespace
}  // namespace aim
