#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <random>
#include <string>

#include "aim/common/files.h"
#include "aim/common/util.h"
#include "aim/kovaaks/kovaaks_bot.h"
#include "aim/kovaaks/kovaaks_importer.h"
#include "aim/kovaaks/kovaaks_map.h"
#include "aim/kovaaks/kovaaks_rules.h"
#include "aim/kovaaks/sce_converter.h"
#include "aim/kovaaks/sce_file.h"
#include "glm/geometric.hpp"

namespace aim::kovaaks {
namespace {

using ::testing::DoubleNear;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

KovaaksWeapon MakeWeapon(bool full_auto, float interval, int magazine = 0, float reload = 0) {
  KovaaksWeapon weapon;
  weapon.set_full_auto(full_auto);
  weapon.set_time_between_shots_seconds(interval);
  weapon.set_damage_per_shot(1);
  weapon.set_magazine_size(magazine);
  weapon.set_reload_seconds(reload);
  return weapon;
}

TEST(KovaaksGunTest, SemiAutoIgnoresClicksFasterThanFireRate) {
  KovaaksGun gun(MakeWeapon(false, 0.25f));
  EXPECT_THAT(gun.Update(0.0, 0.0, true), ElementsAre(0.0));
  EXPECT_THAT(gun.Update(0.1, 0.1, true), IsEmpty());
  EXPECT_THAT(gun.Update(0.25, 0.25, true), ElementsAre(0.25));
  // Holding without a new click doesn't fire.
  EXPECT_THAT(gun.Update(0.6, std::nullopt, true), IsEmpty());
}

TEST(KovaaksGunTest, FullAutoFiresOnScheduleIndependentOfFrames) {
  KovaaksGun gun(MakeWeapon(true, 0.1f));
  EXPECT_THAT(gun.Update(0.0, 0.0, true), ElementsAre(0.0));
  // One long frame catches up every shot that was due.
  auto shots = gun.Update(0.35, std::nullopt, true);
  ASSERT_THAT(shots, SizeIs(3));
  EXPECT_THAT(shots[0], DoubleNear(0.1, 1e-6));
  EXPECT_THAT(shots[1], DoubleNear(0.2, 1e-6));
  EXPECT_THAT(shots[2], DoubleNear(0.3, 1e-6));
  // Released: no more shots.
  EXPECT_THAT(gun.Update(0.5, std::nullopt, false), IsEmpty());
  // Pressing again respects the fire rate from the last shot.
  EXPECT_THAT(gun.Update(0.55, 0.55, true), ElementsAre(0.55));
}

TEST(KovaaksGunTest, FullAutoWithNoFireRateStillReturns) {
  KovaaksGun gun(MakeWeapon(true, 0.0f));
  EXPECT_THAT(gun.Update(0.0, 0.0, true), SizeIs(1));
  EXPECT_THAT(gun.Update(0.01, std::nullopt, true), SizeIs(10));
}

TEST(KovaaksGunTest, FullAutoTapShorterThanFrameFiresOnce) {
  KovaaksGun gun(MakeWeapon(true, 0.1f));
  EXPECT_THAT(gun.Update(0.016, 0.01, false), ElementsAre(0.01));
  EXPECT_THAT(gun.Update(0.2, std::nullopt, false), IsEmpty());
}

TEST(KovaaksGunTest, MagazineReloadsAfterLastShot) {
  KovaaksGun gun(MakeWeapon(true, 0.1f, /*magazine=*/2, /*reload=*/1.0f));
  auto shots = gun.Update(0.15, 0.0, true);
  EXPECT_THAT(shots, SizeIs(2));
  EXPECT_EQ(gun.ammo(), 0);
  EXPECT_TRUE(gun.is_reloading(0.5));
  EXPECT_THAT(gun.Update(1.0, std::nullopt, true), IsEmpty());
  shots = gun.Update(1.15, std::nullopt, true);
  ASSERT_THAT(shots, SizeIs(1));
  EXPECT_THAT(shots[0], DoubleNear(1.1, 1e-6));
}

TEST(KovaaksScoreTest, WeightsAndAccuracy) {
  KovaaksScoring scoring;
  scoring.set_per_kill(10);
  scoring.set_per_hit(1);
  scoring.set_loss_per_miss(0.5f);
  KovaaksRunStats stats;
  stats.shots = 10;
  stats.hits = 8;
  stats.kills = 4;
  // 40 + 8 - 1
  EXPECT_DOUBLE_EQ(ComputeKovaaksScore(scoring, stats), 47);
  scoring.set_multiply_by_accuracy(true);
  EXPECT_NEAR(ComputeKovaaksScore(scoring, stats), 47 * 0.8, 1e-5);
  scoring.set_sqrt_accuracy(true);
  EXPECT_NEAR(ComputeKovaaksScore(scoring, stats), 47 * std::sqrt(0.8), 1e-5);
}

TEST(KovaaksScoreTest, DamageCappedAtRemainingHealth) {
  DamageResult result = ApplyDamage(30, 50, /*count_over_damage=*/false);
  EXPECT_TRUE(result.killed);
  EXPECT_DOUBLE_EQ(result.scored_damage, 30);
  result = ApplyDamage(30, 50, /*count_over_damage=*/true);
  EXPECT_DOUBLE_EQ(result.scored_damage, 50);
  result = ApplyDamage(100, 50, false);
  EXPECT_FALSE(result.killed);
  EXPECT_FLOAT_EQ(result.remaining_health, 50);
}

TEST(KovaaksScoreTest, ManySmallHitsKillDespiteRounding) {
  float health = 1;
  bool killed = false;
  for (int i = 0; i < 20 && !killed; ++i) {
    DamageResult result = ApplyDamage(health, 0.05f, false);
    health = result.remaining_health;
    killed = result.killed;
  }
  EXPECT_TRUE(killed);
}

TEST(KovaaksSpawnTest, UsesTeamSpawnsAndSpawnFrameOffset) {
  KovaaksScenarioDef def;
  auto* player_spawn = def.add_spawn_points();
  *player_spawn->mutable_position() = ToStoredVec3(glm::vec3(0, 0, 0));
  player_spawn->set_team_mask(1);
  player_spawn->set_weight(1);
  auto* bot_spawn = def.add_spawn_points();
  *bot_spawn->mutable_position() = ToStoredVec3(glm::vec3(0, 100, 0));
  // Facing -x: forward is (-1, 0, 0) and right is (0, 1, 0).
  bot_spawn->set_yaw_degrees(-90);
  bot_spawn->set_team_mask(2);
  bot_spawn->set_weight(1);

  KovaaksCharacter character;
  *character.mutable_spawn_offset_min() = ToStoredVec3(glm::vec3(5, 2, 1));
  *character.mutable_spawn_offset_max() = ToStoredVec3(glm::vec3(5, 2, 1));
  glm::vec3 position = ChooseSpawnPosition(
      def, 2, character, {}, [](float min, float max) { return (min + max) / 2; });
  EXPECT_NEAR(position.x, -2, 1e-4);
  EXPECT_NEAR(position.y, 105, 1e-4);
  EXPECT_NEAR(position.z, 1, 1e-4);
}

TEST(KovaaksHitTest, SpheroidIsTallerThanItsRadius) {
  glm::vec3 center(0, 10, 0);
  glm::vec3 forward(0, 1, 0);
  // Sphere: front surface at distance 9.
  auto hit = IntersectRaySpheroid(center, 1, 1, glm::vec3(0), forward);
  ASSERT_TRUE(hit.has_value());
  EXPECT_NEAR(*hit, 9, 1e-4);
  // 1.5 above the center misses a sphere of radius 1 but hits a spheroid twice as tall.
  glm::vec3 high(0, 0, 1.5f);
  EXPECT_FALSE(IntersectRaySpheroid(center, 1, 1, high, forward).has_value());
  hit = IntersectRaySpheroid(center, 1, 2, high, forward);
  ASSERT_TRUE(hit.has_value());
  // x^2 + (z/2)^2 = 1 at z = 1.5 gives y = 10 - sqrt(1 - 0.5625).
  EXPECT_NEAR(*hit, 10 - std::sqrt(1 - 0.5625f), 1e-4);
  // Sideways it is still only radius 1 wide.
  EXPECT_FALSE(IntersectRaySpheroid(center, 1, 2, glm::vec3(1.2f, 0, 0), forward).has_value());
  // Behind the ray.
  EXPECT_FALSE(IntersectRaySpheroid(center, 1, 1, glm::vec3(0, 20, 0), forward).has_value());
}

SceFile ParseMap(const std::string& map_json) {
  SceParseResult result = ParseSce("Name=Map Test\n\n[Map Data]\n" + map_json);
  EXPECT_TRUE(result.file.has_value()) << result.error;
  return result.file.value_or(SceFile{});
}

constexpr const char* kCubeMap = R"({
  "objects": [
    {"type": "brush", "mesh": "Cube", "name": "Default",
     "location": "0, 0, 0", "rotation": "0, 0, 0", "scale": "1, 1, 1"},
    {"type": "gameObject", "name": "SpawnPoint",
     "location": "100, 200, 30", "rotation": "0, 0, 90", "scale": "1, 1, 1",
     "properties": [{"name": "TeamMask", "value": 2}, {"name": "Weight", "value": 3.0}]}
  ]
})";

TEST(KovaaksMapTest, CubeFacesPointAwayFromTheSolid) {
  SceFile sce = ParseMap(kCubeMap);
  MapConversion conversion = ConvertMap(sce, 1);
  ASSERT_TRUE(conversion.map.has_value()) << conversion.error;
  const ConvertedMap& map = *conversion.map;
  ASSERT_THAT(map.faces, SizeIs(6));
  glm::vec3 center(5, 5, 5);
  for (const MapFace& face : map.faces) {
    glm::vec3 u = ToVec3(face.u());
    glm::vec3 v = ToVec3(face.v());
    glm::vec3 face_center = ToVec3(face.origin()) + 0.5f * (u + v);
    EXPECT_GT(glm::dot(face_center - center, glm::cross(u, v)), 0);
  }
  // The bounds cover the geometry and the spawn points.
  EXPECT_NEAR(map.bounds_min.x, 0, 1e-4);
  EXPECT_NEAR(map.bounds_min.z, 0, 1e-4);
  EXPECT_NEAR(map.bounds_max.x, 20, 1e-4);
  EXPECT_NEAR(map.bounds_max.y, 10, 1e-4);
  EXPECT_NEAR(map.bounds_max.z, 10, 1e-4);

  ASSERT_THAT(map.spawn_points, SizeIs(1));
  const MapSpawnPoint& spawn = map.spawn_points[0];
  // Unreal (X forward, Y right) becomes world (x right, y forward).
  EXPECT_NEAR(spawn.position.x, 20, 1e-4);
  EXPECT_NEAR(spawn.position.y, 10, 1e-4);
  EXPECT_NEAR(spawn.position.z, 3, 1e-4);
  EXPECT_NEAR(spawn.yaw_degrees, 90, 1e-4);
  EXPECT_EQ(spawn.team_mask, 2);
  EXPECT_FLOAT_EQ(spawn.weight, 3);
}

bool InsideSolid(const KovaaksSolid& solid, const glm::vec3& p) {
  for (const KovaaksPlane& plane : solid.planes()) {
    if (glm::dot(ToVec3(plane.normal()), p) > plane.distance() + 1e-4f) {
      return false;
    }
  }
  return true;
}

TEST(KovaaksMapTest, ClipBrushesBlockButAreNotDrawn) {
  SceFile sce = ParseMap(R"({"objects": [
    {"type": "brush", "mesh": "Cube", "name": "Clip",
     "location": "0, 0, 0", "rotation": "0, 0, 0", "scale": "1, 1, 1"},
    {"type": "brush", "mesh": "Cube", "name": "DefaultNoCollision",
     "location": "500, 0, 0", "rotation": "0, 0, 0", "scale": "1, 1, 1"},
    {"type": "brush", "mesh": "Cube", "name": "WeaponClip",
     "location": "900, 0, 0", "rotation": "0, 0, 0", "scale": "1, 1, 1"}
  ]})");
  MapConversion conversion = ConvertMap(sce, 1);
  ASSERT_TRUE(conversion.map.has_value()) << conversion.error;
  // Only the NoCollision cube is drawn, and only the Clip cube is solid.
  EXPECT_THAT(conversion.map->faces, SizeIs(6));
  ASSERT_THAT(conversion.map->solids, SizeIs(1));
  EXPECT_TRUE(InsideSolid(conversion.map->solids[0], glm::vec3(5, 5, 5)));
  EXPECT_THAT(conversion.map->notes, IsEmpty());
}

TEST(KovaaksMapTest, CylindersAreCenteredAndRiseFromTheirLocation) {
  // Flipped upside down: a floor slab whose top is at z = 0.
  SceFile sce = ParseMap(R"({"objects": [
    {"type": "brush", "mesh": "Cylinder", "name": "Default",
     "location": "0, 0, 0", "rotation": "180, 0, 0", "scale": "10, 10, 1"},
    {"type": "brush", "mesh": "Cone", "name": "Clip",
     "location": "0, 0, 100", "rotation": "0, 0, 0", "scale": "2, 2, 2"}
  ]})");
  MapConversion conversion = ConvertMap(sce, 1);
  ASSERT_TRUE(conversion.map.has_value()) << conversion.error;
  ASSERT_THAT(conversion.map->solids, SizeIs(2));
  const KovaaksSolid& cylinder = conversion.map->solids[0];
  // Radius 500 and height 100 Unreal units are 50 and 10 world units.
  EXPECT_TRUE(InsideSolid(cylinder, glm::vec3(0, 0, -5)));
  EXPECT_TRUE(InsideSolid(cylinder, glm::vec3(45, 0, -5)));
  EXPECT_TRUE(InsideSolid(cylinder, glm::vec3(-30, 30, -9)));
  EXPECT_FALSE(InsideSolid(cylinder, glm::vec3(0, 0, 1)));
  EXPECT_FALSE(InsideSolid(cylinder, glm::vec3(0, 0, -11)));
  EXPECT_FALSE(InsideSolid(cylinder, glm::vec3(40, 40, -5)));

  const KovaaksSolid& cone = conversion.map->solids[1];
  EXPECT_TRUE(InsideSolid(cone, glm::vec3(0, 0, 11)));
  EXPECT_TRUE(InsideSolid(cone, glm::vec3(9, 0, 11)));
  EXPECT_FALSE(InsideSolid(cone, glm::vec3(9, 0, 25)));
  EXPECT_FALSE(InsideSolid(cone, glm::vec3(0, 0, 31)));

  // The top cap faces up.
  int floor_faces = 0;
  for (const MapFace& face : conversion.map->faces) {
    glm::vec3 normal = glm::cross(ToVec3(face.u()), ToVec3(face.v()));
    if (std::abs(face.origin().z()) < 1e-3f && std::abs(ToVec3(face.u()).z) < 1e-3f &&
        std::abs(ToVec3(face.v()).z) < 1e-3f) {
      EXPECT_GT(normal.z, 0);
      floor_faces++;
    }
  }
  EXPECT_GT(floor_faces, 0);
}

TEST(KovaaksMapTest, MapScaleScalesPositions) {
  SceFile sce = ParseMap(kCubeMap);
  MapConversion conversion = ConvertMap(sce, 2);
  ASSERT_TRUE(conversion.map.has_value()) << conversion.error;
  EXPECT_NEAR(conversion.map->bounds_max.z, 20, 1e-4);
  EXPECT_NEAR(conversion.map->spawn_points[0].position.x, 40, 1e-4);
}

TEST(KovaaksMapTest, UnrealRotationYawTurnsForwardToRight) {
  // Unreal yaw 90 turns X (forward) to Y (right).
  glm::vec3 rotated = RotateUnreal(glm::vec3(1, 0, 0), 0, 90, 0);
  EXPECT_NEAR(rotated.x, 0, 1e-5);
  EXPECT_NEAR(rotated.y, 1, 1e-5);
  glm::vec3 forward = YawToForward(90);
  EXPECT_NEAR(forward.x, 1, 1e-5);
  EXPECT_NEAR(forward.y, 0, 1e-5);
}

// Converts every scenario under GYAR_KOVAAKS_CORPUS when it is set and checks that each
// converted scenario is self-consistent. KovaaK's scenarios are not redistributable, so they are
// never checked in.
// Runs every bot against the real map for a while and checks that it stays on the map: no
// falling through floors, no running off forever.
void SimulateMovingBots(const std::string& name, const ScenarioDef& def) {
  const KovaaksScenarioDef& k = def.kovaaks_def();
  CollisionWorld world(k.solids());
  std::mt19937 engine(1234);
  RandomFn random = [&](float min, float max) {
    return std::uniform_real_distribution<float>(min, max)(engine);
  };
  glm::vec3 player = ToVec3(def.room().camera_position());
  bool print = std::getenv("GYAR_KOVAAKS_PRINT_REPORT") != nullptr;
  for (const KovaaksBot& bot : k.bots()) {
    if (bot.helper()) {
      continue;
    }
    for (const KovaaksBotProfile& profile : bot.profiles()) {
      BotMover mover(profile.movement(),
                     profile.character().radius(),
                     profile.character().height(),
                     &world,
                     random);
      glm::vec3 spawn = ChooseSpawnPosition(k, bot.team(), profile.character(), {}, random);
      mover.Spawn(spawn, 0);
      glm::vec3 low(1e9);
      glm::vec3 high(-1e9);
      int fell_out = 0;
      float min_z = spawn.z;
      float max_z = spawn.z;
      float max_wander = 0;
      float min_dist = 1e9;
      float max_dist = 0;
      int ground_frames = 0;
      int frames = 0;
      int expired = 0;
      // Health, for bots that run out of it by themselves (draining, blowing themselves up,
      // abilities that cost health).
      const KovaaksCharacter& character = profile.character();
      float health = character.max_health();
      double spawn_time = 0;
      double regen_time = 0;
      double next_self_damage = profile.has_self_damage() ? profile.self_damage().first_seconds()
                                                          : 1e18;
      auto respawn = [&](double t) {
        spawn = ChooseSpawnPosition(k, bot.team(), profile.character(), {}, random);
        mover.Spawn(spawn, t);
        health = character.max_health();
        spawn_time = regen_time = t;
        next_self_damage = profile.has_self_damage() ? t + profile.self_damage().first_seconds()
                                                     : 1e18;
      };
      float player_damage = 0;
      for (double t = 0.01; t <= 30; t += 0.01) {
        mover.set_health_fraction(health / std::max(1e-6f, character.max_health()));
        mover.Update(t, player);
        player_damage += mover.TakeTargetDamage();
        glm::vec3 p = mover.position();
        ASSERT_TRUE(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) << name;
        if (HasFallenOutOfWorld(k, p)) {
          fell_out++;
          respawn(t);
          continue;
        }
        health += mover.TakeHealthChange();
        health = kovaaks::RegenerateHealth(character, health, spawn_time, regen_time, t);
        regen_time = t;
        while (next_self_damage <= t) {
          health -= profile.self_damage().damage();
          next_self_damage += std::max(0.01f, profile.self_damage().interval_seconds());
        }
        if (health <= 0) {
          expired++;
          respawn(t);
          continue;
        }
        low = glm::min(low, p);
        high = glm::max(high, p);
        min_z = std::min(min_z, p.z);
        max_z = std::max(max_z, p.z);
        max_wander = std::max(max_wander, glm::length(glm::vec2(p - spawn)));
        float dist = glm::length(p - player);
        min_dist = std::min(min_dist, dist);
        max_dist = std::max(max_dist, dist);
        ground_frames += mover.on_ground();
        frames++;
      }
      // Bots stay within the map (walls stop them), give or take their size.
      float margin = profile.character().radius() + profile.character().height() + 1;
      glm::vec3 map_min = ToVec3(k.bounds_min()) - margin;
      glm::vec3 map_max = ToVec3(k.bounds_max()) + margin;
      // Bots below the map fall a while before they count as out of the world.
      map_min.z -= 100;
      // A bot that jumps higher than the whole map (Surge's glider) clears every wall.
      const KovaaksMovement& m = profile.movement();
      float apex = m.gravity() > 0 ? m.jump_velocity_max() * m.jump_velocity_max() /
                                         (2 * m.gravity())
                                   : 0;
      bool jumps_over_map = apex > k.bounds_max().z() - k.bounds_min().z();
      // Bots thrown by their abilities (Skeet's targets) arc off open fields before expiring.
      jumps_over_map = jumps_over_map ||
                       std::any_of(m.abilities().begin(), m.abilities().end(), [](const auto& a) {
                         return a.lock_direction() && a.up_speed() > 0 && a.health_change() < 0;
                       });
      for (int axis = 0; axis < 3 && !jumps_over_map; ++axis) {
        EXPECT_GE(low[axis], map_min[axis]) << name << " / " << profile.name() << " axis " << axis;
        EXPECT_LE(high[axis], map_max[axis]) << name << " / " << profile.name() << " axis " << axis;
      }
      if (print) {
        std::cout << std::format(
                         "SIM {} / {}: z {:.0f}..{:.0f}, wander {:.0f}, player dist {:.0f}..{:.0f}, "
                         "ground {:.0f}%, fell out {}, expired {}{}",
                         name, profile.name(), min_z, max_z, max_wander, min_dist, max_dist,
                         100.0f * ground_frames / frames, fell_out, expired,
                         player_damage > 0 ? std::format(", player damage {:.0f}", player_damage)
                                           : "")
                  << std::endl;
      }
    }
  }
}

// Lets a player who can move stand for a while, then strafe and jump, and checks that the player
// stays on the map.
void SimulatePlayer(const std::string& name, const ScenarioDef& def) {
  const KovaaksScenarioDef& k = def.kovaaks_def();
  if (!k.has_player_movement()) {
    return;
  }
  CollisionWorld world(k.solids());
  kovaaks::PlayerMover player(k.player_movement(), &world);
  glm::vec3 spawn = ToVec3(def.room().camera_position());
  player.Spawn(spawn, 0);
  kovaaks::PlayerMover::Input input;
  input.forward_direction = ToVec3(def.room().camera_front());
  double t = 0;
  for (; t < 3; t += 0.01) {
    player.Update(t, input);
  }
  glm::vec3 rest = player.eye();
  bool rest_on_ground = player.on_ground();
  float max_speed = 0;
  for (; t < 6; t += 0.01) {
    input.right = std::fmod(t, 1.0) < 0.5 ? 1 : -1;
    input.jump = std::fmod(t, 2.0) < 0.1;
    player.Update(t, input);
    max_speed = std::max(max_speed, glm::length(player.velocity()));
  }
  glm::vec3 end = player.eye();
  ASSERT_TRUE(std::isfinite(end.x) && std::isfinite(end.y) && std::isfinite(end.z)) << name;
  // Standing still never drops the player out of the world.
  EXPECT_FALSE(HasFallenOutOfWorld(k, rest)) << name << " player at rest";
  if (std::getenv("GYAR_KOVAAKS_PRINT_REPORT") != nullptr) {
    std::cout << std::format(
                     "PLAYER {}: drops {:.1f} at rest (on ground {}), moves {:.0f}, top speed "
                     "{:.0f}, out of world after moving {}",
                     name, spawn.z - rest.z, rest_on_ground, glm::length(end - rest), max_speed,
                     HasFallenOutOfWorld(k, end))
              << std::endl;
  }
}

// Runs a scenario with helper bots: every bot moves together, the helpers pushing the others.
// The pushed bots must stay on the map.
void SimulateWithHelpers(const std::string& name, const ScenarioDef& def) {
  const KovaaksScenarioDef& k = def.kovaaks_def();
  CollisionWorld world(k.solids());
  std::mt19937 engine(1234);
  RandomFn random = [&](float min, float max) {
    return std::uniform_real_distribution<float>(min, max)(engine);
  };
  glm::vec3 player = ToVec3(def.room().camera_position());
  std::vector<std::unique_ptr<BotMover>> movers;
  std::vector<GroupBot> group;
  for (const KovaaksBot& bot : k.bots()) {
    const KovaaksBotProfile& profile = bot.profiles(0);
    movers.push_back(std::make_unique<BotMover>(profile.movement(),
                                                profile.character().radius(),
                                                profile.character().height(),
                                                &world,
                                                random));
    movers.back()->Spawn(ChooseSpawnPosition(k, bot.team(), profile.character(), {}, random), 0);
    group.push_back({.mover = movers.back().get(), .team = bot.team(), .helper = bot.helper()});
  }
  glm::vec3 low(1e9);
  glm::vec3 high(-1e9);
  int fell_out = 0;
  int ground_frames = 0;
  int frames = 0;
  double group_time = 0;
  for (double t = 0.01; t <= 30; t += 0.01) {
    UpdateBotGroup(t, group, player, &group_time);
    for (const GroupBot& bot : group) {
      if (bot.helper) {
        continue;
      }
      glm::vec3 p = bot.mover->position();
      ASSERT_TRUE(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) << name;
      if (HasFallenOutOfWorld(k, p)) {
        fell_out++;
        continue;
      }
      low = glm::min(low, p);
      high = glm::max(high, p);
      ground_frames += bot.mover->on_ground();
      frames++;
    }
  }
  EXPECT_EQ(fell_out, 0) << name;
  glm::vec3 map_min = ToVec3(k.bounds_min());
  glm::vec3 map_max = ToVec3(k.bounds_max());
  for (int axis = 0; axis < 3; ++axis) {
    EXPECT_GE(low[axis], map_min[axis]) << name << " axis " << axis;
    EXPECT_LE(high[axis], map_max[axis]) << name << " axis " << axis;
  }
  if (std::getenv("GYAR_KOVAAKS_PRINT_REPORT") != nullptr) {
    std::cout << std::format(
                     "SIM GROUP {}: x {:.0f}..{:.0f}, y {:.0f}..{:.0f}, z {:.0f}..{:.0f}, "
                     "ground {:.0f}%",
                     name, low.x, high.x, low.y, high.y, low.z, high.z,
                     100.0f * ground_frames / std::max(1, frames))
              << std::endl;
  }
}

TEST(KovaaksRegenTest, WaitsForTheDelayAndCaps) {
  KovaaksCharacter c;
  c.set_max_health(100);
  c.set_health_regen_per_second(10);
  c.set_health_regen_delay_seconds(2);
  // Hit at t=5: nothing until t=7, then 10 per second.
  EXPECT_FLOAT_EQ(RegenerateHealth(c, 50, 5, 5, 6.5), 50);
  EXPECT_FLOAT_EQ(RegenerateHealth(c, 50, 5, 6.5, 8), 60);
  EXPECT_FLOAT_EQ(RegenerateHealth(c, 95, 5, 8, 20), 100);
}

TEST(KovaaksRegenTest, NegativeRegenDrainsHealth) {
  KovaaksCharacter c;
  c.set_max_health(1900);
  c.set_health_regen_per_second(-100);
  EXPECT_FLOAT_EQ(RegenerateHealth(c, 1900, 0, 0, 19), 0);
}

TEST(KovaaksImportTest, ConvertsLocalCorpus) {
  const char* corpus = std::getenv("GYAR_KOVAAKS_CORPUS");
  if (corpus == nullptr || !std::filesystem::is_directory(corpus)) {
    GTEST_SKIP() << "GYAR_KOVAAKS_CORPUS is not set";
  }
  KovaaksImportResult result = ConvertKovaaksFolder(corpus);
  if (std::getenv("GYAR_KOVAAKS_PRINT_REPORT") != nullptr) {
    std::cout << result.report << std::endl;
  }
  EXPECT_GT(result.bundle.scenarios_size(), 0);
  if (const char* out = std::getenv("GYAR_KOVAAKS_BUNDLE_OUT")) {
    WriteJsonMessageToFile(out, result.bundle);
  }
  for (const BundleScenario& scenario : result.bundle.scenarios()) {
    const ScenarioDef& def = scenario.def();
    ASSERT_TRUE(def.has_kovaaks_def()) << scenario.name();
    const KovaaksScenarioDef& k = def.kovaaks_def();
    EXPECT_GT(k.duration_seconds(), 0) << scenario.name();
    EXPECT_GT(k.bots_size(), 0) << scenario.name();
    EXPECT_GT(def.room().mesh_room().faces_size(), 0) << scenario.name();
    EXPECT_GT(k.weapon().time_between_shots_seconds(), 0) << scenario.name();
    EXPECT_GT(k.weapon().damage_per_shot(), 0) << scenario.name();
    EXPECT_GT(k.solids_size(), 0) << scenario.name();
    for (const KovaaksBot& bot : k.bots()) {
      ASSERT_GT(bot.profiles_size(), 0) << scenario.name();
      for (const KovaaksBotProfile& profile : bot.profiles()) {
        EXPECT_GT(profile.character().radius(), 0) << scenario.name();
        EXPECT_GT(profile.character().max_health(), 0) << scenario.name();
      }
      // Every bot needs a spawn point for its team.
      int team_bit = 1 << (bot.team() - 1);
      bool has_spawn = false;
      for (const KovaaksSpawnPoint& spawn : k.spawn_points()) {
        has_spawn |= (spawn.team_mask() & team_bit) != 0 && spawn.weight() > 0;
      }
      EXPECT_TRUE(has_spawn) << scenario.name() << " team " << bot.team();
    }
    SimulateMovingBots(scenario.name(), def);
    SimulatePlayer(scenario.name(), def);
    if (std::any_of(k.bots().begin(), k.bots().end(), [](const auto& b) { return b.helper(); })) {
      SimulateWithHelpers(scenario.name(), def);
    }
  }
}

}  // namespace
}  // namespace aim::kovaaks
