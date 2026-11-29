#include "kovaaks_bot.h"

#include <algorithm>
#include <cmath>

#include "aim/common/util.h"
#include "glm/geometric.hpp"
#include "glm/trigonometric.hpp"

namespace aim::kovaaks {
namespace {

// Physics steps per second. KovaaK's runs Unreal's movement once per frame, typically at a few
// hundred frames per second.
constexpr double kStepSeconds = kBotStepSeconds;
// Never simulate more than this much at once, e.g. after a pause or hitch.
constexpr double kMaxCatchUpSeconds = 0.25;
// Unreal ApplyVelocityBraking substep.
constexpr float kMaxBrakingStepSeconds = 1.0f / 33.0f;
// Unreal BRAKE_TO_STOP_VELOCITY (10 uu/s) in world units.
constexpr float kBrakeToStopVelocity = 1.0f;
constexpr int kCollisionIterations = 4;
// Surfaces facing up more than this are floors.
constexpr float kWalkableNormalZ = 0.7f;
// Unreal's default MaxStepHeight, 45 uu, in world units.
constexpr float kMaxStepHeight = 4.5f;
// Timers shorter than this are treated as this long, so a 0 duration can't toggle every step.
constexpr double kMinTimerSeconds = 0.01;
// The target counts as strafing above this sideways speed (world units per second).
constexpr float kTargetStrafeSpeed = 5;
// Seeking bots move at most this far between collision checks, so they can't pass through walls
// (KovaaK's thinnest walls are 1.6 units thick).
constexpr float kSeekPieceLength = 0.5f;
constexpr int kMaxSeekPieces = 256;

glm::vec3 Horizontal(const glm::vec3& v) {
  return glm::vec3(v.x, v.y, 0);
}

}  // namespace

CollisionWorld::CollisionWorld(const google::protobuf::RepeatedPtrField<KovaaksSolid>& solids) {
  for (const KovaaksSolid& s : solids) {
    Solid solid;
    for (const KovaaksPlane& p : s.planes()) {
      solid.planes.push_back({ToVec3(p.normal()), p.distance()});
    }
    solid.see_through = s.see_through();
    if (!solid.planes.empty()) {
      solids_.push_back(std::move(solid));
    }
  }
}

bool CollisionWorld::BlocksSight(const glm::vec3& a, const glm::vec3& b) const {
  glm::vec3 d = b - a;
  for (const Solid& solid : solids_) {
    if (solid.see_through) {
      continue;
    }
    // Clip the segment to the inside of every plane.
    float enter = 0;
    float exit = 1;
    for (const Plane& plane : solid.planes) {
      float start = glm::dot(plane.normal, a) - plane.distance;
      float rate = glm::dot(plane.normal, d);
      if (std::abs(rate) < 1e-9f) {
        if (start > 0) {
          exit = -1;
          break;
        }
        continue;
      }
      float t = -start / rate;
      if (rate > 0) {
        exit = std::min(exit, t);
      } else {
        enter = std::max(enter, t);
      }
      if (enter >= exit) {
        break;
      }
    }
    // Grazing an edge or a face doesn't block.
    if (exit - enter > 1e-4f) {
      return true;
    }
  }
  return false;
}

CollisionWorld::Contact CollisionWorld::ResolveCapsule(glm::vec3* center,
                                                       float radius,
                                                       float half_height) const {
  Contact contact;
  if (radius <= 0) {
    return contact;
  }
  // Half the length of the capsule's core segment.
  float segment = std::max(0.0f, half_height - radius);
  glm::vec3 wall_sum(0);
  for (int iteration = 0; iteration < kCollisionIterations; ++iteration) {
    bool moved = false;
    for (const Solid& solid : solids_) {
      // Separating planes test: the capsule overlaps the solid when it reaches behind every face.
      // It is pushed out through the face it reaches least far behind.
      float best_distance = -1e30f;
      const Plane* best = nullptr;
      float floor_distance = -1e30f;
      const Plane* floor = nullptr;
      for (const Plane& plane : solid.planes) {
        float reach = radius + segment * std::abs(plane.normal.z);
        float d = glm::dot(plane.normal, *center) - plane.distance - reach;
        if (d > best_distance) {
          best_distance = d;
          best = &plane;
        }
        if (plane.normal.z > kWalkableNormalZ && d > floor_distance) {
          floor_distance = d;
          floor = &plane;
        }
      }
      if (best == nullptr || best_distance >= 0) {
        continue;
      }
      // Like Unreal's step up: a floor just a little above the bottom of the capsule is stood on
      // rather than walked into, so seams between floor pieces don't stop the bot.
      if (floor != nullptr && floor != best && floor_distance > -kMaxStepHeight) {
        best = floor;
        best_distance = floor_distance;
      }
      *center -= best_distance * best->normal;
      moved = true;
      if (best->normal.z > kWalkableNormalZ) {
        contact.on_ground = true;
      } else if (best->normal.z < -kWalkableNormalZ) {
        contact.hit_ceiling = true;
      } else {
        contact.hit_wall = true;
        wall_sum += Horizontal(best->normal);
      }
    }
    if (!moved) {
      break;
    }
  }
  if (contact.hit_wall && glm::length(wall_sum) > 1e-6f) {
    contact.wall_normal = glm::normalize(wall_sum);
  }
  return contact;
}

void ApplyVelocityBraking(glm::vec3* velocity, float dt, float friction, float braking_deceleration) {
  glm::vec3& v = *velocity;
  if (glm::dot(v, v) <= 0 || dt < 1e-6f) {
    return;
  }
  friction = std::max(0.0f, friction);
  braking_deceleration = std::max(0.0f, braking_deceleration);
  bool zero_friction = friction == 0;
  bool zero_braking = braking_deceleration == 0;
  if (zero_friction && zero_braking) {
    return;
  }
  glm::vec3 old = v;
  glm::vec3 reverse_acceleration =
      zero_braking ? glm::vec3(0) : -braking_deceleration * glm::normalize(v);
  float remaining = dt;
  while (remaining >= 1e-6f) {
    float step = (remaining > kMaxBrakingStepSeconds && !zero_friction)
                     ? std::min(kMaxBrakingStepSeconds, remaining * 0.5f)
                     : remaining;
    remaining -= step;
    v = v + (-friction * v + reverse_acceleration) * step;
    if (glm::dot(v, old) <= 0) {
      v = glm::vec3(0);
      return;
    }
  }
  float speed_squared = glm::dot(v, v);
  if (speed_squared <= 1e-8f ||
      (!zero_braking && speed_squared <= kBrakeToStopVelocity * kBrakeToStopVelocity)) {
    v = glm::vec3(0);
  }
}

void CalcGroundVelocity(glm::vec3* velocity,
                        float dt,
                        const glm::vec3& acceleration,
                        float max_speed,
                        float friction,
                        float braking_friction,
                        float braking_deceleration) {
  glm::vec3& v = *velocity;
  bool zero_acceleration = glm::dot(acceleration, acceleration) <= 0;
  float speed = glm::length(v);
  bool over_max = speed > max_speed;
  if (zero_acceleration || over_max) {
    glm::vec3 old = v;
    ApplyVelocityBraking(&v, dt, braking_friction, braking_deceleration);
    // Braking doesn't take a bot that was over max speed below it while it accelerates forward.
    if (over_max && glm::length(v) < max_speed && glm::dot(acceleration, old) > 0) {
      v = glm::normalize(old) * max_speed;
    }
  } else {
    // Friction turns the velocity towards the acceleration.
    glm::vec3 direction = glm::normalize(acceleration);
    v = v - (v - direction * speed) * std::min(dt * friction, 1.0f);
  }
  if (!zero_acceleration) {
    float new_max = glm::length(v) > max_speed ? glm::length(v) : max_speed;
    v += acceleration * dt;
    float new_speed = glm::length(v);
    if (new_speed > new_max && new_speed > 0) {
      v *= new_max / new_speed;
    }
  }
}

BotMover::BotMover(const KovaaksMovement& movement,
                   float radius,
                   float height,
                   const CollisionWorld* world,
                   RandomFn random)
    : movement_(movement),
      radius_(radius),
      half_height_(std::max(radius, height * 0.5f)),
      world_(world),
      random_(std::move(random)) {}

const KovaaksDodgeProfile* BotMover::profile() const {
  if (!movement_.dodges() || profile_index_ < 0 ||
      profile_index_ >= movement_.dodge_profiles_size()) {
    return nullptr;
  }
  return &movement_.dodge_profiles(profile_index_);
}

void BotMover::Spawn(const glm::vec3& position, double time) {
  position_ = position;
  velocity_ = glm::vec3(0);
  on_ground_ = false;
  sim_time_ = time;
  pending_reverse_time_.reset();
  pending_damage_reaction_time_.reset();
  was_blocked_ = false;
  damage_in_window_ = 0;
  damage_window_start_ = -1e9;
  fuel_ = movement_.jetpack().full_fuel_seconds();
  jet_hold_start_ = -1;
  timer_jump_held_ = false;
  observed_target_dir_ = 0;
  follow_dir_ = 0;
  thrusting_ = false;
  abilities_.assign(movement_.abilities_size(), AbilityState());
  for (int i = 0; i < movement_.abilities_size(); ++i) {
    const KovaaksMovementAbility& a = movement_.abilities(i);
    abilities_[i].charges = a.charges_on_spawn();
    if (abilities_[i].charges < a.max_charges()) {
      abilities_[i].recharge_time = time + a.recharge_seconds();
    }
  }
  next_ability_check_time_ = time + movement_.ability_check_seconds();
  ability_lockout_end_time_ = 0;
  active_ability_ = -1;
  next_knock_times_.clear();
  for (const KovaaksKnock& knock : movement_.knocks()) {
    next_knock_times_.push_back(time + knock.interval_seconds());
  }

  bool first = !spawned_before_;
  spawned_before_ = true;
  if (!movement_.dodges() || movement_.dodge_profiles_size() == 0) {
    return;
  }
  if (first) {
    if (movement_.randomize_profiles()) {
      PickNextProfile(time, Restart::kInitial, Restart::kInitial);
    } else {
      profile_index_ = 0;
      StartProfile(time, Restart::kInitial, Restart::kInitial);
    }
    return;
  }
  const KovaaksDodgeProfile* p = profile();
  if (p == nullptr) {
    return;
  }
  if (p->reset_lr_on_spawn()) {
    StartStrafe(time, InitialDirection(p->initial_right()));
  }
  if (p->reset_fb_on_spawn()) {
    StartForwardBack(time, InitialDirection(p->initial_forward()));
  }
}

int BotMover::InitialDirection(int configured) {
  if (configured != 0) {
    return configured > 0 ? 1 : -1;
  }
  return Chance(0.5f) ? 1 : -1;
}

void BotMover::StartProfile(double time, Restart lr, Restart fb) {
  float max_change = movement_.max_profile_change_seconds();
  profile_end_time_ =
      max_change > 0
          ? time + std::max(kMinTimerSeconds,
                            (double)Random(movement_.min_profile_change_seconds(), max_change))
          : 1e18;
  const KovaaksDodgeProfile* p = profile();
  if (p == nullptr) {
    return;
  }
  if (lr == Restart::kInitial) {
    StartStrafe(time, InitialDirection(p->initial_right()));
  } else if (lr == Restart::kContinue) {
    StartStrafe(time, lr_dir_);
  }
  if (fb == Restart::kInitial) {
    StartForwardBack(time, InitialDirection(p->initial_forward()));
  } else if (fb == Restart::kContinue) {
    StartForwardBack(time, fb_dir_ == 0 ? InitialDirection(p->initial_forward()) : fb_dir_);
  }
  ud_dir_ = Chance(0.5f) ? 1 : -1;
  in_ud_pause_ = false;
  ud_end_time_ = time + std::max(kMinTimerSeconds,
                                 (double)Random(p->min_up_down_seconds(), p->max_up_down_seconds()));
  next_jump_time_ =
      time + std::max(kMinTimerSeconds, (double)Random(p->min_jump_seconds(), p->max_jump_seconds()));
  // Decide on crouching at the next step.
  crouched_ = false;
  next_crouch_time_ = time;
}

void BotMover::PickNextProfile(double time, Restart lr, Restart fb) {
  int n = movement_.dodge_profiles_size();
  if (n == 0) {
    return;
  }
  auto weight = [&](int i) {
    return i < movement_.dodge_profile_weights_size() ? movement_.dodge_profile_weights(i) : 1.0f;
  };
  int next = 0;
  if (n > 1 && movement_.randomize_profiles()) {
    auto allowed = [&](int i) {
      return movement_.repeat_profiles() || i != profile_index_;
    };
    float total = 0;
    for (int i = 0; i < n; ++i) {
      if (allowed(i)) {
        total += weight(i);
      }
    }
    float pick = Random(0, total);
    next = -1;
    for (int i = 0; i < n; ++i) {
      if (!allowed(i)) {
        continue;
      }
      next = i;
      if (pick < weight(i)) {
        break;
      }
      pick -= weight(i);
    }
    next = std::max(next, 0);
  } else if (n > 1) {
    next = (profile_index_ + 1) % n;
  }
  profile_index_ = next;
  StartProfile(time, lr, fb);
}

void BotMover::StartStrafe(double time, int dir) {
  const KovaaksDodgeProfile* p = profile();
  lr_dir_ = dir >= 0 ? 1 : -1;
  in_strafe_pause_ = false;
  if (p == nullptr) {
    return;
  }
  float mult = lr_dir_ > 0 ? p->right_time_mult() : p->left_time_mult();
  double duration = Random(p->min_lr_seconds(), p->max_lr_seconds()) * mult;
  lr_end_time_ = time + std::max(kMinTimerSeconds, duration);
}

void BotMover::StartForwardBack(double time, int dir) {
  const KovaaksDodgeProfile* p = profile();
  fb_dir_ = dir;
  if (p == nullptr) {
    return;
  }
  float mult = fb_dir_ > 0 ? p->forward_time_mult() : p->back_time_mult();
  double duration = Random(p->min_fb_seconds(), p->max_fb_seconds()) * mult;
  fb_end_time_ = time + std::max(kMinTimerSeconds, duration);
}

void BotMover::ReverseStrafe(double time) {
  StartStrafe(time, -lr_dir_);
}

void BotMover::OnDamage(double time, float damage) {
  const KovaaksDodgeProfile* p = profile();
  if (p == nullptr ||
      !(p->damage_reaction_changes_direction() || p->damage_reaction_changes_profile())) {
    return;
  }
  if (time - damage_window_start_ > p->damage_reaction_reset_seconds()) {
    damage_window_start_ = time;
    damage_in_window_ = 0;
  }
  damage_in_window_ += damage;
  if (damage_in_window_ < p->damage_reaction_threshold() || pending_damage_reaction_time_ ||
      time - last_damage_reaction_time_ < p->damage_reaction_cooldown_seconds()) {
    return;
  }
  damage_in_window_ = 0;
  last_damage_reaction_time_ = time;
  if (Chance(p->damage_reaction_ignore_chance())) {
    return;
  }
  pending_damage_reaction_time_ =
      time + Random(p->min_damage_reaction_delay_seconds(), p->max_damage_reaction_delay_seconds());
}

void BotMover::AddImpulse(const glm::vec3& velocity) {
  velocity_ += velocity;
  on_ground_ = false;
}

void BotMover::Knock(double time, const std::vector<BotMover*>& victims) {
  for (int i = 0; i < movement_.knocks_size() && i < (int)next_knock_times_.size(); ++i) {
    const KovaaksKnock& knock = movement_.knocks(i);
    double interval = std::max(1e-3, (double)knock.interval_seconds());
    while (next_knock_times_[i] <= time) {
      next_knock_times_[i] += interval;
      if (!Chance(knock.chance())) {
        continue;
      }
      for (BotMover* victim : victims) {
        std::optional<glm::vec3> impulse =
            KnockImpulse(knock, victim->position(), victim->radius());
        if (impulse) {
          victim->AddImpulse(*impulse);
        }
      }
    }
  }
}

glm::vec3 BotMover::KnockTarget(double time, const glm::vec3& target, float target_radius) {
  glm::vec3 total(0);
  for (int i = 0; i < movement_.knocks_size() && i < (int)next_knock_times_.size(); ++i) {
    const KovaaksKnock& knock = movement_.knocks(i);
    double interval = std::max(1e-3, (double)knock.interval_seconds());
    while (next_knock_times_[i] <= time) {
      next_knock_times_[i] += interval;
      if (!Chance(knock.chance())) {
        continue;
      }
      total += KnockImpulse(knock, target, target_radius).value_or(glm::vec3(0));
    }
  }
  return total;
}

std::optional<glm::vec3> BotMover::KnockImpulse(const KovaaksKnock& knock,
                                                const glm::vec3& victim,
                                                float victim_radius) {
  glm::vec3 to_victim = victim - position_;
  if (glm::length(to_victim) - victim_radius > knock.radius()) {
    return std::nullopt;
  }
  if (!knock.see_through_walls() && world_ != nullptr && world_->BlocksSight(position_, victim)) {
    return std::nullopt;
  }
  glm::vec3 away = Horizontal(to_victim);
  float length = glm::length(away);
  away = length > 1e-4f ? away / length : glm::vec3(0);
  float horizontal = Random(knock.min_horizontal_speed(), knock.max_horizontal_speed());
  float up = Random(knock.min_up_speed(), knock.max_up_speed());
  return away * horizontal + glm::vec3(0, 0, up);
}

void BotMover::SeekStep(float dt, const glm::vec3& target) {
  glm::vec3 start = position_;
  glm::vec3 remaining = target - position_;
  float distance = glm::length(remaining);
  float reach = movement_.max_speed() * dt;
  if (distance > reach && distance > 0) {
    remaining *= reach / distance;
  }
  // Move in small pieces, sliding along whatever pushes back.
  for (int i = 0; i < kMaxSeekPieces; ++i) {
    float length = glm::length(remaining);
    if (length < 1e-5f) {
      break;
    }
    glm::vec3 piece = remaining * std::min(1.0f, kSeekPieceLength / length);
    glm::vec3 expected = position_ + piece;
    position_ = expected;
    remaining -= piece;
    if (world_ == nullptr) {
      continue;
    }
    world_->ResolveCapsule(&position_, radius_, half_height_);
    glm::vec3 push = position_ - expected;
    float push_length = glm::length(push);
    if (push_length > 1e-7f) {
      glm::vec3 normal = push / push_length;
      float into = glm::dot(remaining, normal);
      if (into < 0) {
        remaining -= into * normal;
      }
    }
  }
  velocity_ = (position_ - start) / dt;
  on_ground_ = false;
}

void BotMover::UpdateDodge(double time, const glm::vec3& target) {
  if (profile() == nullptr) {
    return;
  }
  if (time >= profile_end_time_) {
    PickNextProfile(time, Restart::kContinue, Restart::kContinue);
  }
  const KovaaksDodgeProfile* p = profile();
  if (p == nullptr) {
    return;
  }

  if (pending_damage_reaction_time_ && time >= *pending_damage_reaction_time_) {
    pending_damage_reaction_time_.reset();
    if (p->damage_reaction_changes_profile()) {
      PickNextProfile(time, Restart::kContinue, Restart::kContinue);
      p = profile();
    }
    if (p->damage_reaction_changes_direction()) {
      ReverseStrafe(time);
    }
  }
  if (pending_reverse_time_ && time >= *pending_reverse_time_) {
    pending_reverse_time_.reset();
    ReverseStrafe(time);
  }

  // Following the target's strafing: once the target has strafed one way for the reaction delay,
  // the bot strafes along (or against) it until the target stops or turns.
  if (p->target_strafe() != 0) {
    glm::vec3 right(last_forward_.y, -last_forward_.x, 0);
    float lateral = glm::dot(target_velocity_, right);
    int dir = std::abs(lateral) > kTargetStrafeSpeed ? (lateral > 0 ? 1 : -1) : 0;
    if (dir != observed_target_dir_) {
      observed_target_dir_ = dir;
      follow_dir_ = 0;
      follow_start_time_ = time + Random(p->min_target_strafe_delay_seconds(),
                                         p->max_target_strafe_delay_seconds());
    }
    if (observed_target_dir_ != 0 && time >= follow_start_time_) {
      follow_dir_ = observed_target_dir_ * p->target_strafe();
    }
  } else {
    follow_dir_ = 0;
  }

  // Left/right.
  if (follow_dir_ != 0) {
    // A fresh strafe each time the bot starts following, so it carries on for a normal strafe
    // length once the target stops.
    if (lr_dir_ != follow_dir_ || in_strafe_pause_ || time >= lr_end_time_) {
      StartStrafe(time, follow_dir_);
    }
  } else if (in_strafe_pause_) {
    if (time >= strafe_pause_end_time_) {
      StartStrafe(time, lr_dir_);
    }
  } else if (time >= lr_end_time_) {
    int next = p->toggle_left_right() ? -lr_dir_ : (Chance(0.5f) ? 1 : -1);
    float pause = Random(p->min_strafe_pause_seconds(), p->max_strafe_pause_seconds());
    if (pause > 0) {
      lr_dir_ = next;
      in_strafe_pause_ = true;
      strafe_pause_end_time_ = time + pause;
    } else {
      StartStrafe(time, next);
    }
  }

  // Forward/back: back into range first, then optionally toggle.
  float distance = glm::length(target - position_);
  if (p->max_target_distance() > 0 && distance > p->max_target_distance()) {
    fb_dir_ = 1;
    fb_end_time_ = time;
  } else if (distance < p->min_target_distance()) {
    fb_dir_ = -1;
    fb_end_time_ = time;
  } else if (p->toggle_forward_back() && p->max_fb_seconds() > 0) {
    if (time >= fb_end_time_) {
      StartForwardBack(time, fb_dir_ == 0 ? (Chance(0.5f) ? 1 : -1) : -fb_dir_);
    }
  } else {
    fb_dir_ = 0;
  }

  // Up/down for flyers, and holding jump (then crouch) for jetpack bots.
  if (movement_.is_flyer() || movement_.has_jetpack()) {
    if (in_ud_pause_) {
      if (time >= ud_pause_end_time_) {
        in_ud_pause_ = false;
        ud_end_time_ = time + std::max(kMinTimerSeconds,
                                       (double)Random(p->min_up_down_seconds(),
                                                      p->max_up_down_seconds()));
      }
    } else if (time >= ud_end_time_) {
      ud_dir_ = -ud_dir_;
      float pause = Random(p->min_up_down_pause_seconds(), p->max_up_down_pause_seconds());
      if (pause > 0) {
        in_ud_pause_ = true;
        ud_pause_end_time_ = time + pause;
      } else {
        ud_end_time_ = time + std::max(kMinTimerSeconds,
                                       (double)Random(p->min_up_down_seconds(),
                                                      p->max_up_down_seconds()));
      }
    }
  }

  // Crouching.
  if (p->crouch_chance() <= 0) {
    crouched_ = false;
  } else if (time >= next_crouch_time_) {
    next_crouch_time_ = time + std::max(kMinTimerSeconds,
                                        (double)Random(p->min_crouch_seconds(),
                                                       p->max_crouch_seconds()));
    crouched_ = Chance(p->crouch_chance());
  }

  // Jumps.
  if (time >= next_jump_time_) {
    next_jump_time_ = time + std::max(kMinTimerSeconds,
                                      (double)Random(p->min_jump_seconds(), p->max_jump_seconds()));
    if (p->jetpack_jump_from_timer() && movement_.has_jetpack()) {
      // Held until the next decision: a jump off the ground, then thrust.
      timer_jump_held_ = Chance(p->jump_chance());
      return;
    }
    bool can_jump = !crouched_ || movement_.can_jump_from_crouch();
    if (on_ground_ && movement_.gravity() > 0 && !movement_.is_flyer() && can_jump &&
        Chance(p->jump_chance())) {
      velocity_.z = Random(movement_.jump_velocity_min(), movement_.jump_velocity_max());
      on_ground_ = false;
    }
  }
}

bool BotMover::CanUseAbility(int index, double time, const glm::vec3& target) const {
  const KovaaksMovementAbility& a = movement_.abilities(index);
  const AbilityState& state = abilities_[index];
  if (state.charges <= 0 || time - state.last_use_time < a.ai_reuse_seconds()) {
    return false;
  }
  if (on_ground_ ? !a.use_on_ground() : !a.use_in_air()) {
    return false;
  }
  if (health_fraction_ < a.min_health_fraction() || health_fraction_ > a.max_health_fraction()) {
    return false;
  }
  glm::vec3 to_target = target - position_;
  float distance = glm::length(to_target);
  if (distance < a.min_target_distance() || distance > a.max_target_distance()) {
    return false;
  }
  // Bots face the player horizontally, so only the vertical angle counts (none for bots that
  // aim at it).
  if (distance > 1e-4f && a.max_target_angle_degrees() < 180 && !movement_.aims_at_target()) {
    float cosine = glm::dot(last_forward_, to_target / distance);
    float angle = glm::degrees(std::acos(std::clamp(cosine, -1.0f, 1.0f)));
    if (angle > a.max_target_angle_degrees()) {
      return false;
    }
  }
  return true;
}

void BotMover::StartAbility(int index,
                            double time,
                            const glm::vec3& target,
                            const glm::vec3& input) {
  const KovaaksMovementAbility& a = movement_.abilities(index);
  AbilityState& state = abilities_[index];
  if (state.charges == a.max_charges()) {
    state.recharge_time = time + a.recharge_seconds();
  }
  state.charges--;
  state.last_use_time = time;
  health_change_ += a.health_change();
  ability_lockout_end_time_ = time + a.duration_seconds() + a.delay_after_use_seconds();
  active_ability_ = index;
  ability_end_time_ = time + a.duration_seconds();

  glm::vec3 direction = a.along_movement() ? input : target - position_;
  if (!a.can_go_vertical()) {
    direction = Horizontal(direction);
  }
  if (glm::length(direction) < 1e-4f) {
    direction = last_forward_;
  }
  direction = glm::normalize(direction);
  glm::vec3 velocity = direction * a.speed();
  if (!a.can_go_vertical()) {
    velocity.z = velocity_.z;
  }
  velocity.z += a.up_speed();
  dash_velocity_ = velocity;
  velocity_ = velocity;
  on_ground_ = on_ground_ && velocity_.z <= 0;
}

void BotMover::UpdateAbilities(double time, const glm::vec3& target, const glm::vec3& input) {
  if (abilities_.empty()) {
    return;
  }
  for (int i = 0; i < (int)abilities_.size(); ++i) {
    const KovaaksMovementAbility& a = movement_.abilities(i);
    AbilityState& state = abilities_[i];
    while (state.charges < a.max_charges() && time >= state.recharge_time) {
      state.charges++;
      state.recharge_time =
          state.charges < a.max_charges() ? state.recharge_time + a.recharge_seconds() : 1e18;
    }
  }
  // Weapon abilities go off whenever their conditions allow, dash or not.
  for (int i = 0; i < (int)abilities_.size(); ++i) {
    if (movement_.abilities(i).is_weapon() && CanUseAbility(i, time, target)) {
      UseWeaponAbility(i, time, target);
    }
  }
  if (active_ability_ >= 0) {
    if (time < ability_end_time_) {
      return;
    }
    velocity_ *= movement_.abilities(active_ability_).end_velocity_factor();
    active_ability_ = -1;
  }
  if (time < next_ability_check_time_) {
    return;
  }
  next_ability_check_time_ = time + std::max(kStepSeconds, (double)movement_.ability_check_seconds());
  if (time < ability_lockout_end_time_ || !Chance(movement_.ability_use_chance())) {
    return;
  }
  for (int i = 0; i < (int)abilities_.size(); ++i) {
    if (!movement_.abilities(i).is_weapon() && CanUseAbility(i, time, target)) {
      StartAbility(i, time, target, input);
      return;
    }
  }
}

void BotMover::UseWeaponAbility(int index, double time, const glm::vec3& target) {
  const KovaaksMovementAbility& a = movement_.abilities(index);
  AbilityState& state = abilities_[index];
  if (state.charges == a.max_charges()) {
    state.recharge_time = time + a.recharge_seconds();
  }
  state.charges--;
  state.last_use_time = time;
  health_change_ += a.health_change();
  float distance = glm::length(target - position_);
  if (a.player_damage_radius() > 0 && distance <= a.player_damage_radius()) {
    float t = distance / a.player_damage_radius();
    target_damage_ += a.player_damage_center() +
                      t * (a.player_damage_edge() - a.player_damage_center());
  }
}

void BotMover::Step(double time, float dt, const glm::vec3& target) {
  if (movement_.seeks_target()) {
    SeekStep(dt, target);
    return;
  }
  UpdateDodge(time, target);
  const KovaaksDodgeProfile* p = profile();

  glm::vec3 to_target = Horizontal(target - position_);
  if (glm::length(to_target) > 1e-4f) {
    last_forward_ = glm::normalize(to_target);
  }
  glm::vec3 forward = last_forward_;
  glm::vec3 right(forward.y, -forward.x, 0);

  float lateral = (p != nullptr && !in_strafe_pause_) ? (float)lr_dir_ : 0;
  float ahead = p != nullptr ? (float)fb_dir_ : 0;
  glm::vec3 raw = right * lateral + forward * ahead;
  glm::vec3 scaled = right * (lateral * movement_.strafe_speed_mult()) +
                     forward * (ahead * (ahead < 0 ? movement_.back_speed_mult() : 1.0f));
  glm::vec3 acceleration(0);
  bool crouching = crouched_ && on_ground_;
  float max_speed = crouching ? movement_.crouch_max_speed() : movement_.max_speed();
  float raw_length = glm::length(raw);
  if (raw_length > 0 && glm::length(scaled) > 0) {
    max_speed *= glm::length(scaled) / raw_length;
    acceleration = glm::normalize(scaled) *
                   (crouching ? movement_.crouch_acceleration() : movement_.acceleration());
  }

  glm::vec3 input = raw;
  if (movement_.is_flyer() && p != nullptr && !in_ud_pause_) {
    input.z = (float)ud_dir_;
  }
  UpdateAbilities(time, target, input);
  const KovaaksMovementAbility* ability =
      active_ability_ >= 0 ? &movement_.abilities(active_ability_) : nullptr;
  if (ability != nullptr && ability->blocks_movement()) {
    acceleration = glm::vec3(0);
  }

  // Jetpack: holding jump jumps off the ground, then thrusts in the air after a delay.
  thrusting_ = false;
  float air_control = movement_.air_control();
  if (movement_.has_jetpack()) {
    const KovaaksJetpack& jetpack = movement_.jetpack();
    bool jump_held = p != nullptr && (p->jetpack_jump_from_timer() ? timer_jump_held_
                                                                   : ud_dir_ > 0 && !in_ud_pause_);
    if (jump_held && on_ground_) {
      velocity_.z = std::max(velocity_.z,
                             Random(movement_.jump_velocity_min(), movement_.jump_velocity_max()));
      on_ground_ = false;
    }
    if (jump_held && !on_ground_) {
      if (jet_hold_start_ < 0) {
        jet_hold_start_ = time;
      }
      thrusting_ = time - jet_hold_start_ >= jetpack.activation_delay_seconds() && fuel_ > 0;
    } else {
      jet_hold_start_ = -1;
    }
    if (thrusting_) {
      fuel_ = std::max(0.0f, fuel_ - dt);
      air_control = jetpack.air_control();
    } else if (on_ground_ || jetpack.fuel_regens_in_air()) {
      fuel_ = std::min(jetpack.full_fuel_seconds(), fuel_ + jetpack.fuel_regen_per_second() * dt);
    }
  }

  float gravity = movement_.is_flyer() ? 0 : movement_.gravity();
  if (ability != nullptr && ability->negate_gravity()) {
    gravity = 0;
  }
  glm::vec3 horizontal = Horizontal(velocity_);
  if (on_ground_ || gravity <= 0) {
    CalcGroundVelocity(&horizontal,
                       dt,
                       acceleration,
                       max_speed,
                       movement_.friction(),
                       movement_.friction() * movement_.braking_friction_factor(),
                       movement_.braking_deceleration());
  } else {
    CalcGroundVelocity(&horizontal,
                       dt,
                       acceleration * air_control,
                       max_speed,
                       movement_.aerial_friction(),
                       movement_.aerial_friction() * movement_.braking_friction_factor(),
                       0);
  }
  if (ability != nullptr && ability->lock_direction()) {
    horizontal = Horizontal(dash_velocity_);
  }
  float vz = velocity_.z;
  if (ability != nullptr && ability->lock_direction() &&
      (ability->can_go_vertical() || ability->negate_gravity())) {
    vz = dash_velocity_.z;
  } else if (movement_.is_flyer()) {
    float target_vz = 0;
    float accel = std::max(movement_.flight_accel_up(), movement_.flight_accel_down());
    if (p != nullptr && !in_ud_pause_) {
      target_vz = ud_dir_ > 0 ? movement_.flight_velocity_up() : -movement_.flight_velocity_down();
      accel = ud_dir_ > 0 ? movement_.flight_accel_up() : movement_.flight_accel_down();
    }
    float delta = target_vz - vz;
    float max_delta = accel > 0 ? accel * dt : std::abs(delta);
    vz += std::clamp(delta, -max_delta, max_delta);
  } else {
    if (thrusting_) {
      float thrust = movement_.jetpack().thrust() * dt;
      float max_up = movement_.jetpack().max_up_speed();
      vz = max_up > 0 ? std::min(vz + thrust, std::max(vz, max_up)) : vz + thrust;
    }
    if (gravity > 0) {
      vz -= gravity * dt;
      if (movement_.terminal_velocity() > 0) {
        vz = std::max(vz, -movement_.terminal_velocity());
      }
    } else if (ability == nullptr && !thrusting_ && !movement_.has_jetpack()) {
      vz = 0;
    }
  }
  velocity_ = glm::vec3(horizontal.x, horizontal.y, vz);
  position_ += velocity_ * dt;

  if (world_ == nullptr) {
    return;
  }
  CollisionWorld::Contact contact = world_->ResolveCapsule(&position_, radius_, half_height_);
  on_ground_ = contact.on_ground && velocity_.z <= 0;
  if (contact.on_ground && velocity_.z < 0) {
    velocity_.z = 0;
  }
  if (contact.hit_ceiling && velocity_.z > 0) {
    velocity_.z = 0;
  }
  bool blocked = false;
  if (contact.hit_wall) {
    glm::vec3 n = contact.wall_normal;
    float into = glm::dot(velocity_, n);
    if (into < 0) {
      velocity_ -= (movement_.bounce_off_walls() ? 2.0f : 1.0f) * into * n;
    }
    blocked = lateral != 0 && glm::dot(right * lateral, n) < -0.3f;
  }
  if (blocked && !was_blocked_ && p != nullptr && !pending_reverse_time_ &&
      Chance(p->blocked_reverse_chance())) {
    pending_reverse_time_ =
        time + Random(p->min_blocked_reaction_seconds(), p->max_blocked_reaction_seconds());
  }
  was_blocked_ = blocked;
}

void BotMover::Update(double time, const glm::vec3& target) {
  if (time - sim_time_ > kMaxCatchUpSeconds) {
    sim_time_ = time - kMaxCatchUpSeconds;
  }
  while (sim_time_ + kStepSeconds <= time) {
    sim_time_ += kStepSeconds;
    Step(sim_time_, (float)kStepSeconds, target);
  }
}

void UpdateBotGroup(double time,
                    const std::vector<GroupBot>& bots,
                    const glm::vec3& player,
                    double* group_time) {
  if (time - *group_time > kMaxCatchUpSeconds) {
    *group_time = time - kMaxCatchUpSeconds;
  }
  std::vector<BotMover*> victims;
  while (*group_time + kStepSeconds <= time) {
    *group_time += kStepSeconds;
    double t = *group_time;
    for (const GroupBot& bot : bots) {
      if (!bot.helper) {
        bot.mover->Update(t, player);
      }
    }
    for (const GroupBot& helper : bots) {
      if (!helper.helper) {
        continue;
      }
      victims.clear();
      const BotMover* nearest = nullptr;
      float nearest_distance = 0;
      for (const GroupBot& other : bots) {
        if (other.helper || other.team == helper.team) {
          continue;
        }
        victims.push_back(other.mover);
        float distance = glm::distance(other.mover->position(), helper.mover->position());
        if (nearest == nullptr || distance < nearest_distance) {
          nearest = other.mover;
          nearest_distance = distance;
        }
      }
      helper.mover->Update(t, nearest != nullptr ? nearest->position() : player);
      helper.mover->Knock(t, victims);
    }
  }
}

PlayerMover::PlayerMover(const KovaaksPlayerMovement& movement, const CollisionWorld* world)
    : movement_(movement.movement()),
      radius_(movement.radius()),
      half_height_(std::max(0.5f * movement.height(), movement.radius())),
      eye_offset_(ToVec3(movement.eye_offset())),
      world_(world) {}

void PlayerMover::Spawn(const glm::vec3& eye, double time) {
  center_ = eye - eye_offset_;
  velocity_ = glm::vec3(0);
  on_ground_ = false;
  sim_time_ = time;
  fuel_ = movement_.jetpack().full_fuel_seconds();
  jet_hold_start_ = -1;
  thrusting_ = false;
}

void PlayerMover::Update(double time, const Input& input) {
  if (time - sim_time_ > kMaxCatchUpSeconds) {
    sim_time_ = time - kMaxCatchUpSeconds;
  }
  while (sim_time_ + kStepSeconds <= time) {
    sim_time_ += kStepSeconds;
    Step(sim_time_, (float)kStepSeconds, input);
  }
}

void PlayerMover::Step(double time, float dt, const Input& input) {
  glm::vec3 forward = Horizontal(input.forward_direction);
  forward = glm::length(forward) > 1e-4f ? glm::normalize(forward) : glm::vec3(0, 1, 0);
  glm::vec3 right(forward.y, -forward.x, 0);
  float lateral = std::clamp(input.right, -1.0f, 1.0f);
  float ahead = std::clamp(input.forward, -1.0f, 1.0f);
  glm::vec3 raw = right * lateral + forward * ahead;
  glm::vec3 scaled = right * (lateral * movement_.strafe_speed_mult()) +
                     forward * (ahead * (ahead < 0 ? movement_.back_speed_mult() : 1.0f));
  bool crouching =
      input.crouch && on_ground_ && movement_.crouch_max_speed() > 0 && !movement_.is_flyer();
  float max_speed = crouching ? movement_.crouch_max_speed() : movement_.max_speed();
  float accel = crouching && movement_.crouch_acceleration() > 0 ? movement_.crouch_acceleration()
                                                                 : movement_.acceleration();
  glm::vec3 acceleration(0);
  float raw_length = glm::length(raw);
  if (raw_length > 0 && glm::length(scaled) > 0) {
    // Diagonal input is no faster than straight input.
    max_speed *= glm::length(scaled) / raw_length;
    acceleration = glm::normalize(scaled) * accel;
  }

  // Jumping off the ground (a held jump jumps again on landing), then jetpack thrust in the air.
  thrusting_ = false;
  float air_control = movement_.air_control();
  if (input.jump && on_ground_ && !movement_.is_flyer() &&
      (!crouching || movement_.can_jump_from_crouch()) && movement_.jump_velocity_max() > 0) {
    velocity_.z = std::max(velocity_.z, movement_.jump_velocity_max());
    on_ground_ = false;
  }
  if (movement_.has_jetpack() && !movement_.is_flyer()) {
    const KovaaksJetpack& jetpack = movement_.jetpack();
    if (input.jump && !on_ground_) {
      if (jet_hold_start_ < 0) {
        jet_hold_start_ = time;
      }
      thrusting_ = time - jet_hold_start_ >= jetpack.activation_delay_seconds() && fuel_ > 0;
    } else {
      jet_hold_start_ = -1;
    }
    if (thrusting_) {
      fuel_ = std::max(0.0f, fuel_ - dt);
      air_control = jetpack.air_control();
    } else if (on_ground_ || jetpack.fuel_regens_in_air()) {
      fuel_ = std::min(jetpack.full_fuel_seconds(), fuel_ + jetpack.fuel_regen_per_second() * dt);
    }
  }

  float gravity = movement_.is_flyer() ? 0 : movement_.gravity();
  glm::vec3 horizontal = Horizontal(velocity_);
  if (on_ground_ || gravity <= 0) {
    CalcGroundVelocity(&horizontal,
                       dt,
                       acceleration,
                       max_speed,
                       movement_.friction(),
                       movement_.friction() * movement_.braking_friction_factor(),
                       movement_.braking_deceleration());
  } else {
    CalcGroundVelocity(&horizontal,
                       dt,
                       acceleration * air_control,
                       max_speed,
                       movement_.aerial_friction(),
                       movement_.aerial_friction() * movement_.braking_friction_factor(),
                       0);
  }
  float vz = velocity_.z;
  if (movement_.is_flyer()) {
    // Jump flies up, crouch flies down.
    int ud = input.jump == input.crouch ? 0 : (input.jump ? 1 : -1);
    float target_vz = ud > 0 ? movement_.flight_velocity_up()
                             : (ud < 0 ? -movement_.flight_velocity_down() : 0.0f);
    float flight_accel = ud > 0 ? movement_.flight_accel_up() : movement_.flight_accel_down();
    if (ud == 0) {
      flight_accel = std::max(movement_.flight_accel_up(), movement_.flight_accel_down());
    }
    float delta = target_vz - vz;
    float max_delta = flight_accel > 0 ? flight_accel * dt : std::abs(delta);
    vz += std::clamp(delta, -max_delta, max_delta);
  } else {
    if (thrusting_) {
      float thrust = movement_.jetpack().thrust() * dt;
      float max_up = movement_.jetpack().max_up_speed();
      vz = max_up > 0 ? std::min(vz + thrust, std::max(vz, max_up)) : vz + thrust;
    }
    if (gravity > 0) {
      vz -= gravity * dt;
      if (movement_.terminal_velocity() > 0) {
        vz = std::max(vz, -movement_.terminal_velocity());
      }
    } else if (!thrusting_) {
      // Without gravity nothing would bring the player back down after a jump or thrust.
      vz = 0;
    }
  }
  velocity_ = glm::vec3(horizontal.x, horizontal.y, vz);
  center_ += velocity_ * dt;
  if (world_ == nullptr) {
    return;
  }
  CollisionWorld::Contact contact = world_->ResolveCapsule(&center_, radius_, half_height_);
  on_ground_ = contact.on_ground && velocity_.z <= 0;
  if (contact.on_ground && velocity_.z < 0) {
    velocity_.z = 0;
  }
  if (contact.hit_ceiling && velocity_.z > 0) {
    velocity_.z = 0;
  }
  if (contact.hit_wall) {
    float into = glm::dot(velocity_, contact.wall_normal);
    if (into < 0) {
      velocity_ -= into * contact.wall_normal;
    }
  }
}

}  // namespace aim::kovaaks
