#include "sound_manager.h"

#include <cctype>
#include <cmath>
#include <format>
#include <unordered_set>

#include "SDL3/SDL_timer.h"
#include "SDL3_mixer/SDL_mixer.h"
#include "absl/algorithm/container.h"
#include "absl/log/log.h"
#include "glm/common.hpp"

namespace aim {
namespace {

constexpr const float kMaxGain = 2.0f;

// The mixer adopts the device's format whenever it changes (a Bluetooth headset going mono when
// its microphone opens, a new default device), so spec can differ from the engine's at any call.
void SDLCALL PostMixCallback(
    void* userdata, MIX_Mixer* mixer, const SDL_AudioSpec* spec, float* pcm, int samples) {
  auto* output = static_cast<AudioOutput*>(userdata);
  if (output == nullptr || spec == nullptr || spec->channels <= 0) {
    return;
  }
  output->Render(pcm, samples / spec->channels, spec->channels, spec->freq, SDL_GetTicksNS());
}

// The engine always mixes in stereo at a full rate, whatever the device does at startup: a headset
// that happens to be in its low rate mono mode when the game starts must not leave every sound in
// that quality for the whole session once it is back to normal.
constexpr int kEngineChannels = 2;
constexpr int kMinEngineRate = 44100;
constexpr int kFallbackEngineRate = 48000;

float GetPitch(const SoundItem& item) {
  return item.has_pitch_modifier() ? glm::clamp<float>(item.pitch_modifier(), 0.01f, 100.0f)
                                   : 1.0f;
}

std::string GetClipKey(const SoundItem& item) {
  return std::format("{}@{}", item.name(), GetPitch(item));
}

// Decodes the file straight into the engine's output format. A pitch modifier is baked in by
// resampling, which is how the mixer applied it before: higher pitch also plays faster.
std::unique_ptr<AudioClip> DecodeClip(const std::filesystem::path& path,
                                      int sample_rate,
                                      int channels,
                                      float pitch) {
  if (!std::filesystem::exists(path)) {
    return {};
  }
  MIX_AudioDecoder* decoder = MIX_CreateAudioDecoder(path.string().c_str(), 0);
  if (decoder == nullptr) {
    return {};
  }
  SDL_AudioSpec spec;
  spec.format = SDL_AUDIO_F32;
  spec.channels = channels;
  spec.freq = std::max(1, (int)std::lround(sample_rate / pitch));

  auto clip = std::make_unique<AudioClip>();
  clip->channels = channels;
  constexpr int kChunkFrames = 4096;
  std::vector<float> chunk(kChunkFrames * channels);
  // Hit sounds are short. Anything past this is not a hit sound.
  const size_t max_samples = (size_t)sample_rate * channels * 30;
  while (clip->samples.size() < max_samples) {
    int bytes = MIX_DecodeAudio(decoder, chunk.data(), (int)(chunk.size() * sizeof(float)), &spec);
    if (bytes <= 0) {
      break;
    }
    clip->samples.insert(clip->samples.end(), chunk.begin(), chunk.begin() + bytes / sizeof(float));
  }
  MIX_DestroyAudioDecoder(decoder);

  PrepareClip(clip.get(), sample_rate);
  return clip;
}

}  // namespace

const SoundItem& GetSoundItem(const SoundSettings& settings, SoundType type) {
  switch (type) {
    case SoundType::CLICK_MISS:
      return settings.click_miss();
    case SoundType::CLICK_HIT:
      return settings.click_hit();
    case SoundType::CLICK_KILL:
      return settings.click_kill();
    case SoundType::TRACKING_MISS:
      return settings.tracking_miss();
    case SoundType::TRACKING_HIT:
      return settings.tracking_hit();
    case SoundType::TRACKING_KILL:
      return settings.tracking_kill();
    case SoundType::METRONOME:
      return settings.metronome();
    case SoundType::RELOAD:
      return settings.reload();
    case SoundType::TARGET_EXPIRED:
      return settings.target_expired();
  }
  return SoundItem::default_instance();
}

const char* SoundTypeName(SoundType type) {
  switch (type) {
    case SoundType::CLICK_MISS:
      return "click_miss";
    case SoundType::CLICK_HIT:
      return "click_hit";
    case SoundType::CLICK_KILL:
      return "click_kill";
    case SoundType::TRACKING_MISS:
      return "tracking_miss";
    case SoundType::TRACKING_HIT:
      return "tracking_hit";
    case SoundType::TRACKING_KILL:
      return "tracking_kill";
    case SoundType::METRONOME:
      return "metronome";
    case SoundType::RELOAD:
      return "reload";
    case SoundType::TARGET_EXPIRED:
      return "target_expired";
  }
  return "unknown";
}

static bool IsSoundFileName(const std::string& filename) {
  std::string lower = filename;
  for (char& c : lower) {
    c = (char)std::tolower((unsigned char)c);
  }
  return lower.ends_with(".ogg") || lower.ends_with(".wav");
}

std::vector<std::string> SoundManager::ListSounds() {
  std::unordered_set<std::string> sound_names;
  for (const std::filesystem::path& dir : sound_dirs_) {
    if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir)) {
      continue;
    }

    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
      std::string filename = entry.path().filename().string();
      if (entry.is_regular_file() && IsSoundFileName(filename)) {
        sound_names.insert(filename);
      }
    }
  }

  std::vector<std::string> sorted_sound_names(sound_names.begin(), sound_names.end());
  absl::c_sort(sorted_sound_names);
  return sorted_sound_names;
}

SoundManager::SoundManager(MIX_Mixer* mixer, const std::vector<std::filesystem::path>& sound_dirs)
    : sound_dirs_(sound_dirs), mixer_(mixer) {
  if (mixer_ == nullptr) {
    return;
  }
  SDL_AudioSpec spec;
  if (!MIX_GetMixerFormat(mixer_, &spec) || spec.freq <= 0 || spec.channels <= 0) {
    LOG(ERROR) << "Unable to read the audio format: " << SDL_GetError();
    return;
  }
  int rate = spec.freq >= kMinEngineRate ? spec.freq : kFallbackEngineRate;
  engine_ = std::make_unique<AudioEngine>(rate, kEngineChannels);
  output_ = std::make_unique<AudioOutput>(engine_.get());
  if (!MIX_SetPostMixCallback(mixer_, PostMixCallback, output_.get())) {
    LOG(ERROR) << "Unable to attach the audio engine: " << SDL_GetError();
    output_ = {};
    engine_ = {};
    return;
  }
  LOG(INFO) << std::format("Audio engine: {} Hz, {} channels (device {} Hz, {} channels)",
                           rate, kEngineChannels, spec.freq, spec.channels);
}

SoundManager::~SoundManager() {
  if (engine_ && mixer_ != nullptr) {
    // Takes the mixer lock, so no callback is running once this returns.
    MIX_SetPostMixCallback(mixer_, nullptr, nullptr);
    AudioEngineStats stats = engine_->GetStats();
    AudioOutputStats output = output_->GetStats();
    LOG(INFO) << std::format(
        "Audio engine stats: callbacks={} max_frames={} late_starts={} dropped={} "
        "voice_steals={} soft_clipped_buffers={} clock_resets={} format_changes={} "
        "converted_callbacks={}",
        stats.callbacks,
        stats.max_callback_frames,
        stats.late_starts,
        stats.dropped,
        stats.voice_steals,
        stats.soft_clipped_buffers,
        stats.clock_resets,
        output.format_changes,
        output.converted_callbacks);
  }
}

void SoundManager::LoadSounds(const Settings& settings) {
  if (!engine_) {
    return;
  }
  const SoundSettings& s = settings.sounds();
  SetMasterVolume(s);
  std::vector<SoundItem> sounds{
      s.click_hit(),
      s.click_miss(),
      s.click_kill(),
      s.tracking_hit(),
      s.tracking_miss(),
      s.tracking_kill(),
      s.metronome(),
      s.reload(),
      s.target_expired(),
  };
  for (const SoundItem& item : sounds) {
    MaybeLoadClip(item);
  }
}

void SoundManager::SetMasterVolume(const SoundSettings& sounds) {
  if (!engine_) {
    return;
  }
  float level = sounds.has_master_volume_level() ? sounds.master_volume_level() : 1.0f;
  engine_->SetMasterGain(glm::clamp<float>(level, 0, kMaxGain));
}

bool SoundManager::LoadAndPlaySound(const SoundItem& item) {
  MaybeLoadClip(item);
  return PlayLoadedSound(item);
}

const AudioClip* SoundManager::FindClip(const SoundItem& item) {
  if (item.name().empty()) {
    return nullptr;
  }
  auto it = clip_cache_.find(GetClipKey(item));
  return it != clip_cache_.end() ? it->second.get() : nullptr;
}

const AudioClip* SoundManager::MaybeLoadClip(const SoundItem& item) {
  if (!engine_ || item.name().empty()) {
    return nullptr;
  }
  std::string key = GetClipKey(item);
  auto it = clip_cache_.find(key);
  if (it != clip_cache_.end()) {
    return it->second.get();
  }
  std::unique_ptr<AudioClip> clip;
  for (const std::filesystem::path& dir : sound_dirs_) {
    clip = DecodeClip(dir / item.name(), engine_->sample_rate(), engine_->channels(), GetPitch(item));
    if (clip) {
      break;
    }
  }
  if (!clip || clip->frames() == 0) {
    // Not cached, so a file that is added later is picked up the next time sounds are loaded.
    if (reported_missing_.insert(key).second) {
      LOG(WARNING) << std::format("Sound \"{}\" could not be loaded ({}).",
                                  item.name(),
                                  clip ? "it is silent" : "missing or not a readable audio file");
    }
    return nullptr;
  }
  reported_missing_.erase(key);
  const AudioClip* result = clip.get();
  clip_cache_[key] = std::move(clip);
  return result;
}

CadenceSound SoundManager::GetCadenceSound(const SoundItem& item, float gain) {
  CadenceSound sound;
  sound.clip = FindClip(item);
  sound.gain = gain * (item.has_volume_level() ? item.volume_level() : 1.0f);
  return sound;
}

bool SoundManager::PlayLoadedSound(const SoundItem& item, float gain, u64 time_ns) {
  if (!engine_) {
    return false;
  }
  const AudioClip* clip = FindClip(item);
  if (clip == nullptr) {
    return false;
  }
  float effective_gain = gain * (item.has_volume_level() ? item.volume_level() : 1.0f);
  engine_->Play(clip, effective_gain, time_ns == 0 ? SDL_GetTicksNS() : time_ns);
  return true;
}

bool SoundManager::PlayLoadedSound(const SoundSettings& settings,
                                   SoundType type,
                                   float gain,
                                   u64 time_ns) {
  const SoundItem& item = GetSoundItem(settings, type);
  SoundTypeStats& stats = stats_[(int)type % kNumSoundTypes];
  stats.requested++;
  if (!engine_ || FindClip(item) == nullptr) {
    stats.missing++;
    return false;
  }
  if (item.has_volume_level() && !(item.volume_level() > 0)) {
    stats.muted++;
    return true;
  }
  stats.played++;
  return PlayLoadedSound(item, gain, time_ns);
}

}  // namespace aim
