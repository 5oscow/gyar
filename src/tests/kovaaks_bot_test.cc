#include "aim/kovaaks/kovaaks_bot.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <random>

#include "aim/common/util.h"
#include "aim/kovaaks/kovaaks_rules.h"
#include "glm/geometric.hpp"
#include "glm/trigonometric.hpp"

namespace aim::kovaaks {
namespace {

// An axis aligned box solid.
KovaaksSolid Box(const glm::vec3& min, const glm::vec3& max) {
  KovaaksSolid solid;
  auto add = [&](glm::vec3 normal, float distance) {
    KovaaksPlane* p = solid.add_planes();
    *p->mutable_normal() = ToStoredVec3(normal);
    p->set_distance(distance);
  };
  add({1, 0, 0}, max.x);
  add({-1, 0, 0}, -min.x);
  add({0, 1, 0}, max.y);
  add({0, -1, 0}, -min.y);
  add({0, 0, 1}, max.z);
  add({0, 0, -1}, -min.z);
  return solid;
}

// A floor at z = 0 and walls at x = -50 and x = 50.
CollisionWorld Arena() {
  KovaaksScenarioDef def;
  *def.add_solids() = Box({-100, -1000, -10}, {100, 1000, 0});
  *def.add_solids() = Box({-60, -1000, 0}, {-50, 1000, 100});
  *def.add_solids() = Box({50, -1000, 0}, {60, 1000, 100});
  return CollisionWorld(def.solids());
}

// KovaaK's typical ground bot, in world units.
KovaaksMovement GroundMovement() {
  KovaaksMovement m;
  m.set_max_speed(110);
  m.set_acceleration(1200);
  m.set_friction(8);
  m.set_braking_deceleration(204.8f);
  m.set_braking_friction_factor(4);
  m.set_gravity(4 * 98);
  m.set_strafe_speed_mult(1);
  m.set_back_speed_mult(1);
  return m;
}

KovaaksDodgeProfile StrafeProfile(float seconds) {
  KovaaksDodgeProfile p;
  p.set_min_lr_seconds(seconds);
  p.set_max_lr_seconds(seconds);
  p.set_left_time_mult(1);
  p.set_right_time_mult(1);
  p.set_forward_time_mult(1);
  p.set_back_time_mult(1);
  p.set_toggle_left_right(true);
  p.set_initial_right(1);
  return p;
}

float Midpoint(float min, float max) {
  return (min + max) / 2;
}

// Advances like the game does: one update per 10 ms frame.
void RunFrames(BotMover* bot, double from, double to, const glm::vec3& player) {
  for (double t = from + 0.01; t <= to + 1e-9; t += 0.01) {
    bot->Update(t, player);
  }
}

TEST(KovaaksMoveTest, BrakingStopsAndNeverReverses) {
  glm::vec3 v(100, 0, 0);
  for (int i = 0; i < 200; ++i) {
    ApplyVelocityBraking(&v, 1 / 300.0f, 32, 204.8f);
    EXPECT_GE(v.x, 0);
  }
  EXPECT_EQ(v, glm::vec3(0));
}

TEST(KovaaksMoveTest, AccelerationIsClampedToMaxSpeed) {
  glm::vec3 v(0);
  for (int i = 0; i < 300; ++i) {
    CalcGroundVelocity(&v, 1 / 300.0f, glm::vec3(1200, 0, 0), 110, 8, 32, 204.8f);
  }
  EXPECT_NEAR(v.x, 110, 1e-3);
}

TEST(KovaaksMoveTest, FallsOntoTheFloorAndRests) {
  CollisionWorld world = Arena();
  KovaaksMovement m = GroundMovement();
  BotMover bot(m, /*radius=*/5, /*height=*/20, &world, Midpoint);
  bot.Spawn(glm::vec3(0, 0, 30), 0);
  RunFrames(&bot, 0, 2, glm::vec3(0, -200, 10));
  EXPECT_TRUE(bot.on_ground());
  // Capsule center rests half its height above the floor.
  EXPECT_NEAR(bot.position().z, 10, 0.2);
  EXPECT_NEAR(bot.velocity().z, 0, 1e-3);
}

TEST(KovaaksMoveTest, StrafesAlternateOnTheirTimer) {
  CollisionWorld world = Arena();
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  *m.add_dodge_profiles() = StrafeProfile(0.5f);
  m.add_dodge_profile_weights(1);
  BotMover bot(m, 5, 20, &world, Midpoint);
  // The player is at -y looking at +y, so the bot's right (relative to facing the player) is -x.
  glm::vec3 player(0, -200, 10);
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  RunFrames(&bot, 0, 0.45, player);
  EXPECT_EQ(bot.strafe_direction(), 1);
  EXPECT_LT(bot.velocity().x, -50);
  RunFrames(&bot, 0.45, 0.95, player);
  EXPECT_EQ(bot.strafe_direction(), -1);
  EXPECT_GT(bot.velocity().x, 50);
}

TEST(KovaaksMoveTest, WallsStopTheBot) {
  CollisionWorld world = Arena();
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  *m.add_dodge_profiles() = StrafeProfile(100);
  m.add_dodge_profile_weights(1);
  BotMover bot(m, 5, 20, &world, Midpoint);
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  // Strafes are relative to the player, so a near player makes the bot circle it. A far one keeps
  // right pointing at -x, into the wall at x = -50.
  RunFrames(&bot, 0, 5, glm::vec3(0, -100000, 10));
  EXPECT_NEAR(bot.position().x, -45, 0.2);
  EXPECT_NEAR(bot.position().z, 10, 0.2);
}

TEST(KovaaksMoveTest, SpawnOverlappingAFloorIsPushedOnTop) {
  // A thin floor slab, top at z = 0. The capsule's lower part starts inside it, the bottom tip
  // below it: it must come out on top, not underneath.
  KovaaksScenarioDef def;
  *def.add_solids() = Box({-100, -100, -9.6f}, {100, 100, 0});
  CollisionWorld world(def.solids());
  glm::vec3 center(0, 0, 1.2f);
  CollisionWorld::Contact contact = world.ResolveCapsule(&center, 6, 20);
  EXPECT_TRUE(contact.on_ground);
  EXPECT_NEAR(center.z, 20, 1e-3);
}

TEST(KovaaksMoveTest, SlidesAcrossFloorSeams) {
  // Two floor pieces side by side, meeting at x = 0, and no walls.
  KovaaksScenarioDef def;
  *def.add_solids() = Box({-1000, -100, -10}, {0, 100, 0});
  *def.add_solids() = Box({0, -100, -10}, {1000, 100, 0});
  CollisionWorld world(def.solids());
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  *m.add_dodge_profiles() = StrafeProfile(100);
  m.add_dodge_profile_weights(1);
  BotMover bot(m, 5, 20, &world, Midpoint);
  // Strafing right (toward -x) from the +x piece crosses the seam.
  bot.Spawn(glm::vec3(30, 0, 10), 0);
  RunFrames(&bot, 0, 1.5, glm::vec3(0, -100000, 10));
  EXPECT_LT(bot.position().x, -60);
  EXPECT_NEAR(bot.position().z, 10, 0.2);
}

TEST(KovaaksMoveTest, JetpackThrustsWhileJumpIsHeld) {
  KovaaksScenarioDef def;
  *def.add_solids() = Box({-1000, -1000, -10}, {1000, 1000, 0});
  CollisionWorld world(def.solids());
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  m.set_jump_velocity_min(30);
  m.set_jump_velocity_max(30);
  KovaaksJetpack* jetpack = m.mutable_jetpack();
  jetpack->set_thrust(600);
  jetpack->set_max_up_speed(40);
  jetpack->set_activation_delay_seconds(0.1f);
  jetpack->set_full_fuel_seconds(1);
  KovaaksDodgeProfile p = StrafeProfile(100);
  // Hold jump ("up") for 100 s.
  p.set_min_up_down_seconds(100);
  p.set_max_up_down_seconds(100);
  *m.add_dodge_profiles() = p;
  m.add_dodge_profile_weights(1);
  // Random draws return the minimum, so the up/down timer starts on "up".
  BotMover bot(m, 5, 20, &world, [](float min, float) { return min; });
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  RunFrames(&bot, 0, 0.5, glm::vec3(0, -100000, 10));
  EXPECT_TRUE(bot.thrusting());
  // Thrust holds the climb at the max upward speed despite gravity (392).
  EXPECT_NEAR(bot.velocity().z, 40 - 392 / 300.0f, 0.5);
  // The tank holds 1 s of thrust: after that the bot falls back down.
  RunFrames(&bot, 0.5, 1.5, glm::vec3(0, -100000, 10));
  EXPECT_FALSE(bot.thrusting());
  EXPECT_LT(bot.velocity().z, 0);
}

TEST(KovaaksMoveTest, DashesUseChargesAndRecharge) {
  KovaaksScenarioDef def;
  *def.add_solids() = Box({-1000, -1000, -10}, {1000, 1000, 0});
  CollisionWorld world(def.solids());
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  *m.add_dodge_profiles() = StrafeProfile(100);
  m.add_dodge_profile_weights(1);
  m.set_ability_check_seconds(0.05f);
  m.set_ability_use_chance(1);
  KovaaksMovementAbility* dash = m.add_abilities();
  dash->set_max_charges(1);
  dash->set_charges_on_spawn(1);
  dash->set_recharge_seconds(2);
  dash->set_use_on_ground(true);
  dash->set_use_in_air(true);
  dash->set_max_target_distance(1e9f);
  dash->set_max_target_angle_degrees(180);
  dash->set_max_health_fraction(1);
  dash->set_duration_seconds(0.1f);
  dash->set_speed(600);
  dash->set_along_movement(true);
  dash->set_lock_direction(true);
  dash->set_blocks_movement(true);
  dash->set_end_velocity_factor(0.25f);
  BotMover bot(m, 5, 20, &world, Midpoint);
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  glm::vec3 player(0, -100000, 10);
  RunFrames(&bot, 0, 0.1, player);
  EXPECT_EQ(bot.active_ability(), 0);
  // Strafing right is -x: the dash goes that way at 600.
  EXPECT_NEAR(bot.velocity().x, -600, 1);
  RunFrames(&bot, 0.1, 0.3, player);
  EXPECT_EQ(bot.active_ability(), -1);
  float after_first = bot.position().x;
  EXPECT_LT(after_first, -55);
  // No charge until 2 s after the use: the bot just runs (max 110).
  RunFrames(&bot, 0.3, 1.9, player);
  EXPECT_EQ(bot.active_ability(), -1);
  EXPECT_GT(bot.velocity().x, -111);
  RunFrames(&bot, 1.9, 2.2, player);
  EXPECT_LT(bot.position().x, after_first - 176 - 40);
}

TEST(KovaaksMoveTest, ComesBackIntoTargetDistance) {
  CollisionWorld world = Arena();
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  KovaaksDodgeProfile p = StrafeProfile(100);
  p.set_min_lr_seconds(0);
  p.set_max_lr_seconds(0);
  p.set_min_strafe_pause_seconds(100);
  p.set_max_strafe_pause_seconds(100);
  p.set_min_target_distance(20);
  p.set_max_target_distance(60);
  *m.add_dodge_profiles() = p;
  m.add_dodge_profile_weights(1);
  BotMover bot(m, 5, 20, &world, Midpoint);
  glm::vec3 player(0, -90, 10);
  bot.Spawn(glm::vec3(0, 90, 10), 0);
  RunFrames(&bot, 0, 5, player);
  float distance = glm::length(bot.position() - player);
  EXPECT_LE(distance, 62);
  EXPECT_GE(distance, 20);
}

TEST(KovaaksMoveTest, JumpsWithItsChance) {
  CollisionWorld world = Arena();
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  m.set_jump_velocity_min(80);
  m.set_jump_velocity_max(80);
  KovaaksDodgeProfile p = StrafeProfile(100);
  p.set_jump_chance(1);
  p.set_min_jump_seconds(0.5f);
  p.set_max_jump_seconds(0.5f);
  *m.add_dodge_profiles() = p;
  m.add_dodge_profile_weights(1);
  BotMover bot(m, 5, 20, &world, Midpoint);
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  float highest = 0;
  for (int i = 1; i <= 300; ++i) {
    bot.Update(i / 100.0, glm::vec3(0, -200, 10));
    highest = std::max(highest, bot.position().z);
  }
  // Apex of v^2 / 2g above the resting height.
  EXPECT_NEAR(highest, 10 + 80 * 80 / (2 * 392.0f), 0.5);
}

TEST(KovaaksMoveTest, CrouchingUsesCrouchSpeedAndBlocksJumps) {
  CollisionWorld world = Arena();
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  m.set_crouch_max_speed(40);
  m.set_crouch_acceleration(1200);
  m.set_jump_velocity_min(80);
  m.set_jump_velocity_max(80);
  KovaaksDodgeProfile p = StrafeProfile(100);
  p.set_crouch_chance(1);
  p.set_min_crouch_seconds(0.2f);
  p.set_max_crouch_seconds(0.2f);
  p.set_jump_chance(1);
  p.set_min_jump_seconds(0.3f);
  p.set_max_jump_seconds(0.3f);
  *m.add_dodge_profiles() = p;
  m.add_dodge_profile_weights(1);
  BotMover bot(m, 5, 20, &world, Midpoint);
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  float fastest = 0;
  float highest = 0;
  for (int i = 1; i <= 200; ++i) {
    bot.Update(i / 100.0, glm::vec3(0, -200, 10));
    fastest = std::max(fastest, glm::length(glm::vec2(bot.velocity())));
    highest = std::max(highest, bot.position().z);
  }
  EXPECT_TRUE(bot.crouched());
  EXPECT_NEAR(fastest, 40, 0.5);
  // Can't jump while crouched.
  EXPECT_NEAR(highest, 10, 0.2);

  // Allowed to jump from a crouch.
  m.set_can_jump_from_crouch(true);
  BotMover jumper(m, 5, 20, &world, Midpoint);
  jumper.Spawn(glm::vec3(0, 0, 10), 0);
  highest = 0;
  for (int i = 1; i <= 200; ++i) {
    jumper.Update(i / 100.0, glm::vec3(0, -200, 10));
    highest = std::max(highest, jumper.position().z);
  }
  EXPECT_GT(highest, 15);
}

TEST(KovaaksHelperTest, SightIsBlockedByOpaqueSolidsOnly) {
  KovaaksScenarioDef def;
  *def.add_solids() = Box({-1, -10, -10}, {1, 10, 10});
  KovaaksSolid glass = Box({9, -10, -10}, {11, 10, 10});
  glass.set_see_through(true);
  *def.add_solids() = glass;
  CollisionWorld world(def.solids());
  EXPECT_TRUE(world.BlocksSight({-5, 0, 0}, {5, 0, 0}));
  EXPECT_TRUE(world.BlocksSight({5, 0, 0}, {-5, 0, 0}));
  // Passing beside, stopping short of, or crossing only the see through solid.
  EXPECT_FALSE(world.BlocksSight({-5, 20, 0}, {5, 20, 0}));
  EXPECT_FALSE(world.BlocksSight({-5, 0, 0}, {-2, 0, 0}));
  EXPECT_FALSE(world.BlocksSight({5, 0, 0}, {15, 0, 0}));
}

// A helper that never moves, with one knock.
KovaaksMovement Knocker(float horizontal, float up, bool see_through_walls) {
  KovaaksMovement m;
  KovaaksKnock* knock = m.add_knocks();
  knock->set_radius(100);
  knock->set_min_horizontal_speed(horizontal);
  knock->set_max_horizontal_speed(horizontal);
  knock->set_min_up_speed(up);
  knock->set_max_up_speed(up);
  knock->set_interval_seconds(0.05f);
  knock->set_chance(1);
  knock->set_see_through_walls(see_through_walls);
  return m;
}

TEST(KovaaksHelperTest, KnocksPushVictimsInRangeAndSightAway) {
  KovaaksScenarioDef def;
  // A wall between x = 20 and 22.
  *def.add_solids() = Box({20, -10, -10}, {22, 10, 10});
  CollisionWorld world(def.solids());
  auto random = [](float min, float max) { return min; };
  BotMover helper(Knocker(30, 5, false), 1, 2, &world, random);
  helper.Spawn({0, 0, 0}, 0);
  KovaaksMovement still;
  BotMover near(still, 1, 2, nullptr, random);
  BotMover behind_wall(still, 1, 2, nullptr, random);
  BotMover far(still, 1, 2, nullptr, random);
  near.Spawn({0, -50, 0}, 0);
  behind_wall.Spawn({40, 0, 0}, 0);
  far.Spawn({0, 500, 0}, 0);
  std::vector<BotMover*> victims = {&near, &behind_wall, &far};

  helper.Knock(0.04, victims);
  EXPECT_EQ(near.velocity(), glm::vec3(0));
  // One knock is due at 0.05 and another at 0.10.
  helper.Knock(0.11, victims);
  EXPECT_NEAR(near.velocity().y, -60, 1e-4);
  EXPECT_NEAR(near.velocity().x, 0, 1e-4);
  EXPECT_NEAR(near.velocity().z, 10, 1e-4);
  EXPECT_FALSE(near.on_ground());
  EXPECT_EQ(behind_wall.velocity(), glm::vec3(0));
  EXPECT_EQ(far.velocity(), glm::vec3(0));

  BotMover xray(Knocker(30, 0, true), 1, 2, &world, random);
  xray.Spawn({0, 0, 0}, 0);
  xray.Knock(0.06, victims);
  EXPECT_NEAR(behind_wall.velocity().x, 30, 1e-4);
}

TEST(KovaaksHelperTest, SeekingHelperFollowsItsTargetAlongTheOutsideOfAWall) {
  KovaaksScenarioDef def;
  // A wall at y = 0..2 (KovaaK's thinnest are 1.6); the helper starts outside it (y < 0), the
  // target is inside.
  *def.add_solids() = Box({-100, 0, -100}, {100, 2, 100});
  CollisionWorld world(def.solids());
  KovaaksMovement m;
  m.set_max_speed(10000);
  m.set_is_flyer(true);
  m.set_seeks_target(true);
  auto random = [](float min, float max) { return min; };
  BotMover helper(m, 0.001f, 0.002f, &world, random);
  helper.Spawn({-50, -0.01f, 5}, 0);
  glm::vec3 target(30, 40, 20);
  RunFrames(&helper, 0, 1, target);
  // Pressed against the wall's outside, opposite the target.
  EXPECT_NEAR(helper.position().x, 30, 0.1);
  EXPECT_LE(helper.position().y, 0);
  EXPECT_GT(helper.position().y, -0.1);
  EXPECT_NEAR(helper.position().z, 20, 0.1);

  // The target moves; the helper follows it.
  RunFrames(&helper, 1, 2, glm::vec3(-60, 10, -30));
  EXPECT_NEAR(helper.position().x, -60, 0.1);
  EXPECT_NEAR(helper.position().z, -30, 0.1);
  EXPECT_LE(helper.position().y, 0);
}

TEST(KovaaksHelperTest, GroupHelpersKnockTheOtherTeamOnly) {
  CollisionWorld world = Arena();
  auto random = [](float min, float max) { return min; };
  BotMover helper(Knocker(0, 50, true), 1, 2, &world, random);
  KovaaksMovement ground = GroundMovement();
  BotMover enemy(ground, 2, 4, &world, random);
  BotMover friendly(ground, 2, 4, &world, random);
  helper.Spawn({0, 0, 50}, 0);
  enemy.Spawn({0, 10, 2}, 0);
  friendly.Spawn({0, -10, 2}, 0);
  std::vector<GroupBot> group = {{.mover = &helper, .team = 1, .helper = true},
                                 {.mover = &enemy, .team = 2},
                                 {.mover = &friendly, .team = 1}};
  double group_time = 0;
  float enemy_top = 0;
  for (double t = 0.01; t <= 1; t += 0.01) {
    UpdateBotGroup(t, group, glm::vec3(0, -500, 10), &group_time);
    enemy_top = std::max(enemy_top, enemy.position().z);
  }
  EXPECT_GT(enemy_top, 5);
  EXPECT_NEAR(friendly.position().z, 2, 0.1);
}

TEST(KovaaksSpawnTest, SpawnPointsThatListCharactersOnlyTakeThose) {
  KovaaksScenarioDef def;
  KovaaksSpawnPoint* open = def.add_spawn_points();
  *open->mutable_position() = ToStoredVec3(glm::vec3(0, 0, 0));
  open->set_team_mask(0b11);
  open->set_weight(1);
  KovaaksSpawnPoint* only_repel = def.add_spawn_points();
  *only_repel->mutable_position() = ToStoredVec3(glm::vec3(100, 0, 0));
  only_repel->set_team_mask(0b01);
  only_repel->set_weight(1);
  only_repel->add_characters("repel b");
  auto random = [](float min, float max) { return (min + max) / 2; };
  KovaaksCharacter repel;
  repel.set_name("Repel B");
  KovaaksCharacter other;
  other.set_name("Target");
  for (int i = 0; i < 20; ++i) {
    EXPECT_EQ(ChooseSpawnPosition(def, 1, other, {}, random), glm::vec3(0));
  }
  // Both points allow Repel B; the middle pick lands on the second.
  EXPECT_EQ(ChooseSpawnPosition(def, 1, repel, {}, random), glm::vec3(100, 0, 0));
  // Team 2 can't use the second point at all.
  EXPECT_EQ(ChooseSpawnPosition(def, 2, repel, {}, random), glm::vec3(0));
}

TEST(KovaaksMoveTest, RotationsCycleInOrderOrByWeight) {
  KovaaksBot slot;
  slot.add_profiles();
  slot.add_profiles();
  slot.add_profiles();
  EXPECT_EQ(PickBotProfile(slot, -1, 0, Midpoint), 0);
  EXPECT_EQ(PickBotProfile(slot, 0, 1, Midpoint), 1);
  EXPECT_EQ(PickBotProfile(slot, 1, 5, Midpoint), 2);
  slot.set_randomized(true);
  slot.set_allow_repeat_entries(true);
  slot.add_weights(1);
  slot.add_weights(1);
  slot.add_weights(1);
  // Midpoint of [0, 3) is 1.5: the second profile, unless it was just used.
  EXPECT_EQ(PickBotProfile(slot, 0, 1, Midpoint), 1);
  slot.set_allow_repeat_entries(false);
  // Without profile 1 the total is 2, midpoint 1 lands on profile 2.
  EXPECT_EQ(PickBotProfile(slot, 1, 2, Midpoint), 2);
}


TEST(KovaaksMoveTest, MimicBotsStrafeAlongTheTargetAfterTheDelay) {
  CollisionWorld world = Arena();
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  KovaaksDodgeProfile p = StrafeProfile(100);
  p.set_target_strafe(1);
  p.set_min_target_strafe_delay_seconds(0.2f);
  p.set_max_target_strafe_delay_seconds(0.2f);
  *m.add_dodge_profiles() = p;
  m.add_dodge_profile_weights(1);
  BotMover bot(m, 5, 20, &world, Midpoint);
  glm::vec3 player(0, -200, 10);
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  // The bot starts strafing right, which is -x.
  RunFrames(&bot, 0, 0.3, player);
  EXPECT_LT(bot.velocity().x, -50);
  // The player strafes +x: the bot follows the same way once the delay is over.
  bot.set_target_velocity(glm::vec3(100, 0, 0));
  RunFrames(&bot, 0.3, 0.45, player);
  EXPECT_LT(bot.velocity().x, 0);
  RunFrames(&bot, 0.45, 0.9, player);
  EXPECT_GT(bot.velocity().x, 50);
}

TEST(KovaaksMoveTest, OpposeBotsStrafeAgainstTheTarget) {
  CollisionWorld world = Arena();
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  KovaaksDodgeProfile p = StrafeProfile(100);
  p.set_target_strafe(-1);
  *m.add_dodge_profiles() = p;
  m.add_dodge_profile_weights(1);
  BotMover bot(m, 5, 20, &world, Midpoint);
  glm::vec3 player(0, -200, 10);
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  bot.set_target_velocity(glm::vec3(-100, 0, 0));
  // Short of the wall at x = 50.
  RunFrames(&bot, 0, 0.3, player);
  EXPECT_GT(bot.velocity().x, 50);
}

TEST(KovaaksMoveTest, JetpackBotsHoldJumpFromTheJumpTimer) {
  KovaaksScenarioDef def;
  *def.add_solids() = Box({-1000, -1000, -10}, {1000, 1000, 0});
  CollisionWorld world(def.solids());
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  m.set_jump_velocity_min(30);
  m.set_jump_velocity_max(30);
  KovaaksJetpack* jetpack = m.mutable_jetpack();
  jetpack->set_thrust(600);
  jetpack->set_max_up_speed(40);
  jetpack->set_activation_delay_seconds(0.1f);
  jetpack->set_full_fuel_seconds(100);
  KovaaksDodgeProfile p = StrafeProfile(100);
  p.set_jetpack_jump_from_timer(true);
  p.set_jump_chance(1);
  // Decides every 0.05 s, always to hold.
  p.set_min_jump_seconds(0.05f);
  p.set_max_jump_seconds(0.05f);
  *m.add_dodge_profiles() = p;
  m.add_dodge_profile_weights(1);
  BotMover bot(m, 5, 20, &world, [](float min, float) { return min; });
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  RunFrames(&bot, 0, 1, glm::vec3(0, -100000, 10));
  EXPECT_TRUE(bot.thrusting());
  EXPECT_GT(bot.position().z, 30);
}

TEST(KovaaksMoveTest, AbilitiesChangeHealth) {
  KovaaksScenarioDef def;
  *def.add_solids() = Box({-1000, -1000, -10}, {1000, 1000, 0});
  CollisionWorld world(def.solids());
  KovaaksMovement m = GroundMovement();
  m.set_dodges(true);
  *m.add_dodge_profiles() = StrafeProfile(100);
  m.add_dodge_profile_weights(1);
  m.set_ability_check_seconds(0.05f);
  m.set_ability_use_chance(1);
  KovaaksMovementAbility* a = m.add_abilities();
  a->set_max_charges(1);
  a->set_charges_on_spawn(1);
  a->set_recharge_seconds(100);
  a->set_use_on_ground(true);
  a->set_use_in_air(true);
  a->set_max_target_distance(1e9f);
  a->set_max_target_angle_degrees(180);
  a->set_max_health_fraction(1);
  a->set_duration_seconds(0.1f);
  a->set_speed(10);
  a->set_along_movement(true);
  a->set_health_change(-30);
  BotMover bot(m, 5, 20, &world, Midpoint);
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  EXPECT_EQ(bot.TakeHealthChange(), 0);
  RunFrames(&bot, 0, 0.3, glm::vec3(0, -100000, 10));
  EXPECT_EQ(bot.TakeHealthChange(), -30);
  // Taken once only.
  RunFrames(&bot, 0.3, 1, glm::vec3(0, -100000, 10));
  EXPECT_EQ(bot.TakeHealthChange(), 0);
}

KovaaksPlayerMovement PlayerMovement() {
  KovaaksPlayerMovement pm;
  KovaaksMovement* m = pm.mutable_movement();
  *m = GroundMovement();
  m->set_max_speed(100);
  m->set_jump_velocity_min(50);
  m->set_jump_velocity_max(50);
  m->set_air_control(0.1f);
  pm.set_radius(3);
  pm.set_height(18);
  *pm.mutable_eye_offset() = ToStoredVec3(glm::vec3(0, 0, 6));
  return pm;
}

void RunPlayer(PlayerMover* player, double from, double to, const PlayerMover::Input& input) {
  for (double t = from + 0.01; t <= to + 1e-9; t += 0.01) {
    player->Update(t, input);
  }
}

TEST(KovaaksPlayerTest, LandsWalksAndJumps) {
  KovaaksScenarioDef def;
  *def.add_solids() = Box({-1000, -1000, -10}, {1000, 1000, 0});
  CollisionWorld world(def.solids());
  PlayerMover player(PlayerMovement(), &world);
  player.Spawn(glm::vec3(0, 0, 40), 0);
  PlayerMover::Input input;
  RunPlayer(&player, 0, 2, input);
  EXPECT_TRUE(player.on_ground());
  // Capsule center 9 above the floor, the eye 6 above that.
  EXPECT_NEAR(player.eye().z, 15, 0.2);

  // Looking +y, strafing right moves +x at max speed.
  input.right = 1;
  RunPlayer(&player, 2, 3, input);
  EXPECT_NEAR(player.velocity().x, 100, 1);
  EXPECT_NEAR(player.velocity().y, 0, 1e-3);
  EXPECT_NEAR(player.eye().z, 15, 0.2);

  // Forward follows where the player looks.
  input.right = 0;
  input.forward = 1;
  input.forward_direction = glm::vec3(-1, 0, 0.5f);
  RunPlayer(&player, 3, 4, input);
  EXPECT_NEAR(player.velocity().x, -100, 1);
  EXPECT_NEAR(player.velocity().z, 0, 1e-3);

  input.forward = 0;
  input.jump = true;
  RunPlayer(&player, 4, 4.05, input);
  EXPECT_FALSE(player.on_ground());
  EXPECT_GT(player.velocity().z, 30);
  input.jump = false;
  RunPlayer(&player, 4.05, 6, input);
  EXPECT_TRUE(player.on_ground());
  EXPECT_NEAR(player.eye().z, 15, 0.2);
}

TEST(KovaaksPlayerTest, WallsStopThePlayer) {
  CollisionWorld world = Arena();
  PlayerMover player(PlayerMovement(), &world);
  player.Spawn(glm::vec3(0, 0, 20), 0);
  PlayerMover::Input input;
  input.right = 1;
  RunPlayer(&player, 0, 3, input);
  // The wall's face is at x = 50; the capsule's radius is 3.
  EXPECT_NEAR(player.eye().x, 47, 0.2);
}

TEST(KovaaksScoreTest, TimeMovementDistanceAndDamageTaken) {
  KovaaksScoring scoring;
  scoring.set_per_kill(10);
  scoring.set_per_second(2);
  scoring.mutable_movement()->set_max_score(50);
  scoring.set_per_distance(0.5f);
  scoring.set_max_distance_score(20);
  scoring.set_loss_per_damage_taken(1);
  KovaaksRunStats stats;
  stats.kills = 3;
  stats.seconds_left = 4.5;
  stats.movement_points = 80;
  stats.distance = 100;
  stats.damage_taken = 7;
  // 30 for kills + 9 for time + 50 (capped) movement + 20 (capped) distance - 7.
  EXPECT_DOUBLE_EQ(ComputeKovaaksScore(scoring, stats), 30 + 9 + 50 + 20 - 7);
}

TEST(KovaaksScoreTest, DamageEfficiency) {
  KovaaksScoring scoring;
  scoring.set_per_damage(1);
  scoring.set_multiply_by_damage_efficiency(true);
  KovaaksRunStats stats;
  stats.damage = 300;
  stats.damage_fired = 400;
  EXPECT_DOUBLE_EQ(ComputeKovaaksScore(scoring, stats), 300 * 0.75);
  stats.damage_fired = 0;
  EXPECT_DOUBLE_EQ(ComputeKovaaksScore(scoring, stats), 0);
}

TEST(KovaaksWeaponTest, DamageFallsOffBetweenStartAndEnd) {
  KovaaksWeapon w;
  w.set_damage_per_shot(100);
  EXPECT_FLOAT_EQ(DamageAtDistance(w, 1e6f), 100);
  w.set_falloff_start(100);
  w.set_falloff_end(300);
  w.set_damage_at_max_range(20);
  EXPECT_FLOAT_EQ(DamageAtDistance(w, 50), 100);
  EXPECT_FLOAT_EQ(DamageAtDistance(w, 200), 60);
  EXPECT_FLOAT_EQ(DamageAtDistance(w, 1000), 20);
}

TEST(KovaaksWeaponTest, SpreadStaysInsideItsCone) {
  std::mt19937 gen(7);
  auto random = [&](float min, float max) {
    return std::uniform_real_distribution<float>(min, max)(gen);
  };
  glm::vec3 front = glm::normalize(glm::vec3(1, 2, 0.5f));
  float max_angle = 0;
  for (int i = 0; i < 2000; ++i) {
    glm::vec3 d = SpreadDirection(front, 10, false, random);
    EXPECT_NEAR(glm::length(d), 1, 1e-4);
    max_angle = std::max(max_angle, glm::degrees(std::acos(std::min(1.0f, glm::dot(d, front)))));
  }
  // Full cone angle 10: up to 5 off center, and the draws reach near the edge.
  EXPECT_LE(max_angle, 5.01f);
  EXPECT_GT(max_angle, 4.5f);
  EXPECT_EQ(SpreadDirection(front, 0, false, random), front);
}

TEST(KovaaksWeaponTest, SpreadGrowsWithShotsAndRecovers) {
  KovaaksWeapon w;
  KovaaksSpread* s = w.mutable_spread_still();
  s->set_min_degrees(1);
  s->set_max_degrees(5);
  s->set_increase_per_shot(1.5f);
  s->set_recovery_per_second(2);
  KovaaksSpreadState spread(w);
  EXPECT_FLOAT_EQ(spread.Degrees(0, false), 1);
  spread.OnShot(0, false);
  spread.OnShot(0, false);
  EXPECT_FLOAT_EQ(spread.Degrees(0, false), 4);
  spread.OnShot(0, false);
  EXPECT_FLOAT_EQ(spread.Degrees(0, false), 5);
  EXPECT_FLOAT_EQ(spread.Degrees(1, false), 3);
  EXPECT_FLOAT_EQ(spread.Degrees(10, false), 1);
}

TEST(KovaaksWeaponTest, RayBox) {
  glm::vec3 center(0, 10, 0);
  glm::vec3 half(1, 2, 3);
  auto hit = IntersectRayBox(center, half, glm::vec3(0), glm::vec3(0, 1, 0));
  ASSERT_TRUE(hit.has_value());
  EXPECT_NEAR(*hit, 8, 1e-4);
  EXPECT_FALSE(IntersectRayBox(center, half, glm::vec3(1.5f, 0, 0), glm::vec3(0, 1, 0)));
  EXPECT_FALSE(IntersectRayBox(center, half, glm::vec3(0), glm::vec3(0, -1, 0)));
}

TEST(KovaaksScoreTest, MovementScoresTheLongestThresholdOnEachSwitch) {
  KovaaksMovementScoring scoring;
  scoring.add_hold_seconds(0.2f);
  scoring.add_points(1);
  scoring.add_hold_seconds(0.5f);
  scoring.add_points(3);
  MovementScorer scorer(scoring);
  EXPECT_EQ(scorer.Update(0, 1), 0);
  // Held right 0.3 s, then left: the 0.2 s threshold.
  EXPECT_EQ(scorer.Update(0.3, -1), 1);
  // Held left 0.6 s, a pause, then right: the 0.5 s threshold.
  EXPECT_EQ(scorer.Update(0.9, 0), 0);
  EXPECT_EQ(scorer.Update(1.0, 1), 3);
  // Too short a hold scores nothing.
  EXPECT_EQ(scorer.Update(1.1, -1), 0);
  // Stopping and going the same way again isn't a switch.
  EXPECT_EQ(scorer.Update(1.5, 0), 0);
  EXPECT_EQ(scorer.Update(1.6, -1), 0);
}

TEST(KovaaksScoreTest, DistanceConditions) {
  EXPECT_TRUE(DistanceCounts(0, 0, 0));
  EXPECT_TRUE(DistanceCounts(1, 1, 1));
  EXPECT_FALSE(DistanceCounts(1, 1, -1));
  EXPECT_FALSE(DistanceCounts(1, 0, 0));
  EXPECT_TRUE(DistanceCounts(2, 1, -1));
  EXPECT_FALSE(DistanceCounts(2, 1, 0));
  EXPECT_TRUE(DistanceCounts(3, -1, 0));
  EXPECT_TRUE(DistanceCounts(3, -1, 1));
  EXPECT_FALSE(DistanceCounts(3, -1, -1));
}


TEST(KovaaksMoveTest, DashesMoveBotsThatCantWalk) {
  // Pressure Aiming's balloons: no walking speed and no gravity, braking only. Their dash at the
  // player carries them until braking stops them.
  KovaaksScenarioDef def;
  CollisionWorld world(def.solids());
  KovaaksMovement m;
  m.set_braking_deceleration(204.8f);
  m.set_ability_check_seconds(1);
  m.set_ability_use_chance(1);
  KovaaksMovementAbility* a = m.add_abilities();
  a->set_max_charges(1);
  a->set_charges_on_spawn(1);
  a->set_use_on_ground(true);
  a->set_use_in_air(true);
  a->set_min_target_distance(200);
  a->set_max_target_distance(1e5f);
  a->set_max_target_angle_degrees(180);
  a->set_max_health_fraction(1);
  a->set_recharge_seconds(100);
  a->set_speed(500);
  a->set_can_go_vertical(true);
  a->set_negate_gravity(true);
  a->set_end_velocity_factor(1);
  BotMover bot(m, 10, 20, &world, Midpoint);
  bot.Spawn(glm::vec3(0, 0, 0), 0);
  RunFrames(&bot, 0, 1.5, glm::vec3(0, 2000, 0));
  EXPECT_GT(bot.position().y, 100);
  // 500 at 204.8 braking lasts about 2.4 s, covering about 610.
  RunFrames(&bot, 1.5, 4, glm::vec3(0, 2000, 0));
  EXPECT_NEAR(bot.position().y, 610, 30);
  EXPECT_NEAR(bot.velocity().y, 0, 1e-3);
}

TEST(KovaaksMoveTest, WeaponAbilitiesHurtTheBotAndThePlayerInRange) {
  KovaaksScenarioDef def;
  CollisionWorld world(def.solids());
  KovaaksMovement m;
  m.set_ability_check_seconds(1);
  KovaaksMovementAbility* a = m.add_abilities();
  a->set_is_weapon(true);
  a->set_max_charges(1);
  a->set_charges_on_spawn(1);
  a->set_ai_reuse_seconds(1);
  a->set_recharge_seconds(100);
  a->set_use_on_ground(true);
  a->set_use_in_air(true);
  a->set_max_target_distance(1000);
  a->set_max_target_angle_degrees(180);
  a->set_max_health_fraction(0.51f);
  a->set_health_change(-2);
  a->set_player_damage_center(4);
  a->set_player_damage_edge(2);
  a->set_player_damage_radius(1000);
  BotMover bot(m, 10, 20, &world, Midpoint);
  bot.Spawn(glm::vec3(0, 0, 0), 0);
  glm::vec3 player(0, 500, 0);
  // Not used at full health, whatever the bot's ability chance (0 here).
  RunFrames(&bot, 0, 0.5, player);
  EXPECT_EQ(bot.TakeHealthChange(), 0);
  bot.set_health_fraction(0.5f);
  RunFrames(&bot, 0.5, 0.6, player);
  EXPECT_EQ(bot.TakeHealthChange(), -2);
  // Halfway to the edge: halfway between center and edge damage.
  EXPECT_FLOAT_EQ(bot.TakeTargetDamage(), 3);
  // One use per charge.
  RunFrames(&bot, 0.6, 3, player);
  EXPECT_EQ(bot.TakeHealthChange(), 0);
}


TEST(KovaaksHelperTest, KnocksReachTheirTargetInRange) {
  KovaaksScenarioDef def;
  CollisionWorld world(def.solids());
  KovaaksMovement m = Knocker(50, 20, /*see_through_walls=*/true);
  BotMover bot(m, 5, 20, &world, Midpoint);
  bot.Spawn(glm::vec3(0, 0, 10), 0);
  // Radius 100 plus the target's 10: pushed away along +y every 0.05 s.
  glm::vec3 push = bot.KnockTarget(0.12, glm::vec3(0, 105, 10), 10);
  EXPECT_NEAR(push.y, 2 * 50, 1e-3);
  EXPECT_NEAR(push.z, 2 * 20, 1e-3);
  EXPECT_EQ(bot.KnockTarget(0.22, glm::vec3(0, 200, 10), 10), glm::vec3(0));
}

TEST(KovaaksWeaponTest, ExplosionDamageFallsToTheEdge) {
  KovaaksProjectile p;
  EXPECT_FALSE(ExplosionDamage(p, 0));
  p.set_explosion_radius(50);
  p.set_explosion_damage_center(120);
  p.set_explosion_damage_edge(20);
  EXPECT_FLOAT_EQ(*ExplosionDamage(p, 0), 120);
  EXPECT_FLOAT_EQ(*ExplosionDamage(p, 25), 70);
  EXPECT_FLOAT_EQ(*ExplosionDamage(p, 50), 20);
  EXPECT_FALSE(ExplosionDamage(p, 51));
}

TEST(KovaaksScoreTest, MidairDirectHits) {
  KovaaksScoring scoring;
  scoring.set_per_damage(1);
  scoring.set_per_midair_direct(50);
  KovaaksRunStats stats;
  stats.damage = 240;
  stats.midair_direct_hits = 2;
  EXPECT_DOUBLE_EQ(ComputeKovaaksScore(scoring, stats), 340);
}

}  // namespace
}  // namespace aim::kovaaks
