#include "aim/kovaaks/voltaic_benchmarks.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>

#include "aim/common/files.h"

namespace aim::kovaaks {
namespace {

using ::testing::ElementsAre;

constexpr const char* kTiers = R"json([
  {"season": "S5", "tier": "Novice", "benchmark_id": 459,
   "rank_names": ["Iron", "Bronze", "Silver", "Gold"],
   "categories": [
     {"name": "Clicking", "scenarios": [
       {"name": "A1", "rank_maxes": [100, 200, 300, 400]},
       {"name": "A2", "rank_maxes": [10, 20, 30, 40]},
       {"name": "B1", "rank_maxes": [100, 200, 300, 400]},
       {"name": "B2", "rank_maxes": [100, 200, 300, 400]},
       {"name": "C1", "rank_maxes": [100, 200, 300, 400]},
       {"name": "C2", "rank_maxes": [100, 200, 300, 400]}]}]},
  {"season": "S5", "tier": "Elite",
   "rank_names": ["Nova", "Astra", "Celestial", "Stellaris", "Lunara", "Solara"],
   "categories": [
     {"name": "Reactive", "scenarios": [
       {"name": "R1", "rank_maxes": [1, 2, 3, 4, 5, 6]},
       {"name": "R2", "rank_maxes": [1, 2, 3, 4, 5, 6]}]}]},
  {"season": "S4", "tier": "Novice",
   "rank_names": ["Iron", "Bronze", "Silver", "Gold"],
   "categories": [
     {"name": "TrackingReactive", "scenarios": [
       {"name": "T1", "rank_maxes": [1, 2, 3, 4]},
       {"name": "Bad", "rank_maxes": [1, 2]}]}]}
])json";

std::vector<BenchmarkTier> ParseTiers() {
  std::string error;
  std::vector<BenchmarkTier> tiers = ParseVoltaicBenchmarks(kTiers, &error);
  EXPECT_EQ(error, "");
  return tiers;
}

TEST(VoltaicBenchmarksTest, SplitsCategoriesIntoSubcategories) {
  std::vector<BenchmarkTier> tiers = ParseTiers();
  ASSERT_EQ(tiers.size(), 3);

  const BenchmarkTier& novice = tiers[0];
  EXPECT_EQ(novice.label(), "S5 Novice");
  EXPECT_EQ(novice.first_rank_energy, 100);
  EXPECT_EQ(novice.MaxEnergy(), 400);
  ASSERT_EQ(novice.subcategories.size(), 3);
  EXPECT_EQ(novice.subcategories[0].category, "Clicking");
  EXPECT_EQ(novice.subcategories[0].name, "Dynamic");
  EXPECT_EQ(novice.subcategories[1].name, "Static");
  EXPECT_EQ(novice.subcategories[2].name, "Linear");
  EXPECT_EQ(novice.subcategories[2].scenarios[1].name, "C2");

  const BenchmarkTier& elite = tiers[1];
  EXPECT_EQ(elite.first_rank_energy, 1000);
  ASSERT_EQ(elite.subcategories.size(), 1);
  EXPECT_EQ(elite.subcategories[0].category, "Tracking");
  EXPECT_EQ(elite.subcategories[0].name, "Reactive");

  // A scenario without a threshold per rank is dropped.
  const BenchmarkTier& s4 = tiers[2];
  ASSERT_EQ(s4.subcategories.size(), 1);
  EXPECT_EQ(s4.subcategories[0].category, "Tracking");
  EXPECT_EQ(s4.subcategories[0].name, "Reactive");
  EXPECT_EQ(s4.subcategories[0].scenarios.size(), 1);
}

TEST(VoltaicBenchmarksTest, RankLadder) {
  EXPECT_EQ(RankLadderEnergy("Iron"), 100);
  EXPECT_EQ(RankLadderEnergy("Platinum"), 500);
  EXPECT_EQ(RankLadderEnergy("Grandmaster"), 900);
  EXPECT_EQ(RankLadderEnergy("Celestial"), 1200);
  EXPECT_EQ(RankLadderEnergy("Nope"), 0);
}

TEST(VoltaicBenchmarksTest, ScenarioEnergyInterpolatesAndCaps) {
  std::vector<double> t = {555, 660, 745, 800};
  EXPECT_EQ(ScenarioEnergy(0, t, 100), 0);
  EXPECT_NEAR(ScenarioEnergy(277.5, t, 100), 50, 1e-9);
  EXPECT_NEAR(ScenarioEnergy(555, t, 100), 100, 1e-9);
  EXPECT_NEAR(ScenarioEnergy(607.5, t, 100), 150, 1e-9);
  EXPECT_NEAR(ScenarioEnergy(745, t, 100), 300, 1e-9);
  EXPECT_NEAR(ScenarioEnergy(800, t, 100), 400, 1e-9);
  EXPECT_NEAR(ScenarioEnergy(5000, t, 100), 400, 1e-9);
  // Intermediate starts at Platinum.
  EXPECT_NEAR(ScenarioEnergy(660, t, 500), 600, 1e-9);

  EXPECT_EQ(ReachedRank(554, t), -1);
  EXPECT_EQ(ReachedRank(555, t), 0);
  EXPECT_EQ(ReachedRank(799, t), 2);
  EXPECT_EQ(ReachedRank(900, t), 3);
}

TEST(VoltaicBenchmarksTest, OverallNeedsEverySubcategory) {
  BenchmarkTier tier = ParseTiers()[0];
  TierProgress progress = ComputeTierProgress(tier, {{"A1", 250}, {"B1", 300}});
  EXPECT_EQ(progress.played_scenarios, 2);
  EXPECT_EQ(progress.scored_subcategories, 2);
  EXPECT_FALSE(progress.overall_energy.has_value());
  EXPECT_EQ(progress.overall_rank, -1);
  EXPECT_EQ(progress.complete_rank, -1);
  EXPECT_NEAR(progress.subcategories[0].energy, 250, 1e-9);
  EXPECT_FALSE(progress.subcategories[2].has_score);
}

TEST(VoltaicBenchmarksTest, OverallIsTheHarmonicMeanOfTheBestPerSubcategory) {
  BenchmarkTier tier = ParseTiers()[0];
  // Dynamic: the better of A1 (200 energy) and A2 (400).
  TierProgress progress = ComputeTierProgress(
      tier, {{"A1", 150}, {"A2", 40}, {"B1", 200}, {"B2", 100}, {"C1", 400}, {"C2", 100}});
  EXPECT_NEAR(progress.subcategories[0].energy, 400, 1e-9);
  EXPECT_NEAR(progress.subcategories[1].energy, 200, 1e-9);
  EXPECT_NEAR(progress.subcategories[2].energy, 400, 1e-9);
  ASSERT_TRUE(progress.overall_energy.has_value());
  // 3 / (1/400 + 1/200 + 1/400) = 300.
  EXPECT_NEAR(*progress.overall_energy, 300, 1e-9);
  EXPECT_EQ(progress.overall_rank, 2);
  // Every scenario has at least Iron.
  EXPECT_EQ(progress.complete_rank, 0);
  EXPECT_THAT(progress.subcategories[0].scenarios[1].rank, 3);
}

TEST(VoltaicBenchmarksTest, RunNamesCountForTheirScenario) {
  EXPECT_EQ(BenchmarkScenarioName("KovaaKs VT Pasu Novice S5"), "VT Pasu Novice S5");
  EXPECT_EQ(BenchmarkScenarioName("KovaaKs VT Pasu Novice S5 45cm"), "VT Pasu Novice S5");
  EXPECT_EQ(BenchmarkScenarioName("AF StaticSwitch"), "");
}

TEST(VoltaicBenchmarksTest, BadJson) {
  std::string error;
  EXPECT_TRUE(ParseVoltaicBenchmarks("{", &error).empty());
  EXPECT_NE(error, "");
}

// Checks the saved benchmark list, when FPSAIMFORGE_KOVAAKS_CORPUS points at the import folder.
TEST(VoltaicBenchmarksTest, SavedBenchmarkList) {
  const char* corpus = std::getenv("FPSAIMFORGE_KOVAAKS_CORPUS");
  if (corpus == nullptr) {
    GTEST_SKIP() << "FPSAIMFORGE_KOVAAKS_CORPUS is not set";
  }
  auto json = ReadFileContentAsString(std::filesystem::path(corpus) / "voltaic_benchmarks.json");
  ASSERT_TRUE(json.has_value());
  std::string error;
  std::vector<BenchmarkTier> tiers = ParseVoltaicBenchmarks(*json, &error);
  EXPECT_EQ(error, "");
  for (const BenchmarkTier& tier : tiers) {
    int scenarios = 0;
    std::string subs;
    for (const BenchmarkSubcategory& sub : tier.subcategories) {
      scenarios += sub.scenarios.size();
      subs += std::format(" {}/{}({})", sub.category, sub.name, sub.scenarios.size());
    }
    std::cout << std::format("TIER {} first={} ranks={} scenarios={}:{}\n",
                             tier.label(),
                             tier.first_rank_energy,
                             tier.rank_names.size(),
                             scenarios,
                             subs);
    EXPECT_GT(RankLadderEnergy(tier.rank_names[0]), 0) << tier.label();
    for (const BenchmarkSubcategory& sub : tier.subcategories) {
      for (const BenchmarkScenario& scenario : sub.scenarios) {
        EXPECT_EQ(BenchmarkScenarioName("KovaaKs " + scenario.name), scenario.name);
        EXPECT_EQ(BenchmarkScenarioName("KovaaKs " + scenario.name + " 52.5cm"), scenario.name);
      }
    }
  }
}

}  // namespace
}  // namespace aim::kovaaks
