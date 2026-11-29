#pragma once

#include <deque>
#include <optional>

#include "aim/common/simple_types.h"

namespace aim {

// Paces vsynced presentation for the lowest latency without tearing.
//
// With vsync the display only ever shows whole frames, swapped between refreshes, so it can't
// tear. The cost of plain vsync is latency: frames queue up and each one waits up to a refresh.
// The pacer instead presents one frame per refresh, rendered as late as it can be while still
// making that refresh: `margin` seconds before it. Input and game state keep updating in between.
//
// It learns when refreshes happen from the times frames actually reached the display, and adapts
// the margin: a frame that misses its refresh raises it, a long run of frames on time lowers it.
// Without display times (other platforms, or until the first ones arrive) it presents once per
// refresh period, at whatever phase.
//
// Pure book keeping on times in seconds, so it can be unit tested.
class FramePacer {
 public:
  struct Options {
    double initial_margin_seconds = 0.003;
    double min_margin_seconds = 0.0015;
    // The margin never exceeds this fraction of the refresh period.
    double max_margin_fraction = 0.75;
    double miss_step_seconds = 0.001;
    double relax_step_seconds = 0.0001;
    // Frames on time in a row before the margin is lowered.
    int relax_after_frames = 600;
  };

  FramePacer() : FramePacer(Options()) {}
  explicit FramePacer(const Options& options);

  // The display's nominal refresh rate. Measured display times refine it.
  void SetRefreshRate(double hz);

  // Whether to render and present a frame now. When it returns true, the frame is due and its
  // target refresh is remembered for OnPresent.
  bool TryBeginFrame(double now);

  // A frame was presented. drawable identifies it in OnPresented (0 if unknown).
  void OnPresent(double now, u64 drawable);

  // Frame drawable reached the display at presented (0 when it was never shown).
  void OnPresented(u64 drawable, double presented);

  // The first refresh strictly after t. Only meaningful with has_phase().
  double NextRefresh(double t) const;

  bool has_phase() const {
    return refresh_reference_.has_value();
  }
  double margin() const {
    return margin_;
  }
  double period() const {
    return period_;
  }
  int missed_frames() const {
    return missed_frames_;
  }
  int presented_frames() const {
    return presented_frames_;
  }

 private:
  Options options_;
  double nominal_period_ = 1.0 / 60;
  double period_ = 1.0 / 60;
  double margin_ = 0;
  // A time a refresh happened at.
  std::optional<double> refresh_reference_;
  std::optional<double> last_presented_;
  // A frame is being rendered, for this refresh when known.
  bool begun_ = false;
  std::optional<double> begun_target_;
  // The refresh of the last frame presented.
  double last_target_ = -1e18;
  // When the last frame without a known target began.
  double last_begin_time_ = -1e18;
  int frames_on_time_ = 0;
  int missed_frames_ = 0;
  int presented_frames_ = 0;

  struct Pending {
    u64 drawable = 0;
    std::optional<double> target;
  };
  std::deque<Pending> pending_;
};

}  // namespace aim
