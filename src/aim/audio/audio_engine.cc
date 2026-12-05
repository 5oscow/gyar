#include "audio_engine.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace aim {
namespace {

// Anything quieter than this before the first transient is dropped (-60 dBFS).
constexpr float kLeadInSilence = 0.001f;
// Anything quieter than this at the end is dropped (-80 dBFS).
constexpr float kTailSilence = 0.0001f;
// A clip that still has signal above this at its last sample gets a short fade out (-60 dBFS).
constexpr float kAbruptTail = 0.001f;
constexpr double kTailFadeSeconds = 0.002;

// Peaks above this level are smoothly limited instead of hard clipped (-1 dBFS).
constexpr float kSoftClipThreshold = 0.891f;

// Sounds that would start more than this long ago (e.g. after the audio device stalled) are dropped
// instead of played late.
constexpr double kMaxLateSeconds = 0.1;

// Clock mapping window.
constexpr u64 kClockWindowNs = 2'000'000'000;

constexpr double kMinIntervalSeconds = 0.001;

// Output above this counts as audible in the stats (-60 dBFS).
constexpr float kAudibleLevel = 0.001f;

// A callback this much later than the audio produced since the previous one means the device
// stalled (a route change, a stuck audio thread), not jitter.
constexpr double kStallNs = 150'000'000;

float MaxAbsInFrame(const AudioClip& clip, i64 frame) {
  float value = 0;
  for (int c = 0; c < clip.channels; ++c) {
    value = std::max(value, std::abs(clip.samples[frame * clip.channels + c]));
  }
  return value;
}

float SoftClip(float x) {
  float magnitude = std::abs(x);
  if (magnitude <= kSoftClipThreshold) {
    return x;
  }
  constexpr float kHeadroom = 1.0f - kSoftClipThreshold;
  float limited =
      kSoftClipThreshold + kHeadroom * std::tanh((magnitude - kSoftClipThreshold) / kHeadroom);
  return x < 0 ? -limited : limited;
}

u32 SlotOf(u32 id) {
  return id & 0xF;
}

}  // namespace

void PrepareClip(AudioClip* clip, int sample_rate) {
  if (clip->channels <= 0) {
    clip->samples.clear();
    return;
  }
  i64 frames = clip->frames();
  clip->samples.resize(frames * clip->channels);

  i64 first = 0;
  while (first < frames && MaxAbsInFrame(*clip, first) < kLeadInSilence) {
    ++first;
  }
  i64 end = frames;
  while (end > first && MaxAbsInFrame(*clip, end - 1) < kTailSilence) {
    --end;
  }
  if (first >= end) {
    clip->samples.clear();
    return;
  }
  clip->samples.erase(clip->samples.begin() + end * clip->channels, clip->samples.end());
  clip->samples.erase(clip->samples.begin(), clip->samples.begin() + first * clip->channels);

  frames = clip->frames();
  if (MaxAbsInFrame(*clip, frames - 1) >= kAbruptTail) {
    i64 fade_frames = std::min<i64>(frames / 4, std::llround(kTailFadeSeconds * sample_rate));
    for (i64 i = 0; i < fade_frames; ++i) {
      i64 frame = frames - fade_frames + i;
      // Raised cosine from 1 down to 0 at one past the last frame.
      double t = (i + 1) / (double)fade_frames;
      float gain = (float)(0.5 * (1.0 + std::cos(t * 3.14159265358979323846)));
      for (int c = 0; c < clip->channels; ++c) {
        clip->samples[frame * clip->channels + c] *= gain;
      }
    }
  }
}

AudioEngine::AudioEngine(int sample_rate, int channels, double latency_margin_seconds)
    : sample_rate_(std::max(sample_rate, 1)),
      channels_(std::max(channels, 1)),
      latency_margin_frames_(latency_margin_seconds * sample_rate_) {}

bool AudioEngine::PushCommand(const Command& command) {
  u32 head = command_head_.load(std::memory_order_relaxed);
  u32 tail = command_tail_.load(std::memory_order_acquire);
  if (head - tail >= kCommandCapacity) {
    stat_dropped_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  commands_[head % kCommandCapacity] = command;
  command_head_.store(head + 1, std::memory_order_release);
  return true;
}

void AudioEngine::Play(const AudioClip* clip, float gain, u64 time_ns) {
  if (clip == nullptr || clip->frames() == 0 || !(gain > 0)) {
    return;
  }
  Command command;
  command.type = CommandType::kPlay;
  command.clip = clip;
  command.gain = gain;
  command.time_ns = time_ns;
  std::lock_guard lock(producer_mu_);
  PushCommand(command);
}

u32 AudioEngine::StartCadence(const CadenceParams& params, u64 start_ns) {
  std::lock_guard lock(producer_mu_);
  for (u32 slot = 0; slot < kMaxCadences; ++slot) {
    if (producer_slot_ids_[slot] != 0) {
      continue;
    }
    u32 id = (next_cadence_generation_++ << 4) | slot;
    if (next_cadence_generation_ >= (1u << 27)) {
      next_cadence_generation_ = 1;
    }
    Command command;
    command.type = CommandType::kStartCadence;
    command.cadence_id = id;
    command.params = params;
    command.time_ns = start_ns;
    // Not on the target until told otherwise.
    cadence_state_[slot].store(((u64)id << 32) | std::bit_cast<u32>(-1.0f),
                               std::memory_order_release);
    if (!PushCommand(command)) {
      return 0;
    }
    producer_slot_ids_[slot] = id;
    return id;
  }
  return 0;
}

void AudioEngine::SetCadenceState(u32 id, float distance) {
  if (id == 0) {
    return;
  }
  cadence_state_[SlotOf(id)].store(((u64)id << 32) | std::bit_cast<u32>(distance),
                                   std::memory_order_release);
}

void AudioEngine::StopCadence(u32 id, u64 stop_ns) {
  if (id == 0) {
    return;
  }
  std::lock_guard lock(producer_mu_);
  u32 slot = SlotOf(id);
  if (producer_slot_ids_[slot] != id) {
    return;
  }
  Command command;
  command.type = CommandType::kStopCadence;
  command.cadence_id = id;
  command.time_ns = stop_ns;
  // If the ring is full the audio thread is not running, so the cadence isn't either. Free the
  // slot regardless. A newer start for this slot replaces the cadence on the audio thread.
  PushCommand(command);
  producer_slot_ids_[slot] = 0;
}

bool AudioEngine::PopCadenceTick(u32 id, CadenceTick* tick) {
  if (id == 0) {
    return false;
  }
  TickRing& ring = tick_rings_[SlotOf(id)];
  while (true) {
    u32 tail = ring.tail.load(std::memory_order_relaxed);
    u32 head = ring.head.load(std::memory_order_acquire);
    if (tail == head) {
      return false;
    }
    u32 index = tail % kTickCapacity;
    CadenceTick value = ring.ticks[index];
    u32 value_id = ring.ids[index];
    ring.tail.store(tail + 1, std::memory_order_release);
    if (value_id == id) {
      *tick = value;
      return true;
    }
  }
}

void AudioEngine::SetMasterGain(float gain) {
  master_gain_.store(std::max(gain, 0.0f), std::memory_order_relaxed);
}

AudioEngineStats AudioEngine::GetStats() const {
  AudioEngineStats stats;
  stats.callbacks = stat_callbacks_.load(std::memory_order_relaxed);
  stats.max_callback_frames = stat_max_callback_frames_.load(std::memory_order_relaxed);
  stats.late_starts = stat_late_starts_.load(std::memory_order_relaxed);
  stats.dropped = stat_dropped_.load(std::memory_order_relaxed);
  stats.voice_steals = stat_voice_steals_.load(std::memory_order_relaxed);
  stats.soft_clipped_buffers = stat_soft_clipped_.load(std::memory_order_relaxed);
  stats.voices_started = stat_voices_started_.load(std::memory_order_relaxed);
  stats.audible_frames = stat_audible_frames_.load(std::memory_order_relaxed);
  stats.peak = stat_peak_.load(std::memory_order_relaxed);
  stats.clock_resets = stat_clock_resets_.load(std::memory_order_relaxed);
  return stats;
}

void AudioEngine::UpdateClock(int frames, u64 now_ns) {
  if (last_clock_now_ns_ != 0 && now_ns > last_clock_now_ns_) {
    double produced_ns = (double)(frame_position_ - last_clock_frame_) * 1e9 / sample_rate_;
    if ((double)(now_ns - last_clock_now_ns_) > produced_ns + kStallNs) {
      // The callbacks before the stall no longer describe where the device is. Kept, they would
      // hold the mapping for a couple of seconds and every new sound would play late by the
      // length of the stall.
      clock_count_ = 0;
      clock_next_ = 0;
      stat_clock_resets_.fetch_add(1, std::memory_order_relaxed);
    }
  }
  last_clock_now_ns_ = now_ns;
  last_clock_frame_ = frame_position_;

  double candidate = (double)frame_position_ - (double)now_ns * sample_rate_ * 1e-9;
  clock_candidates_[clock_next_] = candidate;
  clock_times_[clock_next_] = now_ns;
  clock_next_ = (clock_next_ + 1) % kClockWindow;
  clock_count_ = std::min(clock_count_ + 1, kClockWindow);

  double best = candidate;
  for (int i = 0; i < clock_count_; ++i) {
    if (now_ns - clock_times_[i] <= kClockWindowNs) {
      best = std::max(best, clock_candidates_[i]);
    }
  }
  clock_offset_ = best;

  latency_frames_ = std::max(latency_frames_, frames + latency_margin_frames_);
}

i64 AudioEngine::TimeToFrame(u64 time_ns) const {
  return std::llround((double)time_ns * sample_rate_ * 1e-9 + clock_offset_ + latency_frames_);
}

u64 AudioEngine::FrameToTime(i64 frame) const {
  double seconds = (frame - clock_offset_ - latency_frames_) / sample_rate_;
  return seconds <= 0 ? 0 : (u64)std::llround(seconds * 1e9);
}

void AudioEngine::StartVoice(const AudioClip* clip, float gain, i64 start_frame) {
  if (clip == nullptr || clip->frames() == 0 || clip->channels != channels_ || !(gain > 0)) {
    return;
  }
  Voice* voice = nullptr;
  if (num_voices_ < kMaxVoices) {
    voice = &voices_[num_voices_++];
  } else {
    // Out of voices: replace the one that has played the longest, which is the quietest.
    voice = &voices_[0];
    for (Voice& v : voices_) {
      if (v.position > voice->position) {
        voice = &v;
      }
    }
    stat_voice_steals_.fetch_add(1, std::memory_order_relaxed);
  }
  voice->clip = clip;
  voice->gain = gain;
  voice->start_frame = start_frame;
  voice->position = 0;
  stat_voices_started_.fetch_add(1, std::memory_order_relaxed);
}

void AudioEngine::DrainCommands() {
  u32 tail = command_tail_.load(std::memory_order_relaxed);
  u32 head = command_head_.load(std::memory_order_acquire);
  const i64 max_late_frames = std::llround(kMaxLateSeconds * sample_rate_);
  for (; tail != head; ++tail) {
    const Command& command = commands_[tail % kCommandCapacity];
    switch (command.type) {
      case CommandType::kPlay: {
        i64 frame = TimeToFrame(command.time_ns);
        if (frame < frame_position_ - max_late_frames) {
          stat_dropped_.fetch_add(1, std::memory_order_relaxed);
          break;
        }
        if (frame < frame_position_) {
          stat_late_starts_.fetch_add(1, std::memory_order_relaxed);
          frame = frame_position_;
        }
        StartVoice(command.clip, command.gain * master_gain_.load(std::memory_order_relaxed), frame);
        break;
      }
      case CommandType::kStartCadence: {
        Cadence& cadence = cadences_[SlotOf(command.cadence_id)];
        cadence = {};
        cadence.active = true;
        cadence.id = command.cadence_id;
        cadence.params = command.params;
        double fast = std::max(command.params.fast_interval_seconds, kMinIntervalSeconds);
        double slow = std::max(command.params.slow_interval_seconds, kMinIntervalSeconds);
        cadence.fixed_rate = std::abs(fast - slow) < 1e-9;
        cadence.fast_interval_frames = fast * sample_rate_;
        cadence.slow_interval_frames = slow * sample_rate_;
        cadence.anchor_frame = std::max(TimeToFrame(command.time_ns), frame_position_);
        cadence.next_frame = cadence.anchor_frame;
        break;
      }
      case CommandType::kStopCadence: {
        Cadence& cadence = cadences_[SlotOf(command.cadence_id)];
        if (cadence.active && cadence.id == command.cadence_id) {
          cadence.stop_frame = TimeToFrame(command.time_ns);
        }
        break;
      }
    }
  }
  command_tail_.store(tail, std::memory_order_release);
}

float AudioEngine::ReadCadenceDistance(int slot, u32 id) const {
  u64 state = cadence_state_[slot].load(std::memory_order_acquire);
  if ((u32)(state >> 32) != id) {
    return -1;
  }
  return std::bit_cast<float>((u32)(state & 0xFFFFFFFFu));
}

void AudioEngine::RunCadence(Cadence* cadence, int slot, i64 buffer_end) {
  while (cadence->active) {
    i64 next;
    if (cadence->fixed_rate || cadence->last_frame < 0) {
      next = cadence->next_frame;
      if (cadence->fixed_rate && next < frame_position_) {
        // Missed ticks (the device stalled): continue on the same grid.
        double interval = cadence->fast_interval_frames;
        i64 k = (i64)std::ceil((frame_position_ - cadence->anchor_frame) / interval);
        cadence->tick_count = k;
        next = cadence->anchor_frame + std::llround(k * interval);
      }
    } else {
      // The interval follows how close to the center the aim is right now.
      float distance = ReadCadenceDistance(slot, cadence->id);
      double t = distance < 0 ? 1.0 : std::clamp<double>(distance, 0.0, 1.0);
      double interval =
          cadence->fast_interval_frames +
          std::abs(cadence->slow_interval_frames - cadence->fast_interval_frames) * t;
      next = std::max(cadence->last_frame + std::llround(interval), frame_position_);
    }

    if (next >= cadence->stop_frame) {
      cadence->active = false;
      break;
    }
    if (next >= buffer_end) {
      cadence->next_frame = next;
      break;
    }

    bool hit = ReadCadenceDistance(slot, cadence->id) >= 0;
    const CadenceSound& sound = hit ? cadence->params.hit : cadence->params.miss;
    StartVoice(sound.clip, sound.gain * master_gain_.load(std::memory_order_relaxed), next);

    TickRing& ring = tick_rings_[slot];
    u32 head = ring.head.load(std::memory_order_relaxed);
    u32 tail = ring.tail.load(std::memory_order_acquire);
    if (head - tail < kTickCapacity) {
      ring.ticks[head % kTickCapacity] = CadenceTick{FrameToTime(next), hit};
      ring.ids[head % kTickCapacity] = cadence->id;
      ring.head.store(head + 1, std::memory_order_release);
    }

    cadence->last_frame = next;
    if (cadence->fixed_rate) {
      cadence->tick_count++;
      cadence->next_frame =
          cadence->anchor_frame + std::llround(cadence->tick_count * cadence->fast_interval_frames);
    }
  }
}

void AudioEngine::Render(float* out, int frames, u64 now_ns) {
  if (frames <= 0) {
    return;
  }
  stat_callbacks_.fetch_add(1, std::memory_order_relaxed);
  if ((u64)frames > stat_max_callback_frames_.load(std::memory_order_relaxed)) {
    stat_max_callback_frames_.store(frames, std::memory_order_relaxed);
  }

  UpdateClock(frames, now_ns);

  DrainCommands();

  const i64 buffer_end = frame_position_ + frames;
  for (int slot = 0; slot < kMaxCadences; ++slot) {
    RunCadence(&cadences_[slot], slot, buffer_end);
  }

  for (int i = 0; i < num_voices_; ++i) {
    Voice& voice = voices_[i];
    i64 begin = voice.start_frame - frame_position_;
    if (begin >= frames) {
      continue;
    }
    begin = std::max<i64>(begin, 0);
    const i64 clip_frames = voice.clip->frames();
    i64 count = std::min<i64>(frames - begin, clip_frames - voice.position);
    const float* src = voice.clip->samples.data() + voice.position * channels_;
    float* dst = out + begin * channels_;
    const i64 samples = count * channels_;
    const float gain = voice.gain;
    for (i64 s = 0; s < samples; ++s) {
      dst[s] += src[s] * gain;
    }
    voice.position += count;
    if (voice.position >= clip_frames) {
      voices_[i] = voices_[num_voices_ - 1];
      --num_voices_;
      --i;
    }
  }

  bool clipped = false;
  float peak = 0;
  u64 audible = 0;
  const i64 total = (i64)frames * channels_;
  for (i64 s = 0; s < total; ++s) {
    float magnitude = std::abs(out[s]);
    if (magnitude > kSoftClipThreshold) {
      out[s] = SoftClip(out[s]);
      clipped = true;
    }
    if (magnitude > kAudibleLevel) {
      ++audible;
      peak = std::max(peak, magnitude);
    }
  }
  if (clipped) {
    stat_soft_clipped_.fetch_add(1, std::memory_order_relaxed);
  }
  if (audible > 0) {
    stat_audible_frames_.fetch_add(audible / channels_, std::memory_order_relaxed);
    if (peak > stat_peak_.load(std::memory_order_relaxed)) {
      stat_peak_.store(peak, std::memory_order_relaxed);
    }
  }

  frame_position_ = buffer_end;
}

}  // namespace aim

namespace aim {
namespace {

// Catmull-Rom interpolation between p1 (t = 0) and p2 (t = 1).
float Cubic(float p0, float p1, float p2, float p3, float t) {
  return p1 + 0.5f * t *
                  (p2 - p0 + t * (2 * p0 - 5 * p1 + 4 * p2 - p3 + t * (3 * (p1 - p2) + p3 - p0)));
}

}  // namespace

AudioOutput::AudioOutput(AudioEngine* engine)
    : engine_(engine),
      engine_channels_(engine->channels()),
      engine_rate_(engine->sample_rate()),
      fifo_((size_t)kFifoFrames * engine->channels(), 0.0f) {
  ResetConversion();
}

void AudioOutput::ResetConversion() {
  // One silent history frame before the read position.
  std::fill(fifo_.begin(), fifo_.begin() + engine_channels_, 0.0f);
  fifo_frames_ = 1;
  phase_ = 1;
}

AudioOutputStats AudioOutput::GetStats() const {
  AudioOutputStats stats;
  stats.format_changes = stat_format_changes_.load(std::memory_order_relaxed);
  stats.converted_callbacks = stat_converted_callbacks_.load(std::memory_order_relaxed);
  stats.channels = stat_channels_.load(std::memory_order_relaxed);
  stats.sample_rate = stat_rate_.load(std::memory_order_relaxed);
  return stats;
}

void AudioOutput::Render(float* out, int frames, int channels, int sample_rate, u64 now_ns) {
  if (out == nullptr || frames <= 0 || channels <= 0 || sample_rate <= 0) {
    return;
  }
  if (channels != last_channels_ || sample_rate != last_rate_) {
    if (last_channels_ != 0) {
      stat_format_changes_.fetch_add(1, std::memory_order_relaxed);
    }
    last_channels_ = channels;
    last_rate_ = sample_rate;
    stat_channels_.store(channels, std::memory_order_relaxed);
    stat_rate_.store(sample_rate, std::memory_order_relaxed);
    ResetConversion();
  }
  if (channels == engine_channels_ && sample_rate == engine_rate_) {
    engine_->Render(out, frames, now_ns);
    return;
  }
  stat_converted_callbacks_.fetch_add(1, std::memory_order_relaxed);
  RenderConverted(out, frames, channels, sample_rate, now_ns);
}

void AudioOutput::RenderConverted(
    float* out, int frames, int channels, int sample_rate, u64 now_ns) {
  const int ec = engine_channels_;
  const double ratio = (double)engine_rate_ / sample_rate;
  // Engine frames rendered during this callback, to give each chunk the time its first frame is
  // for, as one callback of that size would have been given.
  i64 rendered = 0;
  float sample[8];
  float* frame_out = out;
  int remaining = frames;
  while (remaining > 0) {
    // Output frames this chunk, so the frames it reads (up to index floor(last position) + 2) fit.
    double room = (kFifoFrames - 3 - phase_) / ratio + 1;
    int chunk = (int)std::min<double>(remaining, std::floor(room));
    if (chunk <= 0) {
      return;  // An absurd rate ratio: stay silent rather than read past the buffer.
    }
    i64 needed = (i64)(phase_ + (chunk - 1) * ratio) + 3;
    if (needed > fifo_frames_) {
      i64 add = needed - fifo_frames_;
      float* dst = fifo_.data() + fifo_frames_ * ec;
      std::fill(dst, dst + add * ec, 0.0f);
      engine_->Render(dst, (int)add, now_ns + (u64)std::llround(rendered * 1e9 / engine_rate_));
      rendered += add;
      fifo_frames_ += add;
    }
    for (int k = 0; k < chunk; ++k) {
      double position = phase_ + k * ratio;
      i64 i = (i64)position;
      float t = (float)(position - i);
      const float* f0 = fifo_.data() + (i - 1) * ec;
      const float* f1 = f0 + ec;
      const float* f2 = f1 + ec;
      const float* f3 = f2 + ec;
      int used = std::min(ec, 8);
      for (int c = 0; c < used; ++c) {
        sample[c] = Cubic(f0[c], f1[c], f2[c], f3[c], t);
      }
      if (channels == 1) {
        float sum = 0;
        for (int c = 0; c < used; ++c) {
          sum += sample[c];
        }
        frame_out[0] += sum / used;
      } else if (used == 1) {
        frame_out[0] += sample[0];
        frame_out[1] += sample[0];
      } else {
        for (int c = 0; c < std::min(used, channels); ++c) {
          frame_out[c] += sample[c];
        }
      }
      frame_out += channels;
    }
    phase_ += chunk * ratio;
    remaining -= chunk;
    // Keep the frame before the read position as history; drop everything older.
    // Downsampling by more than 2 can move the read position past what was rendered; those
    // frames are rendered (the engine's time must pass) before the next chunk reads.
    i64 drop = std::min<i64>((i64)phase_ - 1, fifo_frames_ - 1);
    if (drop > 0) {
      std::copy(fifo_.begin() + drop * ec, fifo_.begin() + fifo_frames_ * ec, fifo_.begin());
      fifo_frames_ -= drop;
      phase_ -= drop;
    }
  }
}

}  // namespace aim
