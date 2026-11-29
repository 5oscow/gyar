#pragma once

#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "aim/audio/sound_manager.h"
#include "aim/common/simple_types.h"
#include "aim/proto/scenario.pb.h"

namespace aim {

inline constexpr const int kRecordScoresPerSecond = 10;

struct Target;

struct ReplayTargetData {
  float radius = -1;
  glm::vec3 position{};
  u8 health = 255;
};

enum class ReplayEventType : u16 {
  REMOVE_TARGET = 1,
  PLAY_SOUND = 2,
  MOUSE_CLICK = 3,
};

struct PlaySoundEvent {
  SoundType sound;
};

struct ReplayTargetMetadata {
  u32 add_time_micros;
  u16 target_id;
  u16 data_channel;
  ReplayTargetData initial_data;
  float pill_height;
  bool is_ghost = false;
  bool has_health = false;
};

union ReplayEventData {
  PlaySoundEvent play_sound;
  u16 target_id;
  bool is_hit;
};

struct ReplayEvent {
  ReplayEventType type;
  ReplayEventData data{};
  u32 time_micros = 0;
};

// A shot, for the run analysis.
struct ReplayShot {
  u32 time_micros = 0;
  bool is_hit = false;
  // Where the shot went relative to the centre of the target it was aimed at, in target sizes
  // (1 = the target's edge): +x right, +y up on screen. Unset when there was nothing to aim at.
  bool has_offset = false;
  glm::vec2 offset{0};
};

// Where the crosshair was relative to the nearest target in one frame of a tracking run.
struct ReplayTrackingFrame {
  bool valid = false;
  u16 target_id = 0;
  // Crosshair relative to the target's centre, in target sizes (like ReplayShot::offset).
  glm::vec2 offset{0};
  // The view angles that would point at the target's centre (in the same terms as pitch_yaws).
  PitchYaw target_angles;
};

inline bool IsTrackingShotType(ShotType::TypeCase shot_type) {
  return shot_type == ShotType::kTrackingKill || shot_type == ShotType::kTrackingInvincible ||
         shot_type == ShotType::kTrackingProximity;
}

// A target killed, for the run analysis.
struct ReplayKill {
  u32 time_micros = 0;
  u16 target_id = 0;
};

struct Replay {
  Room room;
  ShotType::TypeCase shot_type = ShotType::TYPE_NOT_SET;
  u16 replay_fps;
  u16 num_targets;
  std::string scenario_name;
  std::vector<ReplayEvent> events;
  std::vector<ReplayTargetData> target_data;
  std::vector<PitchYaw> pitch_yaws;
  std::vector<ReplayTargetMetadata> target_metadata;
  std::vector<float> scores;
  std::vector<glm::vec3> camera_positions;
  std::vector<ReplayShot> shots;
  std::vector<ReplayKill> kills;
  // One per frame, for tracking runs only.
  std::vector<ReplayTrackingFrame> tracking;

  float GetApproximateSizeMb() const;
  float GetDurationSeconds() const;
};

class ReplayRecorder {
 public:
  ReplayRecorder(const std::string& scenario_name,
                 const Room& room,
                 ShotType::TypeCase shot_type,
                 u16 replay_fps,
                 i32 duration_seconds,
                 i32 num_targets,
                 bool requires_per_frame_target_data,
                 bool record_camera_position);

  void AddTarget(i64 now_micros, const Target& target);
  void RemoveTarget(i64 now_micros, u16 target_id);
  void PlaySound(i64 now_micros, SoundType sound);
  void SetPitchYaw(i64 frame_number, float pitch, float yaw);
  void SetCameraPosition(i64 frame_number, const glm::vec3& position);
  void AddMouseClick(i64 now_micros, bool is_hit);
  void AddScore(float score);
  void AddShot(i64 now_micros, bool is_hit, std::optional<glm::vec2> offset);
  void AddKill(i64 now_micros, u16 target_id);
  void SetTrackingFrame(i64 frame_number, const ReplayTrackingFrame& frame);
  bool records_tracking() const {
    return !replay_->tracking.empty();
  }

  void SnapshotTargets(i64 frame_number, const std::vector<Target>& targets);

  std::shared_ptr<Replay> replay() {
    return replay_;
  }

  // After the run is done call this to fill in  pitch_yaw from any missing frames.
  void FillInMissingPitchYaws();

 private:
  ReplayEvent& AddEvent(i64 now_micros, ReplayEventType type);
  i32 num_targets_;

  std::unordered_map<u16, u16> target_data_channel_map_;
  std::shared_ptr<Replay> replay_;
};

}  // namespace aim
