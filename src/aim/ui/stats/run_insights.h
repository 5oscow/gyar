#pragma once

#include <optional>
#include <string>
#include <vector>

#include "aim/common/simple_types.h"

// Plain language takeaways for a finished run, computed from the scenario's score history and the
// run's replay. Kept free of UI code so it can be unit tested.
namespace aim {

// How the run went from start to finish. Each value is the score the player was scoring at during
// that third of the run, in the same units as the final score.
struct PaceInsight {
  float first = 0;
  float middle = 0;
  float last = 0;
  // (last - first) / first.
  float change = 0;
};

// replay_scores[i] is the running score at i / samples_per_second seconds, normalized like the final
// score (i.e. score(t) = accumulated(t) * k / t). Needs at least 6 seconds of samples.
std::optional<PaceInsight> ComputePace(const std::vector<float>& replay_scores,
                                       int samples_per_second);

// Average of the latest runs against the runs before them.
struct TrendInsight {
  int window = 0;
  double recent_average = 0;
  double previous_average = 0;
  // (recent - previous) / previous.
  double change = 0;
};

// scores are chronological with the current run last. Runs that scored 0 are ignored. Needs at
// least 6 runs.
std::optional<TrendInsight> ComputeTrend(const std::vector<double>& scores);

// How much the latest scores vary.
struct ConsistencyInsight {
  int window = 0;
  double average = 0;
  // Standard deviation / average.
  double spread = 0;
};

// scores are chronological with the current run last. Runs that scored 0 are ignored. Needs at
// least 5 runs.
std::optional<ConsistencyInsight> ComputeConsistency(const std::vector<double>& scores);

// Runs of this scenario in the current sitting: runs with no gap over max_gap_seconds between them,
// ending with the current run.
struct SessionInsight {
  int runs = 0;
  double best = 0;
  bool current_is_session_best = false;
};

SessionInsight ComputeSession(const std::vector<i64>& epoch_seconds,
                              const std::vector<double>& scores,
                              i64 max_gap_seconds = 30 * 60);

// One sentence about the current run's score, e.g. "12.5 below your best of 820.".
// scores are chronological with the current run last.
std::string GetScoreVerdict(const std::vector<double>& scores);

}  // namespace aim
