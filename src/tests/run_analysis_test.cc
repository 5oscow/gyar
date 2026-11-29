#include "aim/scenario/run_analysis.h"

#include <gtest/gtest.h>

#include <cmath>

#include <glm/trigonometric.hpp>

#include "aim/core/target.h"
#include "aim/scenario/replay.h"

namespace aim {
namespace {

// A camera at the origin looking down +y, with +x right and +z up.
const glm::vec3 kOrigin(0);
const glm::vec3 kRight(1, 0, 0);
const glm::vec3 kUp(0, 0, 1);

std::optional<glm::vec2> ShootAt(const glm::vec3& point, const AimShape& shape) {
  return GetShotOffset(kOrigin, point - kOrigin, kRight, kUp, shape);
}

AimShape Sphere(const glm::vec3& center, float radius) {
  AimShape shape;
  shape.center = center;
  shape.half_width = radius;
  shape.half_height = radius;
  return shape;
}

TEST(RunAnalysisTest, ShotOffsetIsInTargetSizes) {
  AimShape sphere = Sphere({0, 100, 0}, 2);
  auto centre = ShootAt({0, 100, 0}, sphere);
  ASSERT_TRUE(centre);
  EXPECT_NEAR(centre->x, 0, 1e-4);
  EXPECT_NEAR(centre->y, 0, 1e-4);

  auto right_edge = ShootAt({2, 100, 0}, sphere);
  ASSERT_TRUE(right_edge);
  EXPECT_NEAR(right_edge->x, 1, 0.01);
  EXPECT_NEAR(right_edge->y, 0, 1e-4);

  auto low = ShootAt({0, 100, -1}, sphere);
  ASSERT_TRUE(low);
  EXPECT_NEAR(low->x, 0, 1e-4);
  EXPECT_NEAR(low->y, -0.5, 0.01);

  auto left_high = ShootAt({-4, 100, 3}, sphere);
  ASSERT_TRUE(left_high);
  EXPECT_NEAR(left_high->x, -2, 0.02);
  EXPECT_NEAR(left_high->y, 1.5, 0.02);
}

TEST(RunAnalysisTest, NoOffsetForTargetsBehind) {
  EXPECT_FALSE(GetShotOffset(kOrigin, {0, 1, 0}, kRight, kUp, Sphere({0, -100, 0}, 2)));
}

TEST(RunAnalysisTest, PillOffsetIsFromItsCore) {
  Target pill;
  pill.position = {0, 100, 0};
  pill.is_pill = true;
  pill.radius = 1;
  pill.height = 10;
  AimShape shape = GetAimShape(pill);
  EXPECT_FLOAT_EQ(shape.segment_half_length, 4);

  // Anywhere along the core is dead centre.
  auto on_core = ShootAt({0, 100, 3}, shape);
  ASSERT_TRUE(on_core);
  EXPECT_NEAR(on_core->x, 0, 1e-3);
  EXPECT_NEAR(on_core->y, 0, 1e-3);

  // The top of the cap is the edge.
  auto top = ShootAt({0, 100, 5}, shape);
  ASSERT_TRUE(top);
  EXPECT_NEAR(top->y, 1, 0.01);

  auto side = ShootAt({1, 100, -2}, shape);
  ASSERT_TRUE(side);
  EXPECT_NEAR(side->x, 1, 0.01);
  EXPECT_NEAR(side->y, 0, 0.01);
}

TEST(RunAnalysisTest, TallTargetsUseTheirHeight) {
  Target target;
  target.position = {0, 100, 0};
  target.radius = 1;
  target.vertical_scale = 2;
  auto top = ShootAt({0, 100, 2}, GetAimShape(target));
  ASSERT_TRUE(top);
  EXPECT_NEAR(top->y, 1, 0.01);
}

// A 10 second run recorded at 100 fps, turning right at turn_degrees_per_second.
Replay MakeReplay(float turn_degrees_per_second, float run_seconds = 10) {
  Replay replay;
  replay.replay_fps = 100;
  int frames = 1000;
  for (int i = 0; i < frames; ++i) {
    float yaw = glm::radians(turn_degrees_per_second * i / 100.0f);
    // Keep it wrapped to (-pi, pi] like the camera does.
    yaw = std::remainder(yaw, 2 * static_cast<float>(M_PI));
    replay.pitch_yaws.push_back({0, yaw});
  }
  replay.scores.resize(static_cast<size_t>(run_seconds * kRecordScoresPerSecond), 1.0f);
  return replay;
}

void AddKill(Replay* replay, u16 id, float spawn_seconds, float kill_seconds) {
  ReplayTargetMetadata metadata{};
  metadata.target_id = id;
  metadata.add_time_micros = static_cast<u32>(spawn_seconds * 1e6);
  replay->target_metadata.push_back(metadata);
  replay->kills.push_back({static_cast<u32>(kill_seconds * 1e6), id});
}

TEST(RunAnalysisTest, TimeToKillFromSpawnToKill) {
  Replay replay = MakeReplay(0);
  for (int i = 0; i < 12; ++i) {
    // Target ids get reused: the latest spawn before the kill counts.
    AddKill(&replay, i % 3, i * 0.8f, i * 0.8f + 0.5f);
  }
  RunAnalysis analysis = AnalyzeRun(replay);
  ASSERT_EQ(analysis.kills.size(), 12u);
  ASSERT_TRUE(analysis.mean_time_to_kill);
  EXPECT_NEAR(*analysis.mean_time_to_kill, 0.5, 1e-3);
  EXPECT_NEAR(analysis.kills[5].time, 4.5, 1e-3);
  ASSERT_EQ(analysis.time_to_kill_trend.size(), 12u);
  EXPECT_NEAR(analysis.time_to_kill_trend[6], 0.5, 1e-3);
  EXPECT_EQ(analysis.time_to_kill_summary, "Steady pace from start to finish.");
}

TEST(RunAnalysisTest, TimeToKillSummaryNoticesSlowingDown) {
  Replay replay = MakeReplay(0);
  for (int i = 0; i < 12; ++i) {
    float ttk = i < 6 ? 0.5f : 0.75f;
    AddKill(&replay, i, i * 0.8f, i * 0.8f + ttk);
  }
  EXPECT_EQ(AnalyzeRun(replay).time_to_kill_summary, "Kills took 50% longer by the end of the run.");
}

TEST(RunAnalysisTest, NoSummaryFromAFewKills) {
  Replay replay = MakeReplay(0);
  AddKill(&replay, 1, 0, 0.5f);
  RunAnalysis analysis = AnalyzeRun(replay);
  EXPECT_EQ(analysis.kills.size(), 1u);
  EXPECT_EQ(analysis.time_to_kill_summary, "");
}

void AddShots(Replay* replay, glm::vec2 offset, int count, bool is_hit = true) {
  for (int i = 0; i < count; ++i) {
    ReplayShot shot;
    shot.time_micros = 100000 * i;
    shot.is_hit = is_hit;
    shot.has_offset = true;
    shot.offset = offset;
    replay->shots.push_back(shot);
  }
}

TEST(RunAnalysisTest, DispersionCentred) {
  Replay replay = MakeReplay(0);
  AddShots(&replay, {0.05f, -0.05f}, 10);
  RunAnalysis analysis = AnalyzeRun(replay);
  EXPECT_EQ(analysis.dispersion_summary, "Shots centre on the target.");
  EXPECT_FLOAT_EQ(analysis.inside_fraction, 1);
}

TEST(RunAnalysisTest, DispersionBias) {
  Replay replay = MakeReplay(0);
  AddShots(&replay, {-0.25f, 0}, 10);
  EXPECT_EQ(AnalyzeRun(replay).dispersion_summary, "Shots land slightly left of centre.");

  replay.shots.clear();
  AddShots(&replay, {0.6f, -0.6f}, 10);
  EXPECT_EQ(AnalyzeRun(replay).dispersion_summary, "Shots land low and right of centre.");

  replay.shots.clear();
  AddShots(&replay, {0, 0.5f}, 10);
  EXPECT_EQ(AnalyzeRun(replay).dispersion_summary, "Shots land high.");
}

TEST(RunAnalysisTest, WildShotsAreClampedAndLeftOutOfTheAverage) {
  Replay replay = MakeReplay(0);
  AddShots(&replay, {0, 0}, 9);
  AddShots(&replay, {30, 0}, 1, /*is_hit=*/false);
  ReplayShot no_target;
  replay.shots.push_back(no_target);
  RunAnalysis analysis = AnalyzeRun(replay);
  ASSERT_EQ(analysis.shots.size(), 10u);
  EXPECT_NEAR(analysis.shots.back().offset.x, kMaxShotOffset, 1e-4);
  EXPECT_NEAR(analysis.mean_offset.x, 0, 1e-4);
  EXPECT_NEAR(analysis.inside_fraction, 0.9, 1e-4);
  // Both misses mark the aim path, even the one with no target near.
  EXPECT_EQ(analysis.miss_points.size(), 2u);
}

TEST(RunAnalysisTest, AimPathUnwrapsAndMeasuresSpeed) {
  // 72 deg/s for 10s turns two full circles, crossing the +-180 wrap.
  Replay replay = MakeReplay(72);
  RunAnalysis analysis = AnalyzeRun(replay);
  ASSERT_GT(analysis.path_yaw.size(), 100u);
  for (size_t i = 1; i < analysis.path_yaw.size(); ++i) {
    EXPECT_GT(analysis.path_yaw[i], analysis.path_yaw[i - 1]) << i;
  }
  EXPECT_NEAR(analysis.path_yaw.back(), 72 * 9.99, 0.5);
  EXPECT_NEAR(analysis.mean_speed, 72, 0.5);
  EXPECT_NEAR(analysis.peak_speed, 72, 0.5);
  EXPECT_NEAR(analysis.speed_times.size(), 10 / kSpeedBucketSeconds, 1);
}

TEST(RunAnalysisTest, RunThatEndedEarly) {
  Replay replay = MakeReplay(10, /*run_seconds=*/4);
  RunAnalysis analysis = AnalyzeRun(replay);
  EXPECT_NEAR(analysis.duration_seconds, 4, 1e-4);
  EXPECT_EQ(analysis.path_yaw.size(), 400u);
  EXPECT_NEAR(analysis.path_yaw.back(), 39.9, 0.01);
}

// A tracking run at 100 fps: the target swings left and right (yaw = 20 sin(pi t) degrees) and the
// view follows it lag_seconds late. The target is 2 degrees wide either side.
Replay MakeTrackingReplay(float lag_seconds) {
  Replay replay;
  replay.replay_fps = 100;
  replay.shot_type = ShotType::kTrackingInvincible;
  auto target_degrees = [](float t) { return 20 * std::sin(static_cast<float>(M_PI) * t); };
  for (int i = 0; i < 1000; ++i) {
    float t = i / 100.0f;
    float target = target_degrees(t);
    float view = target_degrees(t - lag_seconds);
    replay.pitch_yaws.push_back({0, glm::radians(view)});
    ReplayTrackingFrame frame;
    frame.valid = true;
    frame.target_id = 1;
    frame.offset = {(view - target) / 2, 0};
    frame.target_angles = {0, glm::radians(target)};
    replay.tracking.push_back(frame);
  }
  replay.scores.resize(100, 1.0f);
  return replay;
}

TEST(RunAnalysisTest, TrackingReactionLagAndTrailing) {
  RunAnalysis analysis = AnalyzeRun(MakeTrackingReplay(0.15f));
  ASSERT_TRUE(analysis.tracking);
  const TrackingAnalysis& tracking = *analysis.tracking;
  ASSERT_TRUE(tracking.reaction_lag_seconds);
  EXPECT_NEAR(*tracking.reaction_lag_seconds, 0.15, 0.015);
  EXPECT_EQ(tracking.reaction_summary, "Your view follows the target's moves about 150 ms behind.");
  // Following late means sitting behind the target as it moves.
  EXPECT_LT(tracking.mean_motion_offset.x, -0.35f);
  EXPECT_NEAR(tracking.mean_motion_offset.y, 0, 0.01);
  EXPECT_EQ(tracking.motion_summary.rfind("You trail behind the target, about", 0), 0u)
      << tracking.motion_summary;
  EXPECT_GT(tracking.on_target_fraction, 0.1f);
  EXPECT_LT(tracking.on_target_fraction, 0.9f);
  EXPECT_EQ(tracking.on_target_fractions.size(), 10u);
}

TEST(RunAnalysisTest, TrackingRightOnTheTarget) {
  RunAnalysis analysis = AnalyzeRun(MakeTrackingReplay(0));
  ASSERT_TRUE(analysis.tracking);
  const TrackingAnalysis& tracking = *analysis.tracking;
  EXPECT_FLOAT_EQ(tracking.on_target_fraction, 1);
  EXPECT_EQ(tracking.on_target_summary, "On target 100% of the time, steady throughout.");
  EXPECT_EQ(tracking.motion_summary, "You keep pace with the target as it moves.");
  ASSERT_TRUE(tracking.reaction_lag_seconds);
  EXPECT_NEAR(*tracking.reaction_lag_seconds, 0, 0.011);
  EXPECT_EQ(tracking.reaction_summary, "Your view moves with the target, with almost no delay.");
}

TEST(RunAnalysisTest, TrackingTimeOnTargetDropping) {
  Replay replay = MakeTrackingReplay(0);
  for (size_t i = 500; i < replay.tracking.size(); ++i) {
    replay.tracking[i].offset = {2, 0};
  }
  RunAnalysis analysis = AnalyzeRun(replay);
  ASSERT_TRUE(analysis.tracking);
  EXPECT_EQ(analysis.tracking->on_target_summary,
            "On target 50% of the time, dropping from 100% early on to 0% by the end.");
}

TEST(RunAnalysisTest, NoTrackingAnalysisForClicking) {
  Replay replay = MakeTrackingReplay(0);
  replay.shot_type = ShotType::kClickSingle;
  EXPECT_FALSE(AnalyzeRun(replay).tracking);
}

}  // namespace
}  // namespace aim
