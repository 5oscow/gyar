#pragma once

#include <optional>

#include "SDL3/SDL_timer.h"
#include "aim/audio/audio_engine.h"
#include "aim/audio/sound_manager.h"
#include "aim/common/util.h"
#include "aim/core/application.h"
#include "aim/scenario/replay.h"
#include "aim/ui/ui_app.h"

namespace aim {

constexpr const float kDefaultHitSoundsPerSecond = 9;

constexpr const float kDefaultSlowHitSoundsPerSecond = 5;
constexpr const float kDefaultFastHitSoundsPerSecond = 15;

// Owns a cadence on the audio engine: a stream of ticks generated on the audio thread on an exact
// sample grid, so the spacing between ticks is exactly what was asked for no matter what the game
// loop is doing. Stops when destroyed.
class CadencePlayer {
 public:
  CadencePlayer(const CadenceParams& params, u64 start_ns, float initial_distance)
      : engine_(GetUiApp().sound_manager().engine()), params_(params) {
    if (engine_ != nullptr) {
      id_ = engine_->StartCadence(params, start_ns == 0 ? SDL_GetTicksNS() : start_ns);
      engine_->SetCadenceState(id_, initial_distance);
    }
  }

  ~CadencePlayer() {
    if (engine_ != nullptr) {
      engine_->StopCadence(id_, SDL_GetTicksNS());
    }
  }

  CadencePlayer(const CadencePlayer&) = delete;
  CadencePlayer& operator=(const CadencePlayer&) = delete;

  // distance: 0 = center of the target, 1 = edge, negative = off target.
  void SetState(float distance) {
    if (engine_ == nullptr) {
      return;
    }
    if (id_ == 0) {
      // The start did not get through (the engine's queue was full while the device stalled):
      // try again rather than stay silent for the rest of the hold.
      id_ = engine_->StartCadence(params_, SDL_GetTicksNS());
    }
    engine_->SetCadenceState(id_, distance);
  }

  // Records the ticks the audio thread played into the replay at the times they were due.
  void RecordTicks(i64 replay_now_micros, SoundType hit, SoundType miss, ReplayRecorder* replay) {
    if (engine_ == nullptr) {
      return;
    }
    u64 now_ns = SDL_GetTicksNS();
    CadenceTick tick;
    while (engine_->PopCadenceTick(id_, &tick)) {
      GetUiApp().sound_manager().CountCadenceTick(tick.hit ? hit : miss);
      if (replay == nullptr) {
        continue;
      }
      i64 ago_micros = tick.time_ns < now_ns ? (i64)((now_ns - tick.time_ns) / 1000) : 0;
      replay->PlaySound(std::max<i64>(replay_now_micros - ago_micros, 0), tick.hit ? hit : miss);
    }
  }

 private:
  AudioEngine* engine_ = nullptr;
  CadenceParams params_;
  u32 id_ = 0;
};

inline CadenceParams MakeTrackingCadenceParams(const SoundSettings& settings,
                                               double fast_interval_seconds,
                                               double slow_interval_seconds) {
  SoundManager& sounds = GetUiApp().sound_manager();
  CadenceParams params;
  params.hit = sounds.GetCadenceSound(settings.tracking_hit());
  params.miss = sounds.GetCadenceSound(settings.tracking_miss());
  params.fast_interval_seconds = fast_interval_seconds;
  params.slow_interval_seconds = slow_interval_seconds;
  return params;
}

// Plays the tracking hit or miss sound at a fixed rate while the fire button is held.
class TrackingSound {
 public:
  TrackingSound(const SoundSettings& settings,
                float hits_per_second,
                bool is_hitting,
                u64 start_ns = 0)
      : player_(MakeTrackingCadenceParams(
                    settings,
                    1.0 / FirstGreaterThanZero(hits_per_second, kDefaultHitSoundsPerSecond),
                    1.0 / FirstGreaterThanZero(hits_per_second, kDefaultHitSoundsPerSecond)),
                start_ns,
                is_hitting ? 0.0f : -1.0f) {}

  void DoTick(i64 replay_now_micros, bool is_hitting, ReplayRecorder* replay) {
    player_.SetState(is_hitting ? 0.0f : -1.0f);
    player_.RecordTicks(replay_now_micros, SoundType::TRACKING_HIT, SoundType::TRACKING_MISS, replay);
  }

 private:
  CadencePlayer player_;
};

// Plays the tracking sound faster the closer the aim is to the center of the target.
class ProximityTrackingSound {
 public:
  ProximityTrackingSound(const SoundSettings& settings,
                         float slow_hits_per_second,
                         float fast_hits_per_second,
                         std::optional<float> normalized_distance_from_center,
                         u64 start_ns = 0)
      : player_(MakeTrackingCadenceParams(
                    settings,
                    1.0 / FirstGreaterThanZero(fast_hits_per_second, kDefaultFastHitSoundsPerSecond),
                    1.0 / FirstGreaterThanZero(slow_hits_per_second, kDefaultSlowHitSoundsPerSecond)),
                start_ns,
                ToDistance(normalized_distance_from_center)) {}

  // Value from 0 to 1 when on the target. 0 plays at the fast rate, 1 at the slow rate. Off the
  // target the miss sound plays at the slow rate.
  void DoTick(i64 replay_now_micros,
              std::optional<float> normalized_distance_from_center,
              ReplayRecorder* replay) {
    player_.SetState(ToDistance(normalized_distance_from_center));
    player_.RecordTicks(replay_now_micros, SoundType::TRACKING_HIT, SoundType::TRACKING_MISS, replay);
  }

 private:
  static float ToDistance(std::optional<float> normalized_distance_from_center) {
    return normalized_distance_from_center.has_value()
               ? std::clamp(*normalized_distance_from_center, 0.0f, 1.0f)
               : -1.0f;
  }

  CadencePlayer player_;
};

}  // namespace aim
