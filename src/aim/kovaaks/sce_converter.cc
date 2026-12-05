#include "sce_converter.h"

#include "aim/core/sensitivity.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <set>

#include "absl/strings/ascii.h"
#include "aim/common/util.h"
#include "aim/kovaaks/kovaaks_map.h"
#include "glm/geometric.hpp"

namespace aim::kovaaks {
namespace {

constexpr float kDefaultHorizontalFov = 103;
constexpr float kMinViewDistance = 2000;

bool HasNonEmpty(const std::vector<std::string>& items) {
  return std::any_of(items.begin(), items.end(), [](const std::string& s) { return !s.empty(); });
}

// Unreal (X forward, Y right, Z up) character space to the spawn frame (x right, y forward, z up)
// in world units.
glm::vec3 CharacterVectorToWorld(const glm::vec3& unreal) {
  return UnrealToWorldAxes(unreal) * kWorldUnitsPerUnrealUnit;
}

class Converter {
 public:
  explicit Converter(const SceFile& sce) : sce_(sce), scenario_(sce.scenario) {}

  SceConversion Convert() {
    result_.name = sce_.name();
    CheckScenarioRules();

    const SceSection* player = FindPlayerCharacter();
    const SceSection* weapon = player ? FindPlayerWeapon(*player) : nullptr;
    if (weapon) {
      ConvertWeapon(*weapon);
    }
    if (player) {
      CheckPlayer(*player);
      ConvertPlayerAbilities(*player);
    }
    ConvertBots(weapon);
    if (bots_knock_player_ && player_ != nullptr &&
        !def_.kovaaks_def().has_player_movement()) {
      // A player who can't walk still gets pushed around.
      ConvertPlayerMovement(*player_);
    }
    ConvertScoring();

    std::optional<ConvertedMap> map = ConvertMapData();
    if (map) {
      PlacePlayer(*map, player);
      AddBotSpawns(*map);
      BuildRoom(*map);
    }

    if (!result_.unsupported.empty()) {
      result_.def.reset();
      return std::move(result_);
    }
    FinishDef();
    return std::move(result_);
  }

 private:
  void Unsupported(std::string reason) {
    if (std::find(result_.unsupported.begin(), result_.unsupported.end(), reason) ==
        result_.unsupported.end()) {
      result_.unsupported.push_back(std::move(reason));
    }
  }

  void Note(std::string note) {
    if (std::find(result_.notes.begin(), result_.notes.end(), note) == result_.notes.end()) {
      result_.notes.push_back(std::move(note));
    }
  }

  void RequireZero(const SceSection& section, std::string_view key, std::string_view what) {
    float value = section.GetFloat(key, 0);
    if (value != 0) {
      Unsupported(std::string(what));
    }
  }

  void RequireFalse(const SceSection& section, std::string_view key, std::string_view what) {
    if (section.GetBool(key, false)) {
      Unsupported(std::string(what));
    }
  }

  void CheckScenarioRules() {
    float time_limit = scenario_.GetFloat("Timelimit", 0);
    if (time_limit <= 0) {
      Unsupported("No time limit");
    }
    // Timescale slows the whole game down, the challenge timer included: a 60 second scenario at
    // 0.85 lasts about 70.6 seconds (players report Bounce 180 "plays for 70 sec instead of 60").
    float timescale = scenario_.GetFloat("Timescale", 1);
    if (timescale <= 0.05f || timescale > 10) {
      Unsupported("Slowed down or sped up time (Timescale)");
      timescale = 1;
    }
    if (std::abs(timescale - 1) > 1e-4f) {
      def_.mutable_kovaaks_def()->set_timescale(timescale);
      Note(std::format("Runs at {:g}x speed, so the {:g} second timer takes {:.1f} seconds",
                       timescale,
                       time_limit,
                       time_limit / timescale));
    }
    def_.mutable_kovaaks_def()->set_duration_seconds(time_limit / timescale);
    RequireZero(scenario_, "TimeRefilledByKill", "Kills add time");
    def_.mutable_kovaaks_def()->set_end_after_kills(
        std::max(0, (int)std::lround(scenario_.GetFloat("EndChallengeAfterKills", 0))));
    def_.mutable_kovaaks_def()->set_end_after_damage(
        std::max(0.0f, scenario_.GetFloat("EndChallengeAfterDamage", 0)));
    RequireFalse(scenario_, "IsTimeDilationActive", "Speed adapts to your performance");
    RequireFalse(scenario_, "IsTargetSizeActive", "Target size adapts to your performance");
    def_.mutable_kovaaks_def()->set_invincible_bots(scenario_.GetBool("InvincibleBots", false));
    RequireFalse(scenario_, "ScoreMultKillEfficiency", "Score multiplied by kill efficiency");
    RequireZero(scenario_, "ScorePerAnyDirect", "Score for direct projectile hits");
    RequireZero(scenario_, "ScoreLossPerReload", "Score lost per reload");
  }

  const SceSection* FindPlayerCharacter() {
    std::string name = scenario_.GetString("PlayerProfile");
    if (name.empty()) {
      std::vector<std::string> names = scenario_.GetList("PlayerCharacters");
      if (!names.empty()) {
        name = names[0];
      }
    }
    const SceSection* player = sce_.FindProfile("Character Profile", name);
    if (player == nullptr) {
      Unsupported(std::format("Missing player character \"{}\"", name));
    }
    return player;
  }

  const SceSection* FindPlayerWeapon(const SceSection& player) {
    std::vector<std::string> names = player.GetList("WeaponProfileNames");
    std::vector<std::string> weapons;
    for (const std::string& name : names) {
      if (!name.empty()) {
        weapons.push_back(name);
      }
    }
    if (weapons.empty()) {
      Unsupported("The player has no weapon");
      return nullptr;
    }
    if (std::set<std::string>(weapons.begin(), weapons.end()).size() > 1) {
      // The player starts with the first weapon; Pasu's tracking gun is never the better choice.
      Note(std::format("Only the first of the player's weapons (\"{}\") is used; switching "
                       "weapons isn't supported",
                       weapons[0]));
    }
    const SceSection* weapon = sce_.FindProfile("Weapon Profile", weapons[0]);
    if (weapon == nullptr) {
      Unsupported(std::format("Missing weapon \"{}\"", weapons[0]));
    }
    return weapon;
  }

  // The spread a weapon has in one stance: (min, max, increase per shot, recovery per second).
  // An increase of -1 disables it, and so does a spread that never gets above 0.
  static std::optional<KovaaksSpread> ParseSpread(const SceSection& weapon, std::string_view key) {
    std::vector<std::string> parts = weapon.GetList(key, ',');
    if (parts.size() != 4) {
      return {};
    }
    auto number = [&](int i) {
      try {
        return std::stof(parts[i]);
      } catch (...) {
        return 0.0f;
      }
    };
    if (number(2) < 0) {
      return {};
    }
    if (!(number(0) > 0 || (number(2) > 0 && number(1) > 0))) {
      return {};
    }
    KovaaksSpread spread;
    spread.set_min_degrees(std::max(0.0f, std::min(number(0), number(1))));
    spread.set_max_degrees(std::max(number(0), number(1)));
    spread.set_increase_per_shot(number(2));
    spread.set_recovery_per_second(std::max(0.0f, number(3)));
    return spread;
  }

  void ConvertWeapon(const SceSection& weapon) {
    constexpr float u = kWorldUnitsPerUnrealUnit;
    KovaaksWeapon* w = def_.mutable_kovaaks_def()->mutable_weapon();
    w->set_name(weapon.name());
    std::string type = weapon.GetString("Type");
    if (type == "Projectile") {
      ConvertProjectile(weapon, w->mutable_projectile());
    } else if (type != "Hitscan") {
      Unsupported(std::format("{} weapon", type));
    }
    std::string category = weapon.GetString("Category");
    if (category == "FullyAuto") {
      w->set_full_auto(true);
    } else if (category != "SemiAuto") {
      Unsupported(std::format("{} weapon", category));
    }
    if (weapon.GetFloat("BurstShotCount", 1) > 1) {
      Unsupported("Burst fire");
    }
    float time_between_shots = weapon.GetFloat("TimeBetweenShots", 0);
    if (time_between_shots <= 0) {
      Unsupported("Weapon has no fire rate");
    }
    w->set_time_between_shots_seconds(time_between_shots);
    w->set_damage_per_shot(weapon.GetFloat("DamagePerShot", 0));
    int shots_per_click = (int)weapon.GetFloat("ShotsPerClick", 1);
    if (shots_per_click < 1 || shots_per_click > 64) {
      Unsupported(std::format("{} bullets per shot", shots_per_click));
      shots_per_click = 1;
    }
    w->set_shots_per_click(shots_per_click);
    int magazine = (int)weapon.GetFloat("MagazineMax", 0);
    if (magazine > 0) {
      w->set_magazine_size(magazine);
      w->set_reload_seconds(weapon.GetFloat("ReloadTimeFromEmpty", 0));
      Note("Reloading early with a key is not supported; the magazine reloads when empty");
    }
    w->set_max_range(weapon.GetFloat("MaxHitscanRange", 100000) * kWorldUnitsPerUnrealUnit);
    if (weapon.GetBool("Pierces", false)) {
      Unsupported("Bullets that pass through targets");
    }
    RequireZero(weapon, "DelayBeforeShot", "Delay before each shot");
    float up0 = weapon.GetFloat("MinRecoilUp", 0), up1 = weapon.GetFloat("MaxRecoilUp", 0);
    float side0 = weapon.GetFloat("MinRecoilHoriz", 0), side1 = weapon.GetFloat("MaxRecoilHoriz", 0);
    if (up0 != 0 || up1 != 0 || side0 != 0 || side1 != 0) {
      w->set_min_recoil_up(std::min(up0, up1));
      w->set_max_recoil_up(std::max(up0, up1));
      w->set_min_recoil_horizontal(std::min(side0, side1));
      w->set_max_recoil_horizontal(std::max(side0, side1));
      w->set_recoil_auto_reset(weapon.GetBool("RecoilAutoReset", false));
      w->set_recoil_reset_seconds(std::max(0.0f, weapon.GetFloat("TimeToRecoilReset", 0)));
      Note("Recoil kicks the view straight away; KovaaK's recoil curve is approximated");
    }
    // Hip fire only: there's no aiming down sights. The player stands, so crouched spreads are
    // never used.
    std::optional<KovaaksSpread> still = ParseSpread(weapon, "SpreadSSH");
    std::optional<KovaaksSpread> moving = ParseSpread(weapon, "SpreadMSH");
    if (still) {
      *w->mutable_spread_still() = *still;
    }
    if (moving) {
      *w->mutable_spread_moving() = *moving;
    }
    if (still || moving) {
      w->set_spread_stationary_speed(weapon.GetFloat("SpreadStationaryVelocity", 0) * u);
      w->set_square_spread(!weapon.GetBool("CircularSpread", true));
      if (weapon.GetBool("UsePerBulletSpread", false)) {
        Note("Per bullet spread patterns are replaced by random spread");
      }
      Note("Spread values are taken as the full cone angle in degrees");
    }
    float falloff_start = weapon.GetFloat("DamageFalloffStartDistance", 100000);
    float falloff_end = weapon.GetFloat("DamageFalloffStopDistance", 100000);
    // Weapons that never reach their falloff distance (most of them) keep their damage.
    if (weapon.GetFloat("DamageAtMaxRange", 1) != w->damage_per_shot() && falloff_start < 50000) {
      w->set_falloff_start(falloff_start * u);
      w->set_falloff_end(std::max(falloff_start, falloff_end) * u);
      w->set_damage_at_max_range(weapon.GetFloat("DamageAtMaxRange", 0));
    }
    damage_per_shot_ = w->damage_per_shot();
    w->set_head_multiplier(weapon.GetBool("HeadshotCapable", false)
                               ? weapon.GetFloat("HeadshotMultiplier", 1)
                               : 1);
  }

  void ConvertProjectile(const SceSection& weapon, KovaaksProjectile* p) {
    constexpr float u = kWorldUnitsPerUnrealUnit;
    if (weapon.GetBool("Explosive", false)) {
      if (!weapon.GetBool("ExplodesOnContactWithEnemy", false)) {
        Unsupported("Explosive projectiles that don't explode on contact");
      }
      p->set_explosion_radius(std::max(0.0f, weapon.GetFloat("Radius", 0)) * u);
      p->set_explosion_damage_center(weapon.GetFloat("DamageAtCenter", 0));
      p->set_explosion_damage_edge(weapon.GetFloat("DamageAtEdge", 0));
      p->set_explodes_on_world(weapon.GetBool("ExplodesOnContactWithWorld", false));
      // KovaaK's doesn't say what a knockback factor is: this takes it as unreal units per second
      // of push per point of damage.
      p->set_knockback_per_damage(std::max(0.0f, weapon.GetFloat("KnockbackFactor", 0)) * u);
      Note("Explosions damage bots from the center to the edge of their radius and push them "
           "away (the push strength is a guess); they don't hurt you");
    }
    if (weapon.GetFloat("BounceFactor", 0) > 0 && weapon.GetFloat("GravityScale", 0) > 0) {
      Note("Projectiles don't bounce");
    }
    glm::vec3 v0 = weapon.GetVec3("MuzzleVelocityMin").value_or(glm::vec3(0));
    glm::vec3 v1 = weapon.GetVec3("MuzzleVelocityMax").value_or(glm::vec3(0));
    // Muzzle velocity is (forward, right, up) in the weapon's frame; only forward matters here.
    float speed = 0.5f * (v0.x + v1.x);
    if (speed <= 0) {
      Unsupported("Projectiles without speed");
    }
    if (std::abs(v0.y) + std::abs(v0.z) + std::abs(v1.y) + std::abs(v1.z) > 1e-3f ||
        std::abs(v0.x - v1.x) > 1e-3f) {
      Note("Projectiles fly straight ahead at their average speed");
    }
    p->set_speed(speed * u);
    p->set_gravity(weapon.GetFloat("GravityScale", 0) * kUnrealGravity * u);
    p->set_hit_radius(std::max(0.0f, weapon.GetFloat("ProjectileEnemyHitRadius", 0)) * u);
    p->set_lifetime_seconds(std::max(0.05f, weapon.GetFloat("MaxTravelTime", 5)));
    p->set_passes_through_world(!weapon.GetBool("BlockedByWorld", true));
    Note(p->passes_through_world()
             ? "Projectiles are drawn as small balls and pass through map geometry"
             : "Projectiles are drawn as small balls and stop at map geometry");
  }

  void CheckPlayer(const SceSection& player) {
    player_ = &player;
    bool flyer = player.GetBool("IsFlyer", false);
    if (player.GetFloat("MaxSpeed", 0) <= 0 ||
        (player.GetFloat("Acceleration", 0) <= 0 && !flyer)) {
      return;
    }
    ConvertPlayerMovement(player);
    Note("You move with your movement keys and jump with the jump key, with the character's "
         "physics");
  }

  void ConvertPlayerMovement(const SceSection& player) {
    constexpr float u = kWorldUnitsPerUnrealUnit;
    KovaaksPlayerMovement* p = def_.mutable_kovaaks_def()->mutable_player_movement();
    ConvertPhysics(player, p->mutable_movement());
    float radius = std::max(1.0f, player.GetFloat("MainBBRadius", 55));
    float height = std::max(2 * radius, player.GetFloat("MainBBHeight", 230));
    p->set_radius(radius * u);
    p->set_height(height * u);
    *p->mutable_eye_offset() =
        ToStoredVec3(CharacterVectorToWorld(player.GetVec3("CameraOffset").value_or(glm::vec3(0))));
  }

  // The player's abilities: a melee knock is used with the ability key; others aren't converted.
  void ConvertPlayerAbilities(const SceSection& player) {
    constexpr float u = kWorldUnitsPerUnrealUnit;
    bool skipped = false;
    for (const std::string& reference : player.GetList("AbilityProfileNames")) {
      if (reference.empty()) {
        continue;
      }
      std::string lower = reference;
      std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
      const SceSection* a = lower.ends_with(".abilmelee")
                                ? sce_.FindProfile("Melee Ability Profile", reference)
                                : nullptr;
      if (a == nullptr || def_.kovaaks_def().has_player_knock() ||
          a->GetFloat("HurtboxDamage", 0) != 0) {
        skipped = true;
        continue;
      }
      float h0 = a->GetFloat("FlatKnockbackHorizontalMin", 0);
      float h1 = a->GetFloat("FlatKnockbackHorizontal", 0);
      float v0 = a->GetFloat("FlatKnockbackVerticalMin", 0);
      float v1 = a->GetFloat("FlatKnockbackVertical", 0);
      if (h0 == 0 && h1 == 0 && v0 == 0 && v1 == 0) {
        skipped = true;
        continue;
      }
      KovaaksPlayerKnock* p = def_.mutable_kovaaks_def()->mutable_player_knock();
      p->set_name(a->name());
      KovaaksKnock* knock = p->mutable_knock();
      knock->set_name(a->name());
      knock->set_radius(std::max(0.0f, a->GetFloat("HurtboxRadius", 0)) * u);
      knock->set_min_horizontal_speed(std::min(h0, h1) * u);
      knock->set_max_horizontal_speed(std::max(h0, h1) * u);
      knock->set_min_up_speed(std::min(v0, v1) * u);
      knock->set_max_up_speed(std::max(v0, v1) * u);
      knock->set_chance(1);
      p->set_max_charges(std::max(1, (int)std::lround(a->GetFloat("MaxCharges", 1))));
      p->set_recharge_seconds(std::max(0.0f, a->GetFloat("ChargeTimer", 0)));
      p->set_charges_refunded_on_kill(
          std::max(0, (int)std::lround(a->GetFloat("ChargesRefundedOnKill", 0))));
      p->set_delay_after_use_seconds(
          std::max(0.0f, a->GetFloat("DelayAfterUse", 0) + a->GetFloat("AbilityDuration", 0)));
      Note(std::format("Your ability \"{}\" is on the ability key (E unless rebound): it pushes "
                       "the bots around you that you can see",
                       a->name()));
    }
    if (skipped) {
      Note("Some of the player's abilities (dashes etc.) are not converted");
    }
  }

  void ConvertBots(const SceSection* weapon) {
    std::vector<std::string> added = scenario_.GetList("AddedBots");
    std::vector<std::string> teams = scenario_.GetList("BotTeams");
    std::vector<std::string> lives = scenario_.GetList("BotMaxLives");
    int player_team = (int)scenario_.GetFloat("PlayerTeam", 1);
    player_team_ = player_team;
    if (added.empty()) {
      Unsupported("No bots");
    }
    for (size_t i = 0; i < added.size(); ++i) {
      int team = 2;
      if (i < teams.size() && !teams[i].empty()) {
        try {
          team = std::stoi(teams[i]);
        } catch (...) {
        }
      }
      // Team 0 is the default enemy team: those maps only have spawns for team 2 (teamB).
      if (team <= 0) {
        team = player_team == 2 ? 1 : 2;
      }
      // Bots on the player's team are helpers: invisible bots that push the targets around.
      converting_helper_ = team == player_team;
      const SceSection* bot = sce_.ResolveAddedBot(added[i]);
      if (bot == nullptr) {
        Unsupported(std::format("Missing bot \"{}\"", added[i]));
        continue;
      }
      KovaaksBot slot;
      slot.set_team(team);
      slot.set_name(bot->name());
      slot.set_helper(converting_helper_);
      if (i < lives.size()) {
        slot.set_max_lives(std::max(0, (int)ParseFloat(lives[i], 0)));
      }
      if (bot->type() == "Bot Rotation Profile") {
        // A slot that cycles through several bots, one per spawn.
        std::vector<std::string> names = bot->GetList("ProfileNames");
        std::vector<std::string> weights = bot->GetList("ProfileWeights");
        slot.set_randomized(bot->GetBool("Randomized", false));
        slot.set_allow_repeat_entries(bot->GetBool("AllowRepeatEntries", true));
        for (size_t j = 0; j < names.size(); ++j) {
          if (names[j].empty()) {
            continue;
          }
          const SceSection* entry = sce_.FindProfile("Bot Profile", names[j]);
          if (entry == nullptr) {
            Unsupported(std::format("Missing bot \"{}\"", names[j]));
            continue;
          }
          ConvertBotProfile(*entry, slot.add_profiles());
          slot.add_weights(j < weights.size() ? ParseFloat(weights[j], 1) : 1);
        }
        if (slot.profiles_size() == 0) {
          Unsupported(std::format("Empty bot rotation \"{}\"", bot->name()));
          continue;
        }
      } else {
        ConvertBotProfile(*bot, slot.add_profiles());
        slot.add_weights(1);
      }
      if (slot.helper() &&
          std::none_of(slot.profiles().begin(), slot.profiles().end(), [](const auto& profile) {
            return profile.movement().knocks_size() > 0;
          })) {
        // A helper that never pushes anything does nothing.
        continue;
      }
      *def_.mutable_kovaaks_def()->add_bots() = std::move(slot);
    }
    converting_helper_ = false;
    if (std::none_of(def_.kovaaks_def().bots().begin(),
                     def_.kovaaks_def().bots().end(),
                     [](const KovaaksBot& bot) { return !bot.helper(); })) {
      Unsupported("No bots to shoot");
    }
    bot_teams_ = 0;
    for (const KovaaksBot& bot : def_.kovaaks_def().bots()) {
      bot_teams_ |= TeamBit(bot.team());
    }
  }

  static float ParseFloat(const std::string& text, float fallback) {
    try {
      return std::stof(text);
    } catch (...) {
      return fallback;
    }
  }

  static int TeamBit(int team) {
    return team >= 1 && team <= 30 ? (1 << (team - 1)) : 0;
  }

  void ConvertBotProfile(const SceSection& bot, KovaaksBotProfile* out) {
    out->set_name(bot.name());
    std::string character_name = bot.GetString("CharacterProfile");
    const SceSection* character = sce_.FindProfile("Character Profile", character_name);
    // Bots can only shoot with a weapon: Pasu's knockers set UseWeapons without having one. Bots
    // that don't aim never shoot at anyone (skyTS and voxTS carry a gun they never use).
    if (bot.GetBool("UseWeapons", false) && !bot.GetBool("NoAiming", false) &&
        (HasNonEmpty(bot.GetList("WeaponsProfileNames")) ||
         (character != nullptr && HasNonEmpty(character->GetList("WeaponProfileNames"))))) {
      // Bots fire only while the player is within the aim profile's ShootFOV of their aim: with
      // 0 they never do (Pressure Aiming's balloons carry a gun but only explode).
      std::vector<std::string> aims = bot.GetList("AimingProfileNames");
      const SceSection* aim =
          aims.empty() ? nullptr : sce_.FindProfile("Aim Profile", aims[0]);
      if (aim != nullptr && aim->GetFloat("ShootFOV", 15) <= 0) {
        if (!noted_bots_never_fire_) {
          noted_bots_never_fire_ = true;
          Note("Bots whose aim profile has a ShootFOV of 0 never fire their guns (a guess)");
        }
      } else {
        Unsupported(converting_helper_ ? "Helper bots that shoot the targets"
                                       : "Bots that shoot back");
      }
    }
    // Untargetable only stops other bots from aiming at this one: DotTS bots set it and are still
    // shot by the player. Bots that shoot are refused above, so it changes nothing here.
    if (bot.GetBool("DisableScoring", false) && !converting_helper_) {
      Unsupported("Bots that don't count for score");
    }
    if (bot.GetBool("StandStillUntilHurt", false)) {
      Unsupported("Bots that stand still until hurt");
    }
    if (character == nullptr) {
      Unsupported(std::format("Missing character \"{}\"", character_name));
      return;
    }
    const SceSection& c = *character;
    ConvertCharacter(c, out->mutable_character());
    converting_self_damage_ = out->mutable_self_damage();
    crouch_fraction_ = 1;
    ConvertMovement(bot, c, out->mutable_movement());
    converting_self_damage_ = nullptr;
    if (crouch_fraction_ != 1) {
      out->mutable_character()->set_crouch_height_fraction(crouch_fraction_);
    }
    if (out->self_damage().damage() <= 0) {
      out->clear_self_damage();
    }
  }

  void ConvertCharacter(const SceSection& c, KovaaksCharacter* k) {
    k->set_name(c.name());
    k->set_health_regen_per_second(c.GetFloat("HealthRegenPerSec", 0));
    k->set_health_regen_delay_seconds(std::max(0.0f, c.GetFloat("HealthRegenDelay", 0)));
    float max_health = c.GetFloat("MaxHealth", 100);
    if (max_health <= 0) {
      Unsupported("Bots without health");
    }
    k->set_max_health(max_health);
    k->set_min_respawn_delay_seconds(c.GetFloat("MinRespawnDelay", 0));
    k->set_max_respawn_delay_seconds(
        std::max(c.GetFloat("MinRespawnDelay", 0), c.GetFloat("MaxRespawnDelay", 0)));

    std::string hitbox = c.GetString("MainBBType", "Spheroid");
    float radius = c.GetFloat("MainBBRadius", 0);
    float height = c.GetFloat("MainBBHeight", 0);
    if (radius <= 0) {
      Unsupported("Bots without a hitbox");
    }
    if (hitbox == "Spheroid") {
      // A height other than 2 * radius stretches the sphere vertically.
      if (height <= 0) {
        height = 2 * radius;
      }
    } else if (hitbox == "Cylindrical") {
      // Treated as a capsule of the full height (Unreal's character capsule).
      k->set_is_cylinder(true);
      height = std::max(height, 2 * radius);
    } else if (hitbox == "Cuboid") {
      // A box radius wide and deep (in each direction) and height tall.
      k->set_is_box(true);
      if (height <= 0) {
        height = 2 * radius;
      }
    } else {
      Unsupported(std::format("{} hitboxes", hitbox));
    }
    if (c.GetBool("MainBBHasHead", false) && c.GetFloat("MainBBHeadRadius", 0) > 0) {
      // The head sits on top of the body: its center is the body's top plus the head offset.
      k->set_has_head(true);
      k->set_head_radius(c.GetFloat("MainBBHeadRadius", 0) * kWorldUnitsPerUnrealUnit);
      k->set_head_height((0.5f * height + c.GetFloat("MainBBHeadOffset", 0)) *
                         kWorldUnitsPerUnrealUnit);
      if (!noted_heads_) {
        noted_heads_ = true;
        Note("Bot heads are spheres on top of the body; their placement is approximate");
      }
    }
    // MainBBHide only hides the hitbox outline: bots without a model are still drawn (ControlTS's
    // description talks about its four targets although their hitboxes are hidden).
    std::string model = c.GetString("CharacterModel", "None");
    if (!model.empty() && model != "None") {
      Note("Character models are drawn as their hitbox shape");
    }
    k->set_radius(radius * kWorldUnitsPerUnrealUnit);
    k->set_height(height * kWorldUnitsPerUnrealUnit);

    glm::vec3 offset_min = c.GetVec3("SpawnOffsetMin").value_or(glm::vec3(0));
    glm::vec3 offset_max = c.GetVec3("SpawnOffsetMax").value_or(glm::vec3(0));
    // VerticalSpawnOffset raises (or lowers) every spawn of the character.
    glm::vec3 vertical(0, 0, c.GetFloat("VerticalSpawnOffset", 0) * kWorldUnitsPerUnrealUnit);
    *k->mutable_spawn_offset_min() = ToStoredVec3(
        glm::min(CharacterVectorToWorld(offset_min), CharacterVectorToWorld(offset_max)) + vertical);
    *k->mutable_spawn_offset_max() = ToStoredVec3(
        glm::max(CharacterVectorToWorld(offset_min), CharacterVectorToWorld(offset_max)) + vertical);
    k->set_blocked_spawn_radius(c.GetFloat("BlockedSpawnRadius", 0) * kWorldUnitsPerUnrealUnit);
  }

  // Unreal's default gravity is 980 uu/s^2; KovaaK's Gravity scales it.
  static constexpr float kUnrealGravity = 980;

  void ConvertMovement(const SceSection& bot, const SceSection& c, KovaaksMovement* m) {
    ConvertPhysics(c, m);
    if (std::abs(c.GetFloat("ForwardSpeedBias", 1) - 1) > 1e-4f) {
      Note("Forward speed bias of moving bots is ignored");
    }
    if (c.GetFloat("AirJumpCount", 0) > 0) {
      Note("Bots don't double jump");
    }
    if (!c.GetBool("DisableCharacterCollision", false)) {
      Note("Bots pass through each other");
    }
    if (c.GetBool("HasJetpack", false) && m->is_flyer()) {
      // Flyers move in Unreal's flying mode, where the jetpack (thrust while falling) does nothing.
      Note("Jetpacks of flying bots are ignored");
    }
    ConvertDodging(bot, c, m);
  }

  // The character's own movement physics (bots and the player).
  void ConvertPhysics(const SceSection& c, KovaaksMovement* m) {
    constexpr float u = kWorldUnitsPerUnrealUnit;
    m->set_max_speed(c.GetFloat("MaxSpeed", 0) * u);
    m->set_acceleration(c.GetFloat("Acceleration", 0) * u);
    m->set_friction(c.GetFloat("Friction", 0));
    m->set_braking_deceleration(c.GetFloat("BrakingDeceleration", 0) * u);
    m->set_braking_friction_factor(c.GetFloat("BrakingFrictionFactor", 0));
    m->set_is_flyer(c.GetBool("IsFlyer", false));
    float gravity = c.GetFloat("Gravity", 0);
    m->set_gravity(m->is_flyer() ? 0 : gravity * kUnrealGravity * u);
    m->set_air_control(c.GetFloat("AirControl", 0));
    m->set_aerial_friction(c.GetFloat("AerialFriction", 0));
    float terminal = c.GetFloat("TerminalVelocity", 0);
    // Tiny values can't be speeds (bots would barely fall); KovaaK's seems to ignore them.
    m->set_terminal_velocity(terminal >= 100 ? terminal * u : 0);
    float jump_min = c.GetFloat("JumpVelocityMin", 0);
    float jump_max = c.GetFloat("JumpVelocityMax", 0);
    if (jump_max <= 0) {
      jump_min = jump_max = c.GetFloat("JumpVelocity", 0);
    }
    m->set_jump_velocity_min(std::min(jump_min, jump_max) * u);
    m->set_jump_velocity_max(std::max(jump_min, jump_max) * u);
    m->set_strafe_speed_mult(c.GetFloat("StrafeSpeedMult", 1));
    m->set_back_speed_mult(c.GetFloat("BackSpeedMult", 1));
    m->set_flight_velocity_up(c.GetFloat("FlightVelocityUp", 0) * u);
    m->set_flight_velocity_down(c.GetFloat("FlightVelocityDown", 0) * u);
    m->set_flight_accel_up(c.GetFloat("FlightAccelUp", 0) * u);
    m->set_flight_accel_down(c.GetFloat("FlightAccelDown", 0) * u);
    m->set_bounce_off_walls(c.GetBool("BounceOffWalls", false));
    m->set_crouch_max_speed(c.GetFloat("MaxCrouchSpeed", 0) * u);
    m->set_crouch_acceleration(c.GetFloat("CrouchingAcceleration", 0) * u);
    m->set_can_jump_from_crouch(c.GetBool("CanJumpFromCrouch", false));
    if (c.GetBool("HasJetpack", false) && !m->is_flyer()) {
      KovaaksJetpack* jetpack = m->mutable_jetpack();
      jetpack->set_thrust(c.GetFloat("JetpackThrust", 0) * u);
      jetpack->set_max_up_speed(std::max(0.0f, c.GetFloat("JetpackMaxZVelocity", 0)) * u);
      jetpack->set_activation_delay_seconds(std::max(0.0f, c.GetFloat("JetpackActivationDelay", 0)));
      jetpack->set_full_fuel_seconds(std::max(0.0f, c.GetFloat("JetpackFullFuelTime", 0)));
      jetpack->set_fuel_regen_per_second(std::max(0.0f, c.GetFloat("JetpackFuelIncPerSec", 0)));
      jetpack->set_fuel_regens_in_air(c.GetBool("JetpackFuelRegensInAir", false));
      jetpack->set_air_control(c.GetFloat("JetpackAirControlWithThrust", 0));
    }
  }

  void ConvertDodging(const SceSection& bot, const SceSection& c, KovaaksMovement* m) {
    ConvertAbilities(bot, c, m);
    m->set_aims_at_target(!bot.GetBool("NoAiming", false));

    std::vector<std::string> names = bot.GetList("DodgeProfileNames");
    std::vector<std::string> weights = bot.GetList("DodgeProfileWeights");
    if (bot.GetBool("NoDodging", false) || !HasNonEmpty(names)) {
      m->set_dodges(false);
      return;
    }
    m->set_dodges(true);
    m->set_min_profile_change_seconds(bot.GetFloat("DodgeProfileMinChangeTime", 0));
    m->set_max_profile_change_seconds(std::max(bot.GetFloat("DodgeProfileMinChangeTime", 0),
                                               bot.GetFloat("DodgeProfileMaxChangeTime", 0)));
    m->set_randomize_profiles(bot.GetBool("RandomizeDodgeProfiles", false));
    m->set_repeat_profiles(bot.GetBool("RepeatDodgeProfileEntries", true));
    for (size_t i = 0; i < names.size(); ++i) {
      if (names[i].empty()) {
        continue;
      }
      const SceSection* dodge = sce_.FindProfile("Dodge Profile", names[i]);
      if (dodge == nullptr) {
        Unsupported(std::format("Missing dodge profile \"{}\"", names[i]));
        continue;
      }
      ConvertDodgeProfile(*dodge, c, m->add_dodge_profiles());
      m->add_dodge_profile_weights(i < weights.size() ? ParseFloat(weights[i], 1) : 1);
    }
    bool keys_steer_abilities =
        std::any_of(m->abilities().begin(), m->abilities().end(), [](const auto& a) {
          return a.along_movement();
        });
    if ((m->max_speed() <= 0 || (m->acceleration() <= 0 && !m->is_flyer())) &&
        !keys_steer_abilities) {
      // Configured to dodge but physically can't move. (Skeet's targets can't walk, but their
      // dodge still presses the movement keys that aim their launches.)
      m->set_dodges(false);
    }
    // Raw Control's helpers fly at their target (forward only, pitched towards it) from outside
    // the arena's walls, so they slide along the walls following it.
    if (converting_helper_ && m->dodges() && m->is_flyer() &&
        c.GetBool("FlightObeysPitch", false) &&
        std::all_of(m->dodge_profiles().begin(), m->dodge_profiles().end(), [](const auto& p) {
          bool forward_only = p.initial_forward() > 0 &&
                              (!p.toggle_forward_back() ||
                               p.back_time_mult() * p.max_fb_seconds() < 0.01f);
          return forward_only && p.min_target_distance() <= 0 && p.max_target_distance() <= 0;
        })) {
      m->set_seeks_target(true);
    }
  }

  void ConvertAbilities(const SceSection& bot, const SceSection& c, KovaaksMovement* m) {
    constexpr float u = kWorldUnitsPerUnrealUnit;
    // Bot profiles written without the key still use their abilities (Reactive Flick's targets
    // dash when hit, Pressure Aiming's balloons fly at the player), so it defaults to always.
    float chance = bot.GetFloat("UseAbilityFrequency", 1);
    for (const std::string& reference : c.GetList("AbilityProfileNames")) {
      if (reference.empty()) {
        continue;
      }
      std::string lower = reference;
      std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
      if (lower.ends_with(".abilmelee")) {
        // A helper's knocks push the other bots; anyone else's push the player.
        if (chance > 0) {
          ConvertKnock(bot, reference, m);
        }
        continue;
      }
      if (lower.ends_with(".abilwep")) {
        ConvertWeaponAbility(reference, m);
        continue;
      }
      if (!lower.ends_with(".abilmov")) {
        Unsupported("Bot abilities of an unknown kind");
        continue;
      }
      if (chance <= 0) {
        // Never used.
        continue;
      }
      const SceSection* a = sce_.FindProfile("Movement Ability Profile", reference);
      if (a == nullptr) {
        Unsupported(std::format("Missing ability \"{}\"", reference));
        continue;
      }
      if (a->GetBool("Hurtbox", false)) {
        Unsupported("Bot abilities that damage");
      }
      if (!a->GetBool("AIUseInCombat", true)) {
        Unsupported("Bot abilities used only out of combat");
      }
      if (a->GetFloat("AIMinTargHealth", 0) > 100 || a->GetFloat("AIMaxTargHealth", 100) < 100) {
        // The player is never hurt, so its health is always full.
        continue;
      }
      KovaaksMovementAbility* ability = m->add_abilities();
      ability->set_name(a->name());
      ability->set_max_charges(std::max(1, (int)std::lround(a->GetFloat("MaxCharges", 1))));
      ability->set_charges_on_spawn(std::clamp((int)std::lround(a->GetFloat("ChargesOnSpawn", 1)),
                                               0, ability->max_charges()));
      ability->set_recharge_seconds(std::max(0.0f, a->GetFloat("ChargeTimer", 0)));
      ability->set_delay_after_use_seconds(std::max(0.0f, a->GetFloat("DelayAfterUse", 0)));
      ability->set_ai_reuse_seconds(std::max(0.0f, a->GetFloat("AIReuseTimer", 0)));
      ability->set_use_on_ground(a->GetBool("AIUseOnGround", true));
      ability->set_use_in_air(a->GetBool("AIUseInAir", true));
      ability->set_min_target_distance(a->GetFloat("AIMinTargDist", 0) * u);
      ability->set_max_target_distance(a->GetFloat("AIMaxTargDist", 1e6f) * u);
      ability->set_max_target_angle_degrees(a->GetFloat("AIMaxTargFOV", 360) / 2);
      ability->set_min_health_fraction(a->GetFloat("AIMinSelfHealth", 0) / 100);
      ability->set_max_health_fraction(a->GetFloat("AIMaxSelfHealth", 100) / 100);
      ability->set_duration_seconds(std::max(0.0f, a->GetFloat("AbilityDuration", 0)));
      ability->set_speed(a->GetFloat("MainVelocity", 0) * u);
      ability->set_up_speed(a->GetFloat("UpVelocity", 0) * u);
      ability->set_along_movement(a->GetBool("MainVelocitySetToMovementKeys", false));
      ability->set_can_go_vertical(a->GetBool("MainVelocityCanGoVertical", false));
      ability->set_lock_direction(a->GetBool("LockDirectionForDuration", false));
      ability->set_negate_gravity(a->GetBool("NegateGravityForDuration", false));
      ability->set_blocks_movement(a->GetBool("AbilityBlocksMovement", false));
      ability->set_end_velocity_factor(a->GetFloat("EndVelocityFactor", 1));
      ability->set_health_change(a->GetFloat("HealthRestore", 0));
    }
    if (m->abilities_size() > 0) {
      m->set_ability_check_seconds(std::max(0.0f, bot.GetFloat("AbilityUseTimer", 1)));
      m->set_ability_use_chance(std::min(1.0f, chance));
      Note("Bots use abilities whenever their conditions allow; line of sight is not checked");
    }
  }

  // A weapon ability. Supported: an explosion at the bot (a projectile that doesn't fly). One too
  // small to reach anyone but the bot, used without conditions, makes the bot hurt itself on a
  // timer (Reflex Flick's targets expire this way). Otherwise it becomes an ability used when its
  // conditions allow, hurting the bot and the player within its radius (Pressure Aiming's
  // balloons arm themselves, then blow up taking points from the player).
  void ConvertWeaponAbility(const std::string& reference, KovaaksMovement* m) {
    constexpr float u = kWorldUnitsPerUnrealUnit;
    const SceSection* a = sce_.FindProfile("Weapon Ability Profile", reference);
    if (a == nullptr) {
      Unsupported(std::format("Missing ability \"{}\"", reference));
      return;
    }
    const SceSection* w = sce_.FindProfile("Weapon Profile", a->GetString("WeaponProfile"));
    if (w == nullptr) {
      Unsupported(std::format("Missing weapon \"{}\"", a->GetString("WeaponProfile")));
      return;
    }
    glm::vec3 v0 = w->GetVec3("MuzzleVelocityMin").value_or(glm::vec3(0));
    glm::vec3 v1 = w->GetVec3("MuzzleVelocityMax").value_or(glm::vec3(0));
    float muzzle_speed = std::max(glm::length(v0), glm::length(v1));
    // A projectile this slow explodes where the bot is.
    constexpr float kStillSpeed = 10;
    bool explodes_at_bot = w->GetString("Type") == "Projectile" &&
                           w->GetBool("Explosive", false) &&
                           w->GetFloat("DamagePerShot", 0) == 0 && muzzle_speed <= kStillSpeed;
    if (!explodes_at_bot) {
      Unsupported("Bot weapon abilities that fire at the player");
      return;
    }
    // KovaaK's explosions never reach the player from inside a bot when this small.
    constexpr float kSelfOnlyRadius = 100;
    float radius = w->GetFloat("Radius", 0);
    bool self_only = radius < kSelfOnlyRadius;
    bool unconditional = a->GetFloat("AIMinTargDist", 0) <= 0 &&
                         a->GetFloat("AIMaxTargDist", 1e6f) >= 1e5f &&
                         a->GetFloat("AIMaxTargFOV", 360) >= 360 &&
                         a->GetFloat("AIMinSelfHealth", 0) <= 0 &&
                         a->GetFloat("AIMaxSelfHealth", 100) >= 100;
    float center = w->GetFloat("DamageAtCenter", 0);
    float edge = w->GetFloat("DamageAtEdge", 0);
    if (self_only && unconditional && converting_self_damage_ != nullptr) {
      float damage = std::max(center, edge) * w->GetFloat("SelfDamageMultiplier", 1);
      if (damage <= 0) {
        return;
      }
      if (converting_self_damage_->damage() > 0) {
        Unsupported("Several bot weapon abilities");
        return;
      }
      float charges = std::max(1.0f, a->GetFloat("MaxCharges", 1));
      converting_self_damage_->set_damage(damage);
      converting_self_damage_->set_first_seconds(
          std::max(0.0f, w->GetFloat("DelayAfterSpawn", 0)));
      converting_self_damage_->set_interval_seconds(
          std::max({w->GetFloat("TimeBetweenShots", 0), a->GetFloat("ChargeTimer", 0) / charges,
                    0.01f}));
      Note("Bots that blow themselves up do it on a timer, so they expire");
      return;
    }
    if (a->GetFloat("AIMinTargHealth", 0) > 100 || a->GetFloat("AIMaxTargHealth", 100) < 100) {
      // The player's health is always full.
      return;
    }
    KovaaksMovementAbility* ability = m->add_abilities();
    ability->set_name(a->name());
    ability->set_is_weapon(true);
    ability->set_max_charges(std::max(1, (int)std::lround(a->GetFloat("MaxCharges", 1))));
    ability->set_charges_on_spawn(std::clamp(
        (int)std::lround(a->GetFloat("ChargesOnSpawn", (float)ability->max_charges())), 0,
        ability->max_charges()));
    ability->set_recharge_seconds(std::max(0.0f, a->GetFloat("ChargeTimer", 0)));
    // One explosion per use: a fully automatic ability fires again after the weapon's shot time.
    ability->set_ai_reuse_seconds(
        std::max({a->GetFloat("AIReuseTimer", 0), w->GetFloat("TimeBetweenShots", 0), 0.01f}));
    ability->set_use_on_ground(a->GetBool("AIUseOnGround", true));
    ability->set_use_in_air(a->GetBool("AIUseInAir", true));
    ability->set_min_target_distance(a->GetFloat("AIMinTargDist", 0) * u);
    ability->set_max_target_distance(a->GetFloat("AIMaxTargDist", 1e6f) * u);
    ability->set_max_target_angle_degrees(a->GetFloat("AIMaxTargFOV", 360) / 2);
    ability->set_min_health_fraction(a->GetFloat("AIMinSelfHealth", 0) / 100);
    ability->set_max_health_fraction(a->GetFloat("AIMaxSelfHealth", 100) / 100);
    ability->set_end_velocity_factor(1);
    // The bot is at the center of its own explosion.
    ability->set_health_change(-center * w->GetFloat("SelfDamageMultiplier", 1));
    if (!self_only && (center > 0 || edge > 0)) {
      ability->set_player_damage_center(center);
      ability->set_player_damage_edge(edge);
      ability->set_player_damage_radius(radius * u);
      bots_damage_player_ = true;
      if (!noted_bot_explosions_) {
        noted_bot_explosions_ = true;
        Note("Bot explosions reach the player through walls");
      }
      if (w->GetFloat("KnockbackFactor", 0) != 0 || w->GetFloat("FlatKnockbackHorizontal", 0) != 0 ||
          w->GetFloat("FlatKnockbackVertical", 0) != 0) {
        Note("Bot explosions don't knock the player back");
      }
    }
  }

  // A helper's melee ability with flat knockback.
  void ConvertKnock(const SceSection& bot, const std::string& reference, KovaaksMovement* m) {
    constexpr float u = kWorldUnitsPerUnrealUnit;
    const SceSection* a = sce_.FindProfile("Melee Ability Profile", reference);
    if (a == nullptr) {
      Unsupported(std::format("Missing ability \"{}\"", reference));
      return;
    }
    if (a->GetFloat("HurtboxDamage", 0) != 0) {
      Unsupported(converting_helper_ ? "Helper bots that damage bots"
                                     : "Bot melee abilities that damage the player");
      return;
    }
    float h0 = a->GetFloat("FlatKnockbackHorizontalMin", 0);
    float h1 = a->GetFloat("FlatKnockbackHorizontal", 0);
    float v0 = a->GetFloat("FlatKnockbackVerticalMin", 0);
    float v1 = a->GetFloat("FlatKnockbackVertical", 0);
    if (h0 == 0 && h1 == 0 && v0 == 0 && v1 == 0) {
      return;
    }
    KovaaksKnock* knock = m->add_knocks();
    knock->set_name(a->name());
    knock->set_radius(std::max(0.0f, a->GetFloat("HurtboxRadius", 0)) * u);
    knock->set_min_horizontal_speed(std::min(h0, h1) * u);
    knock->set_max_horizontal_speed(std::max(h0, h1) * u);
    knock->set_min_up_speed(std::min(v0, v1) * u);
    knock->set_max_up_speed(std::max(v0, v1) * u);
    // Used as often as the slowest of its timers allows. KovaaK's runs these timers once a frame,
    // so the real rate can be a little lower.
    float charges = std::max(1.0f, a->GetFloat("MaxCharges", 1));
    float interval = std::max({a->GetFloat("AIReuseTimer", 0),
                               bot.GetFloat("AbilityUseTimer", 0),
                               a->GetFloat("ChargeTimer", 0) / charges,
                               0.001f});
    knock->set_interval_seconds(interval);
    knock->set_chance(std::min(1.0f, bot.GetFloat("UseAbilityFrequency", 1)));
    knock->set_see_through_walls(bot.GetBool("SeeThroughWalls", false));
    if (!converting_helper_) {
      if (!bots_knock_player_) {
        bots_knock_player_ = true;
        Note("Bots knock you back with their melee abilities; their push rate is approximate");
      }
    } else if (!noted_knocks_) {
      noted_knocks_ = true;
      Note("Invisible helper bots push the targets around; their push rate is approximate");
    }
  }

  static int DirectionSetting(const std::string& value, std::string_view positive) {
    if (value == positive) {
      return 1;
    }
    if (value == "Random" || value.empty()) {
      return 0;
    }
    return -1;
  }

  void ConvertDodgeProfile(const SceSection& d, const SceSection& c, KovaaksDodgeProfile* p) {
    constexpr float u = kWorldUnitsPerUnrealUnit;
    p->set_name(d.name());
    if (c.GetBool("HasJetpack", false) && !c.GetBool("IsFlyer", false) &&
        !d.GetBool("AlterateJumpCrouchInput", false)) {
      // KovaaK's never says how long these bots hold jump: this takes the jump timer as the hold.
      p->set_jetpack_jump_from_timer(true);
      Note("Jetpack bots that don't alternate jump and crouch hold jump for random stretches of "
           "their jump timer (a guess)");
    }
    auto range = [&](std::string_view min_key, std::string_view max_key, float* min, float* max) {
      float a = d.GetFloat(min_key, 0);
      float b = d.GetFloat(max_key, 0);
      *min = std::min(a, b);
      *max = std::max(a, b);
    };
    float a = 0, b = 0;
    range("MinLRTimeChange", "MaxLRTimeChange", &a, &b);
    p->set_min_lr_seconds(a);
    p->set_max_lr_seconds(b);
    p->set_left_time_mult(d.GetFloat("LeftStrafeTimeMult", 1));
    p->set_right_time_mult(d.GetFloat("RightStrafeTimeMult", 1));
    p->set_toggle_left_right(d.GetBool("ToggleLeftRight", true));
    range("StrafeSwapMinPause", "StrafeSwapMaxPause", &a, &b);
    p->set_min_strafe_pause_seconds(a);
    p->set_max_strafe_pause_seconds(b);
    p->set_initial_right(DirectionSetting(d.GetString("InitialRightMovementState", "Random"), "Right"));
    p->set_reset_lr_on_spawn(d.GetString("InitialLeftRightStrafeResetBehavior") == "EverySpawn");

    range("MinFBTimeChange", "MaxFBTimeChange", &a, &b);
    p->set_min_fb_seconds(a);
    p->set_max_fb_seconds(b);
    p->set_forward_time_mult(d.GetFloat("ForwardTimeMult", 1));
    p->set_back_time_mult(d.GetFloat("BackTimeMult", 1));
    p->set_toggle_forward_back(d.GetBool("ToggleForwardBack", false));
    p->set_initial_forward(
        DirectionSetting(d.GetString("InitialForwardMovementState", "Random"), "Forward"));
    p->set_reset_fb_on_spawn(d.GetString("InitialForwardBackStrafeResetBehavior") == "EverySpawn");
    range("MinTargetDistance", "MaxTargetDistance", &a, &b);
    p->set_min_target_distance(a * u);
    p->set_max_target_distance(b * u);

    p->set_jump_chance(d.GetFloat("JumpFrequency", 0));
    range("MinJumpTime", "MaxJumpTime", &a, &b);
    p->set_min_jump_seconds(a);
    p->set_max_jump_seconds(b);

    range("ToggleUpDownMinTime", "ToggleUpDownMaxTime", &a, &b);
    p->set_min_up_down_seconds(a);
    p->set_max_up_down_seconds(b);
    range("UpDownSwapPauseMinTime", "UpDownSwapPauseMaxTime", &a, &b);
    p->set_min_up_down_pause_seconds(a);
    p->set_max_up_down_pause_seconds(b);

    p->set_blocked_reverse_chance(d.GetBool("CounterStrafeOnCollision", false)
                                      ? 1.0f
                                      : d.GetFloat("BlockedMovementPercent", 0));
    range("BlockedMovementReactionMin", "BlockedMovementReactionMax", &a, &b);
    p->set_min_blocked_reaction_seconds(a);
    p->set_max_blocked_reaction_seconds(b);

    p->set_damage_reaction_threshold(d.GetFloat("DamageReactionThreshold", 0));
    p->set_damage_reaction_ignore_chance(d.GetFloat("DamageReactionChanceToIgnore", 0));
    range("DamageReactionMinimumDelay", "DamageReactionMaximumDelay", &a, &b);
    p->set_min_damage_reaction_delay_seconds(a);
    p->set_max_damage_reaction_delay_seconds(b);
    p->set_damage_reaction_cooldown_seconds(d.GetFloat("DamageReactionCooldown", 0));
    p->set_damage_reaction_reset_seconds(d.GetFloat("DamageReactionResetTimer", 0));
    p->set_damage_reaction_changes_direction(d.GetBool("DamageReactionChangesDirection", false));
    p->set_damage_reaction_changes_profile(d.GetBool("DamageReactionTriggersProfileChange", false));

    bool crouches_on_ground = d.GetFloat("CrouchOnGroundFrequency", 0) > 0;
    bool crouches_in_air =
        d.GetFloat("CrouchInAirFrequency", 0) > 0 && c.GetBool("CanCrouchInAir", false);
    if (c.GetBool("CanCrouch", false) && (crouches_on_ground || crouches_in_air)) {
      // Crouching on the ground changes the bot's speed and acceleration, and may stop it from
      // jumping. Flyers crouch to fly down, which the up/down movement already covers.
      if (crouches_on_ground && !c.GetBool("IsFlyer", false)) {
        // Crouching shrinks the hitbox from the top.
        crouch_fraction_ = std::clamp(c.GetFloat("CrouchHeightModifier", 1), 0.1f, 1.0f);
        p->set_crouch_chance(d.GetFloat("CrouchOnGroundFrequency", 0));
        range("MinCrouchTime", "MaxCrouchTime", &a, &b);
        p->set_min_crouch_seconds(a);
        p->set_max_crouch_seconds(b);
      }
    }
    std::string strafe_override = d.GetString("TargetStrafeOverride", "Ignore");
    if (strafe_override == "Mimic" || strafe_override == "Oppose") {
      p->set_target_strafe(strafe_override == "Mimic" ? 1 : -1);
      range("TargetStrafeMinDelay", "TargetStrafeMaxDelay", &a, &b);
      p->set_min_target_strafe_delay_seconds(a);
      p->set_max_target_strafe_delay_seconds(b);
      if (c.GetFloat("MaxSpeed", 0) > 0) {
        Note("Bots that copy or oppose your strafing move the same or the opposite way you move in "
             "the world, after their reaction delay");
      }
    } else if (strafe_override != "Ignore" && !strafe_override.empty()) {
      Unsupported(std::format("Bots that react to your strafing (\"{}\")", strafe_override));
    }
    if (!d.GetString("PlaybackProfile").empty()) {
      Unsupported("Bots that follow a recorded path");
    }
    if (d.GetString("WaypointLogic", "Ignore") != "Ignore") {
      Unsupported("Bots that follow waypoints");
    }
  }

  void ConvertScoring() {
    KovaaksScoring* s = def_.mutable_kovaaks_def()->mutable_scoring();
    s->set_per_kill(scenario_.GetFloat("ScorePerKill", 0));
    s->set_per_hit(scenario_.GetFloat("ScorePerHit", 0));
    s->set_per_damage(scenario_.GetFloat("ScorePerDamage", 0));
    s->set_loss_per_miss(scenario_.GetFloat("ScoreLossPerMiss", 0));
    s->set_multiply_by_accuracy(scenario_.GetBool("ScoreMultAccuracy", false));
    s->set_sqrt_accuracy(scenario_.GetBool("MultSqrtAcc", false));
    s->set_count_over_damage(scenario_.GetBool("EnableOverDamage", false));
    s->set_per_midair_direct(scenario_.GetFloat("ScorePerMidairDirect", 0));
    if (s->per_midair_direct() != 0) {
      Note("A direct hit on a bot counts as midair while the bot is off the ground");
    }
    if (scenario_.GetBool("ScoreMultDamageEfficiency", false)) {
      s->set_multiply_by_damage_efficiency(true);
      Note("Damage efficiency is taken as the damage dealt over the damage fired");
    }
    s->set_loss_per_damage_taken(scenario_.GetFloat("ScoreLossPerDamageTaken", 0));
    // Points for every second left when the run ends early (Ground Plaza: kill every bot fast).
    s->set_per_second(scenario_.GetFloat("ScorePerTime", 0));
    if (s->per_second() != 0) {
      Note("Score for time counts the seconds left when the run ends");
    }
    ConvertMovementScoring(s);
    bool movement_points = s->per_distance() != 0 || s->has_movement();
    if (s->per_kill() == 0 && s->per_hit() == 0 && s->per_damage() == 0 &&
        s->per_second() == 0 && s->per_midair_direct() == 0 && !movement_points) {
      Unsupported("No way to score");
    }
    if (movement_points && !def_.kovaaks_def().has_player_movement()) {
      Unsupported("Movement scoring for a player who can't move");
    }
  }

  void ConvertMovementScoring(KovaaksScoring* s) {
    if (scenario_.GetBool("MBSEnable", false)) {
      KovaaksMovementScoring* m = s->mutable_movement();
      for (int i = 1; i <= 3; ++i) {
        m->add_hold_seconds(scenario_.GetFloat(std::format("MBSTime{}", i), 0));
        m->add_points(scenario_.GetFloat(std::format("MBSTime{}Mult", i), 0));
      }
      m->set_forward_back(scenario_.GetBool("MBSFBInstead", false));
      m->set_require_bot_alive(scenario_.GetBool("MBSRequireEnemyAlive", false));
      m->set_max_score(std::max(0.0f, scenario_.GetFloat("MaxMBSScore", 0)));
      Note("Movement based scoring gives the points of the longest time threshold reached each "
           "time you switch strafe direction (a guess at KovaaK's rule)");
    }
    float per_distance = scenario_.GetFloat("ScorePerDistance", 0);
    if (per_distance != 0) {
      s->set_per_distance(per_distance);
      s->set_max_distance_score(std::max(0.0f, scenario_.GetFloat("MaxDistanceTraveledScore", 0)));
      s->set_distance_accept_seconds(
          std::max(0.0f, scenario_.GetFloat("DistScoreCondAcceptTime", 0)));
      std::string condition = scenario_.GetString("DistanceScoreCondition", "None");
      if (condition == "None" || condition.empty()) {
        s->set_distance_condition(0);
      } else if (condition == "Mirror") {
        s->set_distance_condition(1);
      } else if (condition == "AntiMirror") {
        s->set_distance_condition(2);
      } else if (condition == "LooseAntiMirror") {
        s->set_distance_condition(3);
        Note("\"Loose\" anti mirror distance scoring also counts while the bot doesn't strafe (a "
             "guess)");
      } else {
        Unsupported(std::format("Distance scoring condition \"{}\"", condition));
      }
    }
  }

  std::optional<ConvertedMap> ConvertMapData() {
    MapConversion conversion = ConvertMap(sce_, scenario_.GetFloat("MapScale", 1));
    if (!conversion.map) {
      Unsupported(conversion.error);
      return {};
    }
    for (const std::string& note : conversion.map->notes) {
      Note(note);
    }
    return std::move(conversion.map);
  }

  void PlacePlayer(const ConvertedMap& map, const SceSection* player) {
    int player_bit = TeamBit(player_team_);
    std::string player_name = player != nullptr ? NormalizeCharacterName(player->name()) : "";
    // Prefer a spawn only for the player's team, and one that allows the player's character.
    auto find_spawn = [&](bool team_only, bool check_character) -> const MapSpawnPoint* {
      for (const MapSpawnPoint& s : map.spawn_points) {
        bool team_ok = team_only ? s.team_mask == player_bit : (s.team_mask & player_bit) != 0;
        bool character_ok = !check_character || s.characters.empty() ||
                            std::ranges::find(s.characters, player_name) != s.characters.end();
        if (team_ok && character_ok) {
          return &s;
        }
      }
      return nullptr;
    };
    const MapSpawnPoint* spawn = find_spawn(true, true);
    if (spawn == nullptr) {
      spawn = find_spawn(false, true);
    }
    if (spawn == nullptr) {
      spawn = find_spawn(true, false);
    }
    if (spawn == nullptr) {
      spawn = find_spawn(false, false);
    }
    if (spawn == nullptr) {
      Unsupported("The map has no spawn point for the player");
      return;
    }
    glm::vec3 offset(0);
    if (player != nullptr) {
      glm::vec3 offset_min = player->GetVec3("SpawnOffsetMin").value_or(glm::vec3(0));
      glm::vec3 offset_max = player->GetVec3("SpawnOffsetMax").value_or(glm::vec3(0));
      offset = CharacterVectorToWorld(0.5f * (offset_min + offset_max));
      offset += CharacterVectorToWorld(player->GetVec3("CameraOffset").value_or(glm::vec3(0)));
      offset.z += player->GetFloat("VerticalSpawnOffset", 0) * kWorldUnitsPerUnrealUnit;
    }
    glm::vec3 position = spawn->position + offset.x * YawToRight(spawn->yaw_degrees) +
                         offset.y * YawToForward(spawn->yaw_degrees) + glm::vec3(0, 0, offset.z);
    KovaaksScenarioDef* k = def_.mutable_kovaaks_def();
    *k->mutable_player_position() = ToStoredVec3(position);
    k->set_player_yaw_degrees(spawn->yaw_degrees);
    player_position_ = position;
    player_yaw_ = spawn->yaw_degrees;
  }

  void AddBotSpawns(const ConvertedMap& map) {
    for (const MapSpawnPoint& s : map.spawn_points) {
      if ((s.team_mask & bot_teams_) == 0 || s.weight <= 0) {
        continue;
      }
      KovaaksSpawnPoint* out = def_.mutable_kovaaks_def()->add_spawn_points();
      *out->mutable_position() = ToStoredVec3(s.position);
      out->set_yaw_degrees(s.yaw_degrees);
      out->set_team_mask(s.team_mask);
      out->set_weight(s.weight);
      for (const std::string& name : s.characters) {
        out->add_characters(name);
      }
    }
    if (def_.kovaaks_def().spawn_points_size() == 0) {
      Unsupported("The map has no spawn points for the bots");
    }
  }

  void BuildRoom(const ConvertedMap& map) {
    Room* room = def_.mutable_room();
    for (const MapFace& face : map.faces) {
      *room->mutable_mesh_room()->add_faces() = face;
    }
    if (!room->has_mesh_room()) {
      room->mutable_mesh_room();
    }
    *room->mutable_camera_position() = ToStoredVec3(player_position_);
    *room->mutable_camera_front() = ToStoredVec3(YawToForward(player_yaw_));
    *room->mutable_camera_up() = ToStoredVec3(glm::vec3(0, 0, 1));
    float fov = kDefaultHorizontalFov;
    if (scenario_.GetBool("LockFOVRange", false)) {
      float lock_min = scenario_.GetFloat("LockedFOVMin", fov);
      float lock_max = std::max(lock_min, scenario_.GetFloat("LockedFOVMax", fov));
      std::string lock_scale = scenario_.GetString("LockedFOVScale", "");
      FovLock* lock = room->mutable_fov_lock();
      lock->set_min(lock_min);
      lock->set_max(lock_max);
      lock->set_scale(lock_scale);
      // KovaaK's default view (103 horizontal) clamped to the range, in the range's own scale.
      std::optional<double> default_in_scale =
          FovForHorizontal(GetSensScales().FovScaleFor(lock_scale).films, fov, 16.0 / 9.0);
      float clamped = std::clamp(default_in_scale.has_value() ? (float)*default_in_scale : fov,
                                 lock_min,
                                 lock_max);
      std::optional<FovView> view =
          ViewForFov(GetSensScales().FovScaleFor(lock_scale).films, clamped, 16.0 / 9.0);
      fov = view.has_value() ? (float)view->horizontal : std::clamp(fov, lock_min, lock_max);
    }
    room->set_horizontal_fov(fov);
    for (const KovaaksSolid& solid : map.solids) {
      *def_.mutable_kovaaks_def()->add_solids() = solid;
    }
    *def_.mutable_kovaaks_def()->mutable_bounds_min() = ToStoredVec3(map.bounds_min);
    *def_.mutable_kovaaks_def()->mutable_bounds_max() = ToStoredVec3(map.bounds_max);
    float diagonal = glm::length(map.bounds_max - map.bounds_min);
    room->set_view_distance(std::max(kMinViewDistance, diagonal * 1.5f));
  }

  void FinishDef() {
    KovaaksScenarioDef* k = def_.mutable_kovaaks_def();
    k->set_source_name(sce_.name());
    def_.set_duration_seconds((int)std::lround(k->duration_seconds()));
    if (k->weapon().full_auto()) {
      def_.mutable_shot_type()->set_tracking_kill(true);
    } else {
      def_.mutable_shot_type()->set_click_single(true);
    }
    std::string description = DecodeSceText(scenario_.GetString("Description"));
    // Instructions for KovaaK's own settings don't apply here (the room theme sets the walls).
    const std::string kWallsNote =
        "To change the walls, enable \"Override Scenario Visuals\" in the main settings tab.";
    for (size_t at = description.find(kWallsNote); at != std::string::npos;
         at = description.find(kWallsNote)) {
      description.erase(at, kWallsNote.size());
    }
    description = std::string(absl::StripAsciiWhitespace(description));
    std::string source = std::format("Converted from the KovaaK's scenario \"{}\".", sce_.name());
    def_.set_description(description.empty() ? source : description + "\n\n" + source);
    result_.def = std::move(def_);
  }

  const SceFile& sce_;
  const SceSection& scenario_;
  const SceSection* player_ = nullptr;
  SceConversion result_;
  ScenarioDef def_;
  float damage_per_shot_ = 0;
  int player_team_ = 1;
  // Where the bot profile being converted puts the damage it deals itself.
  KovaaksSelfDamage* converting_self_damage_ = nullptr;
  // Hitbox height fraction while crouched, of the bot profile being converted.
  float crouch_fraction_ = 1;
  bool noted_heads_ = false;
  bool noted_bot_explosions_ = false;
  bool noted_bots_never_fire_ = false;
  bool bots_knock_player_ = false;
  // Some bot can hurt the player: damage taken costs score.
  bool bots_damage_player_ = false;
  int bot_teams_ = 0;
  bool converting_helper_ = false;
  bool noted_knocks_ = false;
  glm::vec3 player_position_{0};
  float player_yaw_ = 0;
};

}  // namespace

SceConversion ConvertSce(const SceFile& sce) {
  return Converter(sce).Convert();
}

}  // namespace aim::kovaaks
