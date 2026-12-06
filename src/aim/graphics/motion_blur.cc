#include "motion_blur.h"

#include <algorithm>
#include <cmath>

#include <glm/geometric.hpp>
#include <glm/matrix.hpp>

namespace aim {

namespace {

constexpr double kTwoPi = 6.283185307179586;
// Frames per phase estimate time constant.
constexpr double kPhaseSmoothing = 1.0 / 32.0;
// Mean resultant length above which frames count as phase locked (0 = uniform, 1 = constant).
constexpr double kPhaseLocked = 0.8;
// Grid moves only for phase errors larger than this (in cells), so jitter never moves it.
constexpr double kPhaseTolerance = 0.03;
// While phase locked, frames sit on cell boundaries give or take timer jitter, and a frame that
// ends just past one (or starts just before one) would cost a second full screen pass for a few
// microseconds of exposure. Slivers up to this long (in cells) join the piece next to them: the
// slot boundary moves by the jitter, onto the frame time.
constexpr double kLockedSliverCells = 2 * kPhaseTolerance;

}  // namespace

void MotionBlurTimeline::Reset() {
  slots_ = {};
  current_slot_ = 0;
  current_cell_ = 0;
  has_last_frame_ = false;
  last_frame_seconds_ = 0;
}

double MotionBlurTimeline::CellSeconds(double shutter_seconds,
                                       double refresh_seconds,
                                       int frames_per_refresh) {
  if (!(refresh_seconds > 0)) {
    return shutter_seconds / kNumBuckets;
  }
  // The largest cell (fewest slots to composite) that divides the refresh period into a whole
  // number of cells, with at most kNumBuckets cells per shutter.
  double cells_per_refresh =
      std::clamp(std::floor(kNumBuckets * refresh_seconds / shutter_seconds + 1e-9), 1.0, 8.0);
  if (frames_per_refresh > 0) {
    // Frames locked to the refreshes: a cell shorter than a frame only splits every frame into
    // more pieces (a full screen pass each). One frame per cell, its boundaries on frame times
    // once the grid locks, makes the window exactly the last frames of the shutter.
    cells_per_refresh = std::min(cells_per_refresh, static_cast<double>(frames_per_refresh));
  }
  const double cell = refresh_seconds / cells_per_refresh;
  if (shutter_seconds > kNumBuckets * cell * (1 + 1e-9)) {
    // Shutters longer than kNumBuckets refreshes. Not locked to the display any more.
    return shutter_seconds / kNumBuckets;
  }
  return cell;
}

long long MotionBlurTimeline::CellAt(double seconds) const {
  return static_cast<long long>(std::floor((seconds - grid_offset_seconds_) / cell_seconds_));
}

void MotionBlurTimeline::TrackFramePhase(double now_seconds) {
  const double phase = std::fmod(now_seconds, cell_seconds_) / cell_seconds_;
  phase_x_ += (std::cos(kTwoPi * phase) - phase_x_) * kPhaseSmoothing;
  phase_y_ += (std::sin(kTwoPi * phase) - phase_y_) * kPhaseSmoothing;
  phase_locked_ = std::hypot(phase_x_, phase_y_) >= kPhaseLocked;
  if (!phase_locked_) {
    return;
  }
  double mean_phase = std::atan2(phase_y_, phase_x_) / kTwoPi;
  double offset_phase = std::fmod(grid_offset_seconds_, cell_seconds_) / cell_seconds_;
  double error = mean_phase - offset_phase;
  error -= std::round(error);
  if (std::abs(error) > kPhaseTolerance) {
    grid_offset_seconds_ = (mean_phase < 0 ? mean_phase + 1 : mean_phase) * cell_seconds_;
  }
}

MotionBlurTimeline::FramePlan MotionBlurTimeline::AddFrame(double now_seconds,
                                                           double shutter_seconds,
                                                           double refresh_seconds,
                                                           float rotation_degrees) {
  FramePlan plan;
  if (!(shutter_seconds > 0)) {
    // Nothing to integrate. Show the frame as is and forget the past.
    Reset();
    plan.reset = true;
    plan.num_segments = 1;
    plan.segments[0] = Segment{};
    plan.slot_weights[0] = 1.0f;
    return plan;
  }

  const double cell_seconds = CellSeconds(shutter_seconds, refresh_seconds, frames_per_refresh_);
  if (cell_seconds != cell_seconds_) {
    // New grid. Slots only depend on the intervals they cover, so history carries over.
    cell_seconds_ = cell_seconds;
    phase_x_ = phase_y_ = 0;
  }
  TrackFramePhase(now_seconds);

  const double frame_seconds = now_seconds - last_frame_seconds_;
  const bool is_cut = !has_last_frame_ || frame_seconds <= 0 ||
                      frame_seconds > kMaxFrameGapSeconds ||
                      !(rotation_degrees <= kCutRotationDegrees);
  const double previous_frame_seconds = last_frame_seconds_;
  has_last_frame_ = true;
  last_frame_seconds_ = now_seconds;
  // The window of time this frame shows. A frame that stays on screen longer than a refresh
  // (frames slower than the display, or a missed refresh) exposes the same share of its own
  // interval as the shutter is of a refresh: all of it for a full shutter, so the motion between
  // two frames never shows as a gap. Such a frame is always exposed as one piece (the share is at
  // most 1), so the grid is untouched. Weights stay in units of the shutter, so pieces of
  // different frames always mix in proportion to their length.
  double window_seconds = shutter_seconds;
  if (!is_cut && refresh_seconds > 0) {
    const double share = std::min(1.0, shutter_seconds / refresh_seconds);
    window_seconds = std::max(shutter_seconds, share * frame_seconds);
  }

  if (is_cut) {
    slots_ = {};
    plan.reset = true;
    // Nothing older is meaningful, so this frame alone stands for the whole window, unsmeared.
    current_slot_ = 0;
    current_cell_ = CellAt(now_seconds);
    slots_[0] = {true, now_seconds - shutter_seconds, now_seconds};
    plan.num_segments = 1;
    plan.segments[0] = Segment{0, true, 1.0f, 1.0f, 1.0f};
  } else {
    // Only the part of the interval inside the window is exposed. Split it at cell boundaries.
    const double exposure_start = std::max(previous_frame_seconds, now_seconds - window_seconds);
    long long first_cell = CellAt(exposure_start);
    const long long last_cell = CellAt(now_seconds);
    if (frame_seconds >= kWholeWindowFraction * window_seconds) {
      // The frame alone covers (nearly) the whole window, as with one frame per refresh: the
      // windows of the next frames only reach back into it by timing jitter, so splitting it
      // into cells buys nothing. One piece, one slot: one full screen pass instead of one per
      // cell, a large share of the GPU time at high refresh rates.
      Slot* slot = &slots_[current_slot_];
      if (slot->valid) {
        current_slot_ = (current_slot_ + 1) % kNumSlots;
        slot = &slots_[current_slot_];
      }
      *slot = {true, exposure_start, now_seconds};
      current_cell_ = last_cell;
      Segment& segment = plan.segments[plan.num_segments++];
      segment.slot = current_slot_;
      segment.clear_slot = true;
      segment.weight = static_cast<float>((now_seconds - exposure_start) / shutter_seconds);
      segment.begin = static_cast<float>((exposure_start - previous_frame_seconds) / frame_seconds);
      segment.end = 1.0f;
      first_cell = last_cell + 1;
    }
    // One piece per cell, each a full screen pass. A boundary closer than the sliver length to
    // either end of the interval is not split at: the sliver joins the piece next to it, and the
    // slot boundary moves onto the frame time.
    const double sliver_seconds =
        std::max(sliver_cells_, phase_locked_ ? kLockedSliverCells : 0.0) * cell_seconds_;
    double start = exposure_start;
    for (long long cell = first_cell; cell <= last_cell && start < now_seconds; ++cell) {
      const double cell_end = grid_offset_seconds_ + static_cast<double>(cell + 1) * cell_seconds_;
      double end = std::min(now_seconds, cell_end);
      if (cell < last_cell) {
        if (cell == first_cell && cell_end - start < sliver_seconds) {
          continue;
        }
        if (now_seconds - cell_end < sliver_seconds) {
          end = now_seconds;
        }
      }
      if (!(end - start > 1e-9 * cell_seconds_) || plan.num_segments == kMaxSegments) {
        start = end;
        continue;
      }
      Slot* slot = &slots_[current_slot_];
      // A new cell takes the next slot. So does a gap (a frame longer than the shutter): the old
      // content of the cell is then entirely before the window.
      const bool clear =
          !slot->valid || cell != current_cell_ || start > slot->end + 1e-9 * cell_seconds_;
      if (clear) {
        if (slot->valid) {
          current_slot_ = (current_slot_ + 1) % kNumSlots;
          slot = &slots_[current_slot_];
        }
        *slot = {true, start, end};
        current_cell_ = cell;
      } else {
        // Sub-frames are contiguous in time, so the covered part of the cell simply grows.
        slot->end = end;
      }
      Segment& segment = plan.segments[plan.num_segments++];
      segment.slot = current_slot_;
      segment.clear_slot = clear;
      segment.weight = static_cast<float>((end - start) / shutter_seconds);
      segment.begin = static_cast<float>((start - previous_frame_seconds) / frame_seconds);
      segment.end = static_cast<float>((end - previous_frame_seconds) / frame_seconds);
      start = end;
    }
    // A degenerate (sub nanosecond) interval has no segments: nothing new to accumulate.
  }

  const double window_start = now_seconds - window_seconds;
  // Total composite weight 1 (it is normalized anyway, this keeps the numbers in range).
  const double window_scale = shutter_seconds / window_seconds;
  for (int i = 0; i < kNumSlots; ++i) {
    Slot& slot = slots_[i];
    plan.slot_weights[i] = 0;
    if (!slot.valid) {
      continue;
    }
    const double length = slot.end - slot.start;
    const double overlap = std::min(slot.end, now_seconds) - std::max(slot.start, window_start);
    if (length <= 0) {
      plan.slot_weights[i] = i == current_slot_ ? static_cast<float>(window_scale) : 0.0f;
      continue;
    }
    if (overlap <= 0) {
      if (i != current_slot_) {
        // The window only ever moves forward, so this slot can never matter again.
        slot.valid = false;
      }
      continue;
    }
    plan.slot_weights[i] = static_cast<float>(std::min(1.0, overlap / length) * window_scale);
  }
  return plan;
}

namespace {

// Maps a view space direction to homogeneous texture coordinates.
glm::mat3 TexCoordFromView(const glm::mat4& projection) {
  // Rows x, y and w of the projection, applied to a direction (w = 0).
  glm::mat3 clip_from_view;
  for (int col = 0; col < 3; ++col) {
    clip_from_view[col][0] = projection[col][0];
    clip_from_view[col][1] = projection[col][1];
    clip_from_view[col][2] = projection[col][3];
  }
  // u = 0.5 * x / w + 0.5, v = 0.5 - 0.5 * y / w (texture v grows downwards).
  glm::mat3 tex_from_clip(0.0f);
  tex_from_clip[0] = glm::vec3(0.5f, 0.0f, 0.0f);
  tex_from_clip[1] = glm::vec3(0.0f, -0.5f, 0.0f);
  tex_from_clip[2] = glm::vec3(0.5f, 0.5f, 1.0f);
  return tex_from_clip * clip_from_view;
}

}  // namespace

glm::mat3 ComputeRotationReprojection(const glm::mat4& projection,
                                      const glm::mat3& frame_rotation,
                                      const glm::mat3& exposure_rotation) {
  const glm::mat3 tex_from_view = TexCoordFromView(projection);
  return tex_from_view * frame_rotation * glm::transpose(exposure_rotation) *
         glm::inverse(tex_from_view);
}

float MaxReprojectionDisplacementPixels(const glm::mat3& reprojection, glm::vec2 screen_size) {
  float max_displacement = 0;
  for (float u : {0.0f, 0.5f, 1.0f}) {
    for (float v : {0.0f, 0.5f, 1.0f}) {
      glm::vec3 p = reprojection * glm::vec3(u, v, 1.0f);
      if (!(p.z > 1e-6f)) {
        return 1e9f;
      }
      glm::vec2 delta = (glm::vec2(p.x, p.y) / p.z - glm::vec2(u, v)) * screen_size;
      max_displacement = std::max(max_displacement, glm::length(delta));
    }
  }
  return max_displacement;
}

glm::mat3 ComputeLimitedRotationWarp(const glm::mat4& projection,
                                     const glm::quat& drawn,
                                     const glm::quat& late,
                                     glm::vec2 screen_size,
                                     float max_pixels) {
  const glm::mat3 from = glm::mat3_cast(drawn);
  glm::mat3 warp = ComputeRotationReprojection(projection, from, glm::mat3_cast(late));
  float moved = MaxReprojectionDisplacementPixels(warp, screen_size);
  // Displacement grows about in proportion to small angles: scale the turn down until it fits.
  float fraction = 1.0f;
  for (int i = 0; i < 4 && moved > max_pixels; ++i) {
    fraction *= 0.999f * max_pixels / moved;
    warp = ComputeRotationReprojection(
        projection, from, glm::mat3_cast(glm::slerp(drawn, late, fraction)));
    moved = MaxReprojectionDisplacementPixels(warp, screen_size);
  }
  if (moved > max_pixels) {
    return ComputeRotationReprojection(projection, from, from);
  }
  return warp;
}

float RotationDegrees(const glm::quat& a, const glm::quat& b) {
  float cos_half = std::min(1.0f, std::abs(glm::dot(a, b)));
  return glm::degrees(2.0f * std::acos(cos_half));
}

SubFrameSmear PlanSubFrameSmear(const glm::mat4& projection,
                                const glm::quat& previous_rotation,
                                const glm::quat& rotation,
                                float begin,
                                float end,
                                glm::vec2 screen_size,
                                float tap_spacing_pixels,
                                int max_taps) {
  SubFrameSmear smear;
  begin = std::clamp(begin, 0.0f, 1.0f);
  end = std::clamp(end, begin, 1.0f);
  if (!(end - begin > 1e-6f)) {
    return smear;
  }
  // Rotation from the view of the previous sub-frame to the view of this one. Along the slerp,
  // the rotation from the view at fraction s to this sub-frame's view is a rotation about the
  // same axis by angle * (1 - s).
  const glm::mat3 frame_rotation = glm::mat3_cast(rotation);
  const glm::mat3 interval_rotation =
      frame_rotation * glm::transpose(glm::mat3_cast(previous_rotation));
  glm::quat relative = glm::normalize(glm::quat_cast(interval_rotation));
  if (relative.w < 0) {
    relative = -relative;
  }
  const float sin_half = glm::length(glm::vec3(relative.x, relative.y, relative.z));
  const float angle = 2.0f * std::atan2(sin_half, relative.w);
  if (!(angle * (end - begin) > 1e-7f)) {
    return smear;
  }
  const glm::vec3 axis = glm::vec3(relative.x, relative.y, relative.z) / sin_half;

  const glm::mat3 tex_from_view = TexCoordFromView(projection);
  const glm::mat3 view_from_tex = glm::inverse(tex_from_view);
  const glm::mat3 axial_view = glm::outerProduct(axis, axis);
  glm::mat3 cross_view(0.0f);  // cross_view * v == cross(axis, v)
  cross_view[0] = glm::vec3(0, axis.z, -axis.y);
  cross_view[1] = glm::vec3(-axis.z, 0, axis.x);
  cross_view[2] = glm::vec3(axis.y, -axis.x, 0);
  smear.axial = tex_from_view * axial_view * view_from_tex;
  smear.tangential = tex_from_view * cross_view * view_from_tex;
  smear.start_angle = angle * (1.0f - begin);
  smear.end_angle = angle * (1.0f - end);

  // On screen length of the piece, to space the taps.
  const glm::mat3 piece_reprojection = ComputeRotationReprojection(
      projection,
      glm::mat3_cast(glm::slerp(previous_rotation, rotation, end)),
      glm::mat3_cast(glm::slerp(previous_rotation, rotation, begin)));
  const float displacement = MaxReprojectionDisplacementPixels(piece_reprojection, screen_size);
  smear.taps = static_cast<int>(std::clamp(
      std::ceil(displacement / tap_spacing_pixels), 1.0f, static_cast<float>(std::max(max_taps, 1))));
  return smear;
}

glm::vec3 SmearTap(const SubFrameSmear& smear, glm::vec2 uv, float phi) {
  const glm::vec3 q(uv, 1.0f);
  const glm::vec3 a = smear.axial * q;
  const glm::vec3 t = smear.tangential * q;
  return a + std::cos(phi) * (q - a) + std::sin(phi) * t;
}

int SmearTapLimit(float weight, int taps_per_shutter, int max_taps) {
  const float share = std::ceil(std::max(weight, 0.0f) * static_cast<float>(taps_per_shutter));
  return static_cast<int>(std::clamp(share, 2.0f, static_cast<float>(std::max(max_taps, 2))));
}

}  // namespace aim
