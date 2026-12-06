#include "aim/graphics/motion_blur.h"

#include <cmath>
#include <random>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

using namespace aim;

namespace {

constexpr double kRefresh = 1.0 / 60.0;
constexpr double kShutter = kRefresh;

// Replays the slot bookkeeping the GPU does and reports, for the latest frame, the weight every
// piece of time ends up with in the composite.
class TimelineSimulator {
 public:
  struct Piece {
    double start, end;  // Seconds.
    int slot;
    float weight;
  };

  explicit TimelineSimulator(double shutter = kShutter, double refresh = kRefresh)
      : shutter_(shutter), refresh_(refresh) {}

  void SetSliverCells(double cells) {
    timeline_.SetSliverCells(cells);
  }

  void SetFrameCadence(int frames_per_refresh) {
    timeline_.SetFrameCadence(frames_per_refresh);
  }

  MotionBlurTimeline::FramePlan Add(double time, float rotation_degrees = 0) {
    auto plan = timeline_.AddFrame(time, shutter_, refresh_, rotation_degrees);
    const double previous = has_previous_ ? previous_ : time;
    for (int i = 0; i < plan.num_segments; ++i) {
      const auto& segment = plan.segments[i];
      if (segment.clear_slot) {
        // Everything previously accumulated into this slot is gone.
        for (Piece& p : pieces_) {
          if (p.slot == segment.slot) {
            p.slot = -1;
          }
        }
      }
      double start = previous + segment.begin * (time - previous);
      double end = previous + segment.end * (time - previous);
      if (plan.reset) {
        start = time - shutter_;
        end = time;
      }
      pieces_.push_back({start, end, segment.slot, segment.weight});
    }
    previous_ = time;
    has_previous_ = true;
    last_plan_ = plan;
    return plan;
  }

  // Sum of slot weight * slot alpha: 1 when the window is completely covered.
  double Coverage() const {
    double total = 0;
    for (const Piece& p : pieces_) {
      if (p.slot >= 0) {
        total += last_plan_.slot_weights[p.slot] * p.weight;
      }
    }
    return total;
  }

  // Normalized composite weight density (per second, integrating to 1) of the moment `age`
  // seconds before the latest frame.
  double KernelAt(double age) const {
    const double t = previous_ - age;
    const double coverage = Coverage();
    for (const Piece& p : pieces_) {
      if (p.slot >= 0 && p.start < t && t <= p.end) {
        return last_plan_.slot_weights[p.slot] / (coverage * shutter_);
      }
    }
    return 0;
  }

  const std::vector<Piece>& pieces() const {
    return pieces_;
  }

 private:
  double shutter_;
  double refresh_;
  MotionBlurTimeline timeline_;
  std::vector<Piece> pieces_;
  MotionBlurTimeline::FramePlan last_plan_;
  double previous_ = 0;
  bool has_previous_ = false;
};

void ExpectFullCoverageForFrameTimes(const std::vector<double>& frame_seconds,
                                     double shutter = kShutter,
                                     double sliver_cells = 0) {
  TimelineSimulator sim(shutter);
  sim.SetSliverCells(sliver_cells);
  double t = 10.0;
  for (size_t i = 0; i < frame_seconds.size(); ++i) {
    t += frame_seconds[i];
    auto plan = sim.Add(t);
    ASSERT_LE(plan.num_segments, MotionBlurTimeline::kMaxSegments);
    if (t - 10.0 > 2 * shutter) {
      ASSERT_NEAR(sim.Coverage(), 1.0, 1e-4) << "frame " << i;
    }
  }
}

}  // namespace

TEST(MotionBlurTimelineTest, FirstFrameIsShownAlone) {
  TimelineSimulator sim;
  auto plan = sim.Add(1.0);
  EXPECT_TRUE(plan.reset);
  ASSERT_EQ(plan.num_segments, 1);
  EXPECT_TRUE(plan.segments[0].clear_slot);
  EXPECT_FLOAT_EQ(plan.segments[0].begin, 1.0f);
  EXPECT_FLOAT_EQ(plan.segments[0].end, 1.0f);
  EXPECT_NEAR(sim.Coverage(), 1.0, 1e-6);
}

TEST(MotionBlurTimelineTest, CellsDivideTheRefreshPeriod) {
  for (double strength : {0.1, 0.25, 0.5, 0.7, 1.0, 1.2, 1.5, 2.0, 2.5, 3.0, 4.0}) {
    SCOPED_TRACE(strength);
    const double cell = MotionBlurTimeline::CellSeconds(strength * kRefresh, kRefresh);
    const double per_refresh = kRefresh / cell;
    EXPECT_NEAR(per_refresh, std::round(per_refresh), 1e-9);
    EXPECT_LE(strength * kRefresh / cell, MotionBlurTimeline::kNumBuckets + 1e-9);
  }
}

TEST(MotionBlurTimelineTest, WindowIsAlwaysExactlyCovered) {
  for (double strength : {0.3, 1.0, 1.5, 3.0}) {
    for (double fps : {30.0, 59.9, 60.0, 61.0, 120.0, 144.0, 239.0, 240.0, 500.0, 1000.0, 2000.0}) {
      SCOPED_TRACE(testing::Message() << "strength " << strength << " fps " << fps);
      ExpectFullCoverageForFrameTimes(std::vector<double>(3000, 1.0 / fps), strength * kRefresh);
    }
  }
}

TEST(MotionBlurTimelineTest, WindowIsCoveredWithJitteryFrameTimes) {
  for (unsigned seed : {1234u, 7u, 99u, 2024u}) {
    for (auto [lo, hi] : {std::pair{150.0, 3000.0}, std::pair{20.0, 5000.0}, std::pair{50.0, 300.0}}) {
      SCOPED_TRACE(testing::Message() << "seed " << seed << " fps " << lo << "-" << hi);
      std::mt19937 rng(seed);
      // Log uniform: frame rates spread evenly across orders of magnitude.
      std::uniform_real_distribution<double> log_fps(std::log(lo), std::log(hi));
      std::vector<double> times;
      for (int i = 0; i < 20000; ++i) {
        times.push_back(1.0 / std::exp(log_fps(rng)));
      }
      ExpectFullCoverageForFrameTimes(times);
    }
  }
}

TEST(MotionBlurTimelineTest, EveryDisplayedFrameGetsTheSameKernel) {
  // Uncapped, jittery frame times, with a frame landing on every refresh (the one the display
  // shows). The temporal kernel of every shown image must be identical, or the tail of a streak
  // shimmers from one refresh to the next.
  for (double strength : {1.0, 1.5, 0.6}) {
    for (double phase : {0.0, 0.37, 0.81}) {
      SCOPED_TRACE(testing::Message() << "strength " << strength << " phase " << phase);
      TimelineSimulator sim(strength * kRefresh);
      std::mt19937 rng(11);
      std::uniform_real_distribution<double> dt(0.0002, 0.0011);
      double t = 5.0;
      double next_display = 5.1 + phase * kRefresh;
      std::vector<std::vector<double>> kernels;
      while (kernels.size() < 12) {
        double step = dt(rng);
        bool display = t + step >= next_display;
        t = display ? next_display : t + step;
        sim.Add(t);
        if (display) {
          std::vector<double> kernel;
          for (int i = 0; i < 400; ++i) {
            kernel.push_back(sim.KernelAt((i + 0.5) / 400.0 * 1.3 * strength * kRefresh));
          }
          kernels.push_back(kernel);
          next_display += kRefresh;
        }
      }
      for (size_t k = 1; k < kernels.size(); ++k) {
        for (size_t i = 0; i < kernels[k].size(); ++i) {
          ASSERT_NEAR(kernels[k][i], kernels[0][i], 2e-3 * kernels[0][0]) << "display " << k << " sample " << i;
        }
      }
    }
  }
}

TEST(MotionBlurTimelineTest, HighFrameRateIsABoxFilterOverTheShutter) {
  TimelineSimulator sim;
  const double dt = 1.0 / 1600.0;
  double t = 5.0;
  for (int i = 0; i < 1000; ++i) {
    t += dt;
    sim.Add(t);
  }
  const double cell = MotionBlurTimeline::CellSeconds(kShutter, kRefresh);
  const double full = 1.0 / kShutter;
  for (double age = 0; age < 2 * kShutter; age += kShutter / 97) {
    if (age < kShutter - cell) {
      // Fully inside the window: every moment counts equally.
      EXPECT_NEAR(sim.KernelAt(age), full, full * 1e-3) << "age " << age;
    } else if (age > kShutter + cell) {
      EXPECT_EQ(sim.KernelAt(age), 0) << "age " << age;
    } else {
      // The trailing edge fades out over at most one cell.
      EXPECT_LE(sim.KernelAt(age), full * (1 + 1e-3));
    }
  }
}

TEST(MotionBlurTimelineTest, SlowFramesStandAloneAndAreFullySmeared) {
  // At the refresh rate there is one sub-frame per shutter: blending older frames would only
  // create a double image, so the frame must stand alone and be smeared over its whole interval,
  // in one piece (one full screen pass, not one per cell).
  TimelineSimulator sim;
  double t = 3.0;
  MotionBlurTimeline::FramePlan plan;
  for (int i = 0; i < 100; ++i) {
    t += kShutter;
    plan = sim.Add(t);
  }
  ASSERT_EQ(plan.num_segments, 1);
  EXPECT_TRUE(plan.segments[0].clear_slot);
  EXPECT_NEAR(plan.segments[0].begin, 0.0f, 1e-4);
  EXPECT_NEAR(plan.segments[plan.num_segments - 1].end, 1.0f, 1e-6);
  float total = 0;
  for (int i = 0; i < plan.num_segments; ++i) {
    total += plan.segments[i].weight;
    if (i > 0) {
      EXPECT_FLOAT_EQ(plan.segments[i].begin, plan.segments[i - 1].end);
    }
  }
  EXPECT_NEAR(total, 1.0f, 1e-5);
  EXPECT_NEAR(sim.Coverage(), 1.0, 1e-5);
  // Only this frame's pieces carry weight.
  double this_frame = 0;
  for (const auto& p : sim.pieces()) {
    if (p.slot >= 0 && p.end > t - kShutter + 1e-9) {
      this_frame += p.weight;
    }
  }
  EXPECT_NEAR(this_frame, 1.0, 1e-5);
}

TEST(MotionBlurTimelineTest, SteadyFrameRatesLockTheGridForAnExactBox) {
  // Vsync (60 fps) and a frame cap (120 fps) at an arbitrary phase, with timer jitter. Once
  // locked, cell boundaries sit on frame boundaries and the window is exactly the last shutter.
  for (double fps : {60.0, 120.0, 240.0}) {
    for (double phase : {0.0013, 0.0071}) {
      SCOPED_TRACE(testing::Message() << "fps " << fps << " phase " << phase);
      TimelineSimulator sim;
      std::mt19937 rng(5);
      std::uniform_real_distribution<double> jitter(-0.00005, 0.00005);
      const double base = 3.0 + phase;
      for (int i = 1; i <= 400; ++i) {
        sim.Add(base + i / fps + jitter(rng));
      }
      const double full = 1.0 / kShutter;
      // Inside the window, away from the jittered boundary at its start.
      for (double age = 0.0002; age < kShutter - 0.0004; age += kShutter / 53) {
        EXPECT_NEAR(sim.KernelAt(age), full, full * 0.02) << "age " << age;
      }
      for (double age = kShutter + 0.0004; age < 2 * kShutter; age += kShutter / 53) {
        EXPECT_NEAR(sim.KernelAt(age), 0.0, full * 0.02) << "age " << age;
      }
    }
  }
}

TEST(MotionBlurTimelineTest, FramesSlowerThanTheDisplayExposeTheirWholeInterval) {
  // 30 fps on 60hz: every frame stays on screen for two refreshes. A full shutter shows all the
  // motion since the previous frame (no gap between streaks), as one piece.
  for (double shutter_refreshes : {1.0, 2.0, 3.0}) {
    SCOPED_TRACE(testing::Message() << "shutter " << shutter_refreshes);
    TimelineSimulator sim(shutter_refreshes * kRefresh);
    double t = 3.0;
    MotionBlurTimeline::FramePlan plan;
    for (int i = 0; i < 100; ++i) {
      t += shutter_refreshes < 2 ? 1.0 / 30.0 : 1.0 / 15.0;
      plan = sim.Add(t);
    }
    ASSERT_EQ(plan.num_segments, 1);
    EXPECT_NEAR(plan.segments[0].begin, 0.0f, 1e-4);
    EXPECT_NEAR(plan.segments[0].end, 1.0f, 1e-6);
    EXPECT_NEAR(sim.Coverage(), 1.0, 1e-5);
  }
}

TEST(MotionBlurTimelineTest, ShortShuttersExposeTheSameShareOfSlowFrames) {
  // Half a refresh is half of what a frame shows while it is on screen, at any frame rate.
  TimelineSimulator sim(0.5 * kRefresh);
  double t = 3.0;
  MotionBlurTimeline::FramePlan plan;
  for (int i = 0; i < 100; ++i) {
    t += 1.0 / 30.0;
    plan = sim.Add(t);
  }
  ASSERT_EQ(plan.num_segments, 1);
  EXPECT_NEAR(plan.segments[0].begin, 0.5f, 1e-4);
  EXPECT_NEAR(sim.Coverage(), 1.0, 1e-5);
}

TEST(MotionBlurTimelineTest, MissedRefreshIsExposedWhole) {
  // Vsync at 60hz with one frame late by a refresh: the late frame carries the motion of both.
  TimelineSimulator sim;
  double t = 3.0;
  for (int i = 0; i < 100; ++i) {
    t += kRefresh;
    sim.Add(t);
  }
  t += 2 * kRefresh;
  auto plan = sim.Add(t);
  ASSERT_EQ(plan.num_segments, 1);
  EXPECT_NEAR(plan.segments[0].begin, 0.0f, 1e-4);
  EXPECT_NEAR(sim.Coverage(), 1.0, 1e-5);
  // And the next, on time again, is a normal one-refresh frame.
  t += kRefresh;
  plan = sim.Add(t);
  ASSERT_EQ(plan.num_segments, 1);
  EXPECT_NEAR(plan.segments[0].begin, 0.0f, 1e-4);
  EXPECT_NEAR(sim.Coverage(), 1.0, 1e-5);
}

TEST(MotionBlurTimelineTest, WindowIsCoveredAcrossFrameRatesAroundTheRefresh) {
  // Frame times wandering from well above to well below the refresh rate, with jitter.
  std::mt19937 rng(11);
  std::uniform_real_distribution<double> frame(0.002, 0.045);
  std::vector<double> times;
  for (int i = 0; i < 3000; ++i) {
    times.push_back(frame(rng));
  }
  ExpectFullCoverageForFrameTimes(times);
  ExpectFullCoverageForFrameTimes(times, 0.5 * kShutter);
  ExpectFullCoverageForFrameTimes(times, 2.5 * kShutter);
}

TEST(MotionBlurTimelineTest, LongGapResetsHistory) {
  TimelineSimulator sim;
  double t = 1.0;
  for (int i = 0; i < 100; ++i) {
    t += 0.001;
    sim.Add(t);
  }
  auto plan = sim.Add(t + 1.0);
  EXPECT_TRUE(plan.reset);
  EXPECT_NEAR(sim.Coverage(), 1.0, 1e-6);
}

TEST(MotionBlurTimelineTest, CameraSnapResetsHistory) {
  TimelineSimulator sim;
  double t = 1.0;
  for (int i = 0; i < 100; ++i) {
    t += 0.001;
    sim.Add(t, 0.5f);
  }
  auto plan = sim.Add(t + 0.001, 90.0f);
  EXPECT_TRUE(plan.reset);
  ASSERT_EQ(plan.num_segments, 1);
  EXPECT_FLOAT_EQ(plan.segments[0].begin, 1.0f);
  EXPECT_NEAR(sim.Coverage(), 1.0, 1e-6);
}

TEST(MotionBlurTimelineTest, ShutterChangesKeepCoverage) {
  MotionBlurTimeline timeline;
  double t = 1.0;
  std::array<double, MotionBlurTimeline::kNumSlots> alpha{};
  for (int i = 0; i < 6000; ++i) {
    t += 0.0007;
    // Both shutters use the same cells, so history survives the change.
    double shutter = (i / 1000) % 2 == 0 ? kShutter : kShutter * 0.8;
    auto plan = timeline.AddFrame(t, shutter, kRefresh, 0);
    for (int k = 0; k < plan.num_segments; ++k) {
      const auto& segment = plan.segments[k];
      if (segment.clear_slot) {
        alpha[segment.slot] = 0;
      }
      alpha[segment.slot] += segment.weight * shutter;  // In seconds.
    }
    double covered = 0;
    for (int s = 0; s < MotionBlurTimeline::kNumSlots; ++s) {
      covered += plan.slot_weights[s] * alpha[s];
    }
    if (i % 1000 > 100) {
      ASSERT_NEAR(covered, shutter, shutter * 1e-3) << i;
    }
  }
}

TEST(MotionBlurTimelineTest, SliverMergingKeepsTheWindowExactlyCovered) {
  // Merged slivers move slot boundaries off the grid, but never leave a gap or an overlap.
  constexpr double kSliver = 0.25;
  for (double strength : {0.3, 1.0, 1.5, 3.0}) {
    for (double fps : {30.0, 59.9, 60.0, 61.0, 120.0, 144.0, 239.0, 240.0, 420.0, 500.0, 2000.0}) {
      SCOPED_TRACE(testing::Message() << "strength " << strength << " fps " << fps);
      ExpectFullCoverageForFrameTimes(
          std::vector<double>(3000, 1.0 / fps), strength * kRefresh, kSliver);
    }
  }
  for (unsigned seed : {1234u, 7u, 99u}) {
    SCOPED_TRACE(testing::Message() << "seed " << seed);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> log_fps(std::log(20.0), std::log(5000.0));
    std::uniform_real_distribution<double> wander(0.002, 0.045);
    std::vector<double> jittery, wandering;
    for (int i = 0; i < 20000; ++i) {
      jittery.push_back(1.0 / std::exp(log_fps(rng)));
      wandering.push_back(wander(rng));
    }
    ExpectFullCoverageForFrameTimes(jittery, kShutter, kSliver);
    ExpectFullCoverageForFrameTimes(wandering, kShutter, kSliver);
    ExpectFullCoverageForFrameTimes(wandering, 2.5 * kShutter, kSliver);
  }
}

TEST(MotionBlurTimelineTest, SliverMergingSavesPassesAtSteadyFrameRates) {
  // 240 fps (one frame per cell): once the grid locks onto the frames, timer jitter makes most
  // frames poke a few microseconds into the next cell, a second full screen pass for nothing:
  // those slivers always merge while locked. 420 fps (7 frames per refresh, 4 cells): the grid
  // cannot lock, and frames straddle cells; only tearing merges their slivers.
  for (double fps : {240.0, 420.0}) {
    for (double sliver : {0.0, 0.25}) {
      SCOPED_TRACE(testing::Message() << "fps " << fps << " sliver " << sliver);
      TimelineSimulator sim;
      sim.SetSliverCells(sliver);
      std::mt19937 rng(5);
      std::uniform_real_distribution<double> jitter(-0.00005, 0.00005);
      int frames = 0;
      int segments = 0;
      for (int i = 1; i <= 2000; ++i) {
        auto plan = sim.Add(3.0013 + i / fps + jitter(rng));
        if (i > 200) {
          ++frames;
          segments += plan.num_segments;
        }
      }
      const double per_frame = static_cast<double>(segments) / frames;
      if (fps == 240) {
        EXPECT_EQ(segments, frames);
      } else if (sliver == 0) {
        EXPECT_GT(per_frame, 1.4);
      } else {
        EXPECT_LT(per_frame, 1.2);
      }
    }
  }
}

TEST(MotionBlurTimelineTest, SliverMergingKeepsTheBoxShape) {
  // Slot boundaries stay within a sliver of the grid, so the trailing edge still fades out over
  // at most one cell plus a sliver at each end.
  constexpr double kSliver = 0.25;
  for (double fps : {420.0, 1600.0}) {
    SCOPED_TRACE(testing::Message() << "fps " << fps);
    TimelineSimulator sim;
    sim.SetSliverCells(kSliver);
    double t = 5.0;
    for (int i = 0; i < 1000; ++i) {
      t += 1.0 / fps;
      sim.Add(t);
    }
    const double cell = MotionBlurTimeline::CellSeconds(kShutter, kRefresh);
    const double edge = (1 + 2 * kSliver) * cell;
    const double full = 1.0 / kShutter;
    for (double age = 0; age < 2 * kShutter; age += kShutter / 97) {
      if (age < kShutter - edge) {
        EXPECT_NEAR(sim.KernelAt(age), full, full * 1e-3) << "age " << age;
      } else if (age > kShutter + edge) {
        EXPECT_EQ(sim.KernelAt(age), 0) << "age " << age;
      } else {
        EXPECT_LE(sim.KernelAt(age), full * (1 + 1e-3));
      }
    }
  }
}

TEST(MotionBlurTimelineTest, KnownCadenceGivesOnePieceAFrameAndAnExactBox) {
  // 2 and 3 frames per refresh (as at 165 Hz with motion blur), locked to the refreshes, with
  // timer jitter. With the cadence known, cells are one frame long: once the grid locks onto the
  // frames, every frame is a single piece (jitter slivers merge), and the window is exactly the
  // last frames of the shutter.
  for (double hz : {60.0, 165.0}) {
    for (int k : {2, 3}) {
      for (double sliver : {0.0, 0.25}) {
        SCOPED_TRACE(testing::Message() << hz << " Hz, " << k << " per refresh, sliver " << sliver);
        const double refresh = 1.0 / hz;
        TimelineSimulator sim(refresh, refresh);
        sim.SetSliverCells(sliver);
        sim.SetFrameCadence(k);
        EXPECT_NEAR(MotionBlurTimeline::CellSeconds(refresh, refresh, k), refresh / k, 1e-12);
        // The same frames on the usual cells, for comparison.
        TimelineSimulator usual(refresh, refresh);
        usual.SetSliverCells(sliver);
        std::mt19937 rng(5);
        std::uniform_real_distribution<double> jitter(-0.00003, 0.00003);
        int frames = 0;
        int segments = 0;
        int usual_segments = 0;
        for (int i = 1; i <= 1000; ++i) {
          const double t = 3.0013 + i * refresh / k + jitter(rng);
          auto plan = sim.Add(t);
          auto usual_plan = usual.Add(t);
          if (i > 200) {
            ++frames;
            segments += plan.num_segments;
            usual_segments += usual_plan.num_segments;
          }
        }
        EXPECT_EQ(segments, frames);
        EXPECT_LT(segments, 0.75 * usual_segments);
        const double full = 1.0 / refresh;
        for (double age = 0.0001; age < refresh - 0.0002; age += refresh / 53) {
          EXPECT_NEAR(sim.KernelAt(age), full, full * 0.02) << "age " << age;
        }
        for (double age = refresh + 0.0002; age < 2 * refresh; age += refresh / 53) {
          EXPECT_NEAR(sim.KernelAt(age), 0.0, full * 0.02) << "age " << age;
        }
      }
    }
  }
}

TEST(MotionBlurTimelineTest, KnownCadenceNeverAddsCells) {
  // Many frames per refresh keep the usual cells; a short shutter keeps its own.
  EXPECT_DOUBLE_EQ(MotionBlurTimeline::CellSeconds(kShutter, kRefresh, 8),
                   MotionBlurTimeline::CellSeconds(kShutter, kRefresh));
  EXPECT_DOUBLE_EQ(MotionBlurTimeline::CellSeconds(kShutter, kRefresh, 4),
                   MotionBlurTimeline::CellSeconds(kShutter, kRefresh));
  EXPECT_DOUBLE_EQ(MotionBlurTimeline::CellSeconds(0.5 * kShutter, kRefresh, 2), kRefresh / 2);
  EXPECT_DOUBLE_EQ(MotionBlurTimeline::CellSeconds(kShutter, kRefresh, 1), kRefresh);
}

TEST(MotionBlurTimelineTest, LockedFramesShowTheSameKernelEveryRefresh) {
  // Frames locked to the refreshes with timer jitter, the last one of each refresh displayed
  // (vsync, mailbox). Slot boundaries move with the jitter (merged jitter slivers while locked),
  // so the kernels of the displayed frames may differ by about the jitter, never by more.
  for (double hz : {60.0, 165.0}) {
    for (int k : {1, 2, 3, 4, 5, 8}) {
      for (int cadence : {0, k}) {
        SCOPED_TRACE(testing::Message() << hz << " Hz, " << k << " per refresh, cadence " << cadence);
        const double refresh = 1.0 / hz;
        TimelineSimulator sim(refresh, refresh);
        sim.SetFrameCadence(cadence);
        std::mt19937 rng(17);
        std::uniform_real_distribution<double> jitter(-0.00003, 0.00003);
        constexpr int kSamples = 3000;
        const double step = 1.5 * refresh / kSamples;
        std::vector<std::vector<double>> kernels;
        for (int i = 1; i <= 120 * k; ++i) {
          sim.Add(2.0007 + i * refresh / k + jitter(rng));
          if (i % k == 0 && i > 60 * k) {
            std::vector<double> kernel;
            for (int j = 0; j < kSamples; ++j) {
              kernel.push_back(sim.KernelAt((j + 0.5) * step));
            }
            kernels.push_back(kernel);
          }
        }
        double worst = 0;
        for (size_t d = 1; d < kernels.size(); ++d) {
          double l1 = 0;
          for (int j = 0; j < kSamples; ++j) {
            l1 += std::abs(kernels[d][j] - kernels[0][j]) * step;
          }
          worst = std::max(worst, l1);
        }
        // Measured: at most 0.011 at 60 Hz and 0.028 at 165 Hz (0.020 even for one frame per
        // refresh, where nothing is split). Merging quarter cell slivers (as with tearing) reaches
        // 0.047.
        EXPECT_LT(worst, 0.035);
      }
    }
  }
}

TEST(MotionBlurReprojectionTest, IdentityWithoutRotation) {
  glm::mat4 projection = glm::perspective(glm::radians(70.0f), 16.0f / 9.0f, 0.1f, 2000.0f);
  glm::mat3 r = glm::mat3_cast(glm::angleAxis(0.3f, glm::normalize(glm::vec3(0.2f, 1, 0.1f))));
  glm::mat3 h = ComputeRotationReprojection(projection, r, r);
  for (int c = 0; c < 3; ++c) {
    for (int k = 0; k < 3; ++k) {
      EXPECT_NEAR(h[c][k] / h[2][2], c == k ? 1.0f : 0.0f, 1e-5);
    }
  }
  EXPECT_NEAR(MaxReprojectionDisplacementPixels(h, glm::vec2(1920, 1080)), 0.0f, 1e-2);
}

TEST(MotionBlurReprojectionTest, MatchesFullProjectionOfWorldDirections) {
  glm::mat4 projection = glm::perspective(glm::radians(73.0f), 16.0f / 9.0f, 0.1f, 2000.0f);
  glm::vec3 eye(3, -40, 12);
  glm::mat4 view_a = glm::lookAt(eye, eye + glm::vec3(0.1f, 1, 0.05f), glm::vec3(0, 0, 1));
  glm::mat4 view_b = glm::lookAt(eye, eye + glm::vec3(0.25f, 1, -0.02f), glm::vec3(0, 0, 1));
  glm::mat3 h = ComputeRotationReprojection(projection, glm::mat3(view_a), glm::mat3(view_b));

  auto to_uv = [&](const glm::mat4& view, glm::vec3 world) {
    glm::vec4 clip = projection * view * glm::vec4(world, 1.0f);
    glm::vec2 ndc = glm::vec2(clip) / clip.w;
    return glm::vec2(0.5f + 0.5f * ndc.x, 0.5f - 0.5f * ndc.y);
  };
  // Far away points behave like directions, which is what the reprojection models.
  for (glm::vec3 dir : {glm::vec3(0.2f, 1, 0), glm::vec3(0.0f, 1, 0.1f), glm::vec3(0.3f, 1, -0.2f)}) {
    glm::vec3 world = eye + glm::normalize(dir) * 1e5f;
    glm::vec2 uv_b = to_uv(view_b, world);
    glm::vec2 uv_a = to_uv(view_a, world);
    glm::vec3 mapped = h * glm::vec3(uv_b, 1.0f);
    EXPECT_NEAR(mapped.x / mapped.z, uv_a.x, 1e-4);
    EXPECT_NEAR(mapped.y / mapped.z, uv_a.y, 1e-4);
  }
}

TEST(MotionBlurReprojectionTest, LimitedWarpKeepsSmallTurnsWhole) {
  const glm::mat4 projection = glm::perspective(glm::radians(73.0f), 16.0f / 10.0f, 0.1f, 2000.0f);
  const glm::vec2 screen(1920, 1200);
  const glm::quat drawn = glm::angleAxis(0.4f, glm::vec3(0, 0, 1));
  const glm::quat late = glm::angleAxis(glm::radians(0.05f), glm::vec3(0, 0, 1)) * drawn;
  const glm::mat3 full = ComputeRotationReprojection(projection, glm::mat3_cast(drawn), glm::mat3_cast(late));
  ASSERT_LT(MaxReprojectionDisplacementPixels(full, screen), 4.0f);
  const glm::mat3 limited = ComputeLimitedRotationWarp(projection, drawn, late, screen, 4.0f);
  for (int c = 0; c < 3; ++c) {
    for (int k = 0; k < 3; ++k) {
      EXPECT_FLOAT_EQ(limited[c][k], full[c][k]);
    }
  }
}

TEST(MotionBlurReprojectionTest, LimitedWarpTurnsFastTurnsPartway) {
  const glm::mat4 projection = glm::perspective(glm::radians(73.0f), 16.0f / 10.0f, 0.1f, 2000.0f);
  const glm::vec2 screen(1920, 1200);
  const glm::quat drawn = glm::angleAxis(0.4f, glm::normalize(glm::vec3(0.1f, 0, 1)));
  for (float degrees : {0.5f, 3.0f, 40.0f, 179.0f}) {
    const glm::quat late =
        glm::angleAxis(glm::radians(degrees), glm::normalize(glm::vec3(0.3f, 0.2f, 1))) * drawn;
    const glm::mat3 limited = ComputeLimitedRotationWarp(projection, drawn, late, screen, 4.0f);
    const float moved = MaxReprojectionDisplacementPixels(limited, screen);
    EXPECT_LE(moved, 4.0f) << degrees;
    if (degrees < 10) {
      // Still turned (most of the way to) the limit, toward the late camera.
      EXPECT_GT(moved, 3.0f) << degrees;
      const glm::mat3 full =
          ComputeRotationReprojection(projection, glm::mat3_cast(drawn), glm::mat3_cast(late));
      const glm::vec3 a = limited * glm::vec3(0.5f, 0.5f, 1.0f);
      const glm::vec3 b = full * glm::vec3(0.5f, 0.5f, 1.0f);
      EXPECT_GT(glm::dot(glm::vec2(a) / a.z - 0.5f, glm::vec2(b) / b.z - 0.5f), 0.0f) << degrees;
    }
  }
}

TEST(MotionBlurSmearTest, PathFollowsTheExactCameraRotation) {
  // A large, oblique per frame rotation (yaw and pitch at once), as a slow frame of a flick has.
  const glm::mat4 projection = glm::perspective(glm::radians(73.0f), 16.0f / 9.0f, 0.1f, 2000.0f);
  auto camera = [](float yaw_degrees, float pitch_degrees) {
    const float y = glm::radians(yaw_degrees), p = glm::radians(pitch_degrees);
    const glm::vec3 front(std::cos(p) * std::sin(y), std::cos(p) * std::cos(y), std::sin(p));
    return glm::normalize(glm::quat_cast(glm::mat3(glm::lookAt(glm::vec3(0), front, glm::vec3(0, 0, 1)))));
  };
  const glm::quat previous = camera(10, 25);
  const glm::quat current = camera(48, 5);
  const float begin = 0.3f, end = 0.9f;
  SubFrameSmear smear =
      PlanSubFrameSmear(projection, previous, current, begin, end, glm::vec2(1920, 1080), 1.25f, 1000);
  ASSERT_GT(smear.taps, 100);
  ASSERT_GT(smear.start_angle, glm::radians(20.0f));
  ASSERT_GT(smear.end_angle, glm::radians(2.0f));

  for (glm::vec2 uv : {glm::vec2(0.5f, 0.5f), glm::vec2(0.1f, 0.2f), glm::vec2(0.9f, 0.85f), glm::vec2(0.3f, 0.95f)}) {
    for (float f : {0.0f, 0.25f, 0.5f, 0.8f, 1.0f}) {
      SCOPED_TRACE(testing::Message() << "uv " << uv.x << "," << uv.y << " f " << f);
      // Camera orientation at this point of the exposure, and where the direction it saw through
      // uv lies in the sub-frame.
      const float s = begin + (end - begin) * f;
      const glm::mat3 h = ComputeRotationReprojection(
          projection, glm::mat3_cast(current), glm::mat3_cast(glm::slerp(previous, current, s)));
      const glm::vec3 expected = h * glm::vec3(uv, 1.0f);
      const glm::vec3 tap =
          SmearTap(smear, uv, smear.start_angle + (smear.end_angle - smear.start_angle) * f);
      if (expected.z <= 0) {
        EXPECT_LE(tap.z, 1e-4f);
        continue;
      }
      EXPECT_NEAR(tap.x / tap.z, expected.x / expected.z, 2e-4);
      EXPECT_NEAR(tap.y / tap.z, expected.y / expected.z, 2e-4);
    }
  }
}

TEST(MotionBlurSmearTest, NoRotationMeansNoSmear) {
  const glm::mat4 projection = glm::perspective(glm::radians(73.0f), 16.0f / 9.0f, 0.1f, 2000.0f);
  const glm::quat q = glm::normalize(glm::angleAxis(0.4f, glm::normalize(glm::vec3(0.3f, 1, 0.2f))));
  SubFrameSmear smear = PlanSubFrameSmear(projection, q, q, 0.0f, 1.0f, glm::vec2(1920, 1080), 1.25f, 48);
  EXPECT_EQ(smear.taps, 1);
  EXPECT_EQ(smear.start_angle, 0.0f);
  smear = PlanSubFrameSmear(projection, q, glm::angleAxis(0.01f, glm::vec3(0, 0, 1)) * q, 1.0f, 1.0f,
                            glm::vec2(1920, 1080), 1.25f, 48);
  EXPECT_EQ(smear.start_angle, 0.0f) << "Nothing of the interval is exposed";
}

TEST(MotionBlurSmearTest, TapLimitSharesABudgetPerShutter) {
  // One sub-frame per shutter gets the whole budget (up to the hard cap).
  EXPECT_EQ(SmearTapLimit(1.0f, 64, 48), 48);
  EXPECT_EQ(SmearTapLimit(1.0f, 32, 48), 32);
  // Many sub-frames share it, but always keep at least two jittered taps.
  EXPECT_EQ(SmearTapLimit(0.25f, 64, 48), 16);
  EXPECT_EQ(SmearTapLimit(1.0f / 27.0f, 64, 48), 3);
  EXPECT_EQ(SmearTapLimit(1e-4f, 64, 48), 2);
  EXPECT_EQ(SmearTapLimit(0.0f, 64, 48), 2);
}

