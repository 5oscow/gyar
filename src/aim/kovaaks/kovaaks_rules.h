#pragma once

#include <functional>
#include <optional>
#include <vector>

#include "aim/proto/scenario.pb.h"
#include "glm/vec3.hpp"

// The game rules of a converted KovaaK's scenario, kept free of rendering and input so they can be
// unit tested: when the weapon fires, how a run is scored and where bots spawn.
namespace aim::kovaaks {

// Decides when the weapon fires.
//
// Semi auto: a click fires if at least time_between_shots has passed since the last shot, and is
// otherwise ignored. Fully auto: holding fires immediately and then every time_between_shots, on an
// exact schedule independent of the frame rate. With a magazine, an empty weapon reloads for
// reload_seconds after its last shot before it can fire again.
class KovaaksGun {
 public:
  explicit KovaaksGun(const KovaaksWeapon& weapon);

  // Returns the times (seconds) of the shots fired since the last call, oldest first.
  // click_time is the time of a new press this update, if any.
  std::vector<double> Update(double now, std::optional<double> click_time, bool is_held);

  int ammo() const {
    return ammo_;
  }
  bool is_reloading(double now) const;

 private:
  bool CanFireAt(double time);
  void Fire(double time, std::vector<double>* shots);

  KovaaksWeapon weapon_;
  double last_shot_time_ = -1e9;
  // Time of the next scheduled fully automatic shot while held.
  std::optional<double> next_auto_shot_time_;
  int ammo_ = 0;
  double reload_done_time_ = -1e9;
};

struct KovaaksRunStats {
  int shots = 0;
  int hits = 0;
  int kills = 0;
  double damage = 0;
  // Damage of every bullet fired, hit or not.
  double damage_fired = 0;
  // Game seconds left on the timer when the run ended.
  double seconds_left = 0;
  // Movement based scoring points, before the cap.
  double movement_points = 0;
  // Distance the player traveled while it counted for score (unreal units).
  double distance = 0;
  double damage_taken = 0;
  // Direct hits on bots in the air.
  int midair_direct_hits = 0;

  float accuracy() const {
    return shots > 0 ? (float)hits / shots : 0;
  }
};

// KovaaK's score: kills, hits and damage weighted by the scenario's values, minus misses,
// optionally multiplied by accuracy (or its square root) and damage efficiency; plus points for
// the seconds left, movement and distance (each capped as configured).
double ComputeKovaaksScore(const KovaaksScoring& scoring, const KovaaksRunStats& stats);

// Damage of an explosion to a bot distance (world units) from its center, if within the radius.
std::optional<float> ExplosionDamage(const KovaaksProjectile& projectile, float distance);

// Damage of a bullet that hits at distance (world units), with the weapon's falloff.
float DamageAtDistance(const KovaaksWeapon& weapon, float distance);

// The weapon's current cone of fire: it grows with each shot and recovers over time.
class KovaaksSpreadState {
 public:
  explicit KovaaksSpreadState(const KovaaksWeapon& weapon);

  // Full cone angle in degrees at time.
  float Degrees(double time, bool moving);
  // Grows the spread after a shot at time.
  void OnShot(double time, bool moving);

 private:
  struct Stance {
    KovaaksSpread spread;
    bool enabled = false;
    float current = 0;
    double time = 0;
  };
  void Recover(Stance* stance, double time);

  Stance still_;
  Stance moving_;
};

// A random direction within a cone of full angle degrees around front (normalized), uniform over
// the cone's circle (or square). random(min, max) returns a uniform value.
glm::vec3 SpreadDirection(const glm::vec3& front,
                          float degrees,
                          bool square,
                          const std::function<float(float, float)>& random);

// Distance along the ray to an axis aligned box, if the ray hits it.
std::optional<float> IntersectRayBox(const glm::vec3& center,
                                     const glm::vec3& half_extents,
                                     const glm::vec3& origin,
                                     const glm::vec3& direction);

// Movement based scoring: each switch of strafe direction scores the points of the highest
// threshold that the previous direction was held for.
class MovementScorer {
 public:
  explicit MovementScorer(const KovaaksMovementScoring& scoring) : scoring_(scoring) {}

  // dir is the direction held at time (-1, 0 or 1). Returns the points scored.
  double Update(double time, int dir);

 private:
  KovaaksMovementScoring scoring_;
  int held_dir_ = 0;
  double held_since_ = 0;
  // The last direction held, and for how long.
  int last_dir_ = 0;
  double last_duration_ = 0;
};

// Whether travel counts for distance scoring under condition (see KovaaksScoring) while the
// player strafes player_dir and the aimed bot moves bot_dir across the screen (-1, 0 or 1).
bool DistanceCounts(int condition, int player_dir, int bot_dir);

// Result of damaging a bot.
struct DamageResult {
  float remaining_health = 0;
  // Damage that counts for score.
  double scored_damage = 0;
  bool killed = false;
};

DamageResult ApplyDamage(float health, float damage, bool count_over_damage);

// Distance along the ray to a vertical spheroid (horizontal radius `radius`, half height
// radius * vertical_scale), if the ray hits it. direction must be normalized.
std::optional<float> IntersectRaySpheroid(const glm::vec3& center,
                                          float radius,
                                          float vertical_scale,
                                          const glm::vec3& origin,
                                          const glm::vec3& direction);

// Picks where a bot spawns: a spawn point allowed for the bot's team, chosen by weight, plus the
// character's random spawn offset in the spawn point's frame. A position within
// blocked_spawn_radius of another bot is rejected and another one is tried. random(min, max)
// returns a uniform value.
glm::vec3 ChooseSpawnPosition(const KovaaksScenarioDef& def,
                              int team,
                              const KovaaksCharacter& character,
                              const std::vector<glm::vec3>& other_bot_positions,
                              const std::function<float(float, float)>& random);

// The bot's health after regenerating from time from to time to: regen_per_second, starting
// delay_seconds after the last hit, capped at max_health. 0 or less when it drained away.
float RegenerateHealth(const KovaaksCharacter& character,
                       float health,
                       double last_hit_time,
                       double from,
                       double to);

// True once a bot has dropped well below everything on the map, e.g. after spawning under the
// lowest floor. Unreal removes such actors; the scenario respawns the bot.
bool HasFallenOutOfWorld(const KovaaksScenarioDef& def, const glm::vec3& position);

// Picks the profile a spawn slot uses for its next spawn: in order (spawn_count is the number of
// earlier spawns), or by weight when randomized, avoiding a repeat of previous unless allowed.
int PickBotProfile(const KovaaksBot& bot,
                   int previous,
                   int spawn_count,
                   const std::function<float(float, float)>& random);

}  // namespace aim::kovaaks
