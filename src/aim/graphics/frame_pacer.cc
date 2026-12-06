#include "frame_pacer.h"

#include <algorithm>
#include <cmath>

namespace aim {
namespace {

// Presented frames remembered while waiting for their display time.
constexpr size_t kMaxPending = 16;
// How fast measured refresh intervals pull the period estimate.
constexpr double kPeriodSmoothing = 0.02;

}  // namespace

FramePacer::FramePacer(const Options& options)
    : options_(options),
      display_(options.initial_display_refreshes * period_ + options.calibration_safety_seconds),
      cost_(options.initial_cost_seconds) {}

void FramePacer::Recalibrate() {
  calibrating_ = true;
  calibration_gaps_.clear();
  // The display may have changed: what was shown on time before says nothing now.
  on_time_margins_.clear();
}

double FramePacer::MaxLead() const {
  return std::max(options_.min_lead_seconds,
                  2 * period_ - options_.max_lead_under_two_refreshes);
}

double FramePacer::lead() const {
  return std::clamp(display_ + cost_, options_.min_lead_seconds, MaxLead());
}

void FramePacer::SetRefreshRate(double hz) {
  if (hz < 20 || hz > 1000) {
    return;
  }
  double period = 1.0 / hz;
  if (std::abs(period - nominal_period_) > 1e-6) {
    // A different display mode: start over from its nominal period.
    nominal_period_ = period;
    period_ = period;
    last_presented_.reset();
    // Measure the display's part for this mode; until then, assume the worst.
    if (!calibrated_) {
      display_ = options_.initial_display_refreshes * period_ + options_.calibration_safety_seconds;
    }
    Recalibrate();
  }
}

double FramePacer::NextRefresh(double t) const {
  double reference = refresh_reference_.value_or(t);
  double n = std::floor((t - reference) / period_) + 1;
  return reference + n * period_;
}

FramePacer::Queue FramePacer::QueueAt(double now, int queued_frames) const {
  Queue queue{queued_frames, 0};
  if (!refresh_reference_) {
    return queue;
  }
  const double next = NextRefresh(now);
  queue.free_refresh = next;
  if (queued_frames == 0) {
    return queue;
  }
  // When a known frame can be shown at the soonest: the first refresh the display's part after
  // its GPU work is done (still running: no sooner than now).
  auto soonest = [&](const Pending& p) {
    const double ready = p.gpu_done ? *p.gpu_done : std::max(now, p.submit);
    return NextRefresh(ready + display_ - options_.calibration_safety_seconds - 1e-6);
  };
  const double previous_refresh = next - period_;
  if (last_presented_ && now - previous_refresh < options_.report_grace_seconds &&
      *last_presented_ < previous_refresh - 0.5 * period_) {
    // A refresh just passed and no frame has been reported for it yet. If a frame was due by it,
    // it is likely on screen already: Metal reports a moment after the refresh.
    for (const Pending& p : pending_) {
      if (soonest(p) < previous_refresh + 0.25 * period_) {
        queue.frames--;
        break;
      }
    }
  }
  // The queued frames are shown one a refresh, in order, each at its soonest. The newest are the
  // ones the pacer presented; any others came before it paced and go first.
  const int known = std::min<int>(queue.frames, (int)pending_.size());
  double slot = previous_refresh + (queue.frames - known) * period_;
  for (size_t i = pending_.size() - known; i < pending_.size(); ++i) {
    slot = std::max(slot + period_, soonest(pending_[i]));
  }
  queue.free_refresh = std::max(next, slot + period_);
  return queue;
}

bool FramePacer::HoldForQueue(int queued_frames) {
  if (queued_frames <= options_.max_queued_frames) {
    holding_for_queue_ = false;
    return false;
  }
  // A drawable for it would only come free when the display shows a queued frame: wait for that
  // here, where the game keeps running, rather than blocked for up to a refresh.
  if (!holding_for_queue_) {
    holding_for_queue_ = true;
    queue_holds_++;
  }
  return true;
}

bool FramePacer::TryBeginFrame(double now, int queued_frames) {
  if (begun_) {
    return true;
  }
  const Queue queue = QueueAt(now, queued_frames);
  queued_frames = queue.frames;
  if (!refresh_reference_) {
    // No display times yet: one frame per refresh period.
    if (now - last_begin_time_ < period_ * 0.995 || HoldForQueue(queued_frames)) {
      return false;
    }
    last_begin_time_ = now;
    begun_ = true;
    begun_target_.reset();
    begun_time_ = now;
    begun_drawable_wait_ = 0;
    begun_off_schedule_ = false;
    begun_calibration_ = false;
    begun_queued_ = queued_frames;
    return true;
  }
  if (calibrating_ && calibration_allowed_) {
    // Sweep frames across the refresh, one a little over every refresh.
    const double spacing = period_ * (1.0 + 1.0 / std::max(1, options_.calibration_phases));
    if (now - last_begin_time_ < spacing || HoldForQueue(queued_frames)) {
      return false;
    }
    last_begin_time_ = now;
    begun_ = true;
    begun_target_.reset();
    begun_time_ = now;
    begun_drawable_wait_ = 0;
    begun_off_schedule_ = true;
    begun_calibration_ = true;
    begun_queued_ = queued_frames;
    return true;
  }
  // The latest refresh whose frame is due to start: target - lead <= now.
  const double reference = *refresh_reference_;
  double target = reference + std::floor((now + lead() - reference) / period_) * period_;
  bool off_schedule = false;
  if (target <= now) {
    if (last_target_ > target - 0.5 * period_) {
      // This refresh has its frame: wait for the next one's start.
      return false;
    }
    // The loop stalled or slept past this refresh's start: start the next refresh's frame now,
    // early, rather than leave it to a loop that may sleep past its start too.
    target += period_;
    off_schedule = true;
  }
  if (last_target_ > target - 0.5 * period_) {
    // Already presented for this refresh.
    return false;
  }
  if (HoldForQueue(queued_frames)) {
    return false;
  }
  if (target < queue.free_refresh - 0.5 * period_) {
    // The frames still queued will take this refresh: a frame for it would wait behind them, a
    // refresh late, and so would every frame after it. Leave it out so the queue drains.
    last_target_ = target;
    drained_refreshes_++;
    queue_drains_++;
    return false;
  }
  if (skip_count_ > 0) {
    // Leave this refresh without a new frame so frames queued behind a late one drain.
    skip_count_--;
    last_target_ = target;
    if (skip_count_ == 0) {
      adapt_after_ = now;
    }
    drained_refreshes_++;
    return false;
  }
  begun_ = true;
  begun_target_ = target;
  begun_time_ = now;
  begun_drawable_wait_ = 0;
  begun_off_schedule_ = off_schedule;
  begun_calibration_ = false;
  begun_queued_ = queued_frames;
  return true;
}

void FramePacer::OnDrawableWait(double seconds) {
  if (begun_) {
    begun_drawable_wait_ += seconds;
  }
}

void FramePacer::OnPresent(double now, u64 drawable) {
  std::optional<double> target = begun_target_;
  double begin = begun_time_;
  bool late_start = begun_off_schedule_;
  const bool calibration = begun_ && begun_calibration_;
  const double drawable_wait = begun_ ? begun_drawable_wait_ : 0;
  const int queued = begun_ ? begun_queued_ : 0;
  if (!begun_) {
    target = refresh_reference_ ? std::optional<double>(NextRefresh(now)) : std::nullopt;
    begin = now;
    late_start = true;
  }
  begun_ = false;
  begun_target_.reset();
  last_target_ = target.value_or(now);
  if (drawable == 0) {
    return;
  }
  Pending pending;
  pending.drawable = drawable;
  pending.target = target;
  pending.begin = begin;
  pending.submit = now;
  pending.display = display_;
  pending.drawable_wait = drawable_wait;
  pending.lead = lead();
  pending.calibration = calibration;
  pending.queued = queued;
  drawable_waits_ += drawable_wait > 0.0005 ? 1 : 0;
  if (target) {
    late_start = late_start || *target - begin < lead() - options_.late_start_seconds;
  }
  pending.late_start = late_start;
  pending_.push_back(pending);
  while (pending_.size() > kMaxPending) {
    pending_.pop_front();
  }
}

void FramePacer::OnGpuDone(u64 drawable, double done) {
  for (Pending& p : pending_) {
    if (p.drawable == drawable) {
      p.gpu_done = done;
      return;
    }
  }
}

void FramePacer::ExpectCost(double seconds, bool from_current_frame) {
  cost_samples_.clear();
  cost_ = std::max(seconds, 0.0);
  // The frames started before did the old amount of work.
  if (begun_) {
    cost_after_ = from_current_frame ? begun_time_ : begun_time_ + 1e-9;
  } else if (!pending_.empty()) {
    cost_after_ = pending_.back().begin + 1e-9;
  }
}

void FramePacer::AddCostSample(double t, double cost, double begin) {
  if (begin < cost_after_) {
    return;
  }
  cost_samples_.emplace_back(t, cost);
  while (!cost_samples_.empty() && cost_samples_.front().first < t - options_.cost_window_seconds) {
    cost_samples_.pop_front();
  }
  cost_scratch_.clear();
  for (const auto& [time, c] : cost_samples_) {
    cost_scratch_.push_back(c);
  }
  size_t k = std::min(cost_scratch_.size() - 1,
                      (size_t)std::floor(options_.cost_percentile * cost_scratch_.size()));
  std::nth_element(cost_scratch_.begin(), cost_scratch_.begin() + k, cost_scratch_.end());
  const double measured = cost_scratch_[k];
  if (measured > cost_ || measured < cost_ - options_.cost_hysteresis_seconds) {
    cost_ = measured;
  }
}

void FramePacer::OnPresented(u64 drawable, double presented, double reported) {
  auto it = std::find_if(
      pending_.begin(), pending_.end(), [&](const Pending& p) { return p.drawable == drawable; });
  std::optional<Pending> frame;
  if (it != pending_.end()) {
    frame = *it;
    pending_.erase(pending_.begin(), it + 1);
  }
  if (presented <= 0) {
    return;
  }
  if (last_presented_) {
    double delta = presented - *last_presented_;
    double refreshes = std::round(delta / period_);
    // Refine the period from whole numbers of refreshes between display times.
    if (refreshes >= 1 && refreshes <= 8) {
      double sample = delta / refreshes;
      if (std::abs(sample - period_) < 0.05 * period_ &&
          std::abs(sample - nominal_period_) < 0.1 * nominal_period_) {
        period_ += kPeriodSmoothing * (sample - period_);
      }
    }
    if (frame && !frame->calibration && refreshes >= 2 && refreshes <= 8) {
      repeated_refreshes_ += (int)refreshes - 1;
    }
  }
  last_presented_ = presented;
  refresh_reference_ = presented;
  if (!frame) {
    return;
  }
  presented_frames_++;
  const double done = frame->gpu_done.value_or(frame->submit);
  const double cost = std::clamp(done - frame->begin - frame->drawable_wait, 0.0, period_);
  if (recording_ && records_.size() < (1u << 20)) {
    FrameRecord r;
    r.begin = frame->begin;
    r.target = frame->target.value_or(0);
    r.submit = frame->submit;
    r.gpu_done = frame->gpu_done.value_or(0);
    r.shown = presented;
    r.drawable_wait = frame->drawable_wait;
    r.lead = frame->lead;
    r.display = frame->display;
    r.cost = cost;
    r.calibration = frame->calibration;
    r.off_schedule = frame->late_start;
    r.reported = reported;
    r.queued = frame->queued;
    records_.push_back(r);
  }
  if (frame->calibration) {
    AddCostSample(presented, cost, frame->begin);
    if (!calibrating_) {
      return;
    }
    calibration_gaps_.push_back(presented - done);
    if (!sweep_forever_ && (int)calibration_gaps_.size() >= options_.calibration_frames) {
      std::sort(calibration_gaps_.begin(), calibration_gaps_.end());
      const size_t rank = std::min(calibration_gaps_.size() - 1,
                                   (size_t)std::max(0, options_.calibration_rank));
      last_calibration_.shortest = calibration_gaps_.front();
      last_calibration_.used = calibration_gaps_[rank];
      last_calibration_.median = calibration_gaps_[calibration_gaps_.size() / 2];
      last_calibration_.frames = (int)calibration_gaps_.size();
      display_ = std::min(MaxLead(), last_calibration_.used + options_.calibration_safety_seconds);
      calibration_gaps_.clear();
      calibrating_ = false;
      calibrated_ = true;
      calibrations_++;
      // The first paced frames go after the refreshes the calibration frames still in flight
      // will take, or they would queue behind them: each takes a refresh of its own, after the
      // one before it, at least the display's part after it is done. That includes the one
      // being rendered.
      double last = presented;
      auto take_refresh = [&](double done) {
        last = std::max(last + period_, NextRefresh(done + display_ - 1e-6));
      };
      for (const Pending& p : pending_) {
        if (p.calibration) {
          take_refresh(p.gpu_done.value_or(p.submit + cost_));
        }
      }
      if (begun_ && begun_calibration_) {
        take_refresh(begun_time_ + cost_);
      }
      last_target_ = std::max(last_target_, last);
      // Frames still in flight from the calibration are calibration frames, ignored above.
      adapt_after_ = -1e18;
      skip_count_ = 0;
      late_run_ = 0;
      late_run_on_schedule_ = 0;
      episode_drained_ = false;
    }
    return;
  }
  if (!frame->target) {
    return;
  }
  const double target = *frame->target;
  latency_seconds_ += presented - frame->begin;
  latency_frames_++;
  if (!frame->late_start) {
    AddCostSample(presented, cost, frame->begin);
  }
  // Done later than its schedule left the display: its own work ran over.
  const double margin = target - done;
  const bool slow = margin < frame->display - 0.0001;
  const bool late = presented > target + 0.5 * period_;
  if (late) {
    missed_frames_++;
    slow_frames_ += slow ? 1 : 0;
  }
  // Frames started before the last adjustment, or after a stall, don't steer the lead.
  if (frame->late_start || frame->begin < adapt_after_) {
    return;
  }
  while (!on_time_margins_.empty() &&
         on_time_margins_.front().first < presented - options_.on_time_window_seconds) {
    on_time_margins_.pop_front();
  }
  if (late) {
    on_time_run_ = 0;
    const int refreshes_late = std::max(1, (int)std::round((presented - target) / period_));
    late_run_min_refreshes_ =
        late_run_ == 0 ? refreshes_late : std::min(late_run_min_refreshes_, refreshes_late);
    late_run_min_margin_ = late_run_ == 0 ? margin : std::min(late_run_min_margin_, margin);
    late_run_++;
    late_run_on_schedule_ += slow ? 0 : 1;
    if (late_run_ < options_.persistent_late_frames) {
      return;
    }
    // Still late after draining the queue, though done on schedule: the display needs more.
    // Unless frames with less margin were shown on time just before: then the display hiccuped.
    if (episode_drained_ && late_run_on_schedule_ == late_run_ && !DisplayHiccup()) {
      display_ = std::min(MaxLead(), display_ + options_.raise_step_seconds);
    }
    episode_drained_ = true;
    skip_count_ = std::min(late_run_min_refreshes_, 8);
    adapt_after_ = 1e18;
    late_run_ = 0;
    late_run_on_schedule_ = 0;
    return;
  }
  if (late_run_ == 1 && late_run_on_schedule_ == 1 && !DisplayHiccup()) {
    // A lone frame, done on schedule, missed: the display's part is a little short.
    display_ = std::min(MaxLead(), display_ + options_.nudge_step_seconds);
  }
  while (!on_time_margins_.empty() && on_time_margins_.back().second >= margin) {
    on_time_margins_.pop_back();
  }
  on_time_margins_.emplace_back(presented, margin);
  late_run_ = 0;
  late_run_on_schedule_ = 0;
  if (++on_time_run_ >= options_.episode_end_frames) {
    episode_drained_ = false;
  }
}

bool FramePacer::DisplayHiccup() const {
  return !on_time_margins_.empty() && late_run_min_margin_ >= on_time_margins_.front().second;
}

int RefreshLockedCadence::FramesPerRefresh(double max_fps, double period_seconds) {
  if (!(max_fps > 0) || !(period_seconds > 0)) {
    return 1;
  }
  // 2% slack: a cap of 240 on a display measured at 60.3 Hz still means 4 frames per refresh.
  return std::max(1, (int)std::floor(max_fps * period_seconds * 1.02));
}

int RefreshLockedCadence::ScanlineSyncFramesPerRefresh(double max_fps, double period_seconds) {
  constexpr double kScanlineSyncSlotSeconds = 0.0025;
  const int most = std::max(1, (int)std::floor(period_seconds / kScanlineSyncSlotSeconds));
  return std::min(FramesPerRefresh(max_fps, period_seconds), most);
}

bool RefreshLockedCadence::IsRefreshSlot(double phase, int frames_per_refresh) {
  if (frames_per_refresh <= 1) {
    return true;
  }
  return std::abs(phase - std::round(phase)) < 0.25 / frames_per_refresh;
}

bool RefreshLockedCadence::ShouldStart(double now,
                                       double vsync,
                                       double period,
                                       int frames_per_refresh,
                                       double lead,
                                       bool centered) {
  if (!(period > 0)) {
    return true;
  }
  const double slot_period = period / std::max(1, frames_per_refresh);
  // Slot starts: vsync + (k + offset) * slot_period - lead. The latest one at or before now:
  const double offset = centered && frames_per_refresh % 2 == 0 ? 0.5 : 0.0;
  const double k = std::floor((now + lead - vsync) / slot_period - offset);
  const double slot = vsync + (k + offset) * slot_period - lead;
  if (slot <= last_slot_ + 0.5 * slot_period) {
    // This slot already has its frame.
    return false;
  }
  last_slot_ = slot;
  return true;
}

void DrawableRateLimit::OnFrame(double now, double wait, double period) {
  if (!(period > 0)) {
    return;
  }
  if (period_ > 0 && std::abs(period - period_) > 0.05 * period_) {
    Reset();  // Another display: its rate says nothing about this one.
  }
  period_ = period;
  if (window_start_ < 0 || now - window_start_ > 4 * kWindowSeconds) {
    // First frame, or the first after a break (a menu): nothing to compare it with.
    window_start_ = now;
    paused_ = 0;
    frames_ = 0;
    waited_ = 0;
  }
  if (wait >= 0.5 * period) {
    paused_ += wait;
  } else {
    ++frames_;
    if (wait > kWaitedSeconds) {
      ++waited_;
    }
  }
  if (now - window_start_ >= kWindowSeconds) {
    EndWindow(now, period);
  }
}

void DrawableRateLimit::EndWindow(double now, double period) {
  const double active = now - window_start_ - paused_;
  const int frames = frames_;
  const int waited = waited_;
  window_start_ = now;
  paused_ = 0;
  frames_ = 0;
  waited_ = 0;
  if (frames < 4 || !(active > 0)) {
    return;
  }
  // Frames started per refresh, outside display pauses.
  const double achieved = frames * period / active;
  if (limit_ > 0 && achieved < kStallShare * std::max(limit_, recover_to_)) {
    // Far fewer frames than the limit (or the one that held before it) allows: the display
    // stalled for a while (it does, every so often, at any rate: each frame then waits about a
    // refresh behind the one before), not this rate. Nothing to learn; the windows around it
    // count as no longer in a row.
    saturated_windows_ = 0;
    busy_windows_ = 0;
    return;
  }
  const double share = (double)waited / frames;
  ++windows_at_limit_;
  if (share < kBusyShare) {
    // How clean the limit is, from its ordinary windows: the rules below deal with the others (one
    // now and then: a stall's edge, a hiccup).
    ++ordinary_windows_at_limit_;
    frames_at_limit_ += frames;
    waited_at_limit_ += waited;
  }

  if (share >= kSaturatedShare) {
    // Frames start as fast as drawables come back: that rate is what the display takes. Taken
    // from several windows in a row (the best of them, the first time), so the edge of a stall
    // can't set it.
    ++saturated_windows_;
    first_measure_ = std::max(first_measure_, achieved);
    if (limit_ == 0 && saturated_windows_ >= kFirstMeasureWindows) {
      SetLimit(std::max(1, (int)std::floor(first_measure_)), /*trying=*/false);
      judging_ = true;
    } else if (limit_ > 0 && saturated_windows_ >= 2) {
      Drop(std::max(1, std::min((int)std::floor(achieved), limit_ - 1)));
    }
    return;
  }
  saturated_windows_ = 0;
  first_measure_ = 0;
  const int from = limit_ > 0 ? limit_ : (int)std::lround(achieved);
  if (share >= kBusyShare) {
    if (++busy_windows_ >= kBusyWindows && StepIsCheap(from, period)) {
      Drop(from - 1);
    }
    return;
  }
  busy_windows_ = 0;
  const bool clean = waited_at_limit_ < kCleanShare * frames_at_limit_;
  if (judging_ && windows_at_limit_ >= kTrialWindows) {
    // A new limit, judged by how many frames waited at it, against the one it came from where
    // there is one: fewer frames per refresh are worth it only if fewer wait (some always do, more
    // while other apps keep the display busy).
    judging_ = false;
    const double here = WaitedShare();
    if (checking_lower_) {
      // One below a first limit too many frames waited at.
      checking_lower_ = false;
      if (here > reference_share_ - kWorseMargin) {
        SetLimit(limit_ + 1, /*trying=*/false);  // Did not help: back up, and keep it.
        return;
      }
    } else if (trying_) {
      if (here > reference_share_ + kWorseMargin) {
        recover_to_ = 0;
        SetLimit(limit_ - 1, /*trying=*/false);  // One too many: back to the one that held.
        return;
      }
      trying_ = false;
      try_after_windows_ = kFirstTryWindows;
    } else if (!clean && StepIsCheap(from, period)) {
      // The first limit measured: see if one fewer is better.
      try_after_windows_ = std::min(kMaxTryWindows, 2 * try_after_windows_);
      SetLimit(from - 1, /*trying=*/false);
      judging_ = true;
      checking_lower_ = true;
      reference_share_ = here;
      return;
    }
  }
  if (recover_to_ > limit_ && ordinary_windows_at_limit_ >= kRecoverWindows &&
      (clean || std::abs(WaitedShare() - recover_share_) <= kWorseMargin)) {
    // A limit that held before something made frames slow for a moment (a flick, a hiccup), or
    // before a drop that did not help (as many frames wait here): try it again soon, rather than
    // one step at a time.
    const int to = recover_to_;
    const double reference = WaitedShare();
    recover_to_ = 0;
    SetLimit(to, /*trying=*/true);
    reference_share_ = reference;
    return;
  }
  // Try one more only while frames start at the limit (not held back by the frame cap or the CPU).
  if (limit_ > 0 && windows_at_limit_ >= try_after_windows_ && clean &&
      achieved > limit_ - 0.5) {
    const double reference = WaitedShare();
    SetLimit(limit_ + 1, /*trying=*/true);
    reference_share_ = reference;
  }
}

double DrawableRateLimit::WaitedShare() const {
  return frames_at_limit_ > 0 ? (double)waited_at_limit_ / frames_at_limit_ : 1.0;
}

bool DrawableRateLimit::StepIsCheap(int from, double period) {
  // One frame per refresh fewer means waiting longer for the next mouse read, on average half the
  // longer gap; a fair trade only while the frames are many (and the gaps short).
  return from > 1 && 0.5 * period * (1.0 / (from - 1) - 1.0 / from) <= kMaxStepCostSeconds;
}

void DrawableRateLimit::Drop(int limit) {
  // The limit that held: this one, or (while trying one more) the one below. Dropping below it,
  // come back to it soon.
  const int held = trying_ ? limit_ - 1 : limit_;
  if (limit < held) {
    if (held > recover_to_) {
      recover_share_ = trying_ ? reference_share_ : WaitedShare();
    }
    recover_to_ = std::max(recover_to_, held);
  }
  SetLimit(limit, /*trying=*/false);
}

void DrawableRateLimit::SetLimit(int limit, bool trying) {
  if (trying_ && !trying) {
    // The last try failed: wait longer before the next.
    try_after_windows_ = std::min(kMaxTryWindows, 2 * try_after_windows_);
  }
  trying_ = trying;
  judging_ = trying;
  checking_lower_ = false;
  reference_share_ = 0;
  limit_ = limit;
  saturated_windows_ = 0;
  first_measure_ = 0;
  busy_windows_ = 0;
  windows_at_limit_ = 0;
  ordinary_windows_at_limit_ = 0;
  frames_at_limit_ = 0;
  waited_at_limit_ = 0;
}

}  // namespace aim
