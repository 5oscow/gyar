#pragma once

#include <functional>
#include <optional>
#include <vector>

#include "aim/proto/scenario.pb.h"
#include "glm/vec3.hpp"

// How converted KovaaK's bots move: Unreal style character physics against the map's solids,
// driven by KovaaK's dodge profiles. Free of rendering so it can be unit tested.
//
// KovaaK's never documented its bot AI, so the dodge behavior follows the meaning of each dodge
// profile setting rather than KovaaK's exact code: the same strafe lengths, pauses, distances and
// jump rates, not the same random sequence.
namespace aim::kovaaks {

// The map's convex solids.
class CollisionWorld {
 public:
  CollisionWorld() {}
  explicit CollisionWorld(const google::protobuf::RepeatedPtrField<KovaaksSolid>& solids);

  struct Contact {
    bool on_ground = false;
    bool hit_wall = false;
    // Average outward normal of the walls touched.
    glm::vec3 wall_normal{0};
    bool hit_ceiling = false;
  };

  // Pushes a vertical capsule (radius, half_height from center to tip) out of every solid.
  Contact ResolveCapsule(glm::vec3* center, float radius, float half_height) const;

  // True when a solid that blocks sight crosses the segment from a to b.
  bool BlocksSight(const glm::vec3& a, const glm::vec3& b) const;

 private:
  struct Plane {
    glm::vec3 normal;
    float distance;
  };
  struct Solid {
    std::vector<Plane> planes;
    bool see_through = false;
  };

  std::vector<Solid> solids_;
};

// Unreal's CharacterMovementComponent::CalcVelocity for one step: turning friction while
// accelerating, braking otherwise, clamped to max_speed. velocity is horizontal.
void CalcGroundVelocity(glm::vec3* velocity,
                        float dt,
                        const glm::vec3& acceleration,
                        float max_speed,
                        float friction,
                        float braking_friction,
                        float braking_deceleration);

// Unreal's ApplyVelocityBraking.
void ApplyVelocityBraking(glm::vec3* velocity, float dt, float friction, float braking_deceleration);

using RandomFn = std::function<float(float, float)>;

// Seconds per physics step of the bots.
inline constexpr double kBotStepSeconds = 1.0 / 300.0;

class BotMover {
 public:
  // height is the full height of the bot's collision capsule.
  BotMover(const KovaaksMovement& movement,
           float radius,
           float height,
           const CollisionWorld* world,
           RandomFn random);

  // Places the bot. The dodge timers restart as configured for the first or a later spawn.
  void Spawn(const glm::vec3& position, double time);

  // Simulates up to time. target is the player's eye position.
  void Update(double time, const glm::vec3& target);

  // Records damage for damage reactions.
  void OnDamage(double time, float damage);

  // Adds to the bot's velocity, like Unreal's LaunchCharacter: the bot leaves the ground.
  void AddImpulse(const glm::vec3& velocity);

  // Uses this (helper) bot's knocks that are due by time on the victims.
  void Knock(double time, const std::vector<BotMover*>& victims);
  // Uses this bot's knocks that are due by time on its target (the player), a body of
  // target_radius centered at target. Returns the velocity they add to it.
  glm::vec3 KnockTarget(double time, const glm::vec3& target, float target_radius);

  // The bot's health as a fraction of its maximum, for abilities used only within a health range.
  void set_health_fraction(float fraction) {
    health_fraction_ = fraction;
  }

  // How the bot's target (the player) moves, for strafing that follows the target's.
  void set_target_velocity(const glm::vec3& velocity) {
    target_velocity_ = velocity;
  }

  // Health gained (or lost) from abilities used since the last call.
  float TakeHealthChange() {
    float change = health_change_;
    health_change_ = 0;
    return change;
  }

  // Damage dealt to the target (the player) by weapon abilities since the last call.
  float TakeTargetDamage() {
    float damage = target_damage_;
    target_damage_ = 0;
    return damage;
  }

  // Crouched on the ground, which shrinks the hitbox.
  bool crouching() const {
    return crouched_ && on_ground_;
  }

  const glm::vec3& position() const {
    return position_;
  }
  const glm::vec3& velocity() const {
    return velocity_;
  }
  float radius() const {
    return radius_;
  }
  bool on_ground() const {
    return on_ground_;
  }
  // 1 right, -1 left, 0 pausing between strafes.
  int strafe_direction() const {
    return in_strafe_pause_ ? 0 : lr_dir_;
  }
  int profile_index() const {
    return profile_index_;
  }
  bool crouched() const {
    return crouched_;
  }
  bool thrusting() const {
    return thrusting_;
  }
  // The ability being used, or -1.
  int active_ability() const {
    return active_ability_;
  }

 private:
  // How a timer restarts when a profile starts: from the profile's initial direction, in the
  // current direction, or not at all.
  enum class Restart { kInitial, kContinue, kKeep };

  const KovaaksDodgeProfile* profile() const;
  void StartProfile(double time, Restart lr, Restart fb);
  void PickNextProfile(double time, Restart lr, Restart fb);
  int InitialDirection(int configured);
  void StartStrafe(double time, int dir);
  void StartForwardBack(double time, int dir);
  void UpdateDodge(double time, const glm::vec3& target);
  void Step(double time, float dt, const glm::vec3& target);
  void UpdateAbilities(double time, const glm::vec3& target, const glm::vec3& input);
  bool CanUseAbility(int index, double time, const glm::vec3& target) const;
  void StartAbility(int index, double time, const glm::vec3& target, const glm::vec3& input);
  void ReverseStrafe(double time);
  void SeekStep(float dt, const glm::vec3& target);
  float Random(float min, float max) {
    return min >= max ? min : random_(min, max);
  }
  bool Chance(float p) {
    return p >= 1 || (p > 0 && random_(0, 1) < p);
  }

  KovaaksMovement movement_;
  float radius_;
  float half_height_;
  const CollisionWorld* world_;
  RandomFn random_;

  glm::vec3 position_{0};
  glm::vec3 velocity_{0};
  bool on_ground_ = false;
  double sim_time_ = 0;
  bool spawned_before_ = false;
  glm::vec3 last_forward_{0, -1, 0};

  int profile_index_ = -1;
  double profile_end_time_ = 0;

  int lr_dir_ = 1;
  double lr_end_time_ = 0;
  bool in_strafe_pause_ = false;
  double strafe_pause_end_time_ = 0;

  int fb_dir_ = 0;
  double fb_end_time_ = 0;

  int ud_dir_ = 1;
  double ud_end_time_ = 0;
  bool in_ud_pause_ = false;
  double ud_pause_end_time_ = 0;

  double next_jump_time_ = 0;
  bool crouched_ = false;
  double next_crouch_time_ = 0;

  std::optional<double> pending_reverse_time_;
  bool was_blocked_ = false;

  // Jetpack.
  float fuel_ = 0;
  // When the jump input started being held in the air, or < 0.
  double jet_hold_start_ = -1;
  bool thrusting_ = false;

  // Abilities.
  void UseWeaponAbility(int index, double time, const glm::vec3& target);
  // The velocity a knock adds to a victim of victim_radius at victim, if it reaches it.
  std::optional<glm::vec3> KnockImpulse(const KovaaksKnock& knock,
                                        const glm::vec3& victim,
                                        float victim_radius);

  struct AbilityState {
    int charges = 0;
    // When the next charge comes back.
    double recharge_time = 1e18;
    double last_use_time = -1e9;
  };
  std::vector<AbilityState> abilities_;
  double next_ability_check_time_ = 0;
  double ability_lockout_end_time_ = 0;
  int active_ability_ = -1;
  double ability_end_time_ = 0;
  glm::vec3 dash_velocity_{0};
  float health_fraction_ = 1;

  // When each knock is next used.
  std::vector<double> next_knock_times_;

  // Following the target's strafing.
  glm::vec3 target_velocity_{0};
  int observed_target_dir_ = 0;
  double follow_start_time_ = 0;
  int follow_dir_ = 0;

  // Jump held by a jetpack bot that decides on its jump timer.
  bool timer_jump_held_ = false;
  float health_change_ = 0;
  float target_damage_ = 0;

  double damage_window_start_ = -1e9;
  float damage_in_window_ = 0;
  double last_damage_reaction_time_ = -1e9;
  std::optional<double> pending_damage_reaction_time_;
};

// The player's own movement: the character's physics driven by the movement keys.
class PlayerMover {
 public:
  PlayerMover(const KovaaksPlayerMovement& movement, const CollisionWorld* world);

  struct Input {
    // -1..1: left/right and back/forward.
    float right = 0;
    float forward = 0;
    bool jump = false;
    bool crouch = false;
    // Where the player looks; only its horizontal part counts.
    glm::vec3 forward_direction{0, 1, 0};
  };

  // Places the player so the camera is at eye.
  void Spawn(const glm::vec3& eye, double time);

  // Simulates up to time with the input held throughout.
  void Update(double time, const Input& input);

  glm::vec3 eye() const {
    return center_ + eye_offset_;
  }
  const glm::vec3& center() const {
    return center_;
  }
  float radius() const {
    return radius_;
  }
  // Adds velocity, e.g. a bot's knockback, lifting the player off the ground.
  void AddImpulse(const glm::vec3& velocity) {
    velocity_ += velocity;
    on_ground_ = false;
  }
  const glm::vec3& velocity() const {
    return velocity_;
  }
  bool on_ground() const {
    return on_ground_;
  }

 private:
  void Step(double time, float dt, const Input& input);

  KovaaksMovement movement_;
  float radius_;
  float half_height_;
  glm::vec3 eye_offset_;
  const CollisionWorld* world_;

  glm::vec3 center_{0};
  glm::vec3 velocity_{0};
  bool on_ground_ = false;
  double sim_time_ = 0;
  float fuel_ = 0;
  double jet_hold_start_ = -1;
  bool thrusting_ = false;
};

// A bot of a scenario as UpdateBotGroup sees it.
struct GroupBot {
  BotMover* mover = nullptr;
  int team = 0;
  bool helper = false;
};

// Moves bots together, one physics step at a time, up to time. Helper bots follow the nearest bot
// of another team (or the player when there is none) and knock the other teams' bots; the other
// bots move against player. *group_time is how far the group has been simulated.
void UpdateBotGroup(double time,
                    const std::vector<GroupBot>& bots,
                    const glm::vec3& player,
                    double* group_time);

}  // namespace aim::kovaaks
