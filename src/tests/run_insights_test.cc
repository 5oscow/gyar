#include "aim/ui/stats/run_insights.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace aim {
namespace {

// Builds the replay's running score for a run whose scoring rate per second is given by rate(t).
std::vector<float> RunningScores(int seconds, int samples_per_second, float (*rate)(float)) {
  std::vector<float> scores;
  double accumulated = 0;
  scores.push_back(0);
  for (int i = 1; i <= seconds * samples_per_second; ++i) {
    float t = (float)i / samples_per_second;
    accumulated += rate(t - 0.5f / samples_per_second) / samples_per_second;
    scores.push_back((float)(accumulated / t));
  }
  return scores;
}

TEST(RunInsightsTest, PaceFindsALateFade) {
  // Scores 100 per second for 20 seconds, then 70 per second for the last 10.
  auto scores = RunningScores(30, 10, [](float t) { return t < 20 ? 100.0f : 70.0f; });
  auto pace = ComputePace(scores, 10);
  ASSERT_TRUE(pace.has_value());
  EXPECT_NEAR(pace->first, 100, 0.01);
  EXPECT_NEAR(pace->middle, 100, 0.01);
  EXPECT_NEAR(pace->last, 70, 0.01);
  EXPECT_NEAR(pace->change, -0.3, 0.001);
}

TEST(RunInsightsTest, PaceNeedsEnoughData) {
  EXPECT_FALSE(ComputePace({}, 10).has_value());
  EXPECT_FALSE(ComputePace(std::vector<float>(30, 50.0f), 10).has_value());
  EXPECT_FALSE(ComputePace(std::vector<float>(100, 0.0f), 10).has_value());
}

TEST(RunInsightsTest, TrendComparesEqualWindows) {
  std::vector<double> scores = {90, 90, 90, 90, 90, 90, 90, 90, 90, 90,
                                99, 99, 99, 99, 99, 99, 99, 99, 99, 99};
  auto trend = ComputeTrend(scores);
  ASSERT_TRUE(trend.has_value());
  EXPECT_EQ(trend->window, 10);
  EXPECT_NEAR(trend->change, 0.1, 1e-9);

  // 7 runs: windows of 3, ignoring the oldest run.
  trend = ComputeTrend({1000, 10, 10, 10, 20, 20, 20});
  ASSERT_TRUE(trend.has_value());
  EXPECT_EQ(trend->window, 3);
  EXPECT_NEAR(trend->change, 1.0, 1e-9);

  EXPECT_FALSE(ComputeTrend({1, 2, 3, 4, 5}).has_value());
}

TEST(RunInsightsTest, ConsistencyIsRelativeSpread) {
  auto consistency = ComputeConsistency({1, 1, 1, 1, 1, 90, 110, 90, 110, 90, 110, 90, 110, 90, 110});
  ASSERT_TRUE(consistency.has_value());
  EXPECT_EQ(consistency->window, 10);
  EXPECT_NEAR(consistency->average, 100, 1e-9);
  EXPECT_NEAR(consistency->spread, 0.1, 1e-9);
  EXPECT_FALSE(ComputeConsistency({1, 2, 3, 4}).has_value());
  EXPECT_FALSE(ComputeConsistency({0, 0, 1, 2, 3, 4}).has_value());
  consistency = ComputeConsistency({0, 0, 0, 100, 100, 100, 100, 100});
  ASSERT_TRUE(consistency.has_value());
  EXPECT_EQ(consistency->window, 5);
  EXPECT_NEAR(consistency->spread, 0, 1e-12);
}

TEST(RunInsightsTest, SessionStopsAtALongBreak) {
  std::vector<i64> times = {0, 100, 5000, 5100, 5200, 5300};
  std::vector<double> scores = {500, 10, 50, 70, 60, 65};
  SessionInsight session = ComputeSession(times, scores);
  EXPECT_EQ(session.runs, 4);
  EXPECT_EQ(session.best, 70);
  EXPECT_FALSE(session.current_is_session_best);

  session = ComputeSession({0}, {5});
  EXPECT_EQ(session.runs, 1);
  EXPECT_TRUE(session.current_is_session_best);
}

TEST(RunInsightsTest, Verdicts) {
  EXPECT_EQ(GetScoreVerdict({50}), "First run. That's the score to beat.");
  EXPECT_EQ(GetScoreVerdict({50, 62.5}), "New personal best, up 12.5.");
  EXPECT_EQ(GetScoreVerdict({50, 40}), "10 below your best of 50.");
  EXPECT_EQ(GetScoreVerdict({50, 50}), "Matched your best.");
  // The recent average leaves out the current run: (100 + 60 + 60 + 60) / 4 = 70.
  EXPECT_EQ(GetScoreVerdict({100, 60, 60, 60, 70}),
            "30 below your best of 100. Right on your recent average.");
  EXPECT_EQ(GetScoreVerdict({100, 60, 60, 60, 65}),
            "35 below your best of 100. 5 below your recent average.");
  EXPECT_EQ(GetScoreVerdict({100, 60, 60, 60, 90}),
            "10 below your best of 100. 20 above your recent average.");
  // Runs that scored nothing don't drag the average down.
  EXPECT_EQ(GetScoreVerdict({100, 0, 60, 0, 60, 60, 90}),
            "10 below your best of 100. 20 above your recent average.");
}

}  // namespace
}  // namespace aim
