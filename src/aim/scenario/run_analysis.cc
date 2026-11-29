#include "run_analysis.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <unordered_map>

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include "aim/core/target.h"
#include "aim/scenario/replay.h"

namespace aim {
namespace {

// Kills on either side of each one in the time to kill trend.
constexpr int kTrendHalfWindow = 4;
// Fewest kills / shots to say anything about them.
constexpr int kMinKillsForSummary = 9;
constexpr int kMinShotsForSummary = 8;
// A change in time to kill from the first third of the run to the last smaller than this is steady.
constexpr float kSteadyChange = 0.1f;
// An average shot offset (in target sizes) below this is centred.
constexpr float kCentredOffset = 0.15f;
constexpr float kSlightOffset = 0.35f;
// The aim path is sampled down to at most this many points.
constexpr int kMaxPathPoints = 3000;

float Median(std::vector<float> values) {
  if (values.empty()) {
    return 0;
  }
  size_t mid = values.size() / 2;
  std::nth_element(values.begin(), values.begin() + mid, values.end());
  float median = values[mid];
  if (values.size() % 2 == 0) {
    median = (median + *std::max_element(values.begin(), values.begin() + mid)) * 0.5f;
  }
  return median;
}

float Mean(const std::vector<RunKill>& kills, size_t begin, size_t end) {
  float sum = 0;
  for (size_t i = begin; i < end; ++i) {
    sum += kills[i].time_to_kill;
  }
  return end > begin ? sum / (end - begin) : 0;
}

std::string TimeToKillSummary(const std::vector<RunKill>& kills) {
  if (kills.size() < kMinKillsForSummary) {
    return "";
  }
  size_t third = kills.size() / 3;
  float first = Mean(kills, 0, third);
  float last = Mean(kills, kills.size() - third, kills.size());
  if (first <= 0) {
    return "";
  }
  float change = (last - first) / first;
  int percent = static_cast<int>(std::round(std::abs(change) * 100));
  if (std::abs(change) < kSteadyChange) {
    return "Steady pace from start to finish.";
  }
  if (change > 0) {
    return std::format("Kills took {}% longer by the end of the run.", percent);
  }
  return std::format("Kills got {}% quicker as the run went on.", percent);
}

std::string DispersionSummary(const glm::vec2& mean, int num_shots) {
  if (num_shots < kMinShotsForSummary) {
    return "";
  }
  float size = glm::length(mean);
  if (size < kCentredOffset) {
    return "Shots centre on the target.";
  }
  std::string amount = size < kSlightOffset ? "slightly " : "";
  bool horizontal = std::abs(mean.x) >= kCentredOffset && std::abs(mean.x) >= 0.5f * std::abs(mean.y);
  bool vertical = std::abs(mean.y) >= kCentredOffset && std::abs(mean.y) >= 0.5f * std::abs(mean.x);
  std::string side = mean.x > 0 ? "right" : "left";
  std::string height = mean.y > 0 ? "high" : "low";
  if (horizontal && vertical) {
    return std::format("Shots land {}{} and {} of centre.", amount, height, side);
  }
  if (horizontal) {
    return std::format("Shots land {}{} of centre.", amount, side);
  }
  return std::format("Shots land {}{}.", amount, height);
}

// The rest of the run, in seconds: replays are sized for the whole scenario duration, but a run can
// end early. The running score is recorded every tenth of a second while it runs.
float GetRunSeconds(const Replay& replay) {
  float seconds = replay.GetDurationSeconds();
  if (!replay.scores.empty()) {
    seconds = std::min(seconds, replay.scores.size() / static_cast<float>(kRecordScoresPerSecond));
  }
  return seconds;
}

// Below this the target counts as standing still (degrees per second).
constexpr float kMovingSpeed = 5;
// Velocities are measured over this long, to smooth out mouse noise.
constexpr float kVelocityWindowSeconds = 0.025f;
constexpr float kMaxReactionLagSeconds = 0.4f;
constexpr float kMinReactionCorrelation = 0.3f;
constexpr int kMaxMotionPoints = 1500;
// A change in time on target from the first third of the run to the last smaller than this (in
// percentage points) is steady.
constexpr float kSteadyOnTargetPoints = 5;

std::string OnTargetSummary(float overall, float first, float last) {
  int percent = static_cast<int>(std::lround(overall * 100));
  int first_percent = static_cast<int>(std::lround(first * 100));
  int last_percent = static_cast<int>(std::lround(last * 100));
  if (std::abs(last_percent - first_percent) < kSteadyOnTargetPoints) {
    return std::format("On target {}% of the time, steady throughout.", percent);
  }
  return std::format("On target {}% of the time, {} from {}% early on to {}% by the end.",
                     percent,
                     last_percent < first_percent ? "dropping" : "rising",
                     first_percent,
                     last_percent);
}

std::string MotionSummary(float along) {
  if (std::abs(along) < kCentredOffset) {
    return "You keep pace with the target as it moves.";
  }
  std::string verb = along < 0 ? "trail" : "lead";
  std::string where = along < 0 ? "behind" : "ahead of";
  if (std::abs(along) < kSlightOffset) {
    return std::format("You {} slightly {} the target as it moves.", verb, where);
  }
  return std::format("You {} {} the target, about {:.1f} target sizes on average.",
                     verb,
                     where,
                     std::abs(along));
}

std::optional<TrackingAnalysis> AnalyzeTracking(const Replay& replay,
                                                const std::vector<float>& yaw,
                                                const std::vector<float>& pitch,
                                                float fps) {
  const std::vector<ReplayTrackingFrame>& frames = replay.tracking;
  size_t n = std::min(frames.size(), yaw.size());
  if (!IsTrackingShotType(replay.shot_type) || n < 2) {
    return {};
  }
  auto on_target = [&](size_t i) { return glm::length(frames[i].offset) <= 1; };

  TrackingAnalysis tracking;
  // Time on target: overall, per second and per third of the run.
  size_t valid = 0;
  size_t on = 0;
  double distance_sum = 0;
  size_t bucket = std::max<size_t>(1, std::lround(fps));
  for (size_t begin = 0; begin < n; begin += bucket) {
    size_t end = std::min(n, begin + bucket);
    size_t bucket_valid = 0;
    size_t bucket_on = 0;
    for (size_t i = begin; i < end; ++i) {
      if (!frames[i].valid) {
        continue;
      }
      bucket_valid++;
      bucket_on += on_target(i);
      distance_sum += glm::length(frames[i].offset);
    }
    valid += bucket_valid;
    on += bucket_on;
    if (bucket_valid > 0) {
      tracking.on_target_times.push_back((begin + end) * 0.5f / fps);
      tracking.on_target_fractions.push_back(bucket_on / static_cast<float>(bucket_valid));
    }
  }
  if (valid == 0) {
    return {};
  }
  tracking.on_target_fraction = on / static_cast<float>(valid);
  tracking.mean_distance = distance_sum / valid;
  auto fraction_between = [&](size_t begin, size_t end) {
    size_t v = 0;
    size_t o = 0;
    for (size_t i = begin; i < end; ++i) {
      if (frames[i].valid) {
        v++;
        o += on_target(i);
      }
    }
    return v > 0 ? o / static_cast<float>(v) : 0.0f;
  };
  if (n >= 3 * fps) {
    tracking.on_target_summary = OnTargetSummary(
        tracking.on_target_fraction, fraction_between(0, n / 3), fraction_between(n - n / 3, n));
  }

  // The target's direction in degrees, unwrapped while it's the same target.
  std::vector<float> target_yaw(n);
  std::vector<float> target_pitch(n);
  for (size_t i = 0; i < n; ++i) {
    target_pitch[i] = glm::degrees(frames[i].target_angles.pitch);
    target_yaw[i] = glm::degrees(frames[i].target_angles.yaw);
    if (i > 0 && frames[i].valid && frames[i - 1].valid &&
        frames[i].target_id == frames[i - 1].target_id) {
      target_yaw[i] += std::round((target_yaw[i - 1] - target_yaw[i]) / 360) * 360;
    }
  }

  // Velocities in degrees per second, measured over a few frames.
  size_t k = std::max<size_t>(1, std::lround(fps * kVelocityWindowSeconds));
  std::vector<std::optional<glm::vec2>> target_velocity(n);
  std::vector<glm::vec2> view_velocity(n, glm::vec2(0));
  for (size_t i = k; i < n; ++i) {
    float scale = fps / k;
    view_velocity[i] = glm::vec2((yaw[i] - yaw[i - k]) * std::cos(glm::radians(pitch[i])),
                                 pitch[i] - pitch[i - k]) *
                       scale;
    if (frames[i].valid && frames[i - k].valid && frames[i].target_id == frames[i - k].target_id) {
      target_velocity[i] =
          glm::vec2((target_yaw[i] - target_yaw[i - k]) * std::cos(glm::radians(target_pitch[i])),
                    target_pitch[i] - target_pitch[i - k]) *
          scale;
    }
  }

  // The crosshair relative to the moving target, turned to the target's direction of travel.
  std::vector<glm::vec2> motion;
  glm::vec2 motion_sum{0};
  int motion_averaged = 0;
  for (size_t i = 0; i < n; ++i) {
    if (!target_velocity[i] || glm::length(*target_velocity[i]) < kMovingSpeed) {
      continue;
    }
    glm::vec2 d = glm::normalize(*target_velocity[i]);
    glm::vec2 o = frames[i].offset;
    glm::vec2 turned(glm::dot(o, d), d.x * o.y - d.y * o.x);
    float size = glm::length(turned);
    if (size <= kMaxShotOffset) {
      motion_sum += turned;
      motion_averaged++;
    } else {
      turned *= kMaxShotOffset / size;
    }
    motion.push_back(turned);
  }
  if (motion_averaged > 0) {
    tracking.mean_motion_offset = motion_sum / static_cast<float>(motion_averaged);
  }
  size_t step = std::max<size_t>(1, (motion.size() + kMaxMotionPoints - 1) / kMaxMotionPoints);
  for (size_t i = 0; i < motion.size(); i += step) {
    tracking.motion_offsets.push_back(motion[i]);
  }
  if (motion.size() >= fps * 0.5f) {
    tracking.motion_summary = MotionSummary(tracking.mean_motion_offset.x);
  }

  // Reaction lag: the delay at which the view's movement best matches the target's.
  size_t max_lag = std::lround(fps * kMaxReactionLagSeconds);
  size_t samples = 0;
  for (size_t i = 0; i < n; ++i) {
    samples += target_velocity[i].has_value();
  }
  if (samples >= 2 * fps) {
    float best_correlation = 0;
    std::optional<size_t> best_lag;
    for (size_t lag = 0; lag <= max_lag; ++lag) {
      double dot = 0;
      double target_power = 0;
      double view_power = 0;
      for (size_t i = k; i + lag < n; ++i) {
        if (!target_velocity[i]) {
          continue;
        }
        const glm::vec2& t = *target_velocity[i];
        const glm::vec2& v = view_velocity[i + lag];
        dot += glm::dot(t, v);
        target_power += glm::dot(t, t);
        view_power += glm::dot(v, v);
      }
      if (target_power <= 0 || view_power <= 0) {
        continue;
      }
      float correlation = dot / std::sqrt(target_power * view_power);
      if (correlation > best_correlation) {
        best_correlation = correlation;
        best_lag = lag;
      }
    }
    if (best_lag && best_correlation >= kMinReactionCorrelation) {
      float lag_seconds = *best_lag / fps;
      tracking.reaction_lag_seconds = lag_seconds;
      tracking.reaction_summary =
          lag_seconds < 0.03f
              ? "Your view moves with the target, with almost no delay."
              : std::format("Your view follows the target's moves about {} ms behind.",
                            static_cast<int>(std::lround(lag_seconds * 1000)));
    }
  }
  return tracking;
}

}  // namespace

AimShape GetAimShape(const Target& target) {
  AimShape shape;
  shape.center = target.position;
  if (target.box_half_extents != glm::vec3(0)) {
    shape.half_width = std::max(target.box_half_extents.x, target.box_half_extents.y);
    shape.half_height = target.box_half_extents.z;
  } else if (target.is_pill) {
    shape.half_width = target.radius;
    shape.half_height = target.radius;
    shape.axis = target.pill_up;
    shape.segment_half_length = std::max(0.0f, target.height * 0.5f - target.radius);
  } else {
    shape.half_width = target.radius;
    shape.half_height = target.radius * target.vertical_scale;
  }
  return shape;
}

AimShape GetHeadAimShape(const Target& target) {
  AimShape shape;
  shape.center = target.position + target.head_offset;
  shape.half_width = target.head_radius;
  shape.half_height = target.head_radius;
  return shape;
}

std::optional<glm::vec2> GetShotOffset(const glm::vec3& origin,
                                       const glm::vec3& direction,
                                       const glm::vec3& right,
                                       const glm::vec3& up,
                                       const AimShape& shape) {
  if (glm::length(direction) < 1e-6f || shape.half_width <= 0 || shape.half_height <= 0) {
    return {};
  }
  glm::vec3 front = glm::normalize(direction);
  glm::vec3 center = shape.center;
  if (shape.segment_half_length > 0 && glm::length(shape.axis) > 1e-6f) {
    // The point of the pill's core closest to the shot.
    glm::vec3 axis = glm::normalize(shape.axis);
    glm::vec3 to_center = shape.center - origin;
    float b = glm::dot(axis, front);
    float denominator = 1 - b * b;
    float s = 0;
    if (denominator > 1e-6f) {
      s = (b * glm::dot(front, to_center) - glm::dot(axis, to_center)) / denominator;
    }
    s = std::clamp(s, -shape.segment_half_length, shape.segment_half_length);
    center = shape.center + axis * s;
  }

  glm::vec3 to_target = center - origin;
  float forward = glm::dot(to_target, front);
  float distance = glm::length(to_target);
  if (forward <= 1e-4f || distance <= 1e-4f) {
    return {};
  }

  // Screen axes around the shot direction (it can differ from the view with weapon spread).
  glm::vec3 screen_right = right - front * glm::dot(right, front);
  if (glm::length(screen_right) < 1e-6f) {
    screen_right = glm::cross(front, up);
  }
  screen_right = glm::normalize(screen_right);
  glm::vec3 screen_up = glm::normalize(glm::cross(screen_right, front));
  if (glm::dot(screen_up, up) < 0) {
    screen_up = -screen_up;
  }

  float target_x = std::atan2(glm::dot(to_target, screen_right), forward);
  float target_y = std::atan2(glm::dot(to_target, screen_up), forward);
  float size_x = std::atan(shape.half_width / distance);
  float size_y = std::atan(shape.half_height / distance);
  // The target is at target_x from the shot, so the shot is at -target_x from the target.
  return glm::vec2(-target_x / size_x, -target_y / size_y);
}

RunAnalysis AnalyzeRun(const Replay& replay) {
  RunAnalysis analysis;
  if (replay.replay_fps == 0) {
    return analysis;
  }
  const float fps = replay.replay_fps;
  analysis.duration_seconds = GetRunSeconds(replay);

  // Time to kill: from the target's (latest) spawn to its kill.
  std::unordered_map<u16, std::vector<u32>> spawn_times;
  for (const ReplayTargetMetadata& metadata : replay.target_metadata) {
    spawn_times[metadata.target_id].push_back(metadata.add_time_micros);
  }
  for (const ReplayKill& kill : replay.kills) {
    auto it = spawn_times.find(kill.target_id);
    if (it == spawn_times.end()) {
      continue;
    }
    std::optional<u32> spawn;
    for (u32 time : it->second) {
      if (time <= kill.time_micros && (!spawn || time > *spawn)) {
        spawn = time;
      }
    }
    if (!spawn) {
      continue;
    }
    analysis.kills.push_back(
        {kill.time_micros * 1e-6f, (kill.time_micros - *spawn) * 1e-6f});
  }
  if (!analysis.kills.empty()) {
    float sum = 0;
    for (size_t i = 0; i < analysis.kills.size(); ++i) {
      sum += analysis.kills[i].time_to_kill;
      size_t begin = i >= kTrendHalfWindow ? i - kTrendHalfWindow : 0;
      size_t end = std::min(analysis.kills.size(), i + kTrendHalfWindow + 1);
      std::vector<float> window;
      for (size_t j = begin; j < end; ++j) {
        window.push_back(analysis.kills[j].time_to_kill);
      }
      analysis.time_to_kill_trend.push_back(Median(std::move(window)));
    }
    analysis.mean_time_to_kill = sum / analysis.kills.size();
  }
  analysis.time_to_kill_summary = TimeToKillSummary(analysis.kills);

  // Dispersion.
  glm::vec2 offset_sum{0};
  int num_averaged = 0;
  int num_inside = 0;
  for (const ReplayShot& shot : replay.shots) {
    if (!shot.has_offset) {
      continue;
    }
    glm::vec2 offset = shot.offset;
    float size = glm::length(offset);
    if (size <= 1) {
      num_inside++;
    }
    if (size <= kMaxShotOffset) {
      offset_sum += offset;
      num_averaged++;
    } else {
      offset *= kMaxShotOffset / size;
    }
    analysis.shots.push_back({shot.time_micros * 1e-6f, shot.is_hit, offset});
  }
  if (num_averaged > 0) {
    analysis.mean_offset = offset_sum / static_cast<float>(num_averaged);
  }
  if (!analysis.shots.empty()) {
    analysis.inside_fraction = num_inside / static_cast<float>(analysis.shots.size());
  }
  analysis.dispersion_summary = DispersionSummary(analysis.mean_offset, analysis.shots.size());

  // Aim path and view speed.
  size_t num_frames =
      std::min(replay.pitch_yaws.size(), static_cast<size_t>(analysis.duration_seconds * fps));
  if (num_frames < 2) {
    return analysis;
  }
  std::vector<float> yaw(num_frames);
  std::vector<float> pitch(num_frames);
  float unwrap = 0;
  for (size_t i = 0; i < num_frames; ++i) {
    float raw = glm::degrees(replay.pitch_yaws[i].yaw);
    if (i > 0) {
      float step = raw + unwrap - yaw[i - 1];
      if (step > 180) {
        unwrap -= 360;
      } else if (step < -180) {
        unwrap += 360;
      }
    }
    yaw[i] = raw + unwrap;
    pitch[i] = glm::degrees(replay.pitch_yaws[i].pitch);
  }

  size_t step = std::max<size_t>(1, (num_frames + kMaxPathPoints - 1) / kMaxPathPoints);
  for (size_t i = 0; i < num_frames; i += step) {
    analysis.path_yaw.push_back(yaw[i]);
    analysis.path_pitch.push_back(pitch[i]);
  }
  auto point_at = [&](u32 time_micros) {
    size_t frame = std::min(num_frames - 1, static_cast<size_t>(time_micros * 1e-6 * fps));
    return glm::vec2(yaw[frame], pitch[frame]);
  };
  for (const ReplayKill& kill : replay.kills) {
    analysis.kill_points.push_back(point_at(kill.time_micros));
  }
  for (const ReplayShot& shot : replay.shots) {
    if (!shot.is_hit) {
      analysis.miss_points.push_back(point_at(shot.time_micros));
    }
  }

  size_t bucket_frames = std::max<size_t>(1, std::lround(kSpeedBucketSeconds * fps));
  float total_angle = 0;
  for (size_t begin = 1; begin < num_frames; begin += bucket_frames) {
    size_t end = std::min(num_frames, begin + bucket_frames);
    float angle = 0;
    for (size_t i = begin; i < end; ++i) {
      float horizontal = (yaw[i] - yaw[i - 1]) * std::cos(glm::radians(pitch[i]));
      float vertical = pitch[i] - pitch[i - 1];
      angle += std::sqrt(horizontal * horizontal + vertical * vertical);
    }
    total_angle += angle;
    float seconds = (end - begin) / fps;
    float speed = angle / seconds;
    analysis.speed_times.push_back((begin + end) * 0.5f / fps);
    analysis.speeds.push_back(speed);
    analysis.peak_speed = std::max(analysis.peak_speed, speed);
  }
  analysis.mean_speed = total_angle / ((num_frames - 1) / fps);
  analysis.tracking = AnalyzeTracking(replay, yaw, pitch, fps);
  return analysis;
}

}  // namespace aim
