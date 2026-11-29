#pragma once

#include <optional>
#include <string>
#include <vector>

#include "aim/common/simple_types.h"
#include "aim/core/stats_manager.h"
#include "aim/ui/stats/run_insights.h"

// Insights across the whole run history: how today and this week went, which scenarios are
// improving or slipping, and per scenario bests, averages and play time. Kept free of UI code so
// it can be unit tested.
namespace aim {

// Runs per scenario that count as "recent" for averages.
constexpr int kRecentRuns = 10;
// A gap longer than this between runs ends a session.
constexpr i64 kSessionGapSeconds = 30 * 60;

// The run's accuracy as a fraction, if it recorded shots.
std::optional<float> RunAccuracy(const StatsDbRow& stats);

// A run of a scenario with a fixed cm/360 (e.g. "Scenario 45cm") is also saved under the name
// without it. Marks those copies, so totals count each run once.
std::vector<bool> FindDuplicateRuns(const std::vector<HistoryRun>& runs);

struct ScenarioHistory {
  std::string name;
  // Indices into the run list, oldest first.
  std::vector<int> runs;
  int best_run = -1;
  double best = 0;
  // Average score and accuracy of the last kRecentRuns runs.
  double recent_average = 0;
  std::optional<float> recent_accuracy;
  // The latest runs against the ones before them.
  std::optional<TrendInsight> trend;
  int play_seconds = 0;
  i64 last_played = 0;
};

// One entry per scenario with runs, in order of first appearance.
std::vector<ScenarioHistory> SummarizeScenarios(const std::vector<HistoryRun>& runs,
                                                const std::vector<HistoryPlayTime>& play_time);

struct DayActivity {
  // Local days since the epoch.
  i64 day = 0;
  int runs = 0;
  int seconds = 0;
};

struct OverviewSummary {
  int total_runs = 0;
  int total_seconds = 0;
  // Consecutive days with a run, ending today (or yesterday when there is no run yet today).
  int streak_days = 0;
  DayActivity today;
  // The runs of the current session: no gap over kSessionGapSeconds, the last one recently.
  int session_runs = 0;
  int session_seconds = 0;
  // Runs in the last 7 days that beat every earlier run of their scenario.
  int week_personal_bests = 0;
  // The last num_days days, oldest first, ending today.
  std::vector<DayActivity> days;
};

// utc_offset_seconds is local time minus UTC, so days split at local midnight.
OverviewSummary SummarizeOverview(const std::vector<HistoryRun>& runs,
                                  const std::vector<bool>& duplicates,
                                  const std::vector<HistoryPlayTime>& play_time,
                                  i64 now_epoch_seconds,
                                  i64 utc_offset_seconds,
                                  int num_days = 30);

// True when the run at position in scenario_runs (indices into runs) beat every earlier run of
// that scenario. A scenario's first run is not a personal best.
bool IsPersonalBest(const std::vector<HistoryRun>& runs,
                    const std::vector<int>& scenario_runs,
                    int position);

// Local days since the epoch.
i64 LocalDay(i64 epoch_seconds, i64 utc_offset_seconds);

}  // namespace aim
