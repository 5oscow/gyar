#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "aim/audio/audio_engine.h"
#include "aim/common/simple_types.h"
#include "aim/proto/settings.pb.h"

struct MIX_Mixer;

namespace aim {

enum class SoundType : u16 {
  CLICK_KILL = 1,
  CLICK_HIT = 2,
  CLICK_MISS = 3,
  RELOAD = 4,
  TRACKING_MISS = 5,
  TRACKING_HIT = 6,
  TRACKING_KILL = 7,
  METRONOME = 8,
  TARGET_EXPIRED = 9,
};

// Gain of the shoot sound when played with the hit. Allows the hit sound to be more prominent.
inline constexpr const float kShootAndHitGainLevel = 0.7f;

inline constexpr int kNumSoundTypes = 10;

const SoundItem& GetSoundItem(const SoundSettings& settings, SoundType type);
const char* SoundTypeName(SoundType type);

// What happened to the sounds of one type, for diagnostics and scripted tests.
struct SoundTypeStats {
  // One shot sounds asked for, and what became of them.
  u64 requested = 0;
  u64 played = 0;
  // The file is not loaded (missing or unreadable).
  u64 missing = 0;
  // Its volume is 0.
  u64 muted = 0;
  // Ticks the audio thread played for this type (tracking hit/miss).
  u64 cadence_ticks = 0;
};

// Loads sounds and plays them through the sample accurate AudioEngine.
class SoundManager {
 public:
  SoundManager(MIX_Mixer* mixer, const std::vector<std::filesystem::path>& sound_dirs);
  ~SoundManager();

  SoundManager(const SoundManager&) = delete;
  SoundManager& operator=(const SoundManager&) = delete;

  // time_ns is when the sound is for in the SDL_GetTicksNS() clock, e.g. the timestamp of the
  // input event that caused it. 0 means now.
  bool PlayLoadedSound(const SoundItem& item, float gain = 1.0f, u64 time_ns = 0);
  bool PlayLoadedSound(const SoundSettings& settings,
                       SoundType type,
                       float gain = 1.0f,
                       u64 time_ns = 0);
  bool LoadAndPlaySound(const SoundItem& item);

  void LoadSounds(const Settings& settings);
  // Applies the master volume of these settings to everything played from now on.
  void SetMasterVolume(const SoundSettings& sounds);

  std::vector<std::string> ListSounds();

  // The loaded clip and effective gain for the item, for scheduling a cadence. The clip is null if
  // the sound is not loaded.
  CadenceSound GetCadenceSound(const SoundItem& item, float gain = 1.0f);

  // Null if there is no audio device.
  AudioEngine* engine() {
    return engine_.get();
  }

  // Null if there is no audio device.
  AudioOutput* output() {
    return output_.get();
  }

  // Whether the file for this item is loaded and can be played.
  bool IsLoaded(const SoundItem& item) {
    return FindClip(item) != nullptr;
  }

  const std::array<SoundTypeStats, kNumSoundTypes>& stats() const {
    return stats_;
  }
  void ResetStats() {
    stats_ = {};
  }
  void CountCadenceTick(SoundType type) {
    stats_[(int)type % kNumSoundTypes].cadence_ticks++;
  }

 private:
  const AudioClip* MaybeLoadClip(const SoundItem& item);
  const AudioClip* FindClip(const SoundItem& item);

  // Clips are never freed while the engine is alive since the audio thread may be playing them.
  std::unordered_map<std::string, std::unique_ptr<AudioClip>> clip_cache_;
  std::vector<std::filesystem::path> sound_dirs_;
  MIX_Mixer* mixer_;
  std::unique_ptr<AudioEngine> engine_;
  // What the mixer calls: feeds the engine to the output in whatever format it currently has.
  std::unique_ptr<AudioOutput> output_;
  std::array<SoundTypeStats, kNumSoundTypes> stats_{};
  // Files already reported as missing, so the log has one line per file.
  std::unordered_set<std::string> reported_missing_;
};

}  // namespace aim
