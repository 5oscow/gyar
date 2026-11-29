#include <SDL3/SDL.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "aim/common/geometry.h"
#include "aim/common/random.h"
#include "aim/common/times.h"
#include "aim/common/util.h"
#include "aim/kovaaks/kovaaks_bot.h"
#include "aim/kovaaks/kovaaks_map.h"
#include "aim/kovaaks/kovaaks_rules.h"
#include "aim/scenario/scenario.h"
#include "aim/scenario/tracking_sound.h"
#include "glm/geometric.hpp"
#include "glm/trigonometric.hpp"

namespace aim {
namespace {

using kovaaks::ApplyDamage;
using kovaaks::BotMover;
using kovaaks::ChooseSpawnPosition;
using kovaaks::CollisionWorld;
using kovaaks::ComputeKovaaksScore;
using kovaaks::KovaaksGun;
using kovaaks::KovaaksRunStats;
using kovaaks::PlayerMover;

// Health bars count down in this many steps for bots that take several hits.
constexpr int kHealthBarSteps = 1000;
// A tracked bot stays highlighted this many fire intervals after the last hit.
constexpr double kHitHighlightIntervals = 2.5;
constexpr double kNever = std::numeric_limits<double>::infinity();
// Drawn size of a projectile (world units).
constexpr float kProjectileDrawRadius = 0.6f;
// Seconds per projectile step.
constexpr double kProjectileStepSeconds = 1.0 / 240.0;
// A bot moves across the screen above this sideways speed (world units per second).
constexpr float kScreenStrafeSpeed = 5;
// How far the player may leave the map's bounds before being put back at the spawn.
constexpr float kOutOfMapMargin = 50;

struct BotState {
  std::optional<u16> target_id;
  float health = 0;
  double respawn_time = 0;
  double last_hit_time = -1e9;
  // When this spawn was first damaged by the player, or negative if it has not been.
  double first_hit_time = -1;
  // Regeneration starts its delay from the last damage (or the spawn).
  double last_damage_time = 0;
  double last_regen_time = 0;
  // The slot's profile used by the current (or last) spawn.
  int profile = 0;
  int spawn_count = 0;
  // One mover per profile, so each keeps its dodge state across respawns.
  std::vector<std::unique_ptr<BotMover>> movers;
  // An invisible bot on the player's team that pushes the others around. It is never a target.
  bool helper = false;
  // Deaths left before the slot stops spawning; < 0 means unlimited.
  int lives_left = -1;
  // When the bot next damages itself.
  double next_self_damage_time = kNever;
  glm::vec3 last_position{0};
  glm::vec3 velocity{0};
};

struct Projectile {
  glm::vec3 position{0};
  glm::vec3 velocity{0};
  double time = 0;
  double end_time = 0;
  float damage = 0;
  std::optional<u16> visual_id;
};

struct BotHit {
  int index = 0;
  float distance = 0;
  bool head = false;
};

// Plays a converted KovaaK's scenario: bots spawn at the map's spawn points, the weapon fires on
// KovaaK's schedule, and the run is scored with the scenario's own score formula.
class KovaaksScenario : public Scenario {
 public:
  explicit KovaaksScenario(const CreateScenarioParams& params)
      : Scenario(params),
        gun_(params.def.kovaaks_def().weapon()),
        spread_(params.def.kovaaks_def().weapon()),
        world_(params.def.kovaaks_def().solids()) {
    const KovaaksScoring& scoring = params.def.kovaaks_def().scoring();
    if (scoring.has_movement()) {
      movement_scorer_.emplace(scoring.movement());
    }
  }

 protected:
  void Initialize() override {
    const KovaaksScenarioDef& k = def_.kovaaks_def();
    bots_.resize(k.bots_size());
    auto random = [this](float min, float max) { return random_.GetInRange(min, max); };
    for (int i = 0; i < k.bots_size(); ++i) {
      for (const KovaaksBotProfile& profile : k.bots(i).profiles()) {
        bots_[i].movers.push_back(std::make_unique<BotMover>(profile.movement(),
                                                             profile.character().radius(),
                                                             profile.character().height(),
                                                             &world_,
                                                             random));
      }
    }
    for (int i = 0; i < k.bots_size(); ++i) {
      bots_[i].helper = k.bots(i).helper();
      bots_[i].lives_left = k.bots(i).max_lives() > 0 ? k.bots(i).max_lives() : -1;
      has_helpers_ = has_helpers_ || bots_[i].helper;
    }
    player_knock_charges_ = k.player_knock().max_charges();
    if (k.has_player_movement()) {
      player_ = std::make_unique<PlayerMover>(k.player_movement(), &world_);
      player_spawn_eye_ = camera_.GetPosition();
      player_->Spawn(player_spawn_eye_, 0);
      last_player_eye_ = player_spawn_eye_;
    }
    for (int i = 0; i < k.bots_size(); ++i) {
      if (bots_[i].helper) {
        SpawnHelper(i);
      } else {
        Spawn(i, 0);
      }
    }
  }

  float GetDurationSeconds() override {
    if (end_real_seconds_) {
      return *end_real_seconds_;
    }
    float duration = def_.kovaaks_def().duration_seconds();
    return duration > 0 ? duration : Scenario::GetDurationSeconds();
  }

  void UpdateState(UpdateStateData* data) override {
    if (end_real_seconds_) {
      return;
    }
    // Bots, the weapon and every timer run on game time, which Timescale slows down.
    double now = timer_.GetElapsedSeconds() * Timescale();
    double dt = std::max(0.0, now - last_update_time_);
    last_update_time_ = now;
    UpdatePlayer(now, dt);
    UpdateRecoil(dt);
    RespawnDueBots(now);
    RegenerateHealth(now);
    ApplySelfDamage(now);
    MoveBots(now, dt);

    std::optional<double> click_time;
    bool is_held = data->is_click_held;
    if (IsPoke()) {
      // The weapon fires by itself once the crosshair has rested on a bot.
      click_time = PokeClickTime(now);
      is_held = false;
    } else if (data->has_click) {
      click_time = ClickTimeInRun(data->click_time_ns, now);
    }
    std::vector<double> shots = gun_.Update(now, click_time, is_held);
    for (double shot_time : shots) {
      Shoot(shot_time);
    }
    UpdateWeaponSounds(now, click_time, is_held, !shots.empty());
    UpdateProjectiles(now);
    UpdateMovementScoring(now, dt);
    RespawnDueBots(now);
    UpdateHitHighlights(now);
    CheckRunEnd(now);
  }

  void OnPause() override {
    StopTrackingSound();
  }

  void OnScenarioDone() override {
    StopTrackingSound();
  }

  std::optional<StatsDbRow> GetStatsRow() override {
    StatsDbRow row;
    row.mm_per_360 = effective_cm_per_360_ * 10;
    KovaaksRunStats stats = stats_;
    if (end_game_time_) {
      double limit = def_.kovaaks_def().duration_seconds() * Timescale();
      stats.seconds_left = std::max(0.0, limit - *end_game_time_);
    }
    row.score = ComputeKovaaksScore(def_.kovaaks_def().scoring(), stats);
    if (stats_.hits > 0) {
      row.info.set_num_hits(stats_.hits);
    }
    if (stats_.shots > 0) {
      row.info.set_num_shots(stats_.shots);
    }
    return row;
  }

 private:
  // Seconds into the run when the click happened. Clicks are timestamped by the OS slightly before
  // this update runs.
  double ClickTimeInRun(u64 click_time_ns, double now) {
    if (click_time_ns == 0) {
      return now;
    }
    u64 now_ns = SDL_GetTicksNS();
    double age = now_ns > click_time_ns ? (now_ns - click_time_ns) / 1e9 : 0;
    // Ignore stale timestamps, e.g. a click delivered across a pause.
    if (age > 0.25) {
      return now;
    }
    return std::max(0.0, now - age * Timescale());
  }

  // The Poke variation of a scenario whose weapon fires one click at a time.
  bool IsPoke() const {
    ShotType::TypeCase type = def_.shot_type().type_case();
    return (type == ShotType::kPoke || type == ShotType::kPokeInstant) &&
           !def_.kovaaks_def().weapon().full_auto();
  }

  // The time of the shot the poke fires this update, if the crosshair has rested on a bot for long
  // enough.
  std::optional<double> PokeClickTime(double now) {
    std::optional<BotHit> hit = FindHitBot(
        camera_.GetPosition(), look_at_.front, def_.kovaaks_def().weapon().max_range(), 0);
    if (!hit) {
      poke_bot_.reset();
      return {};
    }
    double seconds = timer_.GetElapsedSeconds();
    if (!poke_bot_ || *poke_bot_ != hit->index) {
      poke_bot_ = hit->index;
      poke_start_seconds_ = seconds;
    }
    double kill_time = 0;
    if (def_.shot_type().type_case() == ShotType::kPoke) {
      kill_time = def_.shot_type().has_poke_kill_time_seconds()
                      ? def_.shot_type().poke_kill_time_seconds()
                      : kPokeBallKillTimeSeconds;
    }
    if (seconds - poke_start_seconds_ < kill_time) {
      return {};
    }
    // A bot that survives the shot needs the crosshair to rest on it again.
    poke_bot_.reset();
    return now;
  }

  double Timescale() const {
    float timescale = def_.kovaaks_def().timescale();
    return timescale > 0 ? timescale : 1.0;
  }

  // Ends the run now: the timer stops here and the seconds left count for score.
  void EndRun(double now) {
    if (end_real_seconds_) {
      return;
    }
    end_game_time_ = now;
    end_real_seconds_ = std::max(0.0f, timer_.GetElapsedSeconds());
    StopTrackingSound();
  }

  void CheckRunEnd(double now) {
    const KovaaksScenarioDef& k = def_.kovaaks_def();
    if (k.end_after_kills() > 0 && stats_.kills >= k.end_after_kills()) {
      EndRun(now);
      return;
    }
    if (k.end_after_damage() > 0 && stats_.damage >= k.end_after_damage()) {
      EndRun(now);
      return;
    }
    // Every bot has used up its lives.
    bool any_limited = false;
    for (const BotState& bot : bots_) {
      if (bot.helper) {
        continue;
      }
      if (bot.lives_left != 0 || bot.target_id) {
        return;
      }
      any_limited = true;
    }
    if (any_limited) {
      EndRun(now);
    }
  }

  // Keys --------------------------------------------------------------------------------------

  static bool IsScancodeHeld(const bool* keyboard, const std::string& name) {
    if (name.empty()) {
      return false;
    }
    SDL_Scancode scancode = SDL_GetScancodeFromName(name.c_str());
    return scancode != SDL_SCANCODE_UNKNOWN && keyboard[scancode];
  }

  static bool IsKeyHeld(const bool* keyboard, const KeyMapping& mapping, const char* fallback) {
    bool has_mapping = !mapping.mapping1().empty() || !mapping.mapping2().empty() ||
                       !mapping.mapping3().empty() || !mapping.mapping4().empty();
    if (!has_mapping) {
      return IsScancodeHeld(keyboard, fallback);
    }
    return IsScancodeHeld(keyboard, mapping.mapping1()) ||
           IsScancodeHeld(keyboard, mapping.mapping2()) ||
           IsScancodeHeld(keyboard, mapping.mapping3()) ||
           IsScancodeHeld(keyboard, mapping.mapping4());
  }

  // -1, 0 or 1 for a pair of opposite keys; both held cancel out.
  static int KeyAxis(bool negative, bool positive) {
    return negative == positive ? 0 : (positive ? 1 : -1);
  }

  // Player ------------------------------------------------------------------------------------

  void UpdatePlayer(double now, double dt) {
    // A preview plays itself: the keyboard belongs to the menus.
    static const bool kNoKeys[SDL_SCANCODE_COUNT] = {};
    const bool* keyboard = is_preview() ? kNoKeys : SDL_GetKeyboardState(nullptr);
    const Keybinds& keys = settings_.keybinds();
    strafe_input_ = KeyAxis(IsKeyHeld(keyboard, keys.left(), "A"),
                            IsKeyHeld(keyboard, keys.right(), "D"));
    forward_input_ = KeyAxis(IsKeyHeld(keyboard, keys.back(), "S"),
                             IsKeyHeld(keyboard, keys.forward(), "W"));
    UpdatePlayerKnock(now, IsKeyHeld(keyboard, keys.ability(), "E"));
    if (!player_) {
      return;
    }
    PlayerMover::Input input;
    input.right = (float)strafe_input_;
    input.forward = (float)forward_input_;
    input.jump = keyboard[SDL_SCANCODE_SPACE];
    input.crouch = keyboard[SDL_SCANCODE_LCTRL] || keyboard[SDL_SCANCODE_C];
    input.forward_direction = look_at_.front;
    player_->Update(now, input);
    glm::vec3 eye = player_->eye();
    const KovaaksScenarioDef& k = def_.kovaaks_def();
    glm::vec3 lo = ToVec3(k.bounds_min()) - glm::vec3(kOutOfMapMargin);
    glm::vec3 hi = ToVec3(k.bounds_max()) + glm::vec3(kOutOfMapMargin);
    if (glm::any(glm::lessThan(eye, lo)) || glm::any(glm::greaterThan(eye, hi))) {
      // Off the map (KovaaK's kills the player): back to the spawn.
      player_->Spawn(player_spawn_eye_, now);
      eye = player_->eye();
      last_player_eye_ = eye;
    }
    glm::vec3 moved = eye - last_player_eye_;
    last_player_eye_ = eye;
    moved_this_update_ = glm::length(glm::vec2(moved.x, moved.y));
    camera_.UpdatePosition(eye);
    (void)dt;
  }

  glm::vec3 PlayerVelocity() const {
    return player_ ? player_->velocity() : glm::vec3(0);
  }

  bool PlayerIsMoving() const {
    float threshold = def_.kovaaks_def().weapon().spread_stationary_speed();
    glm::vec3 v = PlayerVelocity();
    return glm::length(glm::vec2(v.x, v.y)) > std::max(threshold, 1e-3f);
  }

  void UpdateRecoil(double dt) {
    if (recoil_to_return_ <= 0 || dt <= 0) {
      return;
    }
    float step = std::min(recoil_to_return_, (float)(recoil_return_rate_ * dt));
    recoil_to_return_ -= step;
    camera_.UpdatePitch(camera_.GetPitch() - step);
  }

  void KickView() {
    const KovaaksWeapon& w = def_.kovaaks_def().weapon();
    if (w.max_recoil_up() == 0 && w.max_recoil_horizontal() == 0 && w.min_recoil_up() == 0 &&
        w.min_recoil_horizontal() == 0) {
      return;
    }
    float up = glm::radians(RandomIn(w.min_recoil_up(), w.max_recoil_up()));
    float side = glm::radians(RandomIn(w.min_recoil_horizontal(), w.max_recoil_horizontal()));
    if (random_.GetInRange(0, 1) < 0.5f) {
      side = -side;
    }
    camera_.UpdatePitch(camera_.GetPitch() + up);
    camera_.UpdateYaw(camera_.GetYaw() + side);
    look_at_ = camera_.GetLookAt();
    if (w.recoil_auto_reset() && up > 0) {
      recoil_to_return_ += up;
      float seconds = std::max(0.01f, w.recoil_reset_seconds());
      recoil_return_rate_ = recoil_to_return_ / seconds;
    }
  }

  float RandomIn(float min, float max) {
    return min >= max ? min : random_.GetInRange(min, max);
  }

  // The player's knock ability: on a press of the ability key with a charge left, it pushes the
  // bots in range that the player can see.
  void UpdatePlayerKnock(double now, bool key_down) {
    bool pressed = key_down && !ability_key_was_down_;
    ability_key_was_down_ = key_down;
    const KovaaksScenarioDef& k = def_.kovaaks_def();
    if (!k.has_player_knock()) {
      return;
    }
    const KovaaksPlayerKnock& pk = k.player_knock();
    while (player_knock_charges_ < pk.max_charges() && now >= player_knock_recharge_time_) {
      player_knock_charges_++;
      player_knock_recharge_time_ =
          player_knock_charges_ < pk.max_charges()
              ? player_knock_recharge_time_ + std::max(1e-3, (double)pk.recharge_seconds())
              : kNever;
    }
    if (!pressed || player_knock_charges_ <= 0 || now < player_knock_ready_time_) {
      return;
    }
    if (player_knock_charges_ == pk.max_charges()) {
      player_knock_recharge_time_ = now + pk.recharge_seconds();
    }
    player_knock_charges_--;
    player_knock_ready_time_ = now + pk.delay_after_use_seconds();
    const KovaaksKnock& knock = pk.knock();
    glm::vec3 eye = camera_.GetPosition();
    for (int i = 0; i < (int)bots_.size(); ++i) {
      BotState& bot = bots_[i];
      if (bot.helper || !bot.target_id) {
        continue;
      }
      BotMover& mover = *bot.movers[bot.profile];
      glm::vec3 to_bot = mover.position() - eye;
      if (glm::length(to_bot) - Profile(i).character().radius() > knock.radius()) {
        continue;
      }
      if (!knock.see_through_walls() && world_.BlocksSight(eye, mover.position())) {
        continue;
      }
      glm::vec3 away(to_bot.x, to_bot.y, 0);
      float length = glm::length(away);
      away = length > 1e-4f ? away / length : glm::vec3(0);
      float horizontal = RandomIn(knock.min_horizontal_speed(), knock.max_horizontal_speed());
      float up = RandomIn(knock.min_up_speed(), knock.max_up_speed());
      mover.AddImpulse(away * horizontal + glm::vec3(0, 0, up));
    }
  }

  // Counts a direct hit on a bot in the air, for midair scoring.
  void CountMidairHit(int index) {
    if (def_.kovaaks_def().scoring().per_midair_direct() == 0) {
      return;
    }
    BotState& bot = bots_[index];
    if (!bot.movers[bot.profile]->on_ground()) {
      stats_.midair_direct_hits++;
    }
  }

  // An explosion at point, direct being the bot hit directly (-1 for none): it damages and
  // pushes every bot in its radius. One hit counts for all of them.
  void Explode(const glm::vec3& point, double time, int direct) {
    const KovaaksProjectile& p = def_.kovaaks_def().weapon().projectile();
    bool any_hit = false;
    bool any_kill = false;
    for (int i = 0; i < (int)bots_.size(); ++i) {
      BotState& bot = bots_[i];
      if (bot.helper || !bot.target_id) {
        continue;
      }
      BotMover& mover = *bot.movers[bot.profile];
      glm::vec3 to_bot = mover.position() - point;
      float length = glm::length(to_bot);
      float distance =
          i == direct ? 0 : std::max(0.0f, length - Profile(i).character().radius());
      std::optional<float> damage = kovaaks::ExplosionDamage(p, distance);
      if (!damage || *damage <= 0) {
        continue;
      }
      if (p.knockback_per_damage() > 0) {
        glm::vec3 direction = length > 1e-4f ? to_bot / length : glm::vec3(0, 0, 1);
        mover.AddImpulse(direction * (*damage * p.knockback_per_damage()));
      }
      any_hit = true;
      any_kill = DamageBot(i, time, *damage, /*count_hit=*/false) || any_kill;
    }
    if (any_hit) {
      stats_.hits++;
    }
    PlayShotSound(any_hit, any_kill);
  }

  // Scoring from movement -----------------------------------------------------------------------

  void UpdateMovementScoring(double now, double dt) {
    const KovaaksScoring& scoring = def_.kovaaks_def().scoring();
    bool bot_alive = std::any_of(
        bots_.begin(), bots_.end(), [](const BotState& b) { return !b.helper && b.target_id; });
    if (movement_scorer_) {
      int dir = scoring.movement().forward_back() ? forward_input_ : strafe_input_;
      double points = movement_scorer_->Update(now, dir);
      if (!scoring.movement().require_bot_alive() || bot_alive) {
        stats_.movement_points += points;
      }
    }
    if (scoring.per_distance() != 0 && player_) {
      int bot_dir = AimedBotScreenDirection();
      if (bot_dir != 0) {
        last_bot_dir_ = bot_dir;
        last_bot_dir_time_ = now;
      } else if (now - last_bot_dir_time_ <= scoring.distance_accept_seconds()) {
        bot_dir = last_bot_dir_;
      }
      if (kovaaks::DistanceCounts(scoring.distance_condition(), strafe_input_, bot_dir)) {
        stats_.distance += moved_this_update_ / kovaaks::kWorldUnitsPerUnrealUnit;
      }
    }
    (void)dt;
  }

  // Which way the bot nearest the crosshair moves across the screen.
  int AimedBotScreenDirection() {
    glm::vec3 eye = camera_.GetPosition();
    int best = -1;
    float best_cos = -2;
    for (int i = 0; i < (int)bots_.size(); ++i) {
      if (bots_[i].helper || !bots_[i].target_id) {
        continue;
      }
      glm::vec3 to = bots_[i].last_position - eye;
      float length = glm::length(to);
      if (length < 1e-4f) {
        continue;
      }
      float c = glm::dot(to / length, look_at_.front);
      if (c > best_cos) {
        best_cos = c;
        best = i;
      }
    }
    if (best < 0) {
      return 0;
    }
    float lateral = glm::dot(bots_[best].velocity, look_at_.right);
    return std::abs(lateral) > kScreenStrafeSpeed ? (lateral > 0 ? 1 : -1) : 0;
  }

  // Bots --------------------------------------------------------------------------------------

  void RespawnDueBots(double now) {
    for (int i = 0; i < (int)bots_.size(); ++i) {
      if (!bots_[i].helper && !bots_[i].target_id && bots_[i].lives_left != 0 &&
          bots_[i].respawn_time <= now) {
        Spawn(i, now);
      }
    }
  }

  const KovaaksBotProfile& Profile(int index) {
    return def_.kovaaks_def().bots(index).profiles(bots_[index].profile);
  }

  void MoveBots(double now, double dt) {
    glm::vec3 eye = camera_.GetPosition();
    glm::vec3 player_velocity = PlayerVelocity();
    if (has_helpers_) {
      // Helpers push bots every few steps, so everything moves in lockstep.
      std::vector<kovaaks::GroupBot> group;
      for (int i = 0; i < (int)bots_.size(); ++i) {
        BotState& state = bots_[i];
        if (state.helper || state.target_id) {
          BotMover* mover = state.movers[state.profile].get();
          if (!state.helper) {
            mover->set_health_fraction(state.health / Profile(i).character().max_health());
            mover->set_target_velocity(player_velocity);
          }
          group.push_back({.mover = mover,
                           .team = def_.kovaaks_def().bots(i).team(),
                           .helper = state.helper});
        }
      }
      kovaaks::UpdateBotGroup(now, group, eye, &group_time_);
    }
    for (int i = 0; i < (int)bots_.size(); ++i) {
      BotState& state = bots_[i];
      if (!state.target_id) {
        continue;
      }
      BotMover& mover = *state.movers[state.profile];
      if (!has_helpers_) {
        mover.set_health_fraction(state.health / Profile(i).character().max_health());
        mover.set_target_velocity(player_velocity);
        mover.Update(now, eye);
      }
      if (kovaaks::HasFallenOutOfWorld(def_.kovaaks_def(), mover.position())) {
        // Not a kill: the bot just comes back at a spawn point.
        Despawn(i, now);
        continue;
      }
      // Explosions that reach the player cost score (the player itself never dies).
      stats_.damage_taken += mover.TakeTargetDamage();
      if (player_ && !state.helper && Profile(i).movement().knocks_size() > 0) {
        glm::vec3 push = mover.KnockTarget(now, player_->center(), player_->radius());
        if (push != glm::vec3(0)) {
          player_->AddImpulse(push);
        }
      }
      float health_change = mover.TakeHealthChange();
      if (health_change != 0) {
        state.health = std::min(Profile(i).character().max_health(), state.health + health_change);
        if (state.health <= 0) {
          Expire(i, now);
          continue;
        }
        UpdateHealthBar(i);
      }
      if (dt > 0) {
        state.velocity = (mover.position() - state.last_position) / (float)dt;
      }
      state.last_position = mover.position();
      Target* target = target_manager_.GetMutableTarget(*state.target_id);
      if (target != nullptr) {
        ShapeTarget(Profile(i).character(), mover.position(), mover.crouching(), target);
      }
    }
  }

  // Places the target's hitbox for a bot at position, shrunk from the top while crouching.
  static void ShapeTarget(const KovaaksCharacter& character,
                          const glm::vec3& position,
                          bool crouching,
                          Target* target) {
    float height = character.height() > 0 ? character.height() : 2 * character.radius();
    float fraction = crouching && character.crouch_height_fraction() > 0
                         ? character.crouch_height_fraction()
                         : 1.0f;
    float lowered = 0.5f * height * (1 - fraction);
    float shown_height = height * fraction;
    target->position = position - glm::vec3(0, 0, lowered);
    target->radius = character.radius();
    if (character.is_box()) {
      target->box_half_extents =
          glm::vec3(character.radius(), character.radius(), 0.5f * shown_height);
    } else if (character.is_cylinder()) {
      target->is_pill = true;
      target->pill_up = glm::vec3(0, 0, 1);
      target->height = std::max(shown_height, 2 * character.radius());
    } else if (character.height() > 0) {
      target->vertical_scale = shown_height / (2 * character.radius());
    }
    if (character.has_head()) {
      target->head_radius = character.head_radius();
      target->head_offset = glm::vec3(0, 0, character.head_height() - lowered);
    }
  }

  // Removes a bot that died without being killed by the player.
  void Despawn(int index, double respawn_time) {
    BotState& state = bots_[index];
    u16 target_id = *state.target_id;
    target_manager_.RemoveTarget(target_id);
    AddRemoveTargetEvent(target_id);
    state.target_id.reset();
    state.respawn_time = respawn_time;
    state.next_self_damage_time = kNever;
  }

  // A bot that ran out of health by itself: it uses a life, like a kill.
  void Expire(int index, double now) {
    const KovaaksCharacter& character = Profile(index).character();
    // No "target expired" sound: imported scenarios mostly use this to swap a bot for the next one
    // on a timer, not to say the player was too slow.
    UseLife(index);
    Despawn(index,
            now + random_.GetInRange(character.min_respawn_delay_seconds(),
                                     character.max_respawn_delay_seconds()));
  }

  void UseLife(int index) {
    BotState& state = bots_[index];
    if (state.lives_left > 0) {
      state.lives_left--;
    }
  }

  void RegenerateHealth(double now) {
    for (int i = 0; i < (int)bots_.size(); ++i) {
      BotState& state = bots_[i];
      if (!state.target_id) {
        continue;
      }
      const KovaaksCharacter& character = Profile(i).character();
      double from = state.last_regen_time;
      state.last_regen_time = now;
      float health =
          kovaaks::RegenerateHealth(character, state.health, state.last_damage_time, from, now);
      if (health == state.health) {
        continue;
      }
      state.health = health;
      if (health <= 0) {
        Expire(i, now);
        continue;
      }
      UpdateHealthBar(i);
    }
  }

  void ApplySelfDamage(double now) {
    for (int i = 0; i < (int)bots_.size(); ++i) {
      BotState& state = bots_[i];
      if (!state.target_id || state.next_self_damage_time > now) {
        continue;
      }
      const KovaaksSelfDamage& self = Profile(i).self_damage();
      while (state.target_id && state.next_self_damage_time <= now) {
        state.health -= self.damage();
        state.next_self_damage_time += std::max(0.01f, self.interval_seconds());
        if (state.health <= 1e-4f) {
          Expire(i, now);
        }
      }
      if (state.target_id) {
        UpdateHealthBar(i);
      }
    }
  }

  void UpdateHealthBar(int index) {
    BotState& state = bots_[index];
    Target* target = target_manager_.GetMutableTarget(*state.target_id);
    if (target != nullptr && target->health_clicks > 0) {
      float max_health = Profile(index).character().max_health();
      target->click_count =
          (int)std::lround(kHealthBarSteps * (1 - std::max(0.0f, state.health) / max_health));
    }
  }

  void SpawnHelper(int index) {
    const KovaaksScenarioDef& k = def_.kovaaks_def();
    const KovaaksBot& bot = k.bots(index);
    BotState& slot = bots_[index];
    auto random = [this](float min, float max) { return random_.GetInRange(min, max); };
    slot.profile = kovaaks::PickBotProfile(bot, -1, 0, random);
    glm::vec3 position =
        ChooseSpawnPosition(k, bot.team(), bot.profiles(slot.profile).character(), {}, random);
    slot.movers[slot.profile]->Spawn(position, 0);
  }

  void Spawn(int index, double now) {
    const KovaaksScenarioDef& k = def_.kovaaks_def();
    const KovaaksBot& bot = k.bots(index);
    BotState& slot = bots_[index];
    auto random = [this](float min, float max) { return random_.GetInRange(min, max); };
    slot.profile = kovaaks::PickBotProfile(bot, slot.spawn_count > 0 ? slot.profile : -1,
                                           slot.spawn_count, random);
    slot.spawn_count++;
    const KovaaksBotProfile& profile = bot.profiles(slot.profile);
    const KovaaksCharacter& character = profile.character();
    std::vector<glm::vec3> others;
    for (const BotState& state : bots_) {
      if (state.target_id) {
        others.push_back(state.last_position);
      }
    }
    glm::vec3 position = ChooseSpawnPosition(k, bot.team(), character, others, random);
    slot.movers[slot.profile]->Spawn(position, now);

    Target target;
    ShapeTarget(character, position, false, &target);
    if (character.max_health() > k.weapon().damage_per_shot() * 1.0001f) {
      target.health_clicks = kHealthBarSteps;
      target.click_count = 0;
    }
    Target added = target_manager_.AddTarget(target);
    AddNewTargetEvent(added);

    slot.target_id = added.id;
    slot.health = character.max_health();
    slot.first_hit_time = -1;
    slot.last_damage_time = now;
    slot.last_regen_time = now;
    slot.last_position = position;
    slot.velocity = glm::vec3(0);
    slot.next_self_damage_time =
        profile.has_self_damage() ? now + profile.self_damage().first_seconds() : kNever;
  }

  // Shooting ----------------------------------------------------------------------------------

  // Where a ray first hits the bot, if it does. inflate widens the hitbox (projectile size).
  std::optional<BotHit> HitBot(int index,
                               const glm::vec3& origin,
                               const glm::vec3& direction,
                               float inflate) {
    Target* target = target_manager_.GetMutableTarget(*bots_[index].target_id);
    if (target == nullptr || !target->CanHit()) {
      return {};
    }
    std::optional<float> body;
    if (target->box_half_extents != glm::vec3(0)) {
      body = kovaaks::IntersectRayBox(
          target->position, target->box_half_extents + glm::vec3(inflate), origin, direction);
    } else if (target->is_pill) {
      Pill pill;
      pill.position = target->position;
      pill.up = target->pill_up;
      pill.radius = target->radius + inflate;
      pill.height = target->height + 2 * inflate;
      float distance = 0;
      if (IntersectRayPill(pill, origin, direction, &distance)) {
        body = distance;
      }
    } else {
      float radius = target->radius + inflate;
      float half_height = target->radius * target->vertical_scale + inflate;
      body = kovaaks::IntersectRaySpheroid(
          target->position, radius, half_height / radius, origin, direction);
    }
    std::optional<float> head;
    if (target->head_radius > 0) {
      head = kovaaks::IntersectRaySpheroid(target->position + target->head_offset,
                                           target->head_radius + inflate,
                                           1,
                                           origin,
                                           direction);
    }
    if (!body && !head) {
      return {};
    }
    BotHit hit;
    hit.index = index;
    hit.head = head && (!body || *head <= *body);
    hit.distance = hit.head ? *head : *body;
    return hit;
  }

  // The bot hit first by a ray, if any.
  std::optional<BotHit> FindHitBot(const glm::vec3& origin,
                                   const glm::vec3& direction,
                                   float max_distance,
                                   float inflate) {
    std::optional<BotHit> best;
    for (int i = 0; i < (int)bots_.size(); ++i) {
      if (bots_[i].helper || !bots_[i].target_id) {
        continue;
      }
      std::optional<BotHit> hit = HitBot(i, origin, direction, inflate);
      if (!hit || (max_distance > 0 && hit->distance > max_distance)) {
        continue;
      }
      if (!best || hit->distance < best->distance) {
        best = hit;
      }
    }
    return best;
  }

  // Only bots are aimed at (not projectiles or helpers).
  std::optional<std::vector<u16>> GetAimCandidateIds() override {
    std::vector<u16> ids;
    for (const BotState& bot : bots_) {
      if (!bot.helper && bot.target_id) {
        ids.push_back(*bot.target_id);
      }
    }
    return ids;
  }

  void Shoot(double shot_time) {
    const KovaaksWeapon& weapon = def_.kovaaks_def().weapon();
    bool moving = PlayerIsMoving();
    float spread = spread_.Degrees(shot_time, moving);
    spread_.OnShot(shot_time, moving);
    int bullets = std::max(1, weapon.shots_per_click());
    auto random = [this](float min, float max) { return random_.GetInRange(min, max); };
    glm::vec3 origin = camera_.GetPosition();
    bool any_hit = false;
    bool any_kill = false;
    for (int b = 0; b < bullets; ++b) {
      glm::vec3 direction = kovaaks::SpreadDirection(
          look_at_.front, spread, weapon.square_spread(), random);
      stats_.shots++;
      stats_.damage_fired += weapon.damage_per_shot();
      if (weapon.has_projectile()) {
        // Where a projectile ends up is only known later, so it isn't in the shot analysis.
        FireProjectile(shot_time, origin, direction);
        continue;
      }
      std::optional<BotHit> hit = FindHitBot(origin, direction, weapon.max_range(), 0);
      RecordShot(direction, hit ? bots_[hit->index].target_id : std::nullopt, hit && hit->head);
      if (!hit) {
        continue;
      }
      any_hit = true;
      CountMidairHit(hit->index);
      float damage = kovaaks::DamageAtDistance(weapon, hit->distance);
      if (hit->head) {
        damage *= weapon.head_multiplier() > 0 ? weapon.head_multiplier() : 1;
      }
      any_kill = DamageBot(hit->index, shot_time, damage) || any_kill;
    }
    KickView();
    if (weapon.has_projectile()) {
      return;
    }
    PlayShotSound(any_hit, any_kill);
  }

  // Sounds ------------------------------------------------------------------------------------
  //
  // Weapons fired one click at a time use the click sounds. Fully automatic weapons use the
  // tracking sounds, like the app's own tracking scenarios: one that fires faster than the tracking
  // sound rate plays the steady hit or miss tick while it fires, a slower one (or one firing
  // projectiles) plays a tracking sound per shot.

  double TrackingSoundInterval() const {
    return 1.0 / FirstGreaterThanZero(settings_.tracking_shots_per_second(),
                                      kDefaultHitSoundsPerSecond);
  }

  bool UsesTrackingCadence() const {
    const KovaaksWeapon& weapon = def_.kovaaks_def().weapon();
    return weapon.full_auto() && !weapon.has_projectile() &&
           weapon.time_between_shots_seconds() < TrackingSoundInterval();
  }

  void StopTrackingSound() {
    tracking_sound_.reset();
    last_shot_hit_ = false;
  }

  void UpdateWeaponSounds(double now, std::optional<double> click_time, bool is_held, bool fired) {
    const KovaaksWeapon& weapon = def_.kovaaks_def().weapon();
    bool reloading = gun_.is_reloading(now);
    // A one shot magazine is only how the weapon's fire rate is written, not a reload to hear.
    if (weapon.magazine_size() > 1) {
      if (weapon.full_auto()) {
        // Held through the reload, so there is no click to answer: it sounds once as it starts.
        if (reloading && !was_reloading_) {
          PlaySound(SoundType::RELOAD);
        }
      } else if (click_time && !fired && !IsPoke() && gun_.is_reloading(*click_time)) {
        // A click on an empty magazine.
        PlaySound(SoundType::RELOAD);
      }
    }
    was_reloading_ = reloading;

    if (!UsesTrackingCadence()) {
      return;
    }
    if (!is_held || reloading || end_real_seconds_) {
      StopTrackingSound();
      return;
    }
    if (!tracking_sound_ && !is_preview()) {
      tracking_sound_ = std::make_unique<TrackingSound>(settings_.sounds(),
                                                        settings_.tracking_shots_per_second(),
                                                        last_shot_hit_,
                                                        GetHoldStartTimeNs());
    }
    if (tracking_sound_) {
      tracking_sound_->DoTick(timer_.GetElapsedMicros(), last_shot_hit_, replay_.get());
    }
  }

  void PlayShotSound(bool hit, bool kill) {
    bool kill_sound = kill && kill_sound_due_;
    kill_sound_due_ = false;
    if (!def_.kovaaks_def().weapon().full_auto()) {
      PlaySound(kill  ? SoundType::CLICK_KILL
                : hit ? SoundType::CLICK_HIT
                      : SoundType::CLICK_MISS);
      return;
    }
    last_shot_hit_ = hit || kill;
    if (kill_sound) {
      PlaySound(SoundType::TRACKING_KILL);
      return;
    }
    hit = hit || kill;
    if (UsesTrackingCadence()) {
      // The tick carries it.
      return;
    }
    // Never faster than the tracking sound rate. Hits and misses are limited separately so a miss
    // can't swallow the hit that follows it.
    double seconds = timer_.GetElapsedSeconds();
    double& last = hit ? last_auto_hit_sound_seconds_ : last_auto_miss_sound_seconds_;
    if (seconds - last < TrackingSoundInterval() * 0.9) {
      return;
    }
    last = seconds;
    PlaySound(hit ? SoundType::TRACKING_HIT : SoundType::TRACKING_MISS);
  }

  // Damages a bot hit at time. Returns whether it died.
  bool DamageBot(int index, double time, float amount, bool count_hit = true) {
    const KovaaksScenarioDef& k = def_.kovaaks_def();
    BotState& bot = bots_[index];
    if (count_hit) {
      stats_.hits++;
    }
    bot.last_hit_time = time;
    bot.last_damage_time = time;
    if (bot.first_hit_time < 0) {
      bot.first_hit_time = time;
    }
    kovaaks::DamageResult damage;
    if (k.invincible_bots()) {
      // The damage counts (for score and the bot's reactions), but the bot keeps its health.
      damage.remaining_health = bot.health;
      damage.scored_damage = amount;
    } else {
      damage = ApplyDamage(bot.health, amount, k.scoring().count_over_damage());
    }
    stats_.damage += damage.scored_damage;
    bot.health = damage.remaining_health;
    bot.movers[bot.profile]->OnDamage(time, amount);

    UpdateHealthBar(index);
    if (!damage.killed) {
      return false;
    }
    stats_.kills++;
    // A bot that dies as fast as an automatic weapon hits it (one made to count hits, dying to
    // every bullet) is not a kill to hear: the tracking hit sound carries it.
    if (time - bot.first_hit_time >= TrackingSoundInterval() * Timescale()) {
      kill_sound_due_ = true;
    }
    if (bot.target_id) {
      RecordKill(*bot.target_id);
    }
    if (k.has_player_knock() && k.player_knock().charges_refunded_on_kill() > 0) {
      player_knock_charges_ = std::min(k.player_knock().max_charges(),
                                       player_knock_charges_ +
                                           k.player_knock().charges_refunded_on_kill());
      if (player_knock_charges_ == k.player_knock().max_charges()) {
        player_knock_recharge_time_ = kNever;
      }
    }
    UseLife(index);
    u16 target_id = *bot.target_id;
    target_manager_.RemoveTarget(target_id);
    AddRemoveTargetEvent(target_id);
    bot.target_id.reset();
    bot.next_self_damage_time = kNever;
    const KovaaksCharacter& character = Profile(index).character();
    bot.respawn_time = time + random_.GetInRange(character.min_respawn_delay_seconds(),
                                                 character.max_respawn_delay_seconds());
    return true;
  }

  // Projectiles -------------------------------------------------------------------------------

  void FireProjectile(double time, const glm::vec3& origin, const glm::vec3& direction) {
    const KovaaksProjectile& p = def_.kovaaks_def().weapon().projectile();
    Projectile projectile;
    projectile.position = origin;
    projectile.velocity = direction * p.speed();
    projectile.time = time;
    projectile.end_time = time + p.lifetime_seconds();
    projectile.damage = def_.kovaaks_def().weapon().damage_per_shot();
    Target visual;
    visual.position = origin;
    visual.radius = kProjectileDrawRadius;
    visual.is_ghost = true;
    projectile.visual_id = target_manager_.AddTarget(visual).id;
    projectiles_.push_back(projectile);
  }

  void UpdateProjectiles(double now) {
    if (projectiles_.empty()) {
      return;
    }
    const KovaaksWeapon& weapon = def_.kovaaks_def().weapon();
    float gravity = weapon.projectile().gravity();
    float inflate = weapon.projectile().hit_radius();
    bool explosive = weapon.projectile().explosion_radius() > 0;
    std::vector<Projectile> alive;
    for (Projectile& p : projectiles_) {
      bool done = false;
      while (!done && p.time + kProjectileStepSeconds <= now) {
        double step = kProjectileStepSeconds;
        p.time += step;
        glm::vec3 start = p.position;
        p.velocity.z -= gravity * (float)step;
        glm::vec3 end = start + p.velocity * (float)step;
        glm::vec3 delta = end - start;
        float length = glm::length(delta);
        if (length > 1e-6f) {
          glm::vec3 direction = delta / length;
          std::optional<BotHit> hit = FindHitBot(start, direction, length, inflate);
          if (hit) {
            CountMidairHit(hit->index);
            if (explosive) {
              Explode(start + direction * hit->distance, p.time, hit->index);
            } else {
              bool head = hit->head && weapon.head_multiplier() > 0;
              float damage = p.damage * (head ? weapon.head_multiplier() : 1.0f);
              bool killed = DamageBot(hit->index, p.time, damage);
              PlayShotSound(true, killed);
            }
            done = true;
            break;
          }
          if (!weapon.projectile().passes_through_world() && world_.BlocksSight(start, end)) {
            if (explosive && weapon.projectile().explodes_on_world()) {
              Explode(start, p.time, -1);
            } else {
              PlayShotSound(false, false);
            }
            done = true;
            break;
          }
        }
        p.position = end;
        if (p.time >= p.end_time) {
          // Ran out of range without hitting anything.
          PlayShotSound(false, false);
          done = true;
        }
      }
      if (done) {
        if (p.visual_id) {
          target_manager_.RemoveTarget(*p.visual_id);
        }
        continue;
      }
      if (p.visual_id) {
        Target* visual = target_manager_.GetMutableTarget(*p.visual_id);
        if (visual != nullptr) {
          visual->position = p.position;
        }
      }
      alive.push_back(p);
    }
    projectiles_ = std::move(alive);
  }

  void UpdateHitHighlights(double now) {
    double window = kHitHighlightIntervals * def_.kovaaks_def().weapon().time_between_shots_seconds();
    for (BotState& bot : bots_) {
      if (!bot.target_id) {
        continue;
      }
      Target* target = target_manager_.GetMutableTarget(*bot.target_id);
      if (target != nullptr) {
        target->is_hit = now - bot.last_hit_time <= window;
      }
    }
  }

  KovaaksGun gun_;
  std::unique_ptr<TrackingSound> tracking_sound_;
  // Whether the latest shot of a fully automatic weapon hit.
  bool last_shot_hit_ = false;
  bool was_reloading_ = false;
  // Set by a kill that took long enough to be heard as one (see DamageBot).
  bool kill_sound_due_ = false;
  // The bot the crosshair is resting on in a Poke run, and since when.
  std::optional<int> poke_bot_;
  double poke_start_seconds_ = 0;
  double last_auto_hit_sound_seconds_ = -1;
  double last_auto_miss_sound_seconds_ = -1;
  kovaaks::KovaaksSpreadState spread_;
  CollisionWorld world_;
  KovaaksRunStats stats_;
  int player_knock_charges_ = 0;
  double player_knock_recharge_time_ = kNever;
  double player_knock_ready_time_ = 0;
  bool ability_key_was_down_ = false;
  std::vector<BotState> bots_;
  bool has_helpers_ = false;
  // How far the bots have moved together, when there are helpers.
  double group_time_ = 0;
  double last_update_time_ = 0;
  Random random_;

  // The player, when it can move.
  std::unique_ptr<PlayerMover> player_;
  glm::vec3 player_spawn_eye_{0};
  glm::vec3 last_player_eye_{0};
  float moved_this_update_ = 0;
  int strafe_input_ = 0;
  int forward_input_ = 0;

  std::optional<kovaaks::MovementScorer> movement_scorer_;
  int last_bot_dir_ = 0;
  double last_bot_dir_time_ = -1e9;

  std::vector<Projectile> projectiles_;
  float recoil_to_return_ = 0;
  float recoil_return_rate_ = 0;

  // Set once the run ended early: in game time, and the real time the timer stops at.
  std::optional<double> end_game_time_;
  std::optional<float> end_real_seconds_;
};

}  // namespace

std::unique_ptr<Scenario> CreateKovaaksScenario(const CreateScenarioParams& params) {
  return std::make_unique<KovaaksScenario>(params);
}

}  // namespace aim
