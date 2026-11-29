#pragma once

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Voltaic benchmark tiers (the thresholds saved in voltaic_benchmarks.json) and the ranks a set of
// best scores earns in them.
//
// The rules follow Voltaic's published Season 5 method:
//  - Each scenario score becomes "energy": ranks are 100 energy apart, scores between two rank
//    thresholds are interpolated linearly, scores under the first threshold scale from 0, and
//    energy stops at the tier's top rank.
//  - A subcategory's energy is its best scenario's energy.
//  - The overall energy is the harmonic mean of every subcategory's energy, once each one has a
//    score. The overall rank is the highest rank whose energy it reaches.
// Older seasons are graded with the same rules.
namespace aim::kovaaks {

struct BenchmarkScenario {
  std::string name;
  // The score needed for each rank, lowest rank first.
  std::vector<double> thresholds;
};

struct BenchmarkSubcategory {
  // e.g. "Clicking".
  std::string category;
  // e.g. "Dynamic".
  std::string name;
  std::vector<BenchmarkScenario> scenarios;
};

struct BenchmarkTier {
  std::string season;
  std::string tier;
  std::vector<std::string> rank_names;
  // Energy needed for the first rank, e.g. 100 for Iron and 500 for Platinum.
  double first_rank_energy = 100;
  std::vector<BenchmarkSubcategory> subcategories;

  std::string label() const {
    return season + " " + tier;
  }
  double RankEnergy(int rank) const {
    return first_rank_energy + 100.0 * rank;
  }
  double MaxEnergy() const {
    return RankEnergy((int)rank_names.size() - 1);
  }
};

// Parses voltaic_benchmarks.json. Returns an empty list and sets error when it can't be read.
std::vector<BenchmarkTier> ParseVoltaicBenchmarks(const std::string& json, std::string* error);

// Energy for a rank name on Voltaic's ladder (Iron 100, Bronze 200 ... Celestial 1200 ...), or 0
// when the name is unknown.
double RankLadderEnergy(const std::string& rank_name);

double ScenarioEnergy(double score,
                      const std::vector<double>& thresholds,
                      double first_rank_energy);

// The highest rank the score reaches, or -1 for none.
int ReachedRank(double score, const std::vector<double>& thresholds);

struct ScenarioProgress {
  std::optional<double> best_score;
  double energy = 0;
  int rank = -1;
};

struct SubcategoryProgress {
  // Parallel to the subcategory's scenarios.
  std::vector<ScenarioProgress> scenarios;
  double energy = 0;
  bool has_score = false;
};

struct TierProgress {
  // Parallel to the tier's subcategories.
  std::vector<SubcategoryProgress> subcategories;
  int scored_subcategories = 0;
  int played_scenarios = 0;
  // Set once every subcategory has a score.
  std::optional<double> overall_energy;
  // Voltaic's rank from the overall energy, or -1.
  int overall_rank = -1;
  // The rank every scenario has reached (how KovaaK's in-game benchmark ranks), or -1.
  int complete_rank = -1;
};

// The benchmark scenario name a run in FpsAimForge counts for: "KovaaKs VT Pasu Novice S5" and
// "KovaaKs VT Pasu Novice S5 45cm" both count for "VT Pasu Novice S5". Empty for other runs.
std::string BenchmarkScenarioName(const std::string& run_scenario_name);

// best_scores maps a scenario name as listed in the tier to its best score.
TierProgress ComputeTierProgress(const BenchmarkTier& tier,
                                 const std::unordered_map<std::string, double>& best_scores);

}  // namespace aim::kovaaks
