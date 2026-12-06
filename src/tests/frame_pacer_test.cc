#include "aim/graphics/frame_pacer.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <deque>
#include <random>
#include <vector>

namespace aim {
namespace {

// A 60hz display. A frame whose GPU work is done at t is shown at the first refresh at least
// `deadline` seconds later (more than a refresh when the compositor shows frames the refresh after
// it takes them), and in order: at most one new frame per refresh, so a late frame holds up the
// ones behind it.
struct FakeDisplay {
  double period = 1.0 / 60;
  double phase = 0.004;
  double deadline = 0.001;
  // Every hiccup_every seconds, for hiccup_length, the display needs a refresh more (macOS
  // composites the screen for a moment).
  double hiccup_every = 0;
  double hiccup_length = 0;

  double ShownAt(double done, double previous_shown) const {
    double need = deadline;
    if (hiccup_every > 0 && std::fmod(done, hiccup_every) < hiccup_length) {
      need += period;
    }
    double n = std::ceil((done + need - phase) / period);
    double shown = phase + n * period;
    while (shown < previous_shown + 0.5 * period) {
      shown += period;
    }
    return shown;
  }
};

struct Shown {
  double begin = 0;
  double present = 0;
  double shown = 0;
};

struct LoopOptions {
  double seconds = 1;
  double start = 0;
  // Time between loop passes.
  double tick = 0.0001;
  // CPU time to render a frame (the loop is blocked), then GPU time after it is presented.
  double render_cost = 0.0005;
  double gpu_cost = 0;
  bool report = true;
  // The first frame started at or after spike_time takes spike_cost of CPU time instead.
  double spike_time = -1;
  double spike_cost = 0;
  // Random extra GPU time per frame, uniform in [0, gpu_jitter].
  double gpu_jitter = 0;
  // A system stall (the whole loop blocked) of stall_min..stall_max seconds every stall_every.
  double stall_every = 0;
  double stall_min = 0;
  double stall_max = 0;
  // Counts the frames whose start the loop missed by stalling.
  int* stalls = nullptr;
  // Drawables, like a CAMetalLayer's (0 = unlimited): one is on screen, the rest are rendered or
  // waiting for their refresh. Without a free one, starting a frame waits for the next refresh.
  int drawables = 0;
  // Frames already queued for the display when the loop starts (the menu's plain vsync), which
  // the pacer never saw presented.
  int queued_at_start = 0;
  // Tell the pacer how many frames wait to be shown, as the renderer does.
  bool pass_queue = true;
  // Metal reports a shown frame this long after its refresh. Until then the renderer still counts
  // it as queued.
  double report_delay = 0;
  // Counts the queue holds from the end of the first calibration on.
  int* holds_after_calibration = nullptr;
};

// Runs a game loop that ticks every 0.1ms, rendering a frame whenever the pacer says so.
std::vector<Shown> RunLoop(FramePacer* pacer, const FakeDisplay& display, LoopOptions o) {
  std::vector<Shown> shown;
  struct InFlight {
    u64 drawable;
    double begin;
    double present;
    double done;
    double shown;
    bool done_reported;
  };
  std::deque<InFlight> in_flight;
  static u64 next_drawable = 1;
  double previous_shown = -1;
  std::mt19937 rng(1234);
  std::uniform_real_distribution<double> unit(0, 1);
  double next_stall = o.stall_every > 0 ? o.start + o.stall_every * (0.5 + unit(rng)) : 1e18;
  for (int i = 0; i < o.queued_at_start; ++i) {
    previous_shown = display.ShownAt(o.start, previous_shown);
    in_flight.push_back({next_drawable++, o.start, o.start, o.start, previous_shown, true});
  }
  int holds_at_calibration = -1;
  for (double t = o.start; t < o.start + o.seconds; t += o.tick) {
    if (holds_at_calibration < 0 && pacer->calibrations() > 0) {
      holds_at_calibration = pacer->queue_holds();
    }
    if (t >= next_stall) {
      t += o.stall_min + (o.stall_max - o.stall_min) * unit(rng);
      next_stall = t + o.stall_every * (0.5 + unit(rng));
      if (o.stalls != nullptr) {
        ++*o.stalls;
      }
    }
    for (InFlight& f : in_flight) {
      if (!f.done_reported && f.done <= t) {
        f.done_reported = true;
        if (o.report) {
          pacer->OnGpuDone(f.drawable, f.done);
        }
      }
    }
    while (!in_flight.empty() && in_flight.front().shown + o.report_delay <= t) {
      if (o.report) {
        pacer->OnPresented(in_flight.front().drawable, in_flight.front().shown);
      }
      shown.push_back({in_flight.front().begin, in_flight.front().present, in_flight.front().shown});
      in_flight.pop_front();
    }
    if (!pacer->TryBeginFrame(t, o.pass_queue ? (int)in_flight.size() : 0)) {
      continue;
    }
    const double begin = t;
    int waiting = 0;
    for (const InFlight& f : in_flight) {
      waiting += f.shown > t ? 1 : 0;
    }
    if (o.drawables > 0 && waiting >= o.drawables - 1) {
      // Wait for the frame on screen to be replaced.
      const double free_at = in_flight[in_flight.size() - waiting].shown;
      if (free_at > t) {
        pacer->OnDrawableWait(free_at - t);
        t = free_at;
      }
    }
    if (o.spike_time >= 0 && t >= o.spike_time) {
      t += o.spike_cost;
      o.spike_time = -1;
    } else {
      t += o.render_cost;
    }
    pacer->OnPresent(t, next_drawable);
    const double done = t + o.gpu_cost + o.gpu_jitter * unit(rng);
    previous_shown = display.ShownAt(done, previous_shown);
    in_flight.push_back({next_drawable, begin, t, done, previous_shown, false});
    next_drawable++;
  }
  if (o.holds_after_calibration != nullptr) {
    *o.holds_after_calibration =
        holds_at_calibration < 0 ? -1 : pacer->queue_holds() - holds_at_calibration;
  }
  return shown;
}

void ExpectEveryRefresh(const std::vector<Shown>& shown, double period, size_t from = 1) {
  for (size_t i = std::max<size_t>(from, 1); i < shown.size(); ++i) {
    EXPECT_NEAR(shown[i].shown - shown[i - 1].shown, period, 1e-6) << i;
  }
}

TEST(FramePacerTest, PresentsOneFrameJustBeforeEachRefresh) {
  FramePacer pacer;
  pacer.SetRefreshRate(60);
  FakeDisplay display;
  display.deadline = 0.0008;
  // Calibration first.
  RunLoop(&pacer, display, {.seconds = 2});
  std::vector<Shown> shown = RunLoop(&pacer, display, {.seconds = 3, .start = 2});
  ASSERT_GT(shown.size(), 170u);
  EXPECT_TRUE(pacer.has_phase());
  // Every refresh shows exactly one new frame, started within the lead before it.
  ExpectEveryRefresh(shown, display.period, 10);
  for (size_t i = 10; i < shown.size(); ++i) {
    double latency = shown[i].shown - shown[i].begin;
    EXPECT_LT(latency, pacer.lead() + 0.0002) << i;
  }
  EXPECT_EQ(pacer.missed_frames(), 0);
  EXPECT_LT(pacer.lead(), 0.003);
}

// Calibration measures how long before its refresh the display needs a frame done, to within a
// sweep step, without a single frame missing its refresh.
TEST(FramePacerTest, MeasuresTheDisplayDeadline) {
  FramePacer pacer;
  pacer.SetRefreshRate(60);
  FakeDisplay display;
  display.deadline = 0.005;
  RunLoop(&pacer, display, {.seconds = 3});
  EXPECT_FALSE(pacer.calibrating());
  EXPECT_EQ(pacer.calibrations(), 1);
  EXPECT_GE(pacer.display_seconds(), 0.005);
  EXPECT_LT(pacer.display_seconds(), 0.005 + display.period / 32 + 0.0005 + 1e-4);
  // At most the one refresh between the calibration frames and the first paced one.
  EXPECT_LE(pacer.repeated_refreshes(), 1);
  const int repeats = pacer.repeated_refreshes();
  std::vector<Shown> shown = RunLoop(&pacer, display, {.seconds = 5, .start = 3});
  EXPECT_EQ(pacer.missed_frames(), 0);
  // Only the gap between the two runs (frames in flight at the end of the first are dropped).
  EXPECT_LE(pacer.repeated_refreshes() - repeats, 1);
  ExpectEveryRefresh(shown, display.period, 2);
}

// The display needs more time than it did at calibration: the pacer raises its part until frames
// make their refresh again, and stays there.
TEST(FramePacerTest, RaisesTheDisplayPartWhenItNeedsMore) {
  FramePacer pacer;
  pacer.SetRefreshRate(60);
  FakeDisplay display;
  display.deadline = 0.002;
  RunLoop(&pacer, display, {.seconds = 3});
  display.deadline = 0.004;
  RunLoop(&pacer, display, {.seconds = 5, .start = 3});
  EXPECT_GE(pacer.display_seconds(), 0.004);
  EXPECT_LT(pacer.display_seconds(), 0.0046);
  const int misses = pacer.missed_frames();
  EXPECT_GT(misses, 0);
  std::vector<Shown> shown = RunLoop(&pacer, display, {.seconds = 5, .start = 8});
  EXPECT_EQ(pacer.missed_frames(), misses);
  ExpectEveryRefresh(shown, display.period, 2);
}

// A loop that sleeps 10ms a pass (the menu) gets a frame whenever it wakes, not only when it
// happens to wake inside a frame's start window.
TEST(FramePacerTest, SleepingLoopRendersEveryPass) {
  FramePacer pacer;
  pacer.SetRefreshRate(165);
  FakeDisplay display;
  display.period = 1.0 / 165;
  RunLoop(&pacer, display, {.seconds = 2});
  std::vector<Shown> shown = RunLoop(&pacer, display, {.seconds = 2, .start = 2, .tick = 0.010});
  // 200 passes, less the frames still in flight at the end.
  EXPECT_GE(shown.size(), 185u);
}

// The compositor shows a frame the refresh after it takes it: the lead has to cover more than a
// refresh. The pacer finds it, and every refresh gets a new frame.
TEST(FramePacerTest, LeadLongerThanARefresh) {
  FramePacer pacer;
  pacer.SetRefreshRate(165);
  FakeDisplay display;
  display.period = 1.0 / 165;
  display.deadline = display.period + 0.001;
  RunLoop(&pacer, display, {.seconds = 5, .gpu_cost = 0.001});
  EXPECT_GE(pacer.display_seconds(), display.deadline);
  EXPECT_LT(pacer.display_seconds(), display.deadline + display.period / 32 + 0.0006);
  EXPECT_NEAR(pacer.cost_seconds(), 0.0015, 0.0002);
  int misses_before = pacer.missed_frames();
  std::vector<Shown> shown =
      RunLoop(&pacer, display, {.seconds = 5, .start = 5, .gpu_cost = 0.001});
  EXPECT_EQ(pacer.missed_frames(), misses_before);
  ASSERT_GT(shown.size(), 800u);
  ExpectEveryRefresh(shown, display.period, 2);
}

// One slow frame misses its refresh, and in order the frames behind it would each be shown a
// refresh late for good. The pacer drains that by skipping one refresh, then is back on time,
// without changing the lead: the frame was slow, the display didn't need more time.
TEST(FramePacerTest, RecoversFromOneSlowFrame) {
  FramePacer pacer;
  pacer.SetRefreshRate(60);
  FakeDisplay display;
  display.deadline = 0.0008;
  RunLoop(&pacer, display, {.seconds = 3});
  const double lead_before = pacer.lead();
  const int misses_before = pacer.missed_frames();
  const int drained_before = pacer.drained_refreshes();
  std::vector<Shown> shown = RunLoop(
      &pacer, display, {.seconds = 3, .start = 3, .spike_time = 3.5, .spike_cost = 0.008});
  EXPECT_GT(pacer.missed_frames(), misses_before);
  EXPECT_EQ(pacer.drained_refreshes() - drained_before, 1);
  EXPECT_NEAR(pacer.lead(), lead_before, 1e-9);
  // Soon after: every frame on time again.
  for (const Shown& s : shown) {
    if (s.present > 3.7) {
      EXPECT_LT(s.shown - s.begin, pacer.lead() + 1e-6) << s.present;
    }
  }
}

// Without draining, a queue backed up behind one late frame stays a refresh late forever.
TEST(FramePacerTest, SlowFrameDoesNotLeaveTheQueueBackedUp) {
  FramePacer pacer;
  pacer.SetRefreshRate(165);
  FakeDisplay display;
  display.period = 1.0 / 165;
  display.deadline = display.period + 0.001;
  RunLoop(&pacer, display, {.seconds = 3, .gpu_cost = 0.001});
  const double lead_before = pacer.lead();
  std::vector<Shown> shown = RunLoop(&pacer, display,
                                     {.seconds = 3,
                                      .start = 3,
                                      .gpu_cost = 0.001,
                                      .spike_time = 4,
                                      .spike_cost = 0.02});
  EXPECT_NEAR(pacer.lead(), lead_before, 1e-9);
  int late_after = 0;
  for (const Shown& s : shown) {
    if (s.present > 4.2) {
      late_after += s.shown - s.begin > pacer.lead() + 1e-6 ? 1 : 0;
    }
  }
  EXPECT_EQ(late_after, 0);
}

// The lead follows the frame's cost: a heavier scene starts earlier, a lighter one later.
TEST(FramePacerTest, FollowsTheFrameCost) {
  FramePacer pacer;
  pacer.SetRefreshRate(165);
  FakeDisplay display;
  display.period = 1.0 / 165;
  RunLoop(&pacer, display, {.seconds = 2, .render_cost = 0.0003});
  const double light = pacer.lead();
  RunLoop(&pacer, display, {.seconds = 2, .start = 2, .render_cost = 0.0003, .gpu_cost = 0.002});
  const double heavy = pacer.lead();
  EXPECT_NEAR(heavy - light, 0.002, 0.0003);
  const int misses = pacer.missed_frames();
  std::vector<Shown> shown = RunLoop(
      &pacer, display, {.seconds = 2, .start = 4, .render_cost = 0.0003, .gpu_cost = 0.002});
  EXPECT_EQ(pacer.missed_frames(), misses);
  ExpectEveryRefresh(shown, display.period, 2);
  RunLoop(&pacer, display, {.seconds = 2, .start = 6, .render_cost = 0.0003});
  EXPECT_NEAR(pacer.lead(), light, 0.0003);
}

// A minute of play on a 165hz display whose compositor needs more than a refresh, with GPU time
// varying frame to frame and the whole system stalling every few seconds. The lead settles and
// doesn't creep up, and the only refreshes without a new frame are the stalls' own.
TEST(FramePacerTest, StaysSteadyThroughJitterAndStalls) {
  FramePacer pacer;
  pacer.SetRefreshRate(165);
  FakeDisplay display;
  display.period = 1.0 / 165;
  display.deadline = display.period + 0.001;
  LoopOptions o{.seconds = 2, .render_cost = 0.0004, .gpu_cost = 0.0008, .gpu_jitter = 0.0004};
  RunLoop(&pacer, display, o);
  const double settled = pacer.lead();
  EXPECT_LT(settled, display.deadline + 0.0004 + 0.0012 + 0.0008);
  const int repeats_before = pacer.repeated_refreshes();
  const int misses_before = pacer.missed_frames();
  int stalls = 0;
  o.start = 2;
  o.seconds = 60;
  o.stall_every = 4;
  o.stall_min = 0.010;
  o.stall_max = 0.030;
  o.stalls = &stalls;
  std::vector<Shown> shown = RunLoop(&pacer, display, o);
  EXPECT_GT(stalls, 10);
  EXPECT_LT(pacer.lead(), settled + 0.0006);
  // Each stall costs at most ceil(30ms / period) + 1 refreshes plus its drain.
  const int repeats = pacer.repeated_refreshes() - repeats_before;
  EXPECT_LE(repeats, stalls * 9);
  // Between stalls, every refresh has a new frame: count refresh gaps away from any stall.
  int gaps = 0;
  for (size_t i = 1; i < shown.size(); ++i) {
    gaps += shown[i].shown - shown[i - 1].shown > 1.5 * display.period ? 1 : 0;
  }
  EXPECT_LE(gaps, stalls * 2);
  std::printf("stalls %d, gaps %d, repeats %d, misses %d, drained %d, lead %.2fms -> %.2fms\n",
              stalls, gaps, repeats, pacer.missed_frames() - misses_before,
              pacer.drained_refreshes(), settled * 1000, pacer.lead() * 1000);
}

// With only 3 drawables, a lead over two refreshes would make every frame wait for one, and if
// that wait counted as the frame's cost the lead would grow until it hit its limit. It doesn't:
// the lead settles where frames need it and frames don't wait.
TEST(FramePacerTest, NoRunawayWhenDrawablesRunShort) {
  FramePacer pacer;
  pacer.SetRefreshRate(165);
  FakeDisplay display;
  display.period = 1.0 / 165;
  display.deadline = display.period + 0.002;
  LoopOptions o{.seconds = 3,
                .render_cost = 0.0005,
                .gpu_cost = 0.001,
                .gpu_jitter = 0.0005,
                .drawables = 3};
  RunLoop(&pacer, display, o);
  const double settled = pacer.lead();
  EXPECT_LT(settled, 2 * display.period);
  EXPECT_LT(pacer.cost_seconds(), 0.0025);
  const int waits = pacer.drawable_waits();
  const int misses = pacer.missed_frames();
  o.start = 3;
  o.seconds = 10;
  o.spike_time = 6;
  o.spike_cost = 0.03;
  std::vector<Shown> shown = RunLoop(&pacer, display, o);
  EXPECT_LT(pacer.lead(), settled + 0.0006);
  EXPECT_LT(pacer.cost_seconds(), 0.0025);
  // Only around the spike.
  EXPECT_LE(pacer.drawable_waits() - waits, 6);
  EXPECT_LE(pacer.missed_frames() - misses, 12);
  int gaps = 0;
  for (size_t i = 1; i < shown.size(); ++i) {
    gaps += shown[i].shown - shown[i - 1].shown > 1.5 * display.period ? 1 : 0;
  }
  EXPECT_LE(gaps, 3);
  std::printf("lead %.2fms, cost %.2fms, waits %d, misses %d, gaps %d\n", pacer.lead() * 1000,
              pacer.cost_seconds() * 1000, pacer.drawable_waits() - waits,
              pacer.missed_frames() - misses, gaps);
  // A second of heavy frames (a scenario loading) pushes the lead to its limit; afterwards it
  // comes back down instead of staying pinned by frames waiting for drawables.
  o.start = 13;
  o.seconds = 1;
  o.spike_time = -1;
  o.gpu_cost = 0.009;
  RunLoop(&pacer, display, o);
  o.start = 14;
  o.seconds = 4;
  o.gpu_cost = 0.001;
  RunLoop(&pacer, display, o);
  EXPECT_LT(pacer.lead(), settled + 0.0006);
  const int misses_after = pacer.missed_frames();
  shown = RunLoop(&pacer, display, {.seconds = 3, .start = 18, .render_cost = 0.0005,
                                    .gpu_cost = 0.001, .gpu_jitter = 0.0005, .drawables = 3});
  EXPECT_EQ(pacer.missed_frames(), misses_after);
  ExpectEveryRefresh(shown, display.period, 2);
}

// The renderer makes frames slower on purpose (more motion blur taps) and says so: the lead
// covers the new cost from the first slower frame on, instead of frames missing their refresh
// until the cost estimate catches up.
TEST(FramePacerTest, FramesQueuedBeforePacingDrain) {
  // Plain vsync before pacing (the menu) can leave two frames queued, so a drawable only comes
  // free at a refresh. A loop that blocks for it starts every frame late, and late starts can't
  // steer the lead: frames would stay queued behind each other for good. Waiting for the queue
  // instead gets every frame shown on its own refresh within a few refreshes.
  FramePacer pacer;
  pacer.SetRefreshRate(60);
  pacer.set_calibration_allowed(false);
  FakeDisplay display;
  std::vector<Shown> shown = RunLoop(&pacer,
                                     display,
                                     {.seconds = 2,
                                      .gpu_cost = 0.001,
                                      .drawables = 3,
                                      .queued_at_start = 2,
                                      .pass_queue = true});
  ASSERT_GT(shown.size(), 100u);
  const size_t settled = 2 + 6;
  for (size_t i = settled; i < shown.size(); ++i) {
    // From starting the frame to the screen: the lead, not the lead plus queued refreshes.
    EXPECT_LT(shown[i].shown - shown[i].begin, pacer.lead() + 0.001) << i;
  }
  ExpectEveryRefresh(shown, display.period, settled);
  EXPECT_EQ(pacer.drawable_waits(), 0);
}

TEST(FramePacerTest, LateReportsLeaveNoRefreshOut) {
  // Metal reports a shown frame a little after its refresh, so for a moment the renderer still
  // counts it as queued. When the lead is a little under a whole number of refreshes, frames start
  // in that moment: they must neither wait for the report nor leave a refresh out.
  for (double hz : {60.0, 165.0, 240.0}) {
    for (double delay : {0.0, 0.0005, 0.0015}) {
      FramePacer pacer;
      pacer.SetRefreshRate(hz);
      FakeDisplay display;
      int holds = -1;
      display.period = 1.0 / hz;
      // The lead (display part, its margin and the frame's cost) comes to a refresh less 0.5ms.
      display.deadline = display.period - 0.0025;
      std::vector<Shown> shown = RunLoop(&pacer,
                                         display,
                                         {.seconds = 3,
                                          .gpu_cost = 0.001,
                                          .drawables = 3,
                                          .pass_queue = true,
                                          .report_delay = delay,
                                          .holds_after_calibration = &holds});
      ASSERT_EQ(pacer.calibrations(), 1);
      ASSERT_GT(shown.size(), 100u);
      ASSERT_LT(pacer.lead(), display.period);
      ASSERT_GT(pacer.lead(), display.period - 0.0015);
      // After the calibration frames.
      const size_t settled = shown.size() / 2;
      ExpectEveryRefresh(shown, display.period, settled);
      for (size_t i = settled; i < shown.size(); ++i) {
        EXPECT_LT(shown[i].shown - shown[i].begin, pacer.lead() + 0.0002) << hz << " " << i;
      }
      EXPECT_EQ(pacer.queue_drains(), 0) << hz << "hz, report " << delay;
      // Calibration frames, paced unevenly, may wait for the queue; paced frames never.
      EXPECT_EQ(holds, 0) << hz << "hz, report " << delay;
      EXPECT_EQ(pacer.drawable_waits(), 0) << hz << "hz, report " << delay;
    }
  }
}

TEST(FramePacerTest, DisplayHiccupsDontRaiseTheLead) {
  // Now and then macOS composites the screen for a moment, and frames that had plenty of margin
  // are shown a refresh late. That says nothing about the display's part: the lead stays.
  for (double hz : {60.0, 165.0}) {
    FramePacer pacer;
    pacer.SetRefreshRate(hz);
    FakeDisplay display;
    display.period = 1.0 / hz;
    display.deadline = display.period - 0.0005;
    RunLoop(&pacer, display, {.seconds = 3, .gpu_cost = 0.001, .gpu_jitter = 0.0005, .drawables = 3});
    ASSERT_EQ(pacer.calibrations(), 1);
    const double settled = pacer.lead();
    const int missed_before = pacer.missed_frames();
    display.hiccup_every = 4.3;
    display.hiccup_length = 0.1;
    std::vector<Shown> shown = RunLoop(&pacer,
                                       display,
                                       {.seconds = 60,
                                        .start = 3,
                                        .gpu_cost = 0.001,
                                        .gpu_jitter = 0.0005,
                                        .drawables = 3});
    EXPECT_GT(pacer.missed_frames() - missed_before, 10) << hz;
    EXPECT_LT(pacer.lead(), settled + 0.0003) << hz;
    std::printf("%.0fhz: lead %.2fms -> %.2fms, %d missed in hiccups\n", hz, settled * 1000,
                pacer.lead() * 1000, pacer.missed_frames() - missed_before);
  }
}

TEST(FramePacerTest, AnnouncedCostChangeMissesNothing) {
  for (bool announce : {false, true}) {
    FramePacer pacer;
    pacer.SetRefreshRate(60);
    FakeDisplay display;
    display.deadline = 0.002;
    RunLoop(&pacer, display, {.seconds = 3, .gpu_cost = 0.001});
    const int misses = pacer.missed_frames();
    if (announce) {
      pacer.ExpectCost(pacer.cost_seconds() + 0.004, /*from_current_frame=*/false);
    }
    std::vector<Shown> shown =
        RunLoop(&pacer, display, {.seconds = 3, .start = 3, .gpu_cost = 0.005});
    if (announce) {
      EXPECT_EQ(pacer.missed_frames(), misses);
      ExpectEveryRefresh(shown, display.period, 2);
      EXPECT_NEAR(pacer.cost_seconds(), 0.0055, 0.0003);
    } else {
      // What announcing it prevents.
      EXPECT_GT(pacer.missed_frames(), misses);
    }
  }
}

// When the calibration ends, its frames still in flight (and the one being rendered) each take a
// refresh: the first paced frames go after them rather than queue behind them and miss.
TEST(FramePacerTest, FirstPacedFramesGoAfterTheCalibrationFrames) {
  FramePacer pacer;
  pacer.SetRefreshRate(60);
  FakeDisplay display;
  // A composited display: shown over a refresh after done, so several calibration frames are
  // still in flight when the calibration completes.
  display.deadline = 0.02;
  std::vector<Shown> shown =
      RunLoop(&pacer, display, {.seconds = 4, .render_cost = 0.003, .gpu_cost = 0.005});
  EXPECT_EQ(pacer.calibrations(), 1);
  EXPECT_EQ(pacer.missed_frames(), 0);
}

TEST(FramePacerTest, LearnsTheRealRefreshPeriod) {
  FramePacer pacer;
  pacer.SetRefreshRate(60);
  FakeDisplay display;
  // A "60hz" mode that really runs at 59.94hz.
  display.period = 1.0 / 59.94;
  RunLoop(&pacer, display, {.seconds = 10});
  EXPECT_NEAR(pacer.period(), display.period, 2e-6);
  std::vector<Shown> shown = RunLoop(&pacer, display, {.seconds = 2, .start = 10});
  ExpectEveryRefresh(shown, display.period, 2);
}

TEST(FramePacerTest, WithoutDisplayTimesPresentsOncePerPeriod) {
  FramePacer pacer;
  pacer.SetRefreshRate(100);
  FakeDisplay display;
  display.period = 0.01;
  std::vector<Shown> shown = RunLoop(&pacer, display, {.seconds = 1, .report = false});
  EXPECT_FALSE(pacer.has_phase());
  for (size_t i = 1; i < shown.size(); ++i) {
    EXPECT_GE(shown[i].present - shown[i - 1].present, 0.00995 - 2e-4);
  }
  EXPECT_NEAR((double)shown.size(), 100, 3);
}

}  // namespace
}  // namespace aim

namespace aim {
namespace {

TEST(RefreshLockedCadenceTest, FramesPerRefresh) {
  EXPECT_EQ(RefreshLockedCadence::FramesPerRefresh(240, 1 / 60.0), 4);
  // A display a little faster than nominal still gets 4 (a cap near a multiple is what drifts).
  EXPECT_EQ(RefreshLockedCadence::FramesPerRefresh(240, 1 / 60.3), 4);
  EXPECT_EQ(RefreshLockedCadence::FramesPerRefresh(240, 1 / 59.94), 4);
  EXPECT_EQ(RefreshLockedCadence::FramesPerRefresh(144, 1 / 60.0), 2);
  EXPECT_EQ(RefreshLockedCadence::FramesPerRefresh(144, 1 / 144.0), 1);
  EXPECT_EQ(RefreshLockedCadence::FramesPerRefresh(30, 1 / 60.0), 1);
  EXPECT_EQ(RefreshLockedCadence::FramesPerRefresh(1000, 1 / 60.0), 17);
  EXPECT_EQ(RefreshLockedCadence::FramesPerRefresh(0, 1 / 60.0), 1);
}

TEST(RefreshLockedCadenceTest, ScanlineSyncFramesPerRefresh) {
  // One frame per 2.5 ms at most, and never above the cap.
  EXPECT_EQ(RefreshLockedCadence::ScanlineSyncFramesPerRefresh(2000, 1 / 60.0), 6);
  EXPECT_EQ(RefreshLockedCadence::ScanlineSyncFramesPerRefresh(2000, 1 / 165.0), 2);
  EXPECT_EQ(RefreshLockedCadence::ScanlineSyncFramesPerRefresh(2000, 1 / 360.0), 1);
  EXPECT_EQ(RefreshLockedCadence::ScanlineSyncFramesPerRefresh(240, 1 / 60.0), 4);
  EXPECT_EQ(RefreshLockedCadence::ScanlineSyncFramesPerRefresh(60, 1 / 60.0), 1);
  EXPECT_EQ(RefreshLockedCadence::ScanlineSyncFramesPerRefresh(0, 1 / 60.0), 1);
}

TEST(RefreshLockedCadenceTest, IsRefreshSlot) {
  // Six slots per refresh: only the one on the refresh (allowing for scheduling jitter).
  EXPECT_TRUE(RefreshLockedCadence::IsRefreshSlot(0.0, 6));
  EXPECT_TRUE(RefreshLockedCadence::IsRefreshSlot(3.01, 6));
  EXPECT_TRUE(RefreshLockedCadence::IsRefreshSlot(-0.99, 6));
  EXPECT_FALSE(RefreshLockedCadence::IsRefreshSlot(1.0 / 6, 6));
  EXPECT_FALSE(RefreshLockedCadence::IsRefreshSlot(2.0 + 5.0 / 6, 6));
  EXPECT_FALSE(RefreshLockedCadence::IsRefreshSlot(0.5, 2));
  // One per refresh: every slot is a refresh's.
  EXPECT_TRUE(RefreshLockedCadence::IsRefreshSlot(0.4, 1));
}

// Uncentered slots at six per refresh: exactly one of each refresh's six is a refresh slot.
TEST(RefreshLockedCadenceTest, ScanlineSyncShowsOneFramePerRefresh) {
  const double period = 1 / 60.0, vsync = 0.25, lead = 0.0026;
  const int n = RefreshLockedCadence::ScanlineSyncFramesPerRefresh(2000, period);
  RefreshLockedCadence cadence;
  int shown = 0, started = 0;
  for (double now = 1.0; now < 2.0; now += 10e-6) {
    if (cadence.ShouldStart(now, vsync, period, n, lead, /*centered=*/false)) {
      ++started;
      const double phase = (cadence.last_slot() + lead - vsync) / period;
      if (RefreshLockedCadence::IsRefreshSlot(phase, n)) {
        ++shown;
        // Shown frames start `lead` before a refresh, so they reach the screen on it.
        EXPECT_NEAR(phase, std::round(phase), 1e-6);
      }
    }
  }
  EXPECT_NEAR(shown, 60, 1);
  EXPECT_NEAR(started, 360, 1);
}

// Polls like the main loop (every 10us) for many refreshes and returns the start times.
std::vector<double> RunCadence(double period, double vsync, int n, double lead, bool centered,
                               double seconds, double poll = 10e-6) {
  RefreshLockedCadence cadence;
  std::vector<double> starts;
  for (double t = 0; t < seconds; t += poll) {
    // The display clock reports the next refresh, updated once per refresh.
    double reported = vsync + (std::floor((t - vsync) / period) + 1) * period;
    if (cadence.ShouldStart(t, reported, period, n, lead, centered)) {
      starts.push_back(t);
    }
  }
  return starts;
}

TEST(RefreshLockedCadenceTest, CentredSlotsKeepTheMiddleBetweenTwo) {
  const double period = 1 / 60.0;
  for (int n : {4, 5, 7, 8}) {
    std::vector<double> starts = RunCadence(period, 0, n, 0, /*centered=*/true, 1.0);
    ASSERT_GT(starts.size(), 10u);
    // Where in the refresh each frame starts (lead 0: where it reaches the screen), in slots:
    // the middle of the refresh, n / 2 slots in, is always halfway between two of them.
    for (size_t i = 2; i < starts.size(); ++i) {
      double phase = std::fmod(starts[i], period) / period * n;
      double middle = 0.5 * n;
      double from_middle = std::abs(phase - middle);
      from_middle -= std::floor(from_middle);
      EXPECT_NEAR(from_middle, 0.5, 0.01) << "n " << n << " frame " << i;
    }
  }
}

TEST(RefreshLockedCadenceTest, ExactlyNFramesPerRefreshAtFixedPhases) {
  const double period = 1 / 60.002;
  const double vsync = 0.0031;
  const int n = 4;
  const double lead = 0.0005;
  std::vector<double> starts = RunCadence(period, vsync, n, lead, /*centered=*/true, 10.0);
  // 10 s at 60.002 Hz, 4 per refresh.
  EXPECT_NEAR((double)starts.size(), 10.0 * 60.002 * 4, 2);
  // The very first frame starts at once (for the slot already past); every later one is on the
  // grid.
  for (size_t i = 2; i < starts.size(); ++i) {
    EXPECT_NEAR(starts[i] - starts[i - 1], period / n, 11e-6) << i;
  }
  // Every start is within a poll of its slot: (k + 0.5) / 4 through a refresh, minus the lead.
  for (size_t i = 1; i < starts.size(); ++i) {
    double x = (starts[i] + lead - vsync) / (period / n) - 0.5;
    EXPECT_NEAR(x - std::round(x), 0.0, 11e-6 / (period / n) + 1e-9);
  }
}

TEST(RefreshLockedCadenceTest, PacedSlotsIncludeThePresent) {
  // Not centered: slots at k / n through the refresh minus the lead, so the slot just before
  // each refresh starts exactly `lead` before it (where the pacer presents).
  const double period = 1 / 60.0;
  const double lead = 0.003;
  std::vector<double> starts = RunCadence(period, 0, 4, lead, /*centered=*/false, 1.0);
  int at_present = 0;
  for (double t : starts) {
    double to_refresh = std::ceil(t / period) * period - t;
    if (std::abs(to_refresh - lead) < 11e-6) {
      ++at_present;
    }
  }
  EXPECT_NEAR(at_present, 60, 1);
}

TEST(RefreshLockedCadenceTest, NoDriftAgainstTheDisplay) {
  // The old cap (render when the last frame is over 1 / (fps + 1) old) drifts against a 60 Hz
  // display; locked frames keep the same phase for minutes.
  const double period = 1 / 60.002;
  std::vector<double> starts = RunCadence(period, 0, 4, 0.0005, true, 120.0, 25e-6);
  // Phase within a slot (a quarter refresh): the same at the start and two minutes later.
  auto phase = [&](double t) {
    double x = t / (period / 4);
    return x - std::floor(x);
  };
  EXPECT_NEAR(phase(starts[4]), phase(starts[starts.size() - 4]), 26e-6 / (period / 4));
}

TEST(RefreshLockedCadenceTest, LateLoopTakesTheLatestSlotOnce) {
  RefreshLockedCadence cadence;
  const double period = 0.016;
  EXPECT_TRUE(cadence.ShouldStart(0.0021, 0.0, period, 4, 0, true));   // slot 0.002
  EXPECT_FALSE(cadence.ShouldStart(0.0030, 0.0, period, 4, 0, true));
  // A 10 ms stall: one frame for the latest slot (0.010), not a burst for the missed ones.
  EXPECT_TRUE(cadence.ShouldStart(0.0125, 0.0, period, 4, 0, true));
  EXPECT_FALSE(cadence.ShouldStart(0.0126, 0.0, period, 4, 0, true));
  EXPECT_NEAR(cadence.last_slot(), 0.010, 1e-12);
  // A refresh time in the future works the same.
  EXPECT_TRUE(cadence.ShouldStart(0.0141, 0.016, period, 4, 0, true));
}

// A display that takes `capacity` frames per refresh from a layer: started faster, frames start
// only as drawables come back and nearly all of them wait; started a little under it, some wait;
// well under it, almost none.
struct FakeDrawables {
  double period = 1 / 60.0;
  double capacity = 6.4;
  // Every `pause_every` seconds the display pauses for `pause_seconds`, a refresh per frame.
  double pause_every = 0;
  double pause_seconds = 0;
  // Every `stall_every` seconds it stalls for `stall_seconds`: frames start at 2.3 per refresh
  // whatever the limit, and nearly all of them wait (less than half a refresh each).
  double stall_every = 0;
  double stall_seconds = 0;
  double stall_offset = 0;
  // Within `crowded_margin` frames per refresh of the capacity (but not within 0.6), this share
  // of frames waits: more than at a good limit, but not many.
  double crowded_margin = 0;
  double crowded_share = 0.08;
  std::mt19937 rng{7};
  double now = 0;
  // Frames run at each frames-per-refresh, and how often the limit went up.
  std::vector<int> frames_at = std::vector<int>(64, 0);
  int raises = 0;

  void Run(DrawableRateLimit* limit, int cap_per_refresh, double seconds) {
    std::uniform_real_distribution<double> u(0, 1);
    const double end = now + seconds;
    while (now < end) {
      if (pause_every > 0 && std::fmod(now, pause_every) < pause_seconds) {
        now += period;
        limit->OnFrame(now, period, period);
        continue;
      }
      const int before = limit->limit();
      const int k = before > 0 ? std::min(cap_per_refresh, before) : cap_per_refresh;
      frames_at[std::min(k, 63)]++;
      double rate = k;
      double wait_share = 0.01;
      double wait_seconds = 0.0015;
      if (stall_every > 0 && std::fmod(now + stall_offset, stall_every) < stall_seconds) {
        rate = std::min<double>(k, 2.3);
        wait_share = 0.9;
        wait_seconds = 0.4 * period;
      } else if (k > capacity) {
        rate = capacity;
        wait_share = 0.9;
      } else if (capacity - k < 0.6) {
        wait_share = 0.15;
      } else if (capacity - k < crowded_margin) {
        wait_share = crowded_share;
      }
      now += period / rate;
      const double wait = u(rng) < wait_share ? wait_seconds : 0.00002;
      limit->OnFrame(now, wait, period);
      if (limit->limit() > before && before > 0) {
        raises++;
      }
    }
  }

  double ShareAt(int k) const {
    int total = 0;
    for (int n : frames_at) {
      total += n;
    }
    return total > 0 ? (double)frames_at[k] / total : 0;
  }
};

TEST(DrawableRateLimitTest, StartsUnlimited) {
  DrawableRateLimit limit;
  EXPECT_EQ(limit.limit(), 0);
}

TEST(DrawableRateLimitTest, DropsAtOnceToTheRateTheDisplayTakes) {
  DrawableRateLimit limit;
  FakeDrawables display;
  // A 2000 fps cap: 33 frames per refresh. A second of it is enough.
  display.Run(&limit, 33, 1.1);
  EXPECT_EQ(limit.limit(), 6);
}

TEST(DrawableRateLimitTest, StaysJustUnderTheDisplayAndRarelyTriesMore) {
  DrawableRateLimit limit;
  FakeDrawables display;
  display.capacity = 6.7;
  display.Run(&limit, 33, 120);
  EXPECT_GE(limit.limit(), 6);
  EXPECT_LE(limit.limit(), 7);
  // Tries of 7 fail and come further apart each time: 4 s, then 8, 16, 32 (and 32 after that).
  EXPECT_GE(display.raises, 3);
  EXPECT_LE(display.raises, 7);
  EXPECT_GT(display.ShareAt(6), 0.9);
}

TEST(DrawableRateLimitTest, StepsDownWhenManyFramesWait) {
  DrawableRateLimit limit;
  FakeDrawables display;
  // 7 per refresh (a 420 fps cap) on a display that takes 7.3: some frames wait at 7.
  display.capacity = 7.3;
  // Mostly 6, with tries of 7 now and then (less and less often, and none for longer than the
  // judging takes).
  display.Run(&limit, 7, 60);
  EXPECT_GT(display.ShareAt(6), 0.7);
}

TEST(DrawableRateLimitTest, TriesMoreAfterACleanSpell) {
  DrawableRateLimit limit;
  FakeDrawables display;
  display.Run(&limit, 33, 1.5);
  ASSERT_EQ(limit.limit(), 6);
  // The display got faster (the first measurement caught it slow).
  display.capacity = 8.8;
  display.Run(&limit, 33, 30);
  EXPECT_EQ(limit.limit(), 8);
}

TEST(DrawableRateLimitTest, LeavesALimitWhereAFewMoreFramesWait) {
  DrawableRateLimit limit;
  FakeDrawables display;
  // The first measure is 8, where 8% of frames wait (not many, but more than at 7).
  display.capacity = 8.7;
  display.crowded_margin = 1.0;
  display.Run(&limit, 33, 1.5);
  EXPECT_EQ(limit.limit(), 8);
  // Judged after a few seconds, and 7 after a few more (fewer wait there).
  display.Run(&limit, 33, 9);
  EXPECT_EQ(limit.limit(), 7);
  // Tries of 8 come back to 7, and less and less often.
  display.frames_at.assign(64, 0);
  display.raises = 0;
  display.Run(&limit, 33, 120);
  EXPECT_GT(display.ShareAt(7), 0.75);
  EXPECT_LE(display.raises, 4);
}

TEST(DrawableRateLimitTest, FewerFramesOnlyIfFewerWait) {
  DrawableRateLimit limit;
  FakeDrawables display;
  // 8% of frames wait at any limit the display keeps up with (another app keeps it busy): fewer
  // frames would not help, so after a look at one fewer the limit stays at what the display takes.
  display.capacity = 8.7;
  display.crowded_margin = 100;
  display.Run(&limit, 33, 60);
  EXPECT_EQ(limit.limit(), 8);
  EXPECT_GT(display.ShareAt(8), 0.85);
  EXPECT_EQ(display.ShareAt(6), 0);
}

TEST(DrawableRateLimitTest, NoLimitWhileTheCapKeepsFramesFew) {
  DrawableRateLimit limit;
  FakeDrawables display;
  // 4 per refresh (a 240 fps cap): nothing waits, nothing to limit.
  display.Run(&limit, 4, 30);
  EXPECT_EQ(limit.limit(), 0);
}

TEST(DrawableRateLimitTest, DisplayPausesCountForNothing) {
  DrawableRateLimit limit;
  FakeDrawables display;
  display.capacity = 6.7;
  display.Run(&limit, 33, 1.5);
  ASSERT_EQ(limit.limit(), 6);
  // Half a second of a frame per refresh, every 2 seconds.
  display.pause_every = 2;
  display.pause_seconds = 0.5;
  display.Run(&limit, 33, 60);
  EXPECT_GE(limit.limit(), 6);
  EXPECT_GT(display.ShareAt(6), 0.9);
}

TEST(DrawableRateLimitTest, ComesBackAfterAFlick) {
  DrawableRateLimit limit;
  FakeDrawables display;
  display.capacity = 6.7;
  display.Run(&limit, 33, 5);
  ASSERT_EQ(limit.limit(), 6);
  // A flick: the blur's extra samples make frames slower for a second.
  display.capacity = 4.6;
  display.Run(&limit, 33, 1);
  EXPECT_LE(limit.limit(), 4);
  // Back to 6 within a few clean seconds, not one step per try.
  display.capacity = 6.7;
  display.Run(&limit, 33, 3);
  EXPECT_EQ(limit.limit(), 6);
  display.Run(&limit, 33, 20);
  EXPECT_EQ(limit.limit(), 6);
}

TEST(DrawableRateLimitTest, StallsDontLowerTheLimit) {
  DrawableRateLimit limit;
  FakeDrawables display;
  display.capacity = 6.7;
  display.Run(&limit, 33, 5);
  ASSERT_EQ(limit.limit(), 6);
  // Three quarters of a second of stall every 3 seconds.
  display.stall_every = 3;
  display.stall_seconds = 0.75;
  display.stall_offset = 1.3;
  display.Run(&limit, 33, 60);
  EXPECT_EQ(limit.limit(), 6);
  EXPECT_GT(display.ShareAt(6), 0.85);
}

TEST(DrawableRateLimitTest, AStallCantSetTheFirstMeasure) {
  DrawableRateLimit limit;
  FakeDrawables display;
  // The first quarter second is a stall.
  display.stall_every = 1000;
  display.stall_seconds = 0.3;
  display.Run(&limit, 33, 1.5);
  EXPECT_EQ(limit.limit(), 6);
}

TEST(DrawableRateLimitTest, AnotherDisplayStartsOver) {
  DrawableRateLimit limit;
  FakeDrawables display;
  display.Run(&limit, 33, 1.5);
  ASSERT_EQ(limit.limit(), 6);
  // A 165 Hz display that takes 2.4 frames per refresh.
  display.period = 1 / 165.0;
  display.capacity = 2.4;
  display.Run(&limit, 33, 1.5);
  EXPECT_EQ(limit.limit(), 2);
  // Some frames wait at 2 there, but 1 per refresh would cost more than it saves.
  display.Run(&limit, 33, 30);
  EXPECT_EQ(limit.limit(), 2);
}

TEST(DrawableRateLimitTest, StepsDownOnlyWhileStepsAreSmall) {
  DrawableRateLimit limit;
  FakeDrawables display;
  // Too few frames per refresh to give one up for a few waits: stays at 3.
  display.capacity = 3.3;
  display.Run(&limit, 3, 10);
  EXPECT_EQ(limit.limit(), 0);
  // But a display that can't keep up at all still sets the limit.
  display.capacity = 2.5;
  display.Run(&limit, 3, 1.5);
  EXPECT_EQ(limit.limit(), 2);
}

TEST(DrawableRateLimitTest, ABreakIsNotAWindow) {
  DrawableRateLimit limit;
  FakeDrawables display;
  display.Run(&limit, 33, 1.5);
  ASSERT_EQ(limit.limit(), 6);
  // A menu for 5 seconds: no frames. The next frame alone says nothing.
  display.now += 5;
  limit.OnFrame(display.now, 0.0015, display.period);
  EXPECT_EQ(limit.limit(), 6);
}

}  // namespace
}  // namespace aim
