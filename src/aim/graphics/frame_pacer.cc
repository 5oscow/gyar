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
    : options_(options), margin_(options.initial_margin_seconds) {}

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
  }
}

double FramePacer::NextRefresh(double t) const {
  double reference = refresh_reference_.value_or(t);
  double n = std::floor((t - reference) / period_) + 1;
  return reference + n * period_;
}

bool FramePacer::TryBeginFrame(double now) {
  if (begun_) {
    return true;
  }
  if (!refresh_reference_) {
    // No display times yet: one frame per refresh period.
    if (now - last_begin_time_ < period_ * 0.995) {
      return false;
    }
    last_begin_time_ = now;
    begun_ = true;
    begun_target_.reset();
    return true;
  }
  double target = NextRefresh(now);
  if (last_target_ > target - 0.5 * period_) {
    // Already presented for this refresh.
    return false;
  }
  if (now < target - margin_) {
    return false;
  }
  begun_ = true;
  begun_target_ = target;
  return true;
}

void FramePacer::OnPresent(double now, u64 drawable) {
  std::optional<double> target = begun_target_;
  if (!begun_ && refresh_reference_) {
    target = NextRefresh(now);
  }
  begun_ = false;
  begun_target_.reset();
  last_target_ = target.value_or(now);
  if (drawable != 0) {
    pending_.push_back({drawable, target});
    while (pending_.size() > kMaxPending) {
      pending_.pop_front();
    }
  }
}

void FramePacer::OnPresented(u64 drawable, double presented) {
  auto it = std::find_if(
      pending_.begin(), pending_.end(), [&](const Pending& p) { return p.drawable == drawable; });
  std::optional<double> target;
  bool known = it != pending_.end();
  if (known) {
    target = it->target;
    pending_.erase(pending_.begin(), it + 1);
  }
  if (presented <= 0) {
    return;
  }
  if (last_presented_) {
    // Refine the period from whole numbers of refreshes between display times.
    double delta = presented - *last_presented_;
    double refreshes = std::round(delta / period_);
    if (refreshes >= 1 && refreshes <= 8) {
      double sample = delta / refreshes;
      if (std::abs(sample - period_) < 0.05 * period_ &&
          std::abs(sample - nominal_period_) < 0.1 * nominal_period_) {
        period_ += kPeriodSmoothing * (sample - period_);
      }
    }
  }
  last_presented_ = presented;
  refresh_reference_ = presented;
  if (known) {
    presented_frames_++;
  }
  if (!target) {
    return;
  }
  if (presented > *target + 0.5 * period_) {
    // Missed its refresh: render earlier.
    missed_frames_++;
    frames_on_time_ = 0;
    margin_ = std::min(margin_ + options_.miss_step_seconds,
                       options_.max_margin_fraction * period_);
    return;
  }
  if (++frames_on_time_ >= options_.relax_after_frames) {
    frames_on_time_ = 0;
    margin_ = std::max(options_.min_margin_seconds, margin_ - options_.relax_step_seconds);
  }
}

}  // namespace aim
