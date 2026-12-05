#include "aim/common/util.h"

#include "gmock/gmock.h"
#include "gtest/gtest.h"

using namespace aim;

using ::testing::StrEq;

TEST(UtilTest, MaybeIntToString) {
  EXPECT_THAT(MaybeIntToString(1), StrEq("1"));
  EXPECT_THAT(MaybeIntToString(10), StrEq("10"));
  EXPECT_THAT(MaybeIntToString(10.2), StrEq("10.2"));
  EXPECT_THAT(MaybeIntToString(1.12), StrEq("1.1"));
  EXPECT_THAT(MaybeIntToString(1.0003), StrEq("1"));
  EXPECT_THAT(MaybeIntToString(10.1, 3), StrEq("10.1"));
  EXPECT_THAT(MaybeIntToString(0, 1), StrEq("0"));
  EXPECT_THAT(MaybeIntToString(10.2, 0), StrEq("10"));
  EXPECT_THAT(MaybeIntToString(0.03, 1), StrEq("0"));
  EXPECT_THAT(MaybeIntToString(4.999, 1), StrEq("4.9"));
}

TEST(UtilTest, MaybeIntToString_NoDecimals) {
  EXPECT_THAT(MaybeIntToString(1), StrEq("1"));
  EXPECT_THAT(MaybeIntToString(10), StrEq("10"));
  EXPECT_THAT(MaybeIntToString(0.1, 0), StrEq("0"));
  EXPECT_THAT(MaybeIntToString(10.001, 0), StrEq("10"));
  EXPECT_THAT(MaybeIntToString(10.001, 2), StrEq("10"));
  EXPECT_THAT(MaybeIntToString(1.0001, 3), StrEq("1"));
  EXPECT_THAT(MaybeIntToString(1.0000001, 3), StrEq("1"));
}

TEST(UtilTest, MaybeIntToString_ExactNumber) {
  EXPECT_THAT(MaybeIntToString(1.123, 3), StrEq("1.123"));
  EXPECT_THAT(MaybeIntToString(1.023, 3), StrEq("1.023"));
  EXPECT_THAT(MaybeIntToString(1.003, 3), StrEq("1.003"));
  EXPECT_THAT(MaybeIntToString(1.000, 3), StrEq("1"));
}

TEST(UtilTest, ColorDifference) {
  EXPECT_NEAR(ColorDifference(glm::vec3(0), glm::vec3(0)), 0, 1e-4);
  EXPECT_NEAR(ColorDifference(glm::vec3(0), glm::vec3(1)), 100, 0.1);
  // The stock Marble Dark target (#000000) and ghost (#565656).
  EXPECT_NEAR(ColorDifference(glm::vec3(0), glm::vec3(86 / 255.0f)), 36.6, 0.2);
}

TEST(UtilTest, DistinctGhostColor_SameColorIsMadeDistinct) {
  // A theme whose ghost colour is the target colour: black on black.
  glm::vec3 ghost = DistinctGhostColor(glm::vec3(0), glm::vec3(0));
  EXPECT_GE(ColorDifference(glm::vec3(0), ghost), kMinGhostColorDifference);
  // A grey, lighter than the black target.
  EXPECT_GT(ghost.r, 0.3f);
  EXPECT_NEAR(ghost.r, ghost.g, 1e-3);
  EXPECT_NEAR(ghost.g, ghost.b, 1e-3);
  // Short of plain white, which reads as a target on most rooms.
  EXPECT_LT(ghost.r, 0.6f);
}

TEST(UtilTest, DistinctGhostColor_LightTargetGetsDarkerGhost) {
  glm::vec3 white(1);
  glm::vec3 ghost = DistinctGhostColor(white, glm::vec3(193 / 255.0f));  // Marble's #c1c1c1.
  EXPECT_GE(ColorDifference(white, ghost), kMinGhostColorDifference);
  EXPECT_LT(ghost.r, 193 / 255.0f);
}

TEST(UtilTest, DistinctGhostColor_KeepsAlreadyDistinctColors) {
  glm::vec3 target(1, 1, 0);
  glm::vec3 ghost(60 / 255.0f);
  EXPECT_EQ(DistinctGhostColor(target, ghost), ghost);
}

TEST(UtilTest, DistinctGhostColor_AlwaysDistinct) {
  // Every pair of colours on a grid, including identical ones and saturated ones out at the edge
  // of sRGB.
  constexpr int kSteps = 6;
  std::vector<glm::vec3> colors;
  for (int r = 0; r < kSteps; ++r) {
    for (int g = 0; g < kSteps; ++g) {
      for (int b = 0; b < kSteps; ++b) {
        colors.push_back(glm::vec3(r, g, b) / (float)(kSteps - 1));
      }
    }
  }
  float worst = 1000;
  for (const glm::vec3& target : colors) {
    for (const glm::vec3& ghost : colors) {
      glm::vec3 drawn = DistinctGhostColor(target, ghost);
      float difference = ColorDifference(target, drawn);
      worst = std::min(worst, difference);
      ASSERT_GE(difference, kMinGhostColorDifference)
          << "target " << target.r << "," << target.g << "," << target.b << " ghost " << ghost.r
          << "," << ghost.g << "," << ghost.b;
      ASSERT_GE(drawn.r, 0);
      ASSERT_LE(drawn.r, 1);
      ASSERT_GE(drawn.g, 0);
      ASSERT_LE(drawn.g, 1);
      ASSERT_GE(drawn.b, 0);
      ASSERT_LE(drawn.b, 1);
    }
  }
  EXPECT_GE(worst, kMinGhostColorDifference);
}
