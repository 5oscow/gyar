#include "aim/common/geometry.h"

#include "glm/vec2.hpp"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

using namespace aim;

TEST(GeometryTest, TestIsPointInCircle) {
  EXPECT_TRUE(IsPointInCircle(glm::vec2(0), 1));
  EXPECT_TRUE(IsPointInCircle(glm::vec2(1, 0), 1));
  EXPECT_TRUE(IsPointInCircle(glm::vec2(0, 1), 1));
  EXPECT_FALSE(IsPointInCircle(glm::vec2(0, 1), 0.9));

  EXPECT_TRUE(IsPointInCircle(glm::vec2(0.8, 0.57), 1));
  EXPECT_FALSE(IsPointInCircle(glm::vec2(0.99, 0.57), 1));
}

// Small targets far away (high levels) are hit exactly up to their edge: in floats the old maths
// was off by up to a third of such a target's radius.
TEST(GeometryTest, IntersectRaySphereIsExactForSmallFarTargets) {
  const glm::vec3 origin(0, -124, -178);
  const float radius = 0.167f;
  int checked = 0;
  for (int i = 0; i < 200; ++i) {
    float yaw = -1.2f + 2.4f * i / 200;
    float pitch = 0.9f * std::sin(i * 0.37f);
    glm::vec3 to_target(std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch));
    glm::vec3 position = origin + to_target * 320.0f;
    // A direction sideways to the ray, to aim off centre along.
    glm::vec3 side = glm::normalize(glm::cross(to_target, glm::vec3(0.3f, 0.2f, 1)));
    for (float fraction : {0.99f, 1.01f}) {
      glm::vec3 direction = glm::normalize(position + side * (radius * fraction) - origin);
      float distance = 0;
      bool hit = IntersectRaySphere(position, radius, origin, direction, &distance);
      EXPECT_EQ(hit, fraction < 1) << "i=" << i << " fraction=" << fraction;
      if (hit) {
        EXPECT_NEAR(distance, 320.0f, 0.2f);
      }
      ++checked;
    }
  }
  EXPECT_EQ(checked, 400);
}

// A tall pill well above the eye: the ray passes just over the top of it as drawn, so it misses;
// just under the top of the middle and through the top cap, it hits.
TEST(GeometryTest, IntersectRayPillMatchesTheDrawnPillAboveTheEye) {
  Pill pill;
  pill.position = glm::vec3(0, 20, 12);
  pill.radius = 0.6f;
  pill.height = 9;  // The middle is 7.8 high, from 8.1 to 15.9.
  pill.up = glm::vec3(0, 0, 1);
  const glm::vec3 origin(0);
  float distance = 0;
  auto towards = [&](float z) { return glm::normalize(glm::vec3(0, 20, z) - origin); };
  // Over the top cap (drawn up to 16.5).
  EXPECT_FALSE(IntersectRayPill(pill, origin, towards(17.0f), &distance));
  EXPECT_FALSE(IntersectRayPill(pill, origin, towards(16.7f), &distance));
  // The middle, and the top cap.
  EXPECT_TRUE(IntersectRayPill(pill, origin, towards(15.5f), &distance));
  EXPECT_TRUE(IntersectRayPill(pill, origin, towards(16.2f), &distance));
  // Under the bottom cap (drawn down to 7.5), and just inside it.
  EXPECT_FALSE(IntersectRayPill(pill, origin, towards(7.2f), &distance));
  EXPECT_TRUE(IntersectRayPill(pill, origin, towards(7.8f), &distance));
  // Beside the middle.
  EXPECT_FALSE(IntersectRayPill(pill, origin, glm::normalize(glm::vec3(0.7f, 20, 12)), &distance));
  EXPECT_TRUE(IntersectRayPill(pill, origin, glm::normalize(glm::vec3(0.5f, 20, 12)), &distance));
}
