#pragma once

#include <array>
#include <atomic>
#include <mutex>
#include <vector>

#include "aim/common/simple_types.h"

namespace aim {

// Decoded audio in the engine's output format: interleaved float frames at the engine's sample
// rate and channel count.
struct AudioClip {
  std::vector<float> samples;
  int channels = 2;

  i64 frames() const {
    return channels > 0 ? (i64)samples.size() / channels : 0;
  }
};

// Readies a decoded clip for sample accurate playback: drops the silent lead-in so the transient
// lands on the scheduled sample, drops the silent tail and fades out a tail that was cut off
// mid-waveform so it can't click.
void PrepareClip(AudioClip* clip, int sample_rate);

struct CadenceSound {
  const AudioClip* clip = nullptr;
  float gain = 1.0f;
};

// A steady stream of ticks generated on the audio thread, e.g. the tracking hit sound.
struct CadenceParams {
  CadenceSound hit;
  CadenceSound miss;
  // Seconds between ticks while the aim is at the center of the target (distance 0) and at its
  // edge or off target (distance 1). Equal values give a fixed rate on an exact sample grid.
  double fast_interval_seconds = 1;
  double slow_interval_seconds = 1;
};

struct CadenceTick {
  // When the tick was due, in the SDL_GetTicksNS() clock.
  u64 time_ns = 0;
  bool hit = false;
};

struct AudioEngineStats {
  u64 callbacks = 0;
  u64 max_callback_frames = 0;
  u64 late_starts = 0;
  u64 dropped = 0;
  u64 voice_steals = 0;
  u64 soft_clipped_buffers = 0;
  // Sounds that started playing (one shots and cadence ticks).
  u64 voices_started = 0;
  // Output frames that carried signal, and the loudest sample so far.
  u64 audible_frames = 0;
  float peak = 0;
  // Times the clock mapping was rebuilt after the device stalled.
  u64 clock_resets = 0;
};

// Sample accurate sound scheduler that runs inside the audio device callback.
//
// Every sound is given the time it should be heard for (for example the timestamp of the mouse
// click that fired the shot). The engine maps that time to an exact output sample using a fixed
// latency, so sounds keep their relative timing to the sample no matter how the game's frames or
// the audio buffers happen to line up. Cadences (tracking ticks, the metronome) are generated on
// the audio thread itself on an exact sample grid, so they are perfectly even even if the game
// stutters.
//
// Play/StartCadence/SetCadenceState/StopCadence/PopCadenceTick may be called from any thread other
// than the audio thread. Render is only called by the audio thread. The audio thread never takes
// a lock or allocates.
class AudioEngine {
 public:
  static constexpr int kMaxCadences = 4;
  static constexpr int kMaxVoices = 128;

  AudioEngine(int sample_rate, int channels, double latency_margin_seconds = 0.0025);

  AudioEngine(const AudioEngine&) = delete;
  AudioEngine& operator=(const AudioEngine&) = delete;

  int sample_rate() const {
    return sample_rate_;
  }
  int channels() const {
    return channels_;
  }

  // Plays the clip so that it starts at time_ns plus the engine latency. The clip must stay alive
  // for as long as the engine.
  void Play(const AudioClip* clip, float gain, u64 time_ns);

  // Starts ticking at start_ns. Returns an id for the other cadence calls, or 0 if all cadence
  // slots are in use.
  u32 StartCadence(const CadenceParams& params, u64 start_ns);
  // distance: 0 = at the center of the target, 1 = at its edge, negative = not on the target.
  void SetCadenceState(u32 id, float distance);
  // No tick due at or after stop_ns is played.
  void StopCadence(u32 id, u64 stop_ns);
  // Returns the ticks the audio thread played for this cadence, oldest first.
  bool PopCadenceTick(u32 id, CadenceTick* tick);

  void SetMasterGain(float gain);

  // Audio thread: mixes the scheduled sounds into the interleaved buffer `out` (adds to what is
  // there) and soft limits the result. now_ns is SDL_GetTicksNS() at the time of the call.
  void Render(float* out, int frames, u64 now_ns);

  AudioEngineStats GetStats() const;

 private:
  enum class CommandType : u8 { kPlay, kStartCadence, kStopCadence };

  struct Command {
    CommandType type = CommandType::kPlay;
    u64 time_ns = 0;
    const AudioClip* clip = nullptr;
    float gain = 0;
    u32 cadence_id = 0;
    CadenceParams params;
  };

  struct Voice {
    const AudioClip* clip = nullptr;
    float gain = 0;
    i64 start_frame = 0;
    i64 position = 0;
  };

  struct Cadence {
    bool active = false;
    u32 id = 0;
    CadenceParams params;
    bool fixed_rate = true;
    double fast_interval_frames = 0;
    double slow_interval_frames = 0;
    i64 anchor_frame = 0;
    i64 tick_count = 0;
    i64 last_frame = -1;
    i64 next_frame = 0;
    i64 stop_frame = INT64_MAX;
  };

  static constexpr int kCommandCapacity = 1024;
  static constexpr int kTickCapacity = 64;
  static constexpr int kClockWindow = 1024;

  struct TickRing {
    std::array<CadenceTick, kTickCapacity> ticks;
    std::array<u32, kTickCapacity> ids{};
    std::atomic<u32> head{0};  // Written by the audio thread.
    std::atomic<u32> tail{0};  // Written by the consumer.
  };

  bool PushCommand(const Command& command);
  void DrainCommands();
  void UpdateClock(int frames, u64 now_ns);
  i64 TimeToFrame(u64 time_ns) const;
  u64 FrameToTime(i64 frame) const;
  void StartVoice(const AudioClip* clip, float gain, i64 start_frame);
  void RunCadence(Cadence* cadence, int slot, i64 buffer_end);
  float ReadCadenceDistance(int slot, u32 id) const;

  const int sample_rate_;
  const int channels_;
  const double latency_margin_frames_;

  // Producer side.
  std::mutex producer_mu_;
  std::array<u32, kMaxCadences> producer_slot_ids_{};
  u32 next_cadence_generation_ = 1;

  // Command ring: single consumer (the audio thread), producers serialized by producer_mu_.
  std::array<Command, kCommandCapacity> commands_;
  std::atomic<u32> command_head_{0};
  std::atomic<u32> command_tail_{0};

  // Latest cadence state: (id << 32) | float bits of the distance.
  std::array<std::atomic<u64>, kMaxCadences> cadence_state_{};
  std::array<TickRing, kMaxCadences> tick_rings_;

  std::atomic<float> master_gain_{1.0f};

  // Audio thread state.
  std::array<Voice, kMaxVoices> voices_{};
  int num_voices_ = 0;
  std::array<Cadence, kMaxCadences> cadences_{};
  i64 frame_position_ = 0;
  double latency_frames_ = 0;

  // Clock mapping: frame = time * rate + clock_offset_ + latency. clock_offset_ is the maximum of
  // (buffer start frame - now * rate) over the last couple of seconds, i.e. the timeliest callback.
  std::array<double, kClockWindow> clock_candidates_{};
  std::array<u64, kClockWindow> clock_times_{};
  int clock_count_ = 0;
  int clock_next_ = 0;
  double clock_offset_ = 0;
  // The previous callback, to tell a device stall (much more time passed than audio was produced)
  // from ordinary jitter.
  u64 last_clock_now_ns_ = 0;
  i64 last_clock_frame_ = 0;

  std::atomic<u64> stat_callbacks_{0};
  std::atomic<u64> stat_max_callback_frames_{0};
  std::atomic<u64> stat_late_starts_{0};
  std::atomic<u64> stat_dropped_{0};
  std::atomic<u64> stat_voice_steals_{0};
  std::atomic<u64> stat_soft_clipped_{0};
  std::atomic<u64> stat_voices_started_{0};
  std::atomic<u64> stat_audible_frames_{0};
  std::atomic<float> stat_peak_{0};
  std::atomic<u64> stat_clock_resets_{0};
};

struct AudioOutputStats {
  // Times the output format changed (rate or channel count), and callbacks that had to be
  // converted because the output format differs from the engine's.
  u64 format_changes = 0;
  u64 converted_callbacks = 0;
  int channels = 0;
  int sample_rate = 0;
};

// Delivers the engine's sound to an output whose format may differ from the engine's and may change
// at any moment: the mixer follows the device, so a Bluetooth headset that drops to mono at a low
// rate when its microphone opens, or a new default device with another rate or channel count,
// changes it mid run. The sound must never stop or change pitch because of that.
//
// When the output matches the engine's format the engine renders straight into it, sample exact.
// Otherwise the engine keeps rendering in its own format and its sound is converted: stereo goes to
// the front pair (or is averaged for mono) and the rate is converted by cubic interpolation, on the
// engine's own clock, so timing and pitch stay right.
//
// Render is only called by the audio thread and never allocates or locks. Stats may be read from
// any thread.
class AudioOutput {
 public:
  explicit AudioOutput(AudioEngine* engine);

  AudioOutput(const AudioOutput&) = delete;
  AudioOutput& operator=(const AudioOutput&) = delete;

  // out: frames of `channels` interleaved floats at sample_rate, which the sound is added to.
  void Render(float* out, int frames, int channels, int sample_rate, u64 now_ns);

  AudioOutputStats GetStats() const;

 private:
  // Engine frames that can be held between callbacks (plus the interpolation history).
  static constexpr int kFifoFrames = 8192;

  void RenderConverted(float* out, int frames, int channels, int sample_rate, u64 now_ns);
  void ResetConversion();

  AudioEngine* engine_;
  const int engine_channels_;
  const int engine_rate_;
  // Engine frames rendered and not yet fully used, in the engine's format. Frame 0 is the history
  // frame before the read position.
  std::vector<float> fifo_;
  i64 fifo_frames_ = 0;
  // Read position into fifo_, in engine frames (always >= 1).
  double phase_ = 1;
  int last_channels_ = 0;
  int last_rate_ = 0;

  std::atomic<u64> stat_format_changes_{0};
  std::atomic<u64> stat_converted_callbacks_{0};
  std::atomic<int> stat_channels_{0};
  std::atomic<int> stat_rate_{0};
};

}  // namespace aim
