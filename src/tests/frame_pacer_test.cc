#include "aim/graphics/frame_pacer.h"

#include <gtest/gtest.h>

#include <cmath>
#include <deque>
#include <vector>

namespace aim {
namespace {

// A 60hz display. A frame presented at t is shown at the first refresh at least `deadline`
// seconds later (the GPU and compositor have to be done by then).
struct FakeDisplay {
  double period = 1.0 / 60;
  double phase = 0.004;
  double deadline = 0.001;

  double ShownAt(double present) const {
    double n = std::ceil((present + deadline - phase) / period);
    return phase + n * period;
  }
};

struct Shown {
  double present = 0;
  double shown = 0;
};

// Runs a game loop that ticks every 0.1ms for `seconds`, rendering a frame (taking render_cost)
// whenever the pacer says so.
std::vector<Shown> RunLoop(FramePacer* pacer,
                       const FakeDisplay& display,
                       double seconds,
                       double render_cost,
                       bool report = true) {
  std::vector<Shown> shown;
  struct InFlight {
    u64 drawable;
    double present;
    double shown;
  };
  std::deque<InFlight> in_flight;
  u64 next_drawable = 1;
  for (double t = 0; t < seconds; t += 0.0001) {
    while (!in_flight.empty() && in_flight.front().shown <= t) {
      if (report) {
        pacer->OnPresented(in_flight.front().drawable, in_flight.front().shown);
      }
      shown.push_back({in_flight.front().present, in_flight.front().shown});
      in_flight.pop_front();
    }
    if (!pacer->TryBeginFrame(t)) {
      continue;
    }
    t += render_cost;
    pacer->OnPresent(t, next_drawable);
    in_flight.push_back({next_drawable, t, display.ShownAt(t)});
    next_drawable++;
  }
  return shown;
}

TEST(FramePacerTest, PresentsOneFrameJustBeforeEachRefresh) {
  FramePacer pacer;
  pacer.SetRefreshRate(60);
  FakeDisplay display;
  std::vector<Shown> shown = RunLoop(&pacer, display, 3, 0.0005);
  ASSERT_GT(shown.size(), 170u);
  EXPECT_TRUE(pacer.has_phase());
  // After the first few frames: every refresh shows exactly one new frame, rendered within the
  // margin before it.
  for (size_t i = 10; i < shown.size(); ++i) {
    EXPECT_NEAR(shown[i].shown - shown[i - 1].shown, display.period, 1e-6) << i;
    double lead = shown[i].shown - shown[i].present;
    EXPECT_GT(lead, display.deadline) << i;
    EXPECT_LT(lead, pacer.margin() + 0.0003) << i;
  }
  EXPECT_LE(pacer.missed_frames(), 1);
}

TEST(FramePacerTest, RaisesTheMarginUntilFramesMakeTheirRefresh) {
  FramePacer pacer;
  pacer.SetRefreshRate(60);
  FakeDisplay display;
  // The compositor needs frames 5ms ahead: more than the starting margin.
  display.deadline = 0.005;
  std::vector<Shown> shown = RunLoop(&pacer, display, 5, 0.0005);
  EXPECT_GE(pacer.margin(), 0.005);
  EXPECT_LT(pacer.margin(), 0.0075);
  int misses_before = pacer.missed_frames();
  EXPECT_GT(misses_before, 0);
  // Settled: no more misses, one frame per refresh.
  shown = RunLoop(&pacer, display, 2, 0.0005);
  EXPECT_EQ(pacer.missed_frames(), misses_before);
  for (size_t i = 1; i < shown.size(); ++i) {
    EXPECT_NEAR(shown[i].shown - shown[i - 1].shown, display.period, 1e-6) << i;
  }
}

TEST(FramePacerTest, LowersTheMarginAfterManyFramesOnTime) {
  FramePacer::Options options;
  options.relax_after_frames = 10;
  FramePacer pacer(options);
  pacer.SetRefreshRate(60);
  FakeDisplay display;
  display.deadline = 0.0002;
  RunLoop(&pacer, display, 10, 0.0002);
  EXPECT_LT(pacer.margin(), options.initial_margin_seconds);
  EXPECT_GE(pacer.margin(), options.min_margin_seconds);
}

TEST(FramePacerTest, LearnsTheRealRefreshPeriod) {
  FramePacer pacer;
  pacer.SetRefreshRate(60);
  FakeDisplay display;
  // A "60hz" mode that really runs at 59.94hz.
  display.period = 1.0 / 59.94;
  RunLoop(&pacer, display, 10, 0.0005);
  EXPECT_NEAR(pacer.period(), display.period, 2e-6);
  std::vector<Shown> shown = RunLoop(&pacer, display, 2, 0.0005);
  for (size_t i = 1; i < shown.size(); ++i) {
    EXPECT_NEAR(shown[i].shown - shown[i - 1].shown, display.period, 1e-6) << i;
  }
}

TEST(FramePacerTest, WithoutDisplayTimesPresentsOncePerPeriod) {
  FramePacer pacer;
  pacer.SetRefreshRate(100);
  FakeDisplay display;
  std::vector<Shown> shown = RunLoop(&pacer, display, 1, 0.0005, /*report=*/false);
  EXPECT_FALSE(pacer.has_phase());
  for (size_t i = 1; i < shown.size(); ++i) {
    EXPECT_GE(shown[i].present - shown[i - 1].present, 0.00995 - 2e-4);
  }
  EXPECT_NEAR((double)shown.size(), 100, 3);
}

}  // namespace
}  // namespace aim
