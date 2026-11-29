#pragma once

#include <optional>

#include "aim/scenario/run_analysis.h"

namespace aim {

// Totals shown above the run analysis charts.
struct RunAnalysisHeader {
  std::optional<float> accuracy;
  int hits = 0;
  int shots = 0;
  float cm_per_360 = 0;
  float fov = 0;
};

// The run analysis: tiles with the run's totals, then time to kill over the run, shot dispersion,
// aim path and view speed, each with a one line takeaway.
void DrawRunAnalysis(const RunAnalysis& analysis, const RunAnalysisHeader& header);

}  // namespace aim
