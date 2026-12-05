#pragma once

#include <optional>
#include <string>
#include <unordered_map>

#include "aim/common/simple_types.h"
#include "aim/core/perf.h"
#include "aim/core/screen.h"

namespace aim {

enum ScenarioRunOption {
  START_CURRENT,
  RESUME_CURRENT,
  // Move on to the playlist's next item (the playlist's own Start / Continue buttons).
  PLAYLIST_NEXT,
  // The "Next scenario" key: the playlist's next item while the selected scenario is part of the
  // playlist, otherwise just the selected scenario.
  NEXT_KEY,
};

enum class AppScreen : int {
  SCENARIOS = 1,
  PLAYLISTS = 2,
  BUNDLES = 3,
  GUIDES = 4,
  HOME = 5,
  CREATE = 6,
  CUSTOMIZE = 7,
};

class ApplicationState {
 public:
  ApplicationState() {}

  ApplicationState(const ApplicationState&) = delete;
  ApplicationState& operator=(const ApplicationState&) = delete;

  std::optional<ScenarioRunOption> scenario_run_option;
  std::optional<AppScreen> go_to_app_screen;
  // Goes up each time a run in progress is paused (Esc, or the window losing focus), so the menus
  // show the pause menu once for each pause.
  int pause_count = 0;

  std::optional<RunPerformanceStats> GetPerformanceStats(const std::string& scenario_name,
                                                         i64 run_id);
  void AddPerformanceStats(const std::string& scenario_name,
                           i64 run_id,
                           const RunPerformanceStats& stats);

  InitializationTimes initialization_times{};

 private:
  std::unordered_map<std::string, RunPerformanceStats> perf_stats_;
};

}  // namespace aim
