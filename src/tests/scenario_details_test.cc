#include "aim/scenario/scenario_details.h"

#include "aim/common/name_util.h"
#include "aim/scenario/scenario_overrides.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace aim {
namespace {

using ::testing::ElementsAre;

// A "30s" variation shortens an imported KovaaK's scenario too, which runs for its own length.
TEST(ScenarioOverridesTest, DurationVariationAppliesToKovaaksScenarios) {
  ScenarioDef def;
  def.set_duration_seconds(60);
  def.mutable_kovaaks_def()->set_duration_seconds(60);
  NameInfo name;
  name.duration = 30;
  ApplyDynamicSuffixOverrides(name, &def);
  EXPECT_FLOAT_EQ(def.duration_seconds(), 30);
  EXPECT_FLOAT_EQ(def.kovaaks_def().duration_seconds(), 30);

  ScenarioDef native;
  native.set_duration_seconds(60);
  native.mutable_static_def();
  ApplyDynamicSuffixOverrides(name, &native);
  EXPECT_FLOAT_EQ(native.duration_seconds(), 30);
  EXPECT_FALSE(native.has_kovaaks_def());
}

TEST(ScenarioDetailsTest, ClickingScenario) {
  ScenarioDef def;
  def.set_duration_seconds(60);
  def.mutable_target_def()->set_num_targets(3);
  def.mutable_shot_type()->set_click_single(true);
  def.mutable_room()->set_horizontal_fov(103);
  def.mutable_static_def();
  EXPECT_THAT(GetScenarioDetails(def), ElementsAre("60s", "3 targets", "103° FOV"));
}

TEST(ScenarioDetailsTest, TrackingKillTime) {
  ScenarioDef def;
  def.set_duration_seconds(30);
  def.mutable_target_def()->set_num_targets(1);
  def.mutable_shot_type()->set_tracking_kill(true);
  def.mutable_shot_type()->set_health_seconds(0.45f);
  def.mutable_linear_def();
  EXPECT_THAT(GetScenarioDetails(def), ElementsAre("30s", "1 target", "0.45s to kill"));
}

TEST(ScenarioDetailsTest, MultiClick) {
  ScenarioDef def;
  def.mutable_shot_type()->set_click_multi(true);
  def.mutable_shot_type()->set_health_clicks(4);
  def.mutable_static_def();
  EXPECT_THAT(GetScenarioDetails(def), ElementsAre("4 clicks to kill"));
}

TEST(ScenarioDetailsTest, Kovaaks) {
  ScenarioDef def;
  def.set_duration_seconds(60);
  KovaaksScenarioDef* k = def.mutable_kovaaks_def();
  k->set_duration_seconds(75);
  k->add_bots();
  k->add_bots();
  k->add_bots()->set_helper(true);
  k->set_end_after_kills(40);
  k->mutable_player_movement();
  k->set_timescale(0.8f);
  EXPECT_THAT(GetScenarioDetails(def),
              ElementsAre("75s", "2 targets", "Ends at 40 kills", "You move", "0.8x speed"));
}

TEST(ScenarioDetailsTest, LongDurationInMinutes) {
  ScenarioDef def;
  def.set_duration_seconds(180);
  def.mutable_static_def();
  EXPECT_THAT(GetScenarioDetails(def), ElementsAre("3m"));
}

TEST(ScenarioDetailsTest, TypeDefaultShotType) {
  ScenarioDef def;
  def.mutable_static_def();
  EXPECT_EQ(GetEffectiveShotType(def), ShotType::kClickSingle);
  def.mutable_strafe_def();
  EXPECT_EQ(GetEffectiveShotType(def), ShotType::kTrackingInvincible);
  def.mutable_kovaaks_def()->mutable_weapon()->set_full_auto(true);
  EXPECT_EQ(GetEffectiveShotType(def), ShotType::kTrackingKill);
  def.mutable_shot_type()->set_poke(true);
  EXPECT_EQ(GetEffectiveShotType(def), ShotType::kPoke);
}

TEST(ScenarioDetailsTest, NoKillTimeForKovaaks) {
  ScenarioDef def;
  def.mutable_kovaaks_def()->mutable_weapon()->set_full_auto(true);
  def.mutable_shot_type()->set_tracking_kill(true);
  def.mutable_shot_type()->set_health_seconds(0.8f);
  EXPECT_THAT(GetScenarioDetails(def), ::testing::IsEmpty());
}

}  // namespace
}  // namespace aim
