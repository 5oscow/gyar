#pragma once

#include <deque>
#include <optional>
#include <utility>
#include <vector>

#include "aim/common/simple_types.h"

namespace aim {

// Paces vsynced presentation for the lowest latency without tearing.
//
// With vsync the display only ever shows whole frames, swapped between refreshes, so it can't
// tear. The cost of plain vsync is latency: frames queue up and each one waits up to a refresh.
// The pacer instead starts one frame per refresh, as late as it can be while still reaching the
// screen on its refresh: `lead` seconds before it. Input and game state keep updating in between.
//
// The lead has two parts, measured separately so one doesn't distort the other:
//  - the frame's cost: from starting it until the GPU is done, not counting time spent waiting
//    for a drawable (a high percentile over the last second, so it follows the scene: a menu is
//    cheaper than a scenario);
//  - the display's part: how long before its refresh a finished frame has to be done. macOS often
//    shows a frame a whole refresh after the one it was presented for (the compositor takes it at
//    one refresh and shows it at the next), so this can be longer than a refresh.
//
// The display's part is measured first (and again when the refresh rate changes): for a short
// calibration the pacer starts frames a little slower than the refresh rate, so they sweep across
// it, and the display shows each at the first refresh at least the display's part after it was
// done. The shortest gaps between done and shown are that part. It runs at startup, in the menu,
// where it can't be seen.
//
// The lead stays under two refreshes: one frame on screen, one waiting for its refresh and one
// being rendered are all the drawables macOS has, and a longer lead would wait for them.
//
// The renderer tells it how many presented frames the display has not shown yet. A frame never
// starts while more than one is waiting: getting a drawable for it would block until the display
// shows one, and a loop blocked for a refresh starts every frame late, so lateness can't steer
// the lead and frames stay queued behind each other for good (a refresh of latency per frame
// queued). Nor is a frame started for a refresh the queued frames will take (they are shown one a
// refresh, from the next one on): that refresh is left without a new frame instead, so the queue
// drains. Frames left over from before pacing (the menu's plain vsync can queue two) drain the
// same way.
//
// When frames still reach the screen late:
//  - a frame whose own GPU work ran over (a slow frame) says nothing about the display;
//  - nor does one done with as much margin as a frame shown on time shortly before: the display
//    hiccuped (macOS takes the screen from the game for a refresh or a few now and then);
//  - a late frame can leave the frames behind it queued, each shown a refresh late for good. When
//    frames keep arriving late, the pacer first leaves as many refreshes without a new frame as
//    they were late, so the queue drains; only when they are still late after that does it raise the display's part,
//    by a small step, then drain again;
//  - a lone frame that was done on schedule and still missed nudges it up a little.
// Only frames started after the last adjustment count, so frames already in flight don't make it
// overreact. It is never lowered on its own: lowering it would mean probing for the point where
// frames start to miss, and every probe that finds it is a visible hitch.
//
// It learns when refreshes happen from the times frames actually reached the screen. Without
// those (other platforms, or until the first ones arrive) it starts a frame once per refresh
// period, at whatever phase. A loop that sleeps past a frame's start (the menu) starts it as soon
// as it wakes, for the next refresh.
//
// Pure book keeping on times in seconds, so it can be unit tested.
class FramePacer {
 public:
  struct Options {
    // The display's part before calibration measured it: refreshes, plus the safety margin.
    // Generous, since a composited display needs over a refresh.
    double initial_display_refreshes = 1.25;
    // Calibration: frames started every (1 + 1 / calibration_phases) refreshes, so each lands a
    // calibration_phases-th of a refresh later in it than the one before.
    int calibration_phases = 32;
    int calibration_frames = 64;
    // Uses the calibration_rank-th shortest gap (0 = the shortest), plus a safety margin.
    int calibration_rank = 1;
    double calibration_safety_seconds = 0.0005;
    // Raised by this when frames are still late after the queue drained.
    double raise_step_seconds = 0.0005;
    // Raised by this for a lone frame that was done on schedule and still missed.
    double nudge_step_seconds = 0.00025;
    // Frame cost: this percentile over the frames shown in the last cost_window_seconds.
    double cost_percentile = 0.95;
    double cost_window_seconds = 1;
    // The cost estimate only drops when the measured cost is this far below it, so the lead
    // doesn't twitch with every frame.
    double cost_hysteresis_seconds = 0.00025;
    double initial_cost_seconds = 0.001;
    double min_lead_seconds = 0.001;
    // The lead stays this much under two refresh periods.
    double max_lead_under_two_refreshes = 0.001;
    // A frame started more than this late (the loop stalled) says nothing about the lead.
    double late_start_seconds = 0.0005;
    // Late frames in a row that mean the lateness persists.
    int persistent_late_frames = 2;
    // Frames on time in a row that end a late episode.
    int episode_end_frames = 30;
    // Late frames done with at least the margin a frame shown on time had in this window were
    // late because the display hiccuped (macOS composites the screen for a moment now and then),
    // not because its part is short: they only drain the queue.
    double on_time_window_seconds = 2;
    // A frame starts only while at most this many frames wait to be shown (see above).
    int max_queued_frames = 1;
    // How long after a refresh Metal may take to report the frame it showed: until then, one of
    // the frames still counted as queued may be on screen.
    double report_grace_seconds = 0.002;
  };

  FramePacer() : FramePacer(Options()) {}
  explicit FramePacer(const Options& options);

  // The display's nominal refresh rate. Measured display times refine it.
  void SetRefreshRate(double hz);

  // Measure the display's part again (the display may have changed: macOS composites the screen
  // while any app captures it, for instance). Calibration frames only start while it is allowed.
  void Recalibrate();
  // Calibration frames are paced unevenly: only allow them while the player isn't aiming.
  void set_calibration_allowed(bool allowed) {
    calibration_allowed_ = allowed;
  }

  // Whether to render and present a frame now. When it returns true, the frame is due and its
  // target refresh is remembered for OnPresent. queued_frames: frames presented earlier that the
  // display has neither shown nor dropped yet.
  bool TryBeginFrame(double now, int queued_frames = 0);

  // A frame was presented (its commands submitted). drawable identifies it in OnGpuDone and
  // OnPresented (0 if unknown).
  void OnPresent(double now, u64 drawable);

  // The frame being rendered waited this long for a drawable. Not part of its cost.
  void OnDrawableWait(double seconds);

  // The GPU finished frame drawable's work at `done`. Without it, a frame counts as done when it
  // was presented.
  void OnGpuDone(u64 drawable, double done);

  // Frame drawable reached the display at presented (0 when it was never shown); Metal reported
  // it at reported (0 when unknown, only recorded).
  void OnPresented(u64 drawable, double presented, double reported = 0);

  // The first refresh strictly after t. Only meaningful with has_phase().
  double NextRefresh(double t) const;

  bool has_phase() const {
    return refresh_reference_.has_value();
  }
  // Measuring the display's part. Frames are started at a deliberately uneven pace meanwhile.
  bool calibrating() const {
    return calibrating_;
  }
  // Completed calibrations, and the last one's gaps between done and shown.
  int calibrations() const {
    return calibrations_;
  }
  struct Calibration {
    double shortest = 0;
    double used = 0;
    double median = 0;
    int frames = 0;
  };
  const Calibration& last_calibration() const {
    return last_calibration_;
  }
  // Seconds from starting a frame to the refresh it is meant for.
  double lead() const;
  // The longest lead the drawables allow.
  double max_lead() const {
    return MaxLead();
  }
  // The renderer changed how much work a frame does: frames from now on (from the one being
  // rendered on, with from_current_frame) cost about `seconds`. The cost estimate starts over
  // from it rather than lag behind for a second.
  void ExpectCost(double seconds, bool from_current_frame);
  // The display's part of the lead.
  double display_seconds() const {
    return display_;
  }
  // The frame cost part of the lead.
  double cost_seconds() const {
    return cost_;
  }
  double period() const {
    return period_;
  }
  // Frames shown after the refresh they were meant for.
  int missed_frames() const {
    return missed_frames_;
  }
  // Of those, frames whose own work ran over.
  int slow_frames() const {
    return slow_frames_;
  }
  int presented_frames() const {
    return presented_frames_;
  }
  // Refreshes that showed no new frame, between frames shown at most 8 refreshes apart.
  int repeated_refreshes() const {
    return repeated_refreshes_;
  }
  // Refreshes left without a new frame on purpose, to drain the display queue.
  int drained_refreshes() const {
    return drained_refreshes_;
  }
  // Every frame shown, for tests of the real display (off by default).
  struct FrameRecord {
    double begin = 0;
    double target = 0;  // 0 without one
    double submit = 0;
    double gpu_done = 0;  // 0 when unknown
    double shown = 0;
    double drawable_wait = 0;
    double lead = 0;
    double display = 0;
    double cost = 0;
    bool calibration = false;
    bool off_schedule = false;
    double reported = 0;  // when Metal reported it shown, 0 when unknown
    int queued = 0;       // frames queued for the display when it began
  };
  void set_recording(bool recording) {
    recording_ = recording;
  }
  // Keep sweeping frames across the refresh forever (tests of the real display only).
  void set_sweep_forever(bool sweep) {
    sweep_forever_ = sweep;
  }
  const std::vector<FrameRecord>& records() const {
    return records_;
  }

  // Frames that waited over half a millisecond for a drawable.
  int drawable_waits() const {
    return drawable_waits_;
  }
  // Times frames were held back until the display showed frames still queued for it.
  int queue_holds() const {
    return queue_holds_;
  }
  // Refreshes left without a new frame because frames queued before it would take them.
  int queue_drains() const {
    return queue_drains_;
  }
  // Total seconds from starting a frame to the screen showing it, over latency_frames().
  double latency_seconds() const {
    return latency_seconds_;
  }
  int latency_frames() const {
    return latency_frames_;
  }

 private:
  struct Queue {
    // Frames queued for the display: those counted, less one likely shown at the refresh that
    // just passed.
    int frames;
    // The first refresh a frame presented now could be shown at, behind them.
    double free_refresh;
  };
  Queue QueueAt(double now, int queued_frames) const;
  // Whether the late run's frames were all done with at least the margin of a frame shown on
  // time within the window: the display hiccuped, its part is long enough.
  bool DisplayHiccup() const;
  // Whether a due frame waits because too many frames are queued for the display.
  bool HoldForQueue(int queued_frames);

  struct Pending {
    u64 drawable = 0;
    std::optional<double> target;
    double begin = 0;
    double submit = 0;
    std::optional<double> gpu_done;
    // The display's part when it began.
    double display = 0;
    double drawable_wait = 0;
    double lead = 0;
    // Started late because the loop stalled, or early because it slept: says nothing of the lead.
    bool late_start = false;
    bool calibration = false;
    int queued = 0;
  };

  double MaxLead() const;
  // A frame started at `begin` was shown at t and cost `cost`.
  void AddCostSample(double t, double cost, double begin);

  Options options_;
  double nominal_period_ = 1.0 / 60;
  double period_ = 1.0 / 60;
  double display_ = 0;
  double cost_ = 0;
  // A time a refresh happened at.
  std::optional<double> refresh_reference_;
  std::optional<double> last_presented_;
  // A frame is being rendered, for this refresh when known.
  bool begun_ = false;
  std::optional<double> begun_target_;
  double begun_time_ = 0;
  double begun_drawable_wait_ = 0;
  bool begun_off_schedule_ = false;
  bool begun_calibration_ = false;
  int begun_queued_ = 0;
  bool calibrating_ = true;
  bool calibration_allowed_ = true;
  bool calibrated_ = false;
  std::vector<double> calibration_gaps_;
  int calibrations_ = 0;
  Calibration last_calibration_;
  // The refresh of the last frame presented.
  double last_target_ = -1e18;
  // When the last frame without a known target began.
  double last_begin_time_ = -1e18;
  // Refreshes to leave without a new frame.
  int skip_count_ = 0;
  // Only frames started from this time on steer the lead.
  double adapt_after_ = -1e18;
  // The current run of late frames (that count), and how many of them were done on schedule.
  int late_run_ = 0;
  int late_run_on_schedule_ = 0;
  // The fewest refreshes late in the current run: how many frames are queued.
  int late_run_min_refreshes_ = 0;
  int on_time_run_ = 0;
  // The smallest margin (target refresh less GPU done) in the current late run.
  double late_run_min_margin_ = 0;
  // Margins of the frames shown on time in the last on_time_window_seconds, as (shown, margin),
  // each smaller than every later one: the front is the window's smallest.
  std::deque<std::pair<double, double>> on_time_margins_;
  // The queue was drained in this late episode.
  bool episode_drained_ = false;
  // (shown at, cost) of recent frames.
  std::deque<std::pair<double, double>> cost_samples_;
  std::vector<double> cost_scratch_;
  // Only frames started from this time on are cost samples (see ExpectCost).
  double cost_after_ = -1e18;
  int missed_frames_ = 0;
  int slow_frames_ = 0;
  int presented_frames_ = 0;
  int repeated_refreshes_ = 0;
  int drained_refreshes_ = 0;
  int drawable_waits_ = 0;
  int queue_holds_ = 0;
  int queue_drains_ = 0;
  bool holding_for_queue_ = false;
  double latency_seconds_ = 0;
  int latency_frames_ = 0;
  std::deque<Pending> pending_;
  bool recording_ = false;
  bool sweep_forever_ = false;
  std::vector<FrameRecord> records_;
};

// Spaces frames on a grid locked to the display's refreshes: exactly `frames_per_refresh` frames
// per refresh, each started `lead` seconds before its slot. Slots are the refresh's even divisions
// (k / n of the way through it), or with `centered` placed so that the middle of the refresh falls
// halfway between two of them: (k + 0.5) / n for an even n, k / n for an odd one.
//
// Paced vsync uses it for the motion blur sub-frames between presents (lead = the pacer's lead,
// so the presented frame is one of the slots); unpaced modes use it for every frame (centered).
//
// A frame cap that is merely close to a multiple of the refresh rate (240 fps on a 60 Hz display)
// drifts against it: the moment each frame reaches the screen slides slowly through the refresh,
// so every few seconds the tear lines roll through the middle of the screen, or (composited) a
// refresh gets a frame from a different moment than its neighbours. Locked to the refreshes, every
// refresh gets frames from the same moments, and with tearing the tear lines sit still at
// 1/8, 3/8, 5/8, 7/8 of the screen height (for 4 frames per refresh; 0, 1/5, 2/5, 3/5, 4/5 for 5),
// with the crosshair halfway between two of them. That takes a lead of how long frames take from
// their start to the screen, which unpaced presentation measures.
//
// Pure book keeping on times in seconds, so it can be unit tested.
class RefreshLockedCadence {
 public:
  // Frames per refresh for a frame cap: the most that stay within the cap (allowing for refresh
  // rates a little above nominal), at least 1.
  static int FramesPerRefresh(double max_fps, double period_seconds);

  // Scanline sync: frames per refresh for a frame cap. Only the frame on each refresh is shown;
  // the ones between feed the motion blur and keep the GPU's clock up. With one frame per refresh
  // the M1's GPU slows right down (measured at 60 Hz: 2.6-7.4 ms p10-p90 for a frame it renders
  // in 1.6-2.4 ms at ten per refresh), and the shown frame's flip time scatters with it. At most
  // one per kScanlineSyncSlotSeconds, so they don't pile up on the GPU in front of the shown one.
  static int ScanlineSyncFramesPerRefresh(double max_fps, double period_seconds);

  // Whether a slot's frame is the one shown on a refresh. `phase`: when the frame reaches the
  // screen, in refreshes since a refresh time ((slot start + lead - refresh) / period).
  static bool IsRefreshSlot(double phase, int frames_per_refresh);

  // Whether a frame should start now, given a refresh time `vsync` (past or future) and the
  // refresh period.
  bool ShouldStart(double now,
                   double vsync,
                   double period,
                   int frames_per_refresh,
                   double lead,
                   bool centered);

  // The start time of the slot for the last frame started.
  double last_slot() const {
    return last_slot_;
  }

 private:
  double last_slot_ = -1e18;
};

// Immediate and mailbox presentation (macOS): the most frames per refresh worth starting.
//
// macOS hands a layer's drawables back only so fast: on an M1 at 60 Hz, 300-400 a second whatever
// the GPU load (a bare Metal app that only clears the screen does no better). Frames started
// whenever a drawable comes free keep the display's queue full, so each waits for the one before
// it to reach the screen. Measured at a 2000 fps cap: 3.9-4.3 ms from the camera read to the
// screen, and over a quarter of the frames never shown. Started at a steady 6 frames per refresh,
// a little under that rate, each frame finds a free drawable and nothing queues: 2.7 ms, with more
// frames reaching the screen. The tear lines then also stay where RefreshLockedCadence puts them.
//
// So frames that had to wait for a drawable are the signal. When most frames waited for a second
// (at first) or half a second (later), the limit drops to the rate the display managed; when many
// did for three quarters of a second, to one frame per refresh fewer. After a clean spell it tries
// one more, kept unless clearly more frames wait at it than at the one before (in mailbox, 8 frames
// per refresh at 60 Hz: 7% instead of 3%, and 0.6 ms more from the camera read until the
// compositor takes the frame); each try that fails doubles the spell before the next. The first
// limit measured, if it is not clean, is checked against one fewer the same way: fewer frames are
// worth it only if fewer wait (while another app keeps the display busy, as many wait at any
// rate). A limit that held before a drop is tried again after a short clean spell (outside paced
// vsync, motion blur takes more samples while the camera turns fast, so a flick can make frames
// slow for a moment), or as soon as it is clear that as many frames wait below it. The display
// also stalls every so often, whatever the rate: a frame that waited half a refresh or more counts
// for nothing, and so does a quarter second in which far fewer frames started than the limit
// allows.
//
// Pure book keeping on times in seconds, so it can be unit tested.
class DrawableRateLimit {
 public:
  // A frame got its drawable at `now` after waiting `wait` seconds; `period`: the refresh period.
  void OnFrame(double now, double wait, double period);

  // The most frames per refresh to start, or 0 for no limit (nothing learned yet).
  int limit() const {
    return limit_;
  }

  // Starts over (another presentation mode, or another display).
  void Reset() {
    *this = DrawableRateLimit();
  }

  static constexpr double kWindowSeconds = 0.25;
  // A frame waited if getting its drawable took longer than this.
  static constexpr double kWaitedSeconds = 0.0002;
  // Shares of a window's frames that waited: most (the display's queue stays full), many (the
  // limit is a little too high), and few enough since the limit last changed for it to be a good
  // one (at a good limit 2-5% still wait, for the display's own hiccups).
  static constexpr double kSaturatedShare = 0.5;
  static constexpr double kBusyShare = 0.12;
  // Windows in a row with many waits before a step down (two can happen by chance, when 7% of
  // frames wait at the limit).
  static constexpr int kBusyWindows = 3;
  static constexpr double kCleanShare = 0.06;
  // A window whose frames started at under this share of the limit caught the display stalling.
  static constexpr double kStallShare = 0.5;
  // Ordinary windows (fewer than kBusyShare waited) before going back to a limit that held until
  // something slowed frames down.
  static constexpr int kRecoverWindows = 8;
  // Windows in a row in which most frames waited, for the first limit.
  static constexpr int kFirstMeasureWindows = 4;
  // A step down for many waits only if it adds at most this to the mean wait for a mouse read:
  // 7 to 6 or 6 to 5 frames per refresh at 60 Hz, not 2 to 1 at 165 Hz.
  static constexpr double kMaxStepCostSeconds = 0.0005;
  // Clean windows before the first try of one more frame per refresh, and at most (after tries
  // that failed). Windows at a new limit (one more, or the first measured) before judging it by
  // kCleanShare: a try that is clean by then succeeded, and a limit that is not is one too high.
  static constexpr int kFirstTryWindows = 16;
  static constexpr int kMaxTryWindows = 128;
  static constexpr int kTrialWindows = 16;
  // Judging a limit against the one next to it: what counts as clearly more frames waiting. (Over
  // kTrialWindows, the share at a limit varies by about a point either way.)
  static constexpr double kWorseMargin = 0.03;

 private:
  void EndWindow(double now, double period);
  // Whether one frame per refresh fewer than `from` costs little enough in waiting for a mouse
  // read (kMaxStepCostSeconds).
  static bool StepIsCheap(int from, double period);
  // The share of frames that waited at the limit, in its ordinary windows (1 if none).
  double WaitedShare() const;
  void Drop(int limit);
  void SetLimit(int limit, bool trying);

  int limit_ = 0;
  double period_ = 0;
  // The window being counted: its start, the seconds of it spent in display pauses, its frames
  // and how many of them waited.
  double window_start_ = -1;
  double paused_ = 0;
  int frames_ = 0;
  int waited_ = 0;
  // Windows in a row with most, and with many, frames waiting.
  int saturated_windows_ = 0;
  int busy_windows_ = 0;
  // Since the limit last changed: windows, ordinary ones (fewer than kBusyShare waited), and the
  // frames of those and how many of them waited.
  int windows_at_limit_ = 0;
  int ordinary_windows_at_limit_ = 0;
  int frames_at_limit_ = 0;
  int waited_at_limit_ = 0;
  bool trying_ = false;
  // The limit is new (tried, or the first measured, or none yet) and not yet judged; whether it is
  // one below a first limit that was not clean; and the waited share at the limit it came from.
  bool judging_ = true;
  bool checking_lower_ = false;
  double reference_share_ = 0;
  int try_after_windows_ = kFirstTryWindows;
  // A limit that held before the last drop, to try again soon; 0 for none.
  int recover_to_ = 0;
  // The waited share at recover_to_ before the drop.
  double recover_share_ = 0;
  // The most frames per refresh started in the current run of windows in which most waited.
  double first_measure_ = 0;
};

}  // namespace aim
