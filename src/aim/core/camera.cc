#include "camera.h"

#include <algorithm>
#include <cmath>

#include "aim/common/geometry.h"
#include "aim/common/util.h"
#include "aim/common/wall.h"
#include "aim/core/target.h"
#include "glm/common.hpp"
#include "glm/geometric.hpp"
#include "glm/gtc/constants.hpp"
#include "glm/gtc/matrix_transform.hpp"  // IWYU pragma: keep
#include "glm/mat4x4.hpp"                // IWYU pragma: keep
#include "glm/trigonometric.hpp"
#include "glm/vec3.hpp"  // IWYU pragma: keep

#define GLM_ENABLE_EXPERIMENTAL
#include "glm/gtx/rotate_vector.hpp"
#include "glm/gtx/vector_angle.hpp"

namespace aim {
namespace {

constexpr float kMaxPitch = glm::radians(89.0f);
constexpr float kMinPitch = -1 * kMaxPitch;
constexpr float kDefaultViewDistance = 2000;

glm::vec3 GetNormalizedRight(const glm::vec3& v, const glm::vec3& up) {
  return glm::normalize(glm::cross(v, up));
}

PitchYaw GetPitchYawFromLookAtDefaultOrientation(const glm::vec3& look_at) {
  auto v = glm::normalize(look_at);
  PitchYaw result;
  result.pitch = asin(v.z);
  result.yaw = atan2(v.x, v.y);
  return result;
}

PitchYaw GetPitchYawFromLookAt(const glm::vec3& look_at,
                               const glm::vec3& up,
                               const glm::vec3& front,
                               const glm::vec3& right) {
  glm::vec3 transformed_look_at =
      MakeCoordinateSystemTransform(right, front, up) * glm::vec4(look_at, 1.0f);
  return GetPitchYawFromLookAtDefaultOrientation(transformed_look_at);
}

void FillInLookAt(const glm::vec3& position, const glm::vec3& camera_up, LookAtInfo* info) {
  info->position = position;
  info->front = glm::normalize(info->front);
  info->right = GetNormalizedRight(info->front, camera_up);
  info->up = glm::normalize(glm::cross(info->right, info->front));
  info->transform = glm::lookAt(position, position + info->front, info->up);
}

float ClampPitch(float pitch) {
  return glm::clamp(pitch, kMinPitch, kMaxPitch);
}

}  // namespace

float CmPer360ToRadiansPerDot(float cm_per_360, float dpi) {
  double dots_per_cm = dpi / 2.54;  // 1 inch = 2.54 cm
  double dots_per_360 = cm_per_360 * dots_per_cm;
  return (float)(glm::two_pi<double>() / dots_per_360);
}

PitchYaw Camera::GetPitchYawLookingAt(const glm::vec3& point) const {
  glm::vec3 to_point = glm::normalize(point - GetPosition());
  if (is_default_orientation_) {
    return GetPitchYawFromLookAt(to_point, up_, front_, right_);
  }
  // A scenario's own camera front and up need not be at right angles (a front tilted down, say),
  // so undo what GetLookAt does instead: it turns front_ about right_ by the pitch, toward up_, then
  // about up_ by the yaw. The pitch sets the angle from up_, which the turn about up_ keeps; the yaw
  // is then the turn about up_ from the pitched front to the point.
  PitchYaw result;
  float front_from_up = std::acos(glm::clamp(glm::dot(front_, up_), -1.0f, 1.0f));
  float point_from_up = std::acos(glm::clamp(glm::dot(to_point, up_), -1.0f, 1.0f));
  result.pitch = front_from_up - point_from_up;
  glm::vec3 pitched = glm::rotate(front_, result.pitch, right_);
  glm::vec3 from = pitched - up_ * glm::dot(pitched, up_);
  glm::vec3 to = to_point - up_ * glm::dot(to_point, up_);
  if (glm::length(from) < 1e-6f || glm::length(to) < 1e-6f) {
    // Straight along up_: any yaw.
    result.yaw = (float)yaw_;
    return result;
  }
  result.yaw = -glm::orientedAngle(glm::normalize(from), glm::normalize(to), up_);
  return result;
}

void Camera::SetPitchYawLookingAtPoint(const glm::vec3& look_at_pos) {
  UpdatePitchYaw(GetPitchYawLookingAt(look_at_pos));
}

glm::mat4 GetPerspectiveTransformation(const ScreenInfo& screen,
                                       float horizontal_fov_degrees,
                                       float view_distance) {
  if (view_distance <= 0) {
    view_distance = kDefaultViewDistance;
  }
  if (horizontal_fov_degrees <= 0) {
    horizontal_fov_degrees = 103.0f;
  }
  float aspect_ratio = (float)screen.width / (float)screen.height;
  float horizontal_fov = glm::radians(horizontal_fov_degrees);
  float tan_half_horizontal_fov = glm::tan(horizontal_fov / 2.0f);
  float tan_half_vertical_fov = tan_half_horizontal_fov / aspect_ratio;
  float vertical_fov = 2.0f * glm::atan(tan_half_vertical_fov);
  return glm::perspective(vertical_fov, aspect_ratio, 0.1f, view_distance);
}

glm::mat4 GetPerspectiveTransformation(const FovView& view, float view_distance) {
  if (view_distance <= 0) {
    view_distance = kDefaultViewDistance;
  }
  double tan_half_h = std::tan(glm::radians(view.horizontal) / 2.0);
  double tan_half_v = std::tan(glm::radians(view.vertical) / 2.0);
  // glm's aspect argument only sets the horizontal scale, so this draws exactly the horizontal
  // angle even when it does not match the screen's shape.
  return glm::perspective((float)glm::radians(view.vertical),
                          (float)(tan_half_h / tan_half_v),
                          0.1f,
                          view_distance);
}

glm::mat4 GetPerspectiveTransformation(const ScreenInfo& screen, const Room& room) {
  return GetPerspectiveTransformation(screen, room.horizontal_fov(), room.view_distance());
}

LookAtInfo Camera::GetLookAt() {
  LookAtInfo info;
  if (is_default_orientation_) {
    // sin(0) = 0, cos(0) = 1, sin(90) = 1, cos(90) = 0
    info.front.x = (float)(std::cos(pitch_) * std::sin(yaw_));
    info.front.y = (float)(std::cos(pitch_) * std::cos(yaw_));
    info.front.z = (float)std::sin(pitch_);
  } else {
    info.front = front_;
    info.front = glm::rotate(info.front, (float)pitch_, right_);
    info.front = glm::rotate(info.front, (float)(-1 * yaw_), up_);
  }

  FillInLookAt(position_, up_, &info);
  return info;
}

void Camera::Update(double xrel,
                    double yrel,
                    double x_radians_per_count,
                    double y_radians_per_count) {
  yaw_ += x_radians_per_count * xrel;
  pitch_ = std::clamp(pitch_ - y_radians_per_count * yrel, (double)kMinPitch, (double)kMaxPitch);
}

void Camera::UpdatePosition(const glm::vec3& position) {
  position_ = position;
}

void Camera::UpdatePitch(float pitch) {
  pitch_ = ClampPitch(pitch);
}
void Camera::UpdateYaw(float yaw) {
  yaw_ = yaw;
}

void Camera::UpdatePitchYaw(const PitchYaw& pitch_yaw) {
  UpdatePitch(pitch_yaw.pitch);
  UpdateYaw(pitch_yaw.yaw);
}

Camera::Camera() : Camera(CameraParams{}) {}
Camera::Camera(const CameraParams& params)
    : position_(params.position),
      up_(glm::normalize(params.up)),
      front_(glm::normalize(params.front)),
      right_(glm::normalize(glm::cross(params.front, params.up))),
      pitch_(ClampPitch(params.pitch)),
      yaw_(params.yaw) {
  is_default_orientation_ = front_.y == 1 && up_.z == 1;
  if (params.look_at_point.has_value()) {
    SetPitchYawLookingAtPoint(*params.look_at_point);
  }
}

CameraParams::CameraParams(const Room& room) {
  pitch = room.start_pitch();
  yaw = room.start_yaw();
  position = ToVec3(room.camera_position());
  if (room.has_camera_up()) {
    up = ToVec3(room.camera_up());
  }
  if (room.has_camera_front()) {
    front = ToVec3(room.camera_front());
  }
  if (room.has_look_at_point()) {
    Wall wall = Wall::ForRoom(room);
    glm::vec2 wall_pos = wall.GetRegionVec2(room.look_at_point());
    look_at_point = WallPositionToWorldPosition(wall_pos, /*target_radius=*/1.3, room, /*depth=*/0);
  }
}

float GetMaxPitch() {
  return kMaxPitch;
}

}  // namespace aim
