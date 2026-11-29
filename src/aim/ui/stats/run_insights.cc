#include "run_insights.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>

#include "aim/common/util.h"

namespace aim {
namespace {

constexpr int kMaxWindow = 10;
// Runs whose average is used as "your recent average" in the verdict.
constexpr int kRecentAverageRuns = 10;

double Average(std::vector<double>::const_iterator begin, std::vector<double>::const_iterator end) {
  if (begin == end) {
    return 0;
  }
  return std::accumulate(begin, end, 0.0) / (double)(end - begin);
}

std::string FormatScore(double value) {
  return MaybeIntToString((float)value, 1);
}

}  // namespace

std::optional<PaceInsight> ComputePace(const std::vector<float>& replay_scores,
                                       int samples_per_second) {
  if (samples_per_second <= 0 || replay_scores.size() < (size_t)(6 * samples_per_second + 1)) {
    return {};
  }
  const int last_index = (int)replay_scores.size() - 1;
  // Accumulated amount at sample i, in "score seconds".
  auto accumulated = [&](int i) {
    return (double)replay_scores[i] * ((double)i / samples_per_second);
  };
  const int a = (int)std::lround(last_index / 3.0);
  const int b = (int)std::lround(last_index * 2 / 3.0);
  auto segment = [&](int from, int to) {
    double seconds = (double)(to - from) / samples_per_second;
    return (float)((accumulated(to) - accumulated(from)) / seconds);
  };
  PaceInsight pace;
  pace.first = segment(0, a);
  pace.middle = segment(a, b);
  pace.last = segment(b, last_index);
  if (!(pace.first > 0)) {
    return {};
  }
  pace.change = (pace.last - pace.first) / pace.first;
  return pace;
}

static std::vector<double> PositiveScores(const std::vector<double>& scores) {
  std::vector<double> result;
  result.reserve(scores.size());
  for (double score : scores) {
    if (score > 0) {
      result.push_back(score);
    }
  }
  return result;
}

std::optional<TrendInsight> ComputeTrend(const std::vector<double>& all_scores) {
  const std::vector<double> scores = PositiveScores(all_scores);
  int window = std::min<int>(kMaxWindow, (int)scores.size() / 2);
  if (window < 3) {
    return {};
  }
  TrendInsight trend;
  trend.window = window;
  trend.recent_average = Average(scores.end() - window, scores.end());
  trend.previous_average = Average(scores.end() - 2 * window, scores.end() - window);
  if (!(trend.previous_average > 0)) {
    return {};
  }
  trend.change = (trend.recent_average - trend.previous_average) / trend.previous_average;
  return trend;
}

std::optional<ConsistencyInsight> ComputeConsistency(const std::vector<double>& all_scores) {
  const std::vector<double> scores = PositiveScores(all_scores);
  int window = std::min<int>(kMaxWindow, (int)scores.size());
  if (window < 5) {
    return {};
  }
  ConsistencyInsight consistency;
  consistency.window = window;
  consistency.average = Average(scores.end() - window, scores.end());
  if (!(consistency.average > 0)) {
    return {};
  }
  double sum_squares = 0;
  for (auto it = scores.end() - window; it != scores.end(); ++it) {
    double d = *it - consistency.average;
    sum_squares += d * d;
  }
  consistency.spread = std::sqrt(sum_squares / window) / consistency.average;
  return consistency;
}

SessionInsight ComputeSession(const std::vector<i64>& epoch_seconds,
                              const std::vector<double>& scores,
                              i64 max_gap_seconds) {
  SessionInsight session;
  size_t n = std::min(epoch_seconds.size(), scores.size());
  if (n == 0) {
    return session;
  }
  size_t first = n - 1;
  while (first > 0 && epoch_seconds[first] - epoch_seconds[first - 1] <= max_gap_seconds &&
         epoch_seconds[first] >= epoch_seconds[first - 1]) {
    --first;
  }
  session.runs = (int)(n - first);
  session.best = *std::max_element(scores.begin() + first, scores.begin() + n);
  session.current_is_session_best = scores[n - 1] >= session.best;
  return session;
}

std::string GetScoreVerdict(const std::vector<double>& scores) {
  if (scores.empty()) {
    return "";
  }
  if (scores.size() == 1) {
    return "First run. That's the score to beat.";
  }
  const double score = scores.back();
  const double previous_best = *std::max_element(scores.begin(), scores.end() - 1);
  if (score > previous_best) {
    return std::format("New personal best, up {}.", FormatScore(score - previous_best));
  }
  std::string verdict = score == previous_best
                            ? std::string("Matched your best.")
                            : std::format("{} below your best of {}.",
                                          FormatScore(previous_best - score),
                                          FormatScore(previous_best));
  // The recent average does not include this run, or runs that scored nothing (abandoned runs).
  std::vector<double> previous;
  for (auto it = scores.begin(); it != scores.end() - 1; ++it) {
    if (*it > 0) {
      previous.push_back(*it);
    }
  }
  const int previous_runs = (int)previous.size();
  if (previous_runs >= 3) {
    int count = std::min(previous_runs, kRecentAverageRuns);
    double average = Average(previous.end() - count, previous.end());
    double diff = score - average;
    if (std::abs(diff) >= 0.05) {
      verdict += std::format(" {} {} your recent average.",
                             FormatScore(std::abs(diff)),
                             diff > 0 ? "above" : "below");
    } else {
      verdict += " Right on your recent average.";
    }
  }
  return verdict;
}

}  // namespace aim
