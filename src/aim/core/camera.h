#pragma once

#include <optional>

#include "aim/common/simple_types.h"
#include "aim/core/sensitivity.h"
#include "aim/proto/scenario.pb.h"
#include "glm/mat4x4.hpp"  // IWYU pragma: keep
#include "glm/vec3.hpp"    // IWYU pragma: keep

namespace aim {

// Convert cm/360 to radians per dot reported by mouse at the given dpi.
float CmPer360ToRadiansPerDot(float cm_per_360, float dpi);

float GetMaxPitch();

struct LookAtInfo {
  glm::vec3 front;
  glm::vec3 right;
  glm::vec3 up;
  glm::vec3 position;
  glm::mat4 transform;
};

glm::mat4 GetPerspectiveTransformation(const ScreenInfo& screen,
                                       float horizontal_fov_degrees = 0,
                                       float view_distance = 0);

// Perspective drawing exactly `view` (horizontal and vertical angles, which may not match the
// screen's aspect ratio when a game stretches its view).
glm::mat4 GetPerspectiveTransformation(const FovView& view, float view_distance = 0);

// Perspective for viewing the room, using its field of view and view distance.
glm::mat4 GetPerspectiveTransformation(const ScreenInfo& screen, const Room& room);

struct CameraParams {
  CameraParams() {}
  CameraParams(const Room& room);

  glm::vec3 position{0, 0, 0};
  glm::vec3 up{0, 0, 1};
  glm::vec3 front{0, 1, 0};
  float pitch = 0;
  float yaw = 0;

  std::optional<glm::vec3> look_at_point;
};

class Camera {
 public:
  Camera();
  explicit Camera(const CameraParams& params);

  LookAtInfo GetLookAt();

  const glm::vec3& GetPosition() const {
    return position_;
  }

  float GetPitch() {
    return (float)pitch_;
  }

  float GetYaw() {
    return (float)yaw_;
  }

  double GetPitchPrecise() const {
    return pitch_;
  }

  double GetYawPrecise() const {
    return yaw_;
  }

  void SetPitchYawLookingAtPoint(const glm::vec3& look_at_pos);
  // The pitch and yaw that would look at point (in the same terms as GetPitch() / GetYaw()).
  PitchYaw GetPitchYawLookingAt(const glm::vec3& point) const;

  // Turns by mouse movement: x_radians_per_count and y_radians_per_count are the turn per count on
  // each axis (y negative to invert).
  void Update(double xrel, double yrel, double x_radians_per_count, double y_radians_per_count);
  void UpdatePitch(float pitch);
  void UpdateYaw(float yaw);
  void UpdatePitchYaw(const PitchYaw& pitch_yaw);
  void UpdatePosition(const glm::vec3& position);

 private:
  glm::vec3 position_;
  glm::vec3 up_;
  glm::vec3 front_;
  glm::vec3 right_;
  // Kept in double so small mouse movements are not lost to rounding as the yaw grows.
  double pitch_ = 0;
  double yaw_ = 0;
  bool is_default_orientation_;
};

}  // namespace aim
