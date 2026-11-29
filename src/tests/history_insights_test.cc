#include "aim/ui/stats/history_insights.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace aim {
namespace {

constexpr i64 kDay = 24 * 60 * 60;
constexpr i64 kHour = 60 * 60;
// Noon on some local day, with UTC+2.
constexpr i64 kOffset = 2 * kHour;
constexpr i64 kNow = 20000 * kDay + 12 * kHour - kOffset;

HistoryRun MakeRun(const std::string& name, i64 time, double score, float hits = 0, float shots = 0) {
  HistoryRun run;
  run.scenario_name = name;
  run.stats.epoch_seconds = time;
  run.stats.score = score;
  run.stats.info.set_num_hits(hits);
  run.stats.info.set_num_shots(shots);
  return run;
}

TEST(HistoryInsightsTest, LocalDaysSplitAtLocalMidnight) {
  EXPECT_EQ(LocalDay(kNow, kOffset), 20000);
  // 23:59 local the day before.
  EXPECT_EQ(LocalDay(20000 * kDay - 60 - kOffset, kOffset), 19999);
  EXPECT_EQ(LocalDay(-1, 0), -1);
}

TEST(HistoryInsightsTest, FixedCm360CopiesAreDuplicates) {
  std::vector<HistoryRun> runs = {
      MakeRun("Gridshot", 100, 50),
      MakeRun("Gridshot 45cm", 100, 50),
      MakeRun("Gridshot", 200, 60),
  };
  // The copy saved under the plain name has the same time and score as the 45cm run.
  EXPECT_THAT(FindDuplicateRuns(runs), ::testing::ElementsAre(true, false, false));
}

TEST(HistoryInsightsTest, ScenarioSummaries) {
  std::vector<HistoryRun> runs;
  for (int i = 0; i < 12; ++i) {
    runs.push_back(MakeRun("A", i * 100, i < 6 ? 100 : 120, 8, 10));
  }
  runs.push_back(MakeRun("B", 5000, 30));
  std::vector<HistoryPlayTime> play = {{"A", 100, 60}, {"A", 200, 60}, {"B", 5000, 30}};
  auto summaries = SummarizeScenarios(runs, play);
  ASSERT_EQ(summaries.size(), 2u);
  const ScenarioHistory& a = summaries[0];
  EXPECT_EQ(a.name, "A");
  EXPECT_EQ(a.runs.size(), 12u);
  EXPECT_EQ(a.best, 120);
  // Last 10: four at 100, six at 120.
  EXPECT_DOUBLE_EQ(a.recent_average, 112);
  EXPECT_NEAR(*a.recent_accuracy, 0.8f, 1e-6);
  EXPECT_EQ(a.play_seconds, 120);
  ASSERT_TRUE(a.trend.has_value());
  EXPECT_GT(a.trend->change, 0);
  EXPECT_FALSE(summaries[1].recent_accuracy.has_value());
  EXPECT_FALSE(summaries[1].trend.has_value());
}

TEST(HistoryInsightsTest, OverviewStreakTodayAndSession) {
  std::vector<HistoryRun> runs = {
      // Three days ago, then a gap, then yesterday and today.
      MakeRun("A", kNow - 3 * kDay, 10),
      MakeRun("A", kNow - kDay, 20),
      MakeRun("A", kNow - 2 * kHour, 15),
      // The session: two runs 10 minutes apart, the last 5 minutes ago.
      MakeRun("A", kNow - 15 * 60, 25),
      MakeRun("B", kNow - 5 * 60, 5),
  };
  std::vector<HistoryPlayTime> play = {
      {"A", kNow - 3 * kDay, 60},
      {"A", kNow - 2 * kHour, 60},
      {"A", kNow - 15 * 60, 60},
      {"B", kNow - 5 * 60, 90},
  };
  OverviewSummary summary =
      SummarizeOverview(runs, FindDuplicateRuns(runs), play, kNow, kOffset, 7);
  EXPECT_EQ(summary.total_runs, 5);
  EXPECT_EQ(summary.total_seconds, 270);
  EXPECT_EQ(summary.streak_days, 2);
  EXPECT_EQ(summary.today.runs, 3);
  EXPECT_EQ(summary.today.seconds, 210);
  EXPECT_EQ(summary.session_runs, 2);
  EXPECT_EQ(summary.session_seconds, 150);
  // 20 beat 10 (yesterday) and 25 beat 20 (today); B's only run doesn't count.
  EXPECT_EQ(summary.week_personal_bests, 2);
  ASSERT_EQ(summary.days.size(), 7u);
  EXPECT_EQ(summary.days.back().day, 20000);
  EXPECT_EQ(summary.days.back().runs, 3);
  EXPECT_EQ(summary.days[3].runs, 1);
}

TEST(HistoryInsightsTest, StreakEndsYesterdayWhenNothingPlayedToday) {
  std::vector<HistoryRun> runs = {MakeRun("A", kNow - 2 * kDay, 1), MakeRun("A", kNow - kDay, 2)};
  OverviewSummary summary = SummarizeOverview(runs, FindDuplicateRuns(runs), {}, kNow, kOffset);
  EXPECT_EQ(summary.streak_days, 2);
  EXPECT_EQ(summary.today.runs, 0);
  EXPECT_EQ(summary.session_runs, 0);
}

TEST(HistoryInsightsTest, PersonalBestNeedsToBeatEveryEarlierRun) {
  std::vector<HistoryRun> runs = {MakeRun("A", 1, 10), MakeRun("A", 2, 8), MakeRun("A", 3, 10), MakeRun("A", 4, 11)};
  std::vector<int> all = {0, 1, 2, 3};
  EXPECT_FALSE(IsPersonalBest(runs, all, 0));
  EXPECT_FALSE(IsPersonalBest(runs, all, 1));
  EXPECT_FALSE(IsPersonalBest(runs, all, 2));
  EXPECT_TRUE(IsPersonalBest(runs, all, 3));
}

}  // namespace
}  // namespace aim
