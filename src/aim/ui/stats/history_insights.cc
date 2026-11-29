#include "history_insights.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>

#include "aim/common/name_util.h"

namespace aim {
namespace {

constexpr i64 kSecondsPerDay = 24 * 60 * 60;

i64 FloorDiv(i64 a, i64 b) {
  i64 q = a / b;
  return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

}  // namespace

i64 LocalDay(i64 epoch_seconds, i64 utc_offset_seconds) {
  return FloorDiv(epoch_seconds + utc_offset_seconds, kSecondsPerDay);
}

std::optional<float> RunAccuracy(const StatsDbRow& stats) {
  float shots = stats.info.num_shots();
  if (shots <= 0) {
    return {};
  }
  return std::clamp(stats.info.num_hits() / shots, 0.0f, 1.0f);
}

std::vector<bool> FindDuplicateRuns(const std::vector<HistoryRun>& runs) {
  // The copy is saved just before the real run, with the same time and score.
  std::set<std::tuple<std::string, i64, double>> originals;
  for (const HistoryRun& run : runs) {
    NameInfo info = GetNameInfo(run.scenario_name);
    if (info.cm_per_360) {
      info.cm_per_360 = {};
      originals.insert({info.GetFullName(), run.stats.epoch_seconds, run.stats.score});
    }
  }
  std::vector<bool> duplicates(runs.size(), false);
  if (originals.empty()) {
    return duplicates;
  }
  for (size_t i = 0; i < runs.size(); ++i) {
    const HistoryRun& run = runs[i];
    duplicates[i] =
        originals.contains({run.scenario_name, run.stats.epoch_seconds, run.stats.score});
  }
  return duplicates;
}

bool IsPersonalBest(const std::vector<HistoryRun>& runs,
                    const std::vector<int>& scenario_runs,
                    int position) {
  if (position <= 0 || position >= (int)scenario_runs.size()) {
    return false;
  }
  double score = runs[scenario_runs[position]].stats.score;
  for (int i = 0; i < position; ++i) {
    if (runs[scenario_runs[i]].stats.score >= score) {
      return false;
    }
  }
  return true;
}

std::vector<ScenarioHistory> SummarizeScenarios(const std::vector<HistoryRun>& runs,
                                                const std::vector<HistoryPlayTime>& play_time) {
  std::vector<ScenarioHistory> result;
  std::unordered_map<std::string, int> index_by_name;
  for (int i = 0; i < (int)runs.size(); ++i) {
    const std::string& name = runs[i].scenario_name;
    auto [it, inserted] = index_by_name.try_emplace(name, (int)result.size());
    if (inserted) {
      result.emplace_back().name = name;
    }
    result[it->second].runs.push_back(i);
  }
  for (const HistoryPlayTime& entry : play_time) {
    auto it = index_by_name.find(entry.scenario_name);
    if (it != index_by_name.end()) {
      result[it->second].play_seconds += entry.duration_seconds;
    }
  }

  for (ScenarioHistory& scenario : result) {
    std::vector<double> scores;
    for (int index : scenario.runs) {
      const StatsDbRow& stats = runs[index].stats;
      scores.push_back(stats.score);
      if (scenario.best_run < 0 || stats.score > scenario.best) {
        scenario.best_run = index;
        scenario.best = stats.score;
      }
      scenario.last_played = std::max(scenario.last_played, stats.epoch_seconds);
    }
    int count = std::min<int>(kRecentRuns, scenario.runs.size());
    double score_sum = 0;
    double accuracy_sum = 0;
    int accuracy_count = 0;
    for (int i = (int)scenario.runs.size() - count; i < (int)scenario.runs.size(); ++i) {
      const StatsDbRow& stats = runs[scenario.runs[i]].stats;
      score_sum += stats.score;
      if (auto accuracy = RunAccuracy(stats)) {
        accuracy_sum += *accuracy;
        accuracy_count++;
      }
    }
    scenario.recent_average = count > 0 ? score_sum / count : 0;
    if (accuracy_count > 0) {
      scenario.recent_accuracy = accuracy_sum / accuracy_count;
    }
    scenario.trend = ComputeTrend(scores);
  }
  return result;
}

OverviewSummary SummarizeOverview(const std::vector<HistoryRun>& runs,
                                  const std::vector<bool>& duplicates,
                                  const std::vector<HistoryPlayTime>& play_time,
                                  i64 now_epoch_seconds,
                                  i64 utc_offset_seconds,
                                  int num_days) {
  OverviewSummary summary;
  i64 today = LocalDay(now_epoch_seconds, utc_offset_seconds);
  summary.today.day = today;
  std::map<i64, DayActivity> by_day;
  std::vector<int> counted;
  for (int i = 0; i < (int)runs.size(); ++i) {
    if (i < (int)duplicates.size() && duplicates[i]) {
      continue;
    }
    counted.push_back(i);
    i64 day = LocalDay(runs[i].stats.epoch_seconds, utc_offset_seconds);
    by_day[day].day = day;
    by_day[day].runs++;
  }
  summary.total_runs = counted.size();
  for (const HistoryPlayTime& entry : play_time) {
    summary.total_seconds += entry.duration_seconds;
    i64 day = LocalDay(entry.epoch_seconds, utc_offset_seconds);
    by_day[day].day = day;
    by_day[day].seconds += entry.duration_seconds;
  }

  auto it = by_day.find(today);
  if (it != by_day.end()) {
    summary.today = it->second;
  }
  // The streak may end yesterday: today isn't over yet.
  i64 day = summary.today.runs > 0 ? today : today - 1;
  while (true) {
    auto found = by_day.find(day);
    if (found == by_day.end() || found->second.runs == 0) {
      break;
    }
    summary.streak_days++;
    day--;
  }

  for (i64 d = today - num_days + 1; d <= today; ++d) {
    auto found = by_day.find(d);
    summary.days.push_back(found != by_day.end() ? found->second : DayActivity{d, 0, 0});
  }

  // The current session.
  if (!counted.empty() &&
      now_epoch_seconds - runs[counted.back()].stats.epoch_seconds <= kSessionGapSeconds) {
    int first = (int)counted.size() - 1;
    while (first > 0 && runs[counted[first]].stats.epoch_seconds -
                                runs[counted[first - 1]].stats.epoch_seconds <=
                            kSessionGapSeconds) {
      first--;
    }
    summary.session_runs = (int)counted.size() - first;
    // Play time is stored to the minute when a run ends.
    i64 session_start = runs[counted[first]].stats.epoch_seconds - 60;
    for (const HistoryPlayTime& entry : play_time) {
      if (entry.epoch_seconds >= session_start) {
        summary.session_seconds += entry.duration_seconds;
      }
    }
  }

  // Personal bests in the last 7 days.
  std::unordered_map<std::string, std::vector<int>> by_scenario;
  for (int index : counted) {
    by_scenario[runs[index].scenario_name].push_back(index);
  }
  i64 week_start = now_epoch_seconds - 7 * kSecondsPerDay;
  for (const auto& [name, scenario_runs] : by_scenario) {
    double best = runs[scenario_runs[0]].stats.score;
    for (int position = 1; position < (int)scenario_runs.size(); ++position) {
      const StatsDbRow& stats = runs[scenario_runs[position]].stats;
      if (stats.score > best) {
        best = stats.score;
        if (stats.epoch_seconds >= week_start) {
          summary.week_personal_bests++;
        }
      }
    }
  }
  return summary;
}

}  // namespace aim
