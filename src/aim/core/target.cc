#include "target.h"

#include "aim/common/geometry.h"
#include "aim/common/util.h"
#include "aim/core/profile_selection.h"

namespace aim {

void Target::SetWallPosition(const glm::vec3& p, const Room& room) {
  wall_position = p;
  wall_depth = p.z;
  position = WallPositionToWorldPosition(*wall_position, radius, room, wall_depth);
}

Target TargetManager::AddTarget(Target t) {
  if (t.wall_position.has_value()) {
    t.position = WallPositionToWorldPosition(*t.wall_position, t.radius, room_, t.wall_depth);
  }
  if (t.id == 0) {
    auto new_id = ++target_id_counter_;
    t.id = new_id;
  }

  // Try to overwrite a hidden target.
  for (int i = 0; i < targets_.size(); ++i) {
    if (targets_[i].hidden) {
      targets_[i] = t;
      return t;
    }
  }
  targets_.push_back(t);
  return t;
}

Target* TargetManager::GetMutableTarget(u16 target_id) {
  for (Target& t : targets_) {
    if (t.id == target_id) {
      return &t;
    }
  }
  return nullptr;
}

Target* TargetManager::GetMutableMostRecentlyAddedTarget() {
  Target* result = nullptr;
  u16 newest_target_id = 0;

  for (Target& t : targets_) {
    if (t.id > newest_target_id) {
      result = &t;
      newest_target_id = t.id;
    }
  }
  return result;
}

std::vector<Target*> TargetManager::GetMutableVisibleTargets() {
  std::vector<Target*> result;
  for (Target& t : targets_) {
    if (t.ShouldDraw()) {
      result.push_back(&t);
    }
  }
  return result;
}

bool TargetManager::RemoveTarget(uint16_t target_id) {
  bool removed = false;
  for (Target& t : targets_) {
    if (t.id == target_id) {
      last_removed_target_ = t;
      t.hidden = true;
      t.id = 0;
      removed = true;
    }
  }
  return removed;
}

void TargetManager::MarkAllAsNonGhost() {
  for (Target& t : targets_) {
    t.is_ghost = false;
  }
}

void TargetManager::UpdateTargetPositions(float now_seconds) {
  for (Target& t : targets_) {
    if (t.movement_controller && t.ShouldDraw()) {
      if (t.last_update_time_seconds < 0) {
        t.last_update_time_seconds = now_seconds;
      } else {
        float delta_seconds = now_seconds - t.last_update_time_seconds;
        t.movement_controller->UpdatePosition(now_seconds, t, room_, delta_seconds);
        t.last_update_time_seconds = now_seconds;
      }
    }
  }
}

namespace {

// How far along a ray (from eye, along the unit vector dir) the target is drawn where the ray meets
// it, as AddDrawTargets (draw_data.cc) draws it: most targets as flat discs turned to face the eye,
// upright pills as a flat middle turned about their axis plus two such discs, and targets with
// health or other shapes as real 3D shapes (hit_distance, where the ray meets the real shape).
// Empty when the ray meets the hit shape just outside the drawn one (a sliver at its edge).
std::optional<float> GetDrawnDistanceAlongRay(const Target& target,
                                              const glm::vec3& eye,
                                              const glm::vec3& dir,
                                              float hit_distance) {
  // A disc of radius r at center, facing the eye.
  auto disc = [&](const glm::vec3& center, float r) -> std::optional<float> {
    glm::vec3 to_center = center - eye;
    float length = glm::length(to_center);
    if (length < 1e-4f) {
      return {};
    }
    glm::vec3 normal = to_center / length;
    float along = glm::dot(dir, normal);
    if (along <= 1e-6f) {
      return {};
    }
    float distance = length / along;
    if (glm::length(eye + dir * distance - center) > r) {
      return {};
    }
    return distance;
  };

  bool upright_pill = target.is_pill && target.height >= 2 * target.radius &&
                      (target.pill_up == glm::vec3(0, 0, 1) || target.pill_up == glm::vec3(0, 0, -1));
  bool real_shape = target.HasHealth() || target.box_half_extents != glm::vec3(0) ||
                    target.head_radius > 0 || target.vertical_scale != 1 ||
                    (target.is_pill && target.height >= 2 * target.radius && !upright_pill);
  if (real_shape) {
    return hit_distance;
  }
  if (!upright_pill) {
    return disc(target.position, target.radius);
  }

  float half_middle = 0.5f * (target.height - 2 * target.radius);
  std::optional<float> nearest;
  auto consider = [&](std::optional<float> distance) {
    if (distance && (!nearest || *distance < *nearest)) {
      nearest = distance;
    }
  };
  consider(disc(target.position + glm::vec3(0, 0, half_middle), target.radius));
  consider(disc(target.position - glm::vec3(0, 0, half_middle), target.radius));
  // The middle: a quad through the axis, 2 radii wide, turned about the axis to face the eye.
  glm::vec3 to_center = target.position - eye;
  to_center.z = 0;
  if (glm::length(to_center) >= 1e-3f) {
    glm::vec3 normal = glm::normalize(to_center);
    float along = glm::dot(dir, normal);
    if (along > 1e-6f) {
      float distance = glm::dot(target.position - eye, normal) / along;
      glm::vec3 offset = eye + dir * distance - target.position;
      glm::vec3 side = glm::cross(glm::vec3(0, 0, 1), normal);
      if (std::abs(glm::dot(offset, side)) <= target.radius && std::abs(offset.z) <= half_middle) {
        consider(distance);
      }
    }
  }
  return nearest;
}

}  // namespace

std::optional<uint16_t> TargetManager::GetNearestHitTarget(const Camera& camera,
                                                           const glm::vec3& look_at) {
  // Where targets overlap on screen, the shot hits the one drawn in front at the crosshair, the one
  // the player sees there. That is not always the one whose 3D shape the ray meets first, since
  // most targets are drawn flat. A target drawn where the ray passes comes before one the ray only
  // grazes outside its drawn edge.
  std::optional<uint16_t> closest_hit_target_id;
  float closest_hit_distance = 0.0f;
  bool closest_is_drawn = false;
  const glm::vec3 dir = glm::length(look_at) > 0 ? glm::normalize(look_at) : look_at;

  for (auto& target : targets_) {
    if (!target.CanHit()) {
      continue;
    }
    bool is_hit = false;
    float hit_distance;
    float radius = target.radius;
    if (target.is_pill) {
      Pill pill;
      pill.position = target.position;
      pill.radius = radius;
      pill.height = target.height;
      pill.up = target.pill_up;
      is_hit = IntersectRayPill(pill, camera.GetPosition(), look_at, &hit_distance);
    } else {
      is_hit =
          IntersectRaySphere(target.position, radius, camera.GetPosition(), look_at, &hit_distance);
    }
    if (is_hit) {
      std::optional<float> drawn_distance =
          GetDrawnDistanceAlongRay(target, camera.GetPosition(), dir, hit_distance);
      bool is_drawn = drawn_distance.has_value();
      float distance = drawn_distance.value_or(hit_distance);
      if (!closest_hit_target_id.has_value() || (is_drawn && !closest_is_drawn) ||
          (is_drawn == closest_is_drawn && distance < closest_hit_distance)) {
        closest_hit_distance = distance;
        closest_hit_target_id = target.id;
        closest_is_drawn = is_drawn;
      }
    }
  }
  return closest_hit_target_id;
}

std::optional<uint16_t> TargetManager::GetNearestTargetOnMiss(const Camera& camera,
                                                              const glm::vec3& look_at) {
  if (targets_.size() == 0) {
    return {};
  }

  std::optional<float> closest_distance;
  std::optional<uint16_t> closest_target_id;
  for (auto& target : targets_) {
    if (target.CanHit()) {
      std::optional<float> distance =
          GetNormalizedMissedShotDistance(camera.GetPosition(), look_at, target.position);
      bool is_closest = false;
      if (distance.has_value()) {
        if (closest_distance.has_value()) {
          is_closest = *closest_distance > *distance;
        } else {
          is_closest = true;
        }
      }
      if (is_closest) {
        closest_target_id = target.id;
        closest_distance = distance;
      }
    }
  }
  return closest_target_id;
}

std::vector<u16> TargetManager::visible_target_ids() const {
  std::vector<u16> ids;
  for (auto& target : targets_) {
    if (target.ShouldDraw()) {
      ids.push_back(target.id);
    }
  }
  return ids;
}

TargetProfile TargetManager::GetTargetProfile(const TargetDef& def, Random& rand) {
  selection_context_.counter = target_id_counter_;
  auto maybe_profile =
      SelectProfile(def.profiles_info(), def.profiles(), &selection_context_, rand);
  if (maybe_profile.has_value()) {
    return *maybe_profile;
  }
  TargetProfile t;
  t.set_target_radius(4);
  return t;
}

glm::vec3 WallPositionToWorldPosition(const glm::vec2& wall_position,
                                      float target_radius,
                                      const Room& room,
                                      float depth) {
  // Make sure the target does not clip through wall and use depth if greater.
  // Min depth is 4.
  depth = std::max(depth, std::max(target_radius + 0.5f, 4.0f));

  glm::vec3 world_position;
  world_position.z = wall_position.y;
  if (room.has_simple_room() || room.has_barrel_room()) {
    world_position.x = wall_position.x;
    world_position.z = wall_position.y;

    world_position.y = -1 * depth;
  } else if (room.has_cylinder_room()) {
    // Effectively wrap the wall around the perimeter of the circle.
    float radius = room.cylinder_room().radius();
    // float circumference = glm::two_pi<float>() * radius;
    float radians_per_x = 1 / radius;

    glm::vec2 to_rotate(0, radius - depth);
    glm::vec2 rotated = RotateRadians(to_rotate, -1 * wall_position.x * radians_per_x);

    world_position.x = rotated.x;
    world_position.y = rotated.y;
  }

  return world_position;
}

float Target::GetHealthPercent() const {
  if (health_clicks >= 0) {
    float remaining_clicks = health_clicks - click_count;
    return remaining_clicks / (float)health_clicks;
  }

  if (health_seconds <= 0) {
    return 1;
  }
  float regen_penalty_seconds = 0;
  if (health_regen_rate > 0) {
    regen_penalty_seconds = regen_timer_.GetElapsedSeconds() * (health_regen_rate * health_seconds);
  }
  float elapsed_seconds = ClampPositive(hit_timer_.GetElapsedSeconds() - regen_penalty_seconds);
  float value = (health_seconds - elapsed_seconds) / health_seconds;
  return glm::clamp<float>(value, 0, 1);
}

void Target::StopHitTimer() {
  hit_timer_.Stop();
  regen_timer_.Start();
  MaybeResetTimersForRegen();
}

void Target::StopAllTimers() {
  hit_timer_.Stop();
  regen_timer_.Stop();
}

void Target::MaybeResetTimersForRegen() {
  if (health_regen_rate > 0 &&
      hit_timer_.GetElapsedSeconds() -
              (health_seconds * health_regen_rate * regen_timer_.GetElapsedSeconds()) <
          0) {
    // Reset the timers as health regenerated past 0.
    regen_timer_ = Stopwatch();
    hit_timer_ = Stopwatch();
  }
}

void Target::StartHitTimer() {
  regen_timer_.Stop();
  MaybeResetTimersForRegen();
  hit_timer_.Start();
}

void Target::AddTestDamage() {
  hit_timer_.AddElapsedSeconds(1);
}

glm::vec3 Target::GetWallPosition3() {
  if (!wall_position.has_value()) {
    return glm::vec3(0.0f);
  }
  return glm::vec3(wall_position->x, wall_position->y, wall_depth);
}

}  // namespace aim
