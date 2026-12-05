#include "kovaaks_rules.h"

#include <algorithm>
#include <cmath>

#include "aim/common/util.h"
#include "aim/kovaaks/kovaaks_map.h"
#include "glm/geometric.hpp"
#include "glm/gtc/constants.hpp"
#include "glm/trigonometric.hpp"

namespace aim::kovaaks {
namespace {

// Tolerance for comparing shot times, so a click exactly one fire interval after the last shot
// is not rejected because of rounding.
constexpr double kTimeEpsilon = 1e-6;
// Health at or below this counts as dead, absorbing rounding from many small hits.
constexpr float kDeadHealth = 1e-4f;
constexpr int kMaxSpawnAttempts = 30;

}  // namespace

KovaaksGun::KovaaksGun(const KovaaksWeapon& weapon)
    : weapon_(weapon), ammo_(weapon.magazine_size()) {}

bool KovaaksGun::is_reloading(double now) const {
  return weapon_.magazine_size() > 0 && ammo_ == 0 && now < reload_done_time_;
}

bool KovaaksGun::CanFireAt(double time) {
  if (time - last_shot_time_ < weapon_.time_between_shots_seconds() - kTimeEpsilon) {
    return false;
  }
  if (weapon_.magazine_size() > 0 && ammo_ <= 0) {
    if (time < reload_done_time_ - kTimeEpsilon) {
      return false;
    }
    ammo_ = weapon_.magazine_size();
  }
  return true;
}

void KovaaksGun::Fire(double time, std::vector<double>* shots) {
  last_shot_time_ = time;
  shots->push_back(time);
  if (weapon_.magazine_size() > 0) {
    --ammo_;
    if (ammo_ <= 0) {
      reload_done_time_ = time + weapon_.reload_seconds();
    }
  }
}

std::vector<double> KovaaksGun::Update(double now, std::optional<double> click_time, bool is_held) {
  std::vector<double> shots;
  // A weapon with no fire rate (only possible in a hand written scenario: imports refuse one)
  // would otherwise fire forever within one update.
  double interval = std::max<double>(weapon_.time_between_shots_seconds(), 0.001);
  if (!weapon_.full_auto()) {
    if (click_time && CanFireAt(*click_time)) {
      Fire(*click_time, &shots);
    }
    return shots;
  }

  if (!is_held && !click_time) {
    next_auto_shot_time_.reset();
    return shots;
  }
  if (!next_auto_shot_time_) {
    double start = click_time.value_or(now);
    next_auto_shot_time_ = std::max(start, last_shot_time_ + interval);
  }
  while (*next_auto_shot_time_ <= now + kTimeEpsilon) {
    double time = *next_auto_shot_time_;
    if (CanFireAt(time)) {
      Fire(time, &shots);
      next_auto_shot_time_ = time + interval;
    } else if (is_reloading(time)) {
      next_auto_shot_time_ = reload_done_time_;
    } else {
      next_auto_shot_time_ = last_shot_time_ + interval;
    }
  }
  if (!is_held) {
    // A tap shorter than one update still fires once.
    next_auto_shot_time_.reset();
  }
  return shots;
}

double ComputeKovaaksScore(const KovaaksScoring& scoring, const KovaaksRunStats& stats) {
  int misses = std::max(0, stats.shots - stats.hits);
  double score = stats.kills * (double)scoring.per_kill() + stats.hits * (double)scoring.per_hit() +
                 stats.damage * scoring.per_damage() - misses * (double)scoring.loss_per_miss() +
                 stats.midair_direct_hits * (double)scoring.per_midair_direct();
  if (scoring.multiply_by_accuracy()) {
    double accuracy = stats.accuracy();
    score *= scoring.sqrt_accuracy() ? std::sqrt(accuracy) : accuracy;
  }
  if (scoring.multiply_by_damage_efficiency()) {
    score *= stats.damage_fired > 0 ? std::min(1.0, stats.damage / stats.damage_fired) : 0;
  }
  score += std::max(0.0, stats.seconds_left) * scoring.per_second();
  if (scoring.has_movement()) {
    double points = stats.movement_points;
    if (scoring.movement().max_score() > 0) {
      points = std::min(points, (double)scoring.movement().max_score());
    }
    score += points;
  }
  if (scoring.per_distance() != 0) {
    double points = stats.distance * scoring.per_distance();
    if (scoring.max_distance_score() > 0) {
      points = std::min(points, (double)scoring.max_distance_score());
    }
    score += points;
  }
  score -= stats.damage_taken * scoring.loss_per_damage_taken();
  return score;
}

std::optional<float> ExplosionDamage(const KovaaksProjectile& projectile, float distance) {
  float radius = projectile.explosion_radius();
  if (radius <= 0 || distance > radius) {
    return std::nullopt;
  }
  float t = std::max(0.0f, distance) / radius;
  return projectile.explosion_damage_center() +
         t * (projectile.explosion_damage_edge() - projectile.explosion_damage_center());
}

float DamageAtDistance(const KovaaksWeapon& weapon, float distance) {
  float damage = weapon.damage_per_shot();
  if (weapon.falloff_end() <= 0 || distance <= weapon.falloff_start()) {
    return damage;
  }
  if (distance >= weapon.falloff_end()) {
    return weapon.damage_at_max_range();
  }
  float t = (distance - weapon.falloff_start()) / (weapon.falloff_end() - weapon.falloff_start());
  return damage + t * (weapon.damage_at_max_range() - damage);
}

KovaaksSpreadState::KovaaksSpreadState(const KovaaksWeapon& weapon) {
  if (weapon.has_spread_still()) {
    still_.spread = weapon.spread_still();
    still_.enabled = true;
    still_.current = still_.spread.min_degrees();
  }
  if (weapon.has_spread_moving()) {
    moving_.spread = weapon.spread_moving();
    moving_.enabled = true;
    moving_.current = moving_.spread.min_degrees();
  }
}

void KovaaksSpreadState::Recover(Stance* stance, double time) {
  if (time > stance->time) {
    stance->current = std::max(
        stance->spread.min_degrees(),
        stance->current - (float)(time - stance->time) * stance->spread.recovery_per_second());
    stance->time = time;
  }
}

float KovaaksSpreadState::Degrees(double time, bool moving) {
  Stance& stance = moving ? moving_ : still_;
  if (!stance.enabled) {
    return 0;
  }
  Recover(&stance, time);
  return stance.current;
}

void KovaaksSpreadState::OnShot(double time, bool moving) {
  Stance& stance = moving ? moving_ : still_;
  if (!stance.enabled) {
    return;
  }
  Recover(&stance, time);
  stance.current = std::clamp(stance.current + stance.spread.increase_per_shot(),
                              stance.spread.min_degrees(),
                              stance.spread.max_degrees());
}

glm::vec3 SpreadDirection(const glm::vec3& front,
                          float degrees,
                          bool square,
                          const std::function<float(float, float)>& random) {
  if (degrees <= 0) {
    return front;
  }
  glm::vec3 helper = std::abs(front.z) < 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(1, 0, 0);
  glm::vec3 right = glm::normalize(glm::cross(front, helper));
  glm::vec3 up = glm::cross(right, front);
  float extent = std::tan(glm::radians(0.5f * degrees));
  float x = 0, y = 0;
  if (square) {
    x = random(-1, 1);
    y = random(-1, 1);
  } else {
    // Uniform over the disc.
    float r = std::sqrt(random(0, 1));
    float a = random(0, 2 * glm::pi<float>());
    x = r * std::cos(a);
    y = r * std::sin(a);
  }
  return glm::normalize(front + right * (x * extent) + up * (y * extent));
}

std::optional<float> IntersectRayBox(const glm::vec3& center,
                                     const glm::vec3& half_extents,
                                     const glm::vec3& origin,
                                     const glm::vec3& direction) {
  float near = 0, far = 1e30f;
  for (int axis = 0; axis < 3; ++axis) {
    float lo = center[axis] - half_extents[axis];
    float hi = center[axis] + half_extents[axis];
    if (std::abs(direction[axis]) < 1e-9f) {
      if (origin[axis] < lo || origin[axis] > hi) {
        return {};
      }
      continue;
    }
    float t0 = (lo - origin[axis]) / direction[axis];
    float t1 = (hi - origin[axis]) / direction[axis];
    if (t0 > t1) {
      std::swap(t0, t1);
    }
    near = std::max(near, t0);
    far = std::min(far, t1);
    if (near > far) {
      return {};
    }
  }
  return near;
}

double MovementScorer::Update(double time, int dir) {
  if (dir == held_dir_) {
    return 0;
  }
  if (held_dir_ != 0) {
    last_dir_ = held_dir_;
    last_duration_ = time - held_since_;
  }
  double points = 0;
  if (dir != 0 && last_dir_ != 0 && dir != last_dir_) {
    for (int i = 0; i < scoring_.hold_seconds_size() && i < scoring_.points_size(); ++i) {
      if (last_duration_ >= scoring_.hold_seconds(i)) {
        points = scoring_.points(i);
      }
    }
    // Only the switch away from that hold scores.
    last_dir_ = 0;
  }
  held_dir_ = dir;
  held_since_ = time;
  return points;
}

bool DistanceCounts(int condition, int player_dir, int bot_dir) {
  switch (condition) {
    case 1:
      return player_dir != 0 && player_dir == bot_dir;
    case 2:
      return player_dir != 0 && player_dir == -bot_dir;
    case 3:
      return player_dir != 0 && (bot_dir == 0 || player_dir == -bot_dir);
    default:
      return true;
  }
}

DamageResult ApplyDamage(float health, float damage, bool count_over_damage) {
  DamageResult result;
  result.scored_damage = count_over_damage ? damage : std::min(damage, std::max(health, 0.0f));
  result.remaining_health = health - damage;
  result.killed = result.remaining_health <= kDeadHealth;
  if (result.killed) {
    result.remaining_health = 0;
  }
  return result;
}

std::optional<float> IntersectRaySpheroid(const glm::vec3& center,
                                          float radius,
                                          float vertical_scale,
                                          const glm::vec3& origin,
                                          const glm::vec3& direction) {
  if (radius <= 0 || vertical_scale <= 0) {
    return {};
  }
  // Squash space vertically so the spheroid becomes a sphere, intersect, then measure the distance
  // back in world space.
  glm::vec3 squash(1, 1, 1 / vertical_scale);
  glm::vec3 o = (origin - center) * squash;
  glm::vec3 d = direction * squash;
  float a = glm::dot(d, d);
  float b = glm::dot(o, d);
  float c = glm::dot(o, o) - radius * radius;
  float discriminant = b * b - a * c;
  if (discriminant < 0) {
    return {};
  }
  float root = std::sqrt(discriminant);
  // t is the same parameter along the world ray.
  float t = (-b - root) / a;
  if (t < 0) {
    t = (-b + root) / a;
  }
  if (t < 0) {
    return {};
  }
  return t * glm::length(direction);
}

glm::vec3 ChooseSpawnPosition(const KovaaksScenarioDef& def,
                              int team,
                              const KovaaksCharacter& character,
                              const std::vector<glm::vec3>& other_bot_positions,
                              const std::function<float(float, float)>& random) {
  int team_bit = team >= 1 && team <= 30 ? 1 << (team - 1) : 0;
  std::string name = NormalizeCharacterName(character.name());
  std::vector<const KovaaksSpawnPoint*> spawns;
  float total_weight = 0;
  // Spawn points that list characters only take those. If none takes this character, any spawn
  // point of its team does.
  for (bool check_character : {true, false}) {
    for (const KovaaksSpawnPoint& spawn : def.spawn_points()) {
      bool allowed = !check_character || spawn.characters().empty() ||
                     std::ranges::find(spawn.characters(), name) != spawn.characters().end();
      if ((spawn.team_mask() & team_bit) != 0 && spawn.weight() > 0 && allowed) {
        spawns.push_back(&spawn);
        total_weight += spawn.weight();
      }
    }
    if (!spawns.empty()) {
      break;
    }
  }
  if (spawns.empty()) {
    return glm::vec3(0);
  }
  glm::vec3 offset_min = ToVec3(character.spawn_offset_min());
  glm::vec3 offset_max = ToVec3(character.spawn_offset_max());
  float blocked = character.blocked_spawn_radius();

  glm::vec3 position(0);
  for (int attempt = 0; attempt < kMaxSpawnAttempts; ++attempt) {
    float pick = random(0, total_weight);
    const KovaaksSpawnPoint* spawn = spawns.back();
    for (const KovaaksSpawnPoint* candidate : spawns) {
      if (pick < candidate->weight()) {
        spawn = candidate;
        break;
      }
      pick -= candidate->weight();
    }
    glm::vec3 offset(random(offset_min.x, offset_max.x),
                     random(offset_min.y, offset_max.y),
                     random(offset_min.z, offset_max.z));
    position = ToVec3(spawn->position()) + offset.x * YawToRight(spawn->yaw_degrees()) +
               offset.y * YawToForward(spawn->yaw_degrees()) + glm::vec3(0, 0, offset.z);
    bool is_blocked =
        blocked > 0 && std::any_of(other_bot_positions.begin(),
                                   other_bot_positions.end(),
                                   [&](const glm::vec3& other) {
                                     return glm::distance(other, position) < blocked;
                                   });
    if (!is_blocked) {
      break;
    }
  }
  return position;
}

int PickBotProfile(const KovaaksBot& bot,
                   int previous,
                   int spawn_count,
                   const std::function<float(float, float)>& random) {
  int n = bot.profiles_size();
  if (n <= 1) {
    return 0;
  }
  if (!bot.randomized()) {
    return spawn_count % n;
  }
  auto allowed = [&](int i) { return bot.allow_repeat_entries() || i != previous; };
  auto weight = [&](int i) { return i < bot.weights_size() ? std::max(0.0f, bot.weights(i)) : 1.0f; };
  float total = 0;
  for (int i = 0; i < n; ++i) {
    if (allowed(i)) {
      total += weight(i);
    }
  }
  if (total <= 0) {
    return spawn_count % n;
  }
  float pick = random(0, total);
  int chosen = 0;
  for (int i = 0; i < n; ++i) {
    if (!allowed(i)) {
      continue;
    }
    chosen = i;
    if (pick < weight(i)) {
      break;
    }
    pick -= weight(i);
  }
  return chosen;
}

float RegenerateHealth(const KovaaksCharacter& character,
                       float health,
                       double last_hit_time,
                       double from,
                       double to) {
  float rate = character.health_regen_per_second();
  double start = std::max(from, last_hit_time + character.health_regen_delay_seconds());
  if (rate == 0 || to <= start) {
    return health;
  }
  return std::min(character.max_health(), health + rate * (float)(to - start));
}

bool HasFallenOutOfWorld(const KovaaksScenarioDef& def, const glm::vec3& position) {
  // 1000 Unreal units below the map.
  constexpr float kFallDistance = 100;
  return def.has_bounds_min() && position.z < def.bounds_min().z() - kFallDistance;
}

}  // namespace aim::kovaaks
