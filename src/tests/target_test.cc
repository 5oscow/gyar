#include "aim/core/target.h"

#include "aim/core/camera.h"
#include "glm/glm.hpp"
#include "gtest/gtest.h"

using namespace aim;

namespace {

Target Ball(const glm::vec3& position, float radius) {
  Target t;
  t.position = position;
  t.radius = radius;
  return t;
}

}  // namespace

// The eye is at the origin looking along +y. Targets are drawn as flat discs facing the eye, so
// where two overlap the one whose disc is nearer along the ray is what the player sees there.
TEST(TargetManagerTest, HitsTheTargetDrawnInFront) {
  Room room;
  TargetManager manager(room);
  // The ray straight ahead meets b's sphere first (9.3 along, a's at 9.56), but passes a's disc at
  // 10.08 and b's at 10.3: a is drawn over b there.
  u16 a = manager.AddTarget(Ball({0.9f, 10, 0}, 1)).id;
  u16 b = manager.AddTarget(Ball({0, 10.3f, 0}, 1)).id;
  Camera camera;
  EXPECT_EQ(manager.GetNearestHitTarget(camera, {0, 1, 0}), a);
  // Off to the left only b is under the crosshair.
  EXPECT_EQ(manager.GetNearestHitTarget(camera, glm::normalize(glm::vec3(-0.08f, 1, 0))), b);
}

TEST(TargetManagerTest, DrawnTargetBeatsOneOnlyGrazed) {
  Room room;
  TargetManager manager(room);
  // 28 degrees off to the right the ray grazes the near target's sphere (its outline is 30 degrees
  // across from here) outside its drawn disc (26.6 degrees), and goes on to the far target, which is
  // drawn there.
  glm::vec3 ray(std::sin(glm::radians(28.0f)), std::cos(glm::radians(28.0f)), 0);
  manager.AddTarget(Ball({0, 2, 0}, 1));
  u16 far = manager.AddTarget(Ball(ray * 20.0f, 1)).id;
  Camera camera;
  EXPECT_EQ(manager.GetNearestHitTarget(camera, ray), far);
}

TEST(TargetManagerTest, GrazingStillHitsWhenNothingIsDrawnThere) {
  Room room;
  TargetManager manager(room);
  u16 near = manager.AddTarget(Ball({0, 2, 0}, 1)).id;
  glm::vec3 ray(std::sin(glm::radians(28.0f)), std::cos(glm::radians(28.0f)), 0);
  Camera camera;
  EXPECT_EQ(manager.GetNearestHitTarget(camera, ray), near);
}
