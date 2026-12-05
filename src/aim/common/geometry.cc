#include "geometry.h"

#include <cmath>
#include <limits>

#include "glm/geometric.hpp"
#include "glm/glm.hpp"                   // IWYU pragma: keep
#include "glm/gtc/matrix_transform.hpp"  // IWYU pragma: keep
#include "glm/trigonometric.hpp"

#define GLM_ENABLE_EXPERIMENTAL
#include "glm/gtx/intersect.hpp"

namespace aim {

glm::vec2 GetRandomPositionOnWall(const Wall& wall, Random& rand) {
  return glm::vec2(rand.GetInRange(-0.5, 0.5) * wall.width,
                   rand.GetInRange(-0.5, 0.5) * wall.height);
}

glm::vec2 GetRandomPositionInEllipse(float radius_x, float radius_y, Random& rand) {
  float r = sqrt(rand.GetInRange(0, 1));
  float rotate_radians = glm::radians(rand.GetInRange(0, 360));

  double x = r * std::cos(rotate_radians);
  double y = r * std::sin(rotate_radians);

  return glm::vec2(x * radius_x, y * radius_y);
}

glm::vec2 GetRandomPositionOnCircle(float radius, Random& rand) {
  if (radius <= 0) {
    return glm::vec2(0);
  }
  float rotate_radians = glm::radians(rand.GetInRange(0, 360));
  double x = radius * std::cos(rotate_radians);
  double y = radius * std::sin(rotate_radians);
  return glm::vec2(x, y);
}

glm::vec2 GetRandomPositionInCircle(float min_radius, float max_radius, Random& rand) {
  return GetRandomPositionOnCircle(rand.GetInRange(min_radius, max_radius), rand);
}

glm::vec2 GetRandomPositionInRectangle(float width, float height, Random& rand) {
  return glm::vec2(rand.GetInRange(-0.5, 0.5) * width, rand.GetInRange(-0.5, 0.5) * height);
}

glm::vec2 GetRandomPositionInRectangle(
    float width, float height, float inner_width, float inner_height, Random& rand) {
  if (inner_height <= 0 && inner_width <= 0) {
    return GetRandomPositionInRectangle(width, height, rand);
  }
  if (inner_height <= 0) {
    inner_height = height;
  }
  if (inner_width <= 0) {
    inner_width = width;
  }

  float top_width = width;
  float top_height = height - inner_height;

  float side_width = width - inner_width;
  float side_height = inner_height;

  float top_area = top_width * top_height;
  float side_area = side_width * side_height;
  float top_percent = top_area / (top_area + side_area);
  if (rand.FlipCoin(top_percent)) {
    // Place in top.
    glm::vec2 p = GetRandomPositionInRectangle(top_width, top_height, rand);
    if (p.y < 0) {
      p.y -= (inner_height * 0.5);
    } else {
      p.y += (inner_height * 0.5);
    }
    return p;
  } else {
    // Place on side.
    glm::vec2 p = GetRandomPositionInRectangle(side_width, side_height, rand);
    if (p.x < 0) {
      p.x -= (inner_width * 0.5);
    } else {
      p.x += (inner_width * 0.5);
    }
    return p;
  }
}

bool IsPointInEllipse(const glm::vec2& point, float x_radius, float y_radius) {
  if (x_radius <= 0 || y_radius <= 0) {
    return false;
  }
  double normalized_x = point.x / x_radius;
  double normalized_y = point.y / y_radius;

  return (normalized_x * normalized_x + normalized_y * normalized_y) <= 1.0;
}

bool IsPointInCircle(const glm::vec2& point, float radius) {
  return IsPointInEllipse(point, radius, radius);
}

bool IsPointInRectangle(const glm::vec2& point,
                        const glm::vec2& bottom_left,
                        glm::vec2& top_right) {
  return point.x >= bottom_left.x && point.x <= top_right.x && point.y >= bottom_left.y &&
         point.y <= top_right.y;
}

glm::vec2 RotateRadians(const glm::vec2& v, float radians) {
  const float cos_theta = cos(radians);
  const float sin_theta = sin(radians);
  return glm::vec2(v.x * cos_theta - v.y * sin_theta, v.x * sin_theta + v.y * cos_theta);
}

glm::vec2 RotateDegrees(const glm::vec2& v, float degrees) {
  return RotateRadians(v, glm::radians<float>(degrees));
}

glm::vec3 PointBetween(const glm::vec3& start, const glm::vec3& end, float percent_across) {
  return ((end - start) * percent_across) + start;
}

bool IntersectRayCylinder(const glm::vec3& mid_point,
                          const glm::vec3& cylinder_up,
                          float radius,
                          const glm::vec3& origin,
                          const glm::vec3& direction,
                          float* intersection_distance,
                          float* intersection_height) {
  // Where the ray meets the flat middle of a pill as it is drawn (AddDrawCylinderQuad): the plane
  // through the axis, turned about the axis to face the eye. This used to be a plane facing the eye
  // outright, tilted back for a pill above or below the eye, which stretched the middle's height
  // past the drawn ends (by 1/cos^2 of the angle above or below), so shots over the top of a tall
  // pill seen from below registered as hits. In doubles for small, far pills.
  glm::dvec3 up = glm::normalize(glm::dvec3(cylinder_up));
  glm::dvec3 dir = glm::dvec3(direction);
  glm::dvec3 to_mid = glm::dvec3(mid_point) - glm::dvec3(origin);
  glm::dvec3 facing = to_mid - up * glm::dot(to_mid, up);
  if (glm::length(facing) < 1e-6) {
    // Looking along the axis.
    return false;
  }
  facing = glm::normalize(facing);
  double along = glm::dot(dir, facing);
  if (along <= 1e-9) {
    return false;
  }
  double distance = glm::dot(to_mid, facing) / along;
  glm::dvec3 offset = dir * distance - to_mid;
  if (std::abs(glm::dot(offset, glm::cross(up, facing))) > radius) {
    return false;
  }
  *intersection_height = static_cast<float>(glm::dot(offset, up));
  // TODO: Calculate actual distance on the cylinder.
  *intersection_distance = static_cast<float>(distance * glm::length(dir));
  return true;
}

bool IntersectRayPill(const Pill& pill,
                      const glm::vec3& origin,
                      const glm::vec3& direction,
                      float* intersection_distance) {
  float cylinder_intersection_distance;
  float cylinder_intersection_height;
  bool has_cylinder_hit = IntersectRayCylinder(pill.position,
                                               pill.up,
                                               pill.radius,
                                               origin,
                                               direction,
                                               &cylinder_intersection_distance,
                                               &cylinder_intersection_height);
  if (!has_cylinder_hit) {
    return false;
  }

  float full_pill_height = pill.height;
  float diameter = pill.radius * 2.0f;
  if (diameter >= full_pill_height) {
    return IntersectRaySphere(pill.position, pill.radius, origin, direction, intersection_distance);
  }
  float cylinder_height = (full_pill_height - diameter) * 0.5;

  if (abs(cylinder_intersection_height) <= cylinder_height) {
    // Intersecting with cylinder portion of pill.
    *intersection_distance = cylinder_intersection_distance;
    return true;
  }

  // Do a broad check to see if it could possible even pass through sphere portion.
  if (abs(cylinder_intersection_height) > (cylinder_height + pill.radius + 5)) {
    // Too far to hit sphere.
    return false;
  }

  float tip_offset = cylinder_intersection_height > 0 ? cylinder_height : -1 * cylinder_height;
  glm::vec3 sphere_position = pill.position + pill.up * tip_offset;

  return IntersectRaySphere(sphere_position, pill.radius, origin, direction, intersection_distance);
}

bool IntersectRaySphere(const glm::vec3& position,
                        float radius,
                        const glm::vec3& origin,
                        const glm::vec3& direction,
                        float* intersection_distance) {
  // As glm::intersectRaySphere, but without its rounding: it finds how far the ray passes from the
  // centre as |to centre|^2 - along^2, two nearly equal large numbers, which in floats is off by
  // a sizeable part of a small, far target's radius (a third of it for the smallest ones), so
  // shots registered outside the drawn target or missed inside it. In doubles, from the offset
  // itself.
  glm::dvec3 to_center = glm::dvec3(position) - glm::dvec3(origin);
  double direction_length = glm::length(glm::dvec3(direction));
  if (direction_length <= 0) {
    return false;
  }
  glm::dvec3 dir = glm::dvec3(direction) / direction_length;
  double along = glm::dot(to_center, dir);
  glm::dvec3 offset = to_center - dir * along;
  double offset_squared = glm::dot(offset, offset);
  double radius_squared = static_cast<double>(radius) * radius;
  if (offset_squared > radius_squared) {
    return false;
  }
  double half_chord = std::sqrt(radius_squared - offset_squared);
  // Where the ray enters, or leaves when it starts inside.
  double distance = along > half_chord + std::numeric_limits<float>::epsilon() ? along - half_chord
                                                                              : along + half_chord;
  if (distance <= std::numeric_limits<float>::epsilon()) {
    return false;
  }
  *intersection_distance = static_cast<float>(distance);
  return true;
}

// Axes must be normalized.
glm::mat4 MakeCoordinateSystemTransform(const glm::vec3& x_axis,
                                        const glm::vec3& y_axis,
                                        const glm::vec3& z_axis) {
  // clang-format off
  glm::mat4 rotation = glm::mat4(
      x_axis.x, y_axis.x, z_axis.x, 0.0f,
      x_axis.y, y_axis.y, z_axis.y, 0.0f,
      x_axis.z, y_axis.z, z_axis.z, 0.0f,
      0.0f,     0.0f,     0.0f,     1.0f
  );
  // clang-format on
  return rotation;
}

std::optional<float> GetNormalizedMissedShotDistance(const glm::vec3& camera_position,
                                                     const glm::vec3& look_at,
                                                     const glm::vec3& position) {
  glm::vec3 direction_to_point = glm::normalize(position - camera_position);
  // Find distance on a normalized plane 1 unit in front of the camera position.
  glm::vec3 plane_origin = camera_position + look_at;
  float plane_distance;
  bool has_plane_intersection = glm::intersectRayPlane(
      camera_position, direction_to_point, plane_origin, look_at, plane_distance);
  if (!has_plane_intersection) {
    return {};
  }
  glm::vec3 intersection_point = camera_position + direction_to_point * plane_distance;
  return glm::length(plane_origin - intersection_point);
}

std::optional<float> GetMissedShotDistance(const glm::vec3& camera_position,
                                           const glm::vec3& look_at,
                                           const glm::vec3& position) {
  glm::vec3 plane_origin = position;
  float plane_distance;
  bool has_plane_intersection =
      glm::intersectRayPlane(camera_position, look_at, plane_origin, look_at, plane_distance);
  if (!has_plane_intersection) {
    return {};
  }
  glm::vec3 intersection_point = camera_position + look_at * plane_distance;
  return glm::length(plane_origin - intersection_point);
}

std::optional<float> GetPillMissedShotDistance(const glm::vec3& camera_position,
                                               const glm::vec3& look_at,
                                               const glm::vec3& position,
                                               float pill_height) {
  glm::vec3 plane_origin = position;

  // The plane will be oriented vertically in z direction regardless of look_at matching the pill
  // orientation.
  glm::vec3 plane_normal = look_at;
  plane_normal.z = 0;

  float plane_distance;
  bool has_plane_intersection =
      glm::intersectRayPlane(camera_position, look_at, plane_origin, plane_normal, plane_distance);
  if (!has_plane_intersection) {
    return {};
  }

  glm::vec3 intersection_point = camera_position + look_at * plane_distance;

  // Adjust z of poisiton to be closest to hit along the pill's center line.
  float height_half = pill_height / 2.0f;

  glm::vec3 center_position = position;
  center_position.z = intersection_point.z;

  float max_z = position.z + height_half;
  float min_z = position.z - height_half;
  if (center_position.z > max_z) {
    center_position.z = max_z;
    return GetMissedShotDistance(camera_position, look_at, center_position);
  }
  if (center_position.z < min_z) {
    center_position.z = min_z;
    return GetMissedShotDistance(camera_position, look_at, center_position);
  }

  return glm::length(center_position - intersection_point);
}

glm::vec2 MirrorVector(const glm::vec2& v, const glm::vec2& n) {
  return glm::reflect(v, RotateRadians(glm::normalize(n), glm::half_pi<float>()));
}

}  // namespace aim
