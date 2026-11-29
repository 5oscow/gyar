#pragma once

#include <optional>
#include <string>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "aim/common/simple_types.h"

// What happened during one run, worked out from its replay: how fast targets died, where shots
// landed relative to the targets, where the view went and how fast it moved.
// Pure computation, kept free of UI and scenario code so it can be unit tested.
namespace aim {

struct Replay;
struct Target;

// The part of a target a shot is measured against.
struct AimShape {
  glm::vec3 center{0};
  // Horizontal and vertical half size (a sphere has both equal to its radius).
  float half_width = 1;
  float half_height = 1;
  // A pill: the centre slides along this axis, up to this far either side of `center`.
  glm::vec3 axis{0, 0, 1};
  float segment_half_length = 0;
};

// The shape of a target's body.
AimShape GetAimShape(const Target& target);
// The shape of a target's head (only meaningful when it has one).
AimShape GetHeadAimShape(const Target& target);

// Where a shot fired from origin along direction went relative to shape, in shape sizes:
// (0, 0) is dead centre, length 1 is the edge, +x is right and +y is up on screen (right and up
// are the camera's). Empty when the shape is behind the shot.
std::optional<glm::vec2> GetShotOffset(const glm::vec3& origin,
                                       const glm::vec3& direction,
                                       const glm::vec3& right,
                                       const glm::vec3& up,
                                       const AimShape& shape);

struct RunKill {
  // Seconds into the run.
  float time = 0;
  // Seconds from the target appearing to it dying.
  float time_to_kill = 0;
};

struct RunShot {
  float time = 0;
  bool is_hit = false;
  glm::vec2 offset{0};
};

// How a tracking run went, from where the crosshair was relative to the target every frame.
struct TrackingAnalysis {
  // Fraction of the run the crosshair was on a target.
  float on_target_fraction = 0;
  // Fraction on target in each second of the run.
  std::vector<float> on_target_times;
  std::vector<float> on_target_fractions;
  std::string on_target_summary;

  // Average distance of the crosshair from the target's centre, in target sizes.
  float mean_distance = 0;

  // Crosshair relative to the target while it moves, turned so the target is moving towards +x:
  // +x is ahead of the target, -x behind it (sampled down for drawing, clamped to kMaxShotOffset).
  std::vector<glm::vec2> motion_offsets;
  glm::vec2 mean_motion_offset{0};
  std::string motion_summary;

  // How far the view's movement lags behind the target's.
  std::optional<float> reaction_lag_seconds;
  std::string reaction_summary;
};

struct RunAnalysis {
  float duration_seconds = 0;

  // Time to kill, for kills whose target's spawn is known.
  std::vector<RunKill> kills;
  // Rolling median of time_to_kill, one per kill.
  std::vector<float> time_to_kill_trend;
  std::optional<float> mean_time_to_kill;
  // e.g. "Steady pace from start to finish." Empty with too few kills to tell.
  std::string time_to_kill_summary;

  // Shots measured against a target.
  std::vector<RunShot> shots;
  // Average offset of the shots (within kMaxShotOffset), i.e. the bias.
  glm::vec2 mean_offset{0};
  // Fraction of shots that landed within the target's size.
  float inside_fraction = 0;
  // e.g. "Shots centre on the target." Empty with too few shots to tell.
  std::string dispersion_summary;

  // Where the view pointed over the run, in degrees (yaw unwrapped, +yaw is right), sampled
  // evenly in time.
  std::vector<float> path_yaw;
  std::vector<float> path_pitch;
  // Where the view pointed at each kill.
  std::vector<glm::vec2> kill_points;
  // Where the view pointed at each missed shot.
  std::vector<glm::vec2> miss_points;

  // How fast the view turned, in degrees per second, averaged over kSpeedBucketSeconds buckets.
  std::vector<float> speed_times;
  std::vector<float> speeds;
  float mean_speed = 0;
  float peak_speed = 0;

  // For tracking runs.
  std::optional<TrackingAnalysis> tracking;
};

// Shots further than this many target sizes from the target are drawn at this distance and left out
// of the average.
inline constexpr float kMaxShotOffset = 3;
inline constexpr float kSpeedBucketSeconds = 0.05f;

RunAnalysis AnalyzeRun(const Replay& replay);

}  // namespace aim
