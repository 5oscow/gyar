#include "aim/core/camera.h"

#include "glm/glm.hpp"
#include "gtest/gtest.h"

using namespace aim;

namespace {

// After turning to GetPitchYawLookingAt(point), the camera looks straight at point.
void ExpectLooksAt(const CameraParams& params, const glm::vec3& point) {
  Camera camera(params);
  camera.UpdatePitchYaw(camera.GetPitchYawLookingAt(point));
  glm::vec3 want = glm::normalize(point - params.position);
  glm::vec3 got = camera.GetLookAt().front;
  EXPECT_GT(glm::dot(want, got), std::cos(glm::radians(0.05f)))
      << "point " << point.x << " " << point.y << " " << point.z << ": off by "
      << glm::degrees(std::acos(std::min(1.0f, glm::dot(want, got)))) << " degrees";
}

const glm::vec3 kPoints[] = {{0, 100, 0},   {30, 200, 40},   {-50, 120, -30}, {80, 60, 10},
                             {-10, 300, 90}, {120, -40, -20}, {-90, -90, 50}};

}  // namespace

TEST(CameraTest, LooksAtPointsWithTheDefaultCamera) {
  CameraParams params;
  params.position = glm::vec3(0, -124, -178);
  for (const glm::vec3& p : kPoints) {
    ExpectLooksAt(params, p);
  }
}

// A scenario's own camera front, tilted down (TSK VSTP Soft).
TEST(CameraTest, LooksAtPointsWithATiltedFront) {
  CameraParams params;
  params.position = glm::vec3(0, -176, -42);
  params.front = glm::vec3(0, 1, -0.1f);
  for (const glm::vec3& p : kPoints) {
    ExpectLooksAt(params, p);
  }
}

// Upside down (AF UpsideDown Popcorn).
TEST(CameraTest, LooksAtPointsUpsideDown) {
  CameraParams params;
  params.up = glm::vec3(0, 0, -1);
  for (const glm::vec3& p : kPoints) {
    ExpectLooksAt(params, p);
  }
}
