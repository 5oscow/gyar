#include "voltaic_benchmarks.h"

#include <algorithm>
#include <array>
#include <format>
#include <string_view>

#include "aim/common/name_util.h"
#include "aim/kovaaks/kovaaks_importer.h"
#include "nlohmann/json.h"

namespace aim::kovaaks {
namespace {

using Json = nlohmann::json;

constexpr std::array<std::string_view, 15> kRankLadder = {
    "Iron",
    "Bronze",
    "Silver",
    "Gold",
    "Platinum",
    "Diamond",
    "Jade",
    "Master",
    "Grandmaster",
    "Nova",
    "Astra",
    "Celestial",
    "Stellaris",
    "Lunara",
    "Solara",
};

struct CategoryLayout {
  std::string_view category;
  std::array<std::string_view, 3> subcategories;
};

constexpr std::array<CategoryLayout, 3> kCategoryLayouts = {{
    {"Clicking", {"Dynamic", "Static", "Linear"}},
    {"Tracking", {"Precise", "Reactive", "Control"}},
    {"Switching", {"Speed", "Evasive", "Stability"}},
}};

std::string Trim(std::string_view s) {
  while (!s.empty() && s.front() == ' ') {
    s.remove_prefix(1);
  }
  while (!s.empty() && s.back() == ' ') {
    s.remove_suffix(1);
  }
  return std::string(s);
}

// Splits a listed category into its subcategories. Voltaic lists either whole categories (six
// scenarios, two per subcategory in order), or the subcategories themselves ("Dynamic",
// "Clicking Dynamic").
void AddCategory(const std::string& listed_name,
                 std::vector<BenchmarkScenario> scenarios,
                 std::vector<BenchmarkSubcategory>* out) {
  for (const CategoryLayout& layout : kCategoryLayouts) {
    if (listed_name.starts_with(layout.category) && listed_name.size() > layout.category.size()) {
      out->push_back({std::string(layout.category),
                      Trim(std::string_view(listed_name).substr(layout.category.size())),
                      std::move(scenarios)});
      return;
    }
    for (std::string_view sub : layout.subcategories) {
      if (listed_name == sub) {
        out->push_back({std::string(layout.category), listed_name, std::move(scenarios)});
        return;
      }
    }
  }
  if (scenarios.size() <= 2) {
    out->push_back({listed_name, listed_name, std::move(scenarios)});
    return;
  }
  const CategoryLayout* layout = nullptr;
  for (const CategoryLayout& l : kCategoryLayouts) {
    if (listed_name == l.category) {
      layout = &l;
    }
  }
  for (size_t start = 0; start < scenarios.size(); start += 2) {
    size_t index = start / 2;
    std::string name = layout != nullptr && index < layout->subcategories.size()
                           ? std::string(layout->subcategories[index])
                           : std::format("{} {}", listed_name, index + 1);
    BenchmarkSubcategory sub{listed_name, name, {}};
    for (size_t i = start; i < std::min(start + 2, scenarios.size()); ++i) {
      sub.scenarios.push_back(std::move(scenarios[i]));
    }
    out->push_back(std::move(sub));
  }
}

}  // namespace

double RankLadderEnergy(const std::string& rank_name) {
  for (size_t i = 0; i < kRankLadder.size(); ++i) {
    if (kRankLadder[i] == rank_name) {
      return 100.0 * (i + 1);
    }
  }
  return 0;
}

std::vector<BenchmarkTier> ParseVoltaicBenchmarks(const std::string& json_text,
                                                  std::string* error) {
  std::vector<BenchmarkTier> tiers;
  Json json = Json::parse(json_text, nullptr, false);
  if (json.is_discarded() || !json.is_array()) {
    *error = "The benchmark list isn't valid JSON";
    return {};
  }
  for (const Json& entry : json) {
    if (!entry.is_object()) {
      continue;
    }
    BenchmarkTier tier;
    tier.season = entry.value("season", "");
    tier.tier = entry.value("tier", "");
    for (const Json& rank : entry.value("rank_names", Json::array())) {
      if (rank.is_string()) {
        tier.rank_names.push_back(rank.get<std::string>());
      }
    }
    if (tier.rank_names.empty()) {
      continue;
    }
    double first_energy = RankLadderEnergy(tier.rank_names[0]);
    tier.first_rank_energy = first_energy > 0 ? first_energy : 100;
    for (const Json& category : entry.value("categories", Json::array())) {
      if (!category.is_object()) {
        continue;
      }
      std::vector<BenchmarkScenario> scenarios;
      for (const Json& s : category.value("scenarios", Json::array())) {
        if (!s.is_object()) {
          continue;
        }
        BenchmarkScenario scenario;
        scenario.name = s.value("name", "");
        for (const Json& t : s.value("rank_maxes", Json::array())) {
          if (t.is_number()) {
            scenario.thresholds.push_back(t.get<double>());
          }
        }
        if (!scenario.name.empty() && scenario.thresholds.size() == tier.rank_names.size()) {
          scenarios.push_back(std::move(scenario));
        }
      }
      if (!scenarios.empty()) {
        AddCategory(category.value("name", ""), std::move(scenarios), &tier.subcategories);
      }
    }
    if (!tier.subcategories.empty()) {
      tiers.push_back(std::move(tier));
    }
  }
  if (tiers.empty()) {
    *error = "The benchmark list has no tiers";
  }
  return tiers;
}

double ScenarioEnergy(double score,
                      const std::vector<double>& thresholds,
                      double first_rank_energy) {
  if (score <= 0 || thresholds.empty() || thresholds[0] <= 0) {
    return 0;
  }
  if (score < thresholds[0]) {
    return first_rank_energy * score / thresholds[0];
  }
  for (size_t i = 0; i + 1 < thresholds.size(); ++i) {
    double low = thresholds[i];
    double high = thresholds[i + 1];
    if (score < high) {
      double fraction = high > low ? (score - low) / (high - low) : 1.0;
      return first_rank_energy + 100.0 * (i + fraction);
    }
  }
  return first_rank_energy + 100.0 * (thresholds.size() - 1);
}

int ReachedRank(double score, const std::vector<double>& thresholds) {
  int rank = -1;
  for (int i = 0; i < (int)thresholds.size(); ++i) {
    if (score >= thresholds[i]) {
      rank = i;
    }
  }
  return rank;
}

std::string BenchmarkScenarioName(const std::string& run_scenario_name) {
  NameInfo info = GetNameInfo(run_scenario_name);
  info.cm_per_360 = {};
  std::string name = info.GetFullName();
  std::string prefix = std::format("{} ", kKovaaksBundleName);
  if (!name.starts_with(prefix)) {
    return "";
  }
  return name.substr(prefix.size());
}

TierProgress ComputeTierProgress(const BenchmarkTier& tier,
                                 const std::unordered_map<std::string, double>& best_scores) {
  TierProgress progress;
  int complete_rank = (int)tier.rank_names.size() - 1;
  double reciprocal_sum = 0;
  for (const BenchmarkSubcategory& sub : tier.subcategories) {
    SubcategoryProgress& sub_progress = progress.subcategories.emplace_back();
    for (const BenchmarkScenario& scenario : sub.scenarios) {
      ScenarioProgress& s = sub_progress.scenarios.emplace_back();
      auto it = best_scores.find(scenario.name);
      if (it == best_scores.end()) {
        complete_rank = -1;
        continue;
      }
      progress.played_scenarios++;
      s.best_score = it->second;
      s.energy = ScenarioEnergy(it->second, scenario.thresholds, tier.first_rank_energy);
      s.rank = ReachedRank(it->second, scenario.thresholds);
      complete_rank = std::min(complete_rank, s.rank);
      if (s.energy > 0) {
        sub_progress.has_score = true;
        sub_progress.energy = std::max(sub_progress.energy, s.energy);
      }
    }
    if (sub_progress.has_score) {
      progress.scored_subcategories++;
      reciprocal_sum += 1.0 / sub_progress.energy;
    }
  }
  progress.complete_rank = complete_rank;
  int num_subcategories = (int)tier.subcategories.size();
  if (num_subcategories > 0 && progress.scored_subcategories == num_subcategories) {
    double energy = num_subcategories / reciprocal_sum;
    progress.overall_energy = energy;
    for (int rank = 0; rank < (int)tier.rank_names.size(); ++rank) {
      // A little slack so a mean of exact rank energies isn't lost to rounding.
      if (energy + 1e-6 >= tier.RankEnergy(rank)) {
        progress.overall_rank = rank;
      }
    }
  }
  return progress;
}

}  // namespace aim::kovaaks
