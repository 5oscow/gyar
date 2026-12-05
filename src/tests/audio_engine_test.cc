#include "aim/audio/audio_engine.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <random>
#include <vector>

namespace aim {
namespace {

constexpr int kRate = 48000;
constexpr int kChannels = 2;
constexpr int kBufferFrames = 128;
constexpr u64 kStartNs = 10'000'000'000;
constexpr double kPeriodNs = kBufferFrames * 1e9 / kRate;

// A clip with a single loud sample so its start can be found exactly in the output.
AudioClip MakeImpulse(float value) {
  AudioClip clip;
  clip.channels = kChannels;
  clip.samples.assign(64 * kChannels, 0.0f);
  clip.samples[0] = value;
  clip.samples[1] = value;
  return clip;
}

// Drives the engine like the audio device would: a buffer every period, each callback a little
// late by a random amount.
class FakeDevice {
 public:
  explicit FakeDevice(AudioEngine* engine, double max_jitter_ns = 1e6)
      : engine_(engine), jitter_(0.0, max_jitter_ns) {}

  // Time the next callback will happen at.
  u64 NextCallbackTime() const {
    return next_time_;
  }

  void RunCallback() {
    std::vector<float> buffer(kBufferFrames * kChannels, 0.0f);
    engine_->Render(buffer.data(), kBufferFrames, next_time_);
    output_.insert(output_.end(), buffer.begin(), buffer.end());
    ++count_;
    next_time_ = kStartNs + (u64)std::llround(count_ * kPeriodNs + jitter_(rng_));
  }

  // Runs callbacks until time_ns has passed.
  void RunUntil(u64 time_ns) {
    while (next_time_ <= time_ns) {
      RunCallback();
    }
  }

  // Frames where the left channel crosses the threshold (positive or negative impulses).
  std::vector<std::pair<i64, float>> FindImpulses(float threshold = 0.25f) const {
    std::vector<std::pair<i64, float>> result;
    for (i64 frame = 0; frame < (i64)output_.size() / kChannels; ++frame) {
      float value = output_[frame * kChannels];
      if (std::abs(value) >= threshold) {
        result.push_back({frame, value});
      }
    }
    return result;
  }

 private:
  AudioEngine* engine_;
  std::mt19937 rng_{1234};
  std::uniform_real_distribution<double> jitter_;
  std::vector<float> output_;
  u64 next_time_ = kStartNs;
  i64 count_ = 0;
};

TEST(AudioEngineTest, FixedCadenceIsSampleExact) {
  AudioEngine engine(kRate, kChannels);
  AudioClip hit = MakeImpulse(0.5f);
  FakeDevice device(&engine);
  device.RunCallback();

  CadenceParams params;
  params.hit = {&hit, 1.0f};
  params.miss = {&hit, 1.0f};
  // 9 per second does not divide the sample rate, so this checks there is no drift.
  params.fast_interval_seconds = 1.0 / 9;
  params.slow_interval_seconds = 1.0 / 9;
  u32 id = engine.StartCadence(params, device.NextCallbackTime());
  ASSERT_NE(id, 0u);
  engine.SetCadenceState(id, 0);

  device.RunUntil(kStartNs + 5'000'000'000ull);
  auto impulses = device.FindImpulses();
  ASSERT_GE(impulses.size(), 44u);
  const double interval = kRate / 9.0;
  for (size_t k = 0; k < impulses.size(); ++k) {
    i64 expected = impulses[0].first + std::llround(k * interval);
    EXPECT_EQ(impulses[k].first, expected) << "tick " << k;
  }
  // 1/9 s is 5333.33 frames, so neighboring ticks are 5333 or 5334 frames apart: never more than
  // half a sample (10 microseconds) from the designed spacing.
  for (size_t k = 1; k < impulses.size(); ++k) {
    i64 delta = impulses[k].first - impulses[k - 1].first;
    EXPECT_TRUE(delta == 5333 || delta == 5334) << delta;
  }

  CadenceTick tick;
  int ticks = 0;
  u64 previous_ns = 0;
  while (engine.PopCadenceTick(id, &tick)) {
    if (ticks > 0) {
      EXPECT_NEAR((double)(tick.time_ns - previous_ns), 1e9 / 9, 25'000);
    }
    previous_ns = tick.time_ns;
    EXPECT_TRUE(tick.hit);
    ++ticks;
  }
  EXPECT_EQ(ticks, (int)impulses.size());
}

TEST(AudioEngineTest, CadenceUsesLatestHitState) {
  AudioEngine engine(kRate, kChannels);
  AudioClip hit = MakeImpulse(0.5f);
  AudioClip miss = MakeImpulse(-0.5f);
  FakeDevice device(&engine);
  device.RunCallback();

  CadenceParams params;
  params.hit = {&hit, 1.0f};
  params.miss = {&miss, 1.0f};
  params.fast_interval_seconds = 0.1;
  params.slow_interval_seconds = 0.1;
  u32 id = engine.StartCadence(params, device.NextCallbackTime());
  engine.SetCadenceState(id, 0);
  device.RunUntil(kStartNs + 450'000'000);
  engine.SetCadenceState(id, -1);
  device.RunUntil(kStartNs + 950'000'000);

  auto impulses = device.FindImpulses();
  ASSERT_EQ(impulses.size(), 10u);
  for (size_t k = 0; k < impulses.size(); ++k) {
    EXPECT_EQ(impulses[k].first - impulses[0].first, (i64)k * 4800);
    EXPECT_EQ(impulses[k].second > 0, k < 5) << k;
  }
}

TEST(AudioEngineTest, StopPlaysNothingAfterTheStopTime) {
  AudioEngine engine(kRate, kChannels);
  AudioClip hit = MakeImpulse(0.5f);
  FakeDevice device(&engine);
  device.RunCallback();

  CadenceParams params;
  params.hit = {&hit, 1.0f};
  params.fast_interval_seconds = 0.1;
  params.slow_interval_seconds = 0.1;
  u64 start = device.NextCallbackTime();
  u32 id = engine.StartCadence(params, start);
  engine.SetCadenceState(id, 0);
  device.RunUntil(start + 320'000'000);
  // Stop at 350ms: ticks at 0, 100, 200 and 300ms play.
  engine.StopCadence(id, start + 350'000'000);
  device.RunUntil(start + 2'000'000'000ull);
  EXPECT_EQ(device.FindImpulses().size(), 4u);

  // The slot is free again.
  u32 id2 = engine.StartCadence(params, device.NextCallbackTime());
  EXPECT_NE(id2, 0u);
  EXPECT_NE(id2, id);
}

TEST(AudioEngineTest, ProximityCadenceFollowsDistance) {
  AudioEngine engine(kRate, kChannels);
  AudioClip hit = MakeImpulse(0.5f);
  AudioClip miss = MakeImpulse(-0.5f);
  FakeDevice device(&engine);
  device.RunCallback();

  CadenceParams params;
  params.hit = {&hit, 1.0f};
  params.miss = {&miss, 1.0f};
  params.fast_interval_seconds = 1.0 / 15;
  params.slow_interval_seconds = 1.0 / 5;
  u64 start = device.NextCallbackTime();
  u32 id = engine.StartCadence(params, start);
  engine.SetCadenceState(id, 0);  // Dead center: fast.
  device.RunUntil(start + 1'000'000'000);
  engine.SetCadenceState(id, -1);  // Off target: slow miss sounds.
  device.RunUntil(start + 2'000'000'000ull);

  auto impulses = device.FindImpulses();
  ASSERT_GE(impulses.size(), 20u);
  int fast = 0;
  int slow = 0;
  for (size_t k = 1; k < impulses.size(); ++k) {
    i64 delta = impulses[k].first - impulses[k - 1].first;
    if (impulses[k].second > 0) {
      EXPECT_EQ(delta, 3200);  // 48000 / 15
      ++fast;
    } else if (impulses[k - 1].second < 0) {
      EXPECT_EQ(delta, 9600);  // 48000 / 5
      ++slow;
    }
  }
  EXPECT_GE(fast, 14);
  EXPECT_GE(slow, 3);
}

TEST(AudioEngineTest, ScheduledSoundsKeepTheirSpacingDespiteBufferJitter) {
  AudioEngine engine(kRate, kChannels);
  AudioClip hit = MakeImpulse(0.5f);
  FakeDevice device(&engine);
  device.RunCallback();

  // Clicks at irregular times, each reported right when it happens, like input events.
  std::vector<u64> times;
  u64 t = kStartNs + 20'000'000;
  std::mt19937 rng(99);
  std::uniform_int_distribution<u64> gap(30'000'000, 250'000'000);
  for (int i = 0; i < 40; ++i) {
    times.push_back(t);
    t += gap(rng);
  }
  for (u64 time : times) {
    device.RunUntil(time);
    engine.Play(&hit, 1.0f, time);
  }
  device.RunUntil(t + 100'000'000);

  auto impulses = device.FindImpulses();
  ASSERT_EQ(impulses.size(), times.size());
  for (size_t i = 1; i < times.size(); ++i) {
    double expected = (times[i] - times[0]) * (double)kRate / 1e9;
    double actual = (double)(impulses[i].first - impulses[0].first);
    // Within one sample (21 microseconds).
    EXPECT_NEAR(actual, expected, 1.0) << i;
  }
  EXPECT_EQ(engine.GetStats().late_starts, 0u);
}

TEST(AudioEngineTest, VeryLateSoundsAreDropped) {
  AudioEngine engine(kRate, kChannels);
  AudioClip hit = MakeImpulse(0.5f);
  FakeDevice device(&engine);
  device.RunUntil(kStartNs + 500'000'000);
  engine.Play(&hit, 1.0f, kStartNs + 100'000'000);
  device.RunUntil(kStartNs + 600'000'000);
  EXPECT_TRUE(device.FindImpulses().empty());
  EXPECT_EQ(engine.GetStats().dropped, 1u);
}

TEST(AudioEngineTest, OverlappingSoundsNeverCutEachOtherOff) {
  AudioEngine engine(kRate, kChannels);
  AudioClip tone;
  tone.channels = kChannels;
  tone.samples.assign(kRate / 2 * kChannels, 0.01f);
  FakeDevice device(&engine);
  device.RunCallback();
  // 40 overlapping half second sounds started 5ms apart: all of them play to the end.
  u64 start = device.NextCallbackTime();
  for (int i = 0; i < 40; ++i) {
    device.RunUntil(start + i * 5'000'000ull);
    engine.Play(&tone, 1.0f, start + i * 5'000'000ull);
  }
  device.RunUntil(start + 2'000'000'000ull);
  EXPECT_EQ(engine.GetStats().voice_steals, 0u);
  EXPECT_EQ(engine.GetStats().late_starts, 0u);
}

TEST(AudioEngineTest, LoudPeaksAreSoftLimited) {
  AudioEngine engine(kRate, kChannels);
  AudioClip loud = MakeImpulse(3.0f);
  FakeDevice device(&engine);
  device.RunCallback();
  engine.Play(&loud, 1.0f, device.NextCallbackTime());
  device.RunUntil(device.NextCallbackTime() + 50'000'000);
  auto impulses = device.FindImpulses();
  ASSERT_EQ(impulses.size(), 1u);
  EXPECT_LE(impulses[0].second, 1.0f);
  EXPECT_GT(impulses[0].second, 0.95f);
}

TEST(AudioEngineTest, MasterGainScalesSounds) {
  AudioEngine engine(kRate, kChannels);
  engine.SetMasterGain(0.5f);
  AudioClip hit = MakeImpulse(0.8f);
  FakeDevice device(&engine);
  device.RunCallback();
  engine.Play(&hit, 1.0f, device.NextCallbackTime());
  device.RunUntil(device.NextCallbackTime() + 50'000'000);
  auto impulses = device.FindImpulses();
  ASSERT_EQ(impulses.size(), 1u);
  EXPECT_FLOAT_EQ(impulses[0].second, 0.4f);
}

TEST(AudioEngineTest, StatsCountWhatWasActuallyHeard) {
  AudioEngine engine(kRate, kChannels);
  FakeDevice device(&engine);
  device.RunUntil(kStartNs + 100'000'000);
  EXPECT_EQ(engine.GetStats().voices_started, 0u);
  EXPECT_EQ(engine.GetStats().audible_frames, 0u);

  AudioClip clip = MakeImpulse(0.5f);
  engine.Play(&clip, 1.0f, device.NextCallbackTime());
  // Muted and missing sounds are not voices.
  engine.Play(&clip, 0.0f, device.NextCallbackTime());
  engine.Play(nullptr, 1.0f, device.NextCallbackTime());
  device.RunUntil(device.NextCallbackTime() + 100'000'000);

  AudioEngineStats stats = engine.GetStats();
  EXPECT_EQ(stats.voices_started, 1u);
  EXPECT_EQ(stats.audible_frames, 1u);
  EXPECT_NEAR(stats.peak, 0.5f, 1e-4f);
}

TEST(AudioEngineTest, MutedCadenceSoundStartsNoVoices) {
  AudioEngine engine(kRate, kChannels);
  FakeDevice device(&engine);
  device.RunUntil(kStartNs + 100'000'000);

  AudioClip clip = MakeImpulse(0.5f);
  CadenceParams params;
  params.hit = {&clip, 1.0f};
  // Like a tracking miss sound turned down to nothing.
  params.miss = {&clip, 0.0f};
  params.fast_interval_seconds = 0.1;
  params.slow_interval_seconds = 0.1;
  u32 id = engine.StartCadence(params, device.NextCallbackTime());
  ASSERT_NE(id, 0u);
  // Off target: ticks happen but nothing is heard.
  engine.SetCadenceState(id, -1.0f);
  device.RunUntil(device.NextCallbackTime() + 500'000'000);
  EXPECT_EQ(engine.GetStats().voices_started, 0u);
  CadenceTick tick;
  int misses = 0;
  while (engine.PopCadenceTick(id, &tick)) {
    EXPECT_FALSE(tick.hit);
    ++misses;
  }
  EXPECT_GE(misses, 4);

  // On target: every tick is a voice.
  engine.SetCadenceState(id, 0.0f);
  device.RunUntil(device.NextCallbackTime() + 500'000'000);
  int hits = 0;
  while (engine.PopCadenceTick(id, &tick)) {
    hits += tick.hit;
  }
  EXPECT_GE(hits, 4);
  EXPECT_EQ(engine.GetStats().voices_started, (u64)hits);

  // Stopped: silence.
  engine.StopCadence(id, device.NextCallbackTime());
  device.RunUntil(device.NextCallbackTime() + 100'000'000);
  u64 voices = engine.GetStats().voices_started;
  device.RunUntil(device.NextCallbackTime() + 500'000'000);
  EXPECT_EQ(engine.GetStats().voices_started, voices);
}

// A short smooth bump: unlike a single sample impulse it survives any rate conversion.
AudioClip MakeBump(float peak, int width = 24) {
  AudioClip clip;
  clip.channels = kChannels;
  clip.samples.assign((width + 8) * kChannels, 0.0f);
  for (int i = 0; i < width; ++i) {
    float v = peak * 0.5f * (1.0f - std::cos(2.0f * 3.14159265f * i / (width - 1)));
    clip.samples[i * kChannels] = v;
    clip.samples[i * kChannels + 1] = v;
  }
  return clip;
}

// Drives an AudioOutput like the mixer does, in whatever format the device currently has, and
// keeps what it heard on the left (or only) channel, per output segment.
class OutputDevice {
 public:
  explicit OutputDevice(AudioOutput* output) : output_(output) {}

  u64 now() const {
    return now_ns_;
  }

  // Plays `seconds` of output in this format.
  void Run(double seconds, int channels, int rate, int buffer_frames) {
    Segment segment{channels, rate, now_ns_, {}};
    i64 total = std::llround(seconds * rate);
    std::vector<float> buffer;
    for (i64 done = 0; done < total; done += buffer_frames) {
      int frames = (int)std::min<i64>(buffer_frames, total - done);
      buffer.assign((size_t)frames * channels, 0.0f);
      output_->Render(buffer.data(), frames, channels, rate, now_ns_);
      for (int f = 0; f < frames; ++f) {
        segment.left.push_back(buffer[(size_t)f * channels]);
        for (int c = 2; c < channels; ++c) {
          max_other_channels_ = std::max(max_other_channels_, std::abs(buffer[(size_t)f * channels + c]));
        }
      }
      now_ns_ += (u64)std::llround(frames * 1e9 / rate);
    }
    segments_.push_back(std::move(segment));
  }

  // Skips time with no callbacks, as a stalled device does.
  void Stall(double seconds) {
    now_ns_ += (u64)std::llround(seconds * 1e9);
  }

  // Times (ns) at which sounds start in segment i: where the left channel first crosses threshold.
  std::vector<u64> Onsets(int i, float threshold = 0.1f) const {
    const Segment& s = segments_[i];
    std::vector<u64> result;
    i64 quiet_until = -1;
    for (i64 f = 0; f < (i64)s.left.size(); ++f) {
      if (f <= quiet_until) {
        continue;
      }
      if (std::abs(s.left[f]) >= threshold) {
        result.push_back(s.start_ns + (u64)std::llround(f * 1e9 / s.rate));
        quiet_until = f + s.rate / 200;  // 5 ms: one sound is one onset.
      }
    }
    return result;
  }

  float Peak(int i) const {
    float peak = 0;
    for (float v : segments_[i].left) {
      peak = std::max(peak, std::abs(v));
    }
    return peak;
  }

  const std::vector<float>& Left(int i) const {
    return segments_[i].left;
  }

  float max_other_channels() const {
    return max_other_channels_;
  }

  // Frees what was heard in segment i (long runs keep only what they still check).
  void Forget(int i) {
    std::vector<float>().swap(segments_[i].left);
  }

 private:
  struct Segment {
    int channels;
    int rate;
    u64 start_ns;
    std::vector<float> left;
  };
  AudioOutput* output_;
  u64 now_ns_ = kStartNs;
  std::vector<Segment> segments_;
  float max_other_channels_ = 0;
};

CadenceParams EvenCadence(const AudioClip* clip, double interval) {
  CadenceParams params;
  params.hit.clip = clip;
  params.miss.clip = clip;
  params.fast_interval_seconds = interval;
  params.slow_interval_seconds = interval;
  return params;
}

void ExpectEvenSpacing(const std::vector<u64>& onsets, double interval, double tolerance_seconds) {
  ASSERT_GE(onsets.size(), 3u);
  for (size_t i = 1; i < onsets.size(); ++i) {
    double gap = (onsets[i] - onsets[i - 1]) / 1e9;
    EXPECT_NEAR(gap, interval, tolerance_seconds) << "between onsets " << i - 1 << " and " << i;
  }
}

TEST(AudioOutputTest, MatchingFormatRendersExactlyLikeTheEngine) {
  AudioEngine direct(kRate, kChannels);
  AudioEngine through(kRate, kChannels);
  AudioOutput output(&through);
  AudioClip clip = MakeBump(0.5f);
  u64 now = kStartNs;
  for (int i = 0; i < 400; ++i) {
    if (i % 37 == 0) {
      direct.Play(&clip, 1.0f, now);
      through.Play(&clip, 1.0f, now);
    }
    std::vector<float> a(kBufferFrames * kChannels, 0.0f), b = a;
    direct.Render(a.data(), kBufferFrames, now);
    output.Render(b.data(), kBufferFrames, kChannels, kRate, now);
    ASSERT_EQ(a, b) << "callback " << i;
    now += (u64)kPeriodNs;
  }
  EXPECT_EQ(output.GetStats().converted_callbacks, 0u);
}

// A Bluetooth headset drops to mono at a low rate when its microphone opens, and back after. The
// tracking sound must keep ticking, evenly, the whole time.
TEST(AudioOutputTest, CadenceKeepsTickingThroughFormatChanges) {
  AudioEngine engine(kRate, kChannels);
  AudioOutput output(&engine);
  AudioClip clip = MakeBump(0.5f);
  OutputDevice device(&output);
  const double interval = 1.0 / 9;
  engine.StartCadence(EvenCadence(&clip, interval), device.now());

  device.Run(1.0, 2, 48000, 512);   // Stereo headphones.
  device.Run(2.0, 1, 24000, 480);   // Call mode: mono 24 kHz.
  device.Run(1.0, 2, 48000, 512);   // Back to stereo.
  device.Run(1.0, 6, 44100, 1024);  // A 5.1 device at 44.1 kHz.
  device.Run(1.0, 1, 16000, 160);   // Mono 16 kHz, odd buffer size.
  device.Run(1.0, 2, 96000, 4096);  // Upsampling, big buffers.

  const double expected_seconds[] = {1, 2, 1, 1, 1, 1};
  for (int i = 0; i < 6; ++i) {
    std::vector<u64> onsets = device.Onsets(i);
    // Every tick due in the segment is heard (the ones at the very edges may fall either side).
    EXPECT_NEAR((double)onsets.size(), expected_seconds[i] / interval, 1.5) << "segment " << i;
    ExpectEvenSpacing(onsets, interval, 0.0005);
    EXPECT_GT(device.Peak(i), 0.4f) << "segment " << i;
  }
  // Ticks stay on one grid across the changes.
  std::vector<u64> all;
  for (int i = 0; i < 6; ++i) {
    std::vector<u64> onsets = device.Onsets(i);
    all.insert(all.end(), onsets.begin(), onsets.end());
  }
  ExpectEvenSpacing(all, interval, 0.0005);
  // Stereo only ever goes to the front pair.
  EXPECT_EQ(device.max_other_channels(), 0.0f);
  AudioOutputStats stats = output.GetStats();
  EXPECT_EQ(stats.format_changes, 5u);
  EXPECT_GT(stats.converted_callbacks, 0u);
}

// Converting the rate must not change pitch: a 1 kHz tone stays 1 kHz.
TEST(AudioOutputTest, RateConversionKeepsPitch) {
  AudioEngine engine(kRate, kChannels);
  AudioOutput output(&engine);
  AudioClip tone;
  tone.channels = kChannels;
  for (int i = 0; i < kRate; ++i) {
    float v = 0.4f * std::sin(2.0f * 3.14159265f * 1000.0f * i / kRate);
    tone.samples.push_back(v);
    tone.samples.push_back(v);
  }
  OutputDevice device(&output);
  int segment = 0;
  for (int rate : {44100, 24000, 16000, 88200}) {
    engine.Play(&tone, 1.0f, device.now());
    device.Run(0.5, 1, rate, 441);
    const std::vector<float>& left = device.Left(segment);
    // Count rising zero crossings over the middle of the tone.
    int crossings = 0;
    i64 begin = rate / 10, end = rate * 4 / 10;
    for (i64 f = begin + 1; f < end; ++f) {
      if (left[f - 1] < 0 && left[f] >= 0) {
        ++crossings;
      }
    }
    double hz = crossings / ((end - begin) / (double)rate);
    EXPECT_NEAR(hz, 1000.0, 10.0) << "at " << rate << " Hz";
    device.Run(0.6, 1, rate, 441);  // Let the tone finish before the next rate.
    segment += 2;
  }
}

// A one shot played after a format change starts when it was asked for, not late.
TEST(AudioOutputTest, SoundsKeepTheirTimingAfterAFormatChange) {
  AudioEngine engine(kRate, kChannels);
  AudioOutput output(&engine);
  AudioClip clip = MakeBump(0.5f);
  OutputDevice device(&output);
  device.Run(0.5, 2, 48000, 512);
  u64 asked = device.now() + 100'000'000;
  engine.Play(&clip, 1.0f, asked);
  device.Run(0.5, 1, 24000, 480);
  std::vector<u64> onsets = device.Onsets(1);
  ASSERT_EQ(onsets.size(), 1u);
  // The engine's fixed latency is about one buffer plus a small margin.
  double delay = ((double)onsets[0] - (double)asked) / 1e9;
  EXPECT_GE(delay, 0.0);
  EXPECT_LT(delay, 0.03);
}

// After the device stalls (no callbacks for a while), new sounds must play on time, not late by
// the length of the stall.
TEST(AudioEngineTest, SoundsAreOnTimeAfterADeviceStall) {
  AudioEngine engine(kRate, kChannels);
  AudioOutput output(&engine);
  AudioClip clip = MakeBump(0.5f);
  OutputDevice device(&output);
  device.Run(1.0, 2, 48000, 512);
  device.Stall(1.2);
  u64 asked = device.now() + 50'000'000;
  engine.Play(&clip, 1.0f, asked);
  device.Run(0.5, 2, 48000, 512);
  std::vector<u64> onsets = device.Onsets(1);
  ASSERT_EQ(onsets.size(), 1u);
  double delay = ((double)onsets[0] - (double)asked) / 1e9;
  EXPECT_GE(delay, 0.0);
  EXPECT_LT(delay, 0.03);
  EXPECT_EQ(engine.GetStats().clock_resets, 1u);
}

// Ordinary jitter, bursts and odd buffer sizes are not stalls.
TEST(AudioEngineTest, JitterIsNotAStall) {
  AudioEngine engine(kRate, kChannels);
  FakeDevice device(&engine, 20e6);  // Up to 20 ms late every callback.
  device.RunUntil(kStartNs + 30'000'000'000ull);
  EXPECT_EQ(engine.GetStats().clock_resets, 0u);
}

// Hours of play: tracking holds starting and stopping, one shots, the metronome, the device format
// changing now and then. Every tick and every sound asked for must be heard.
TEST(AudioOutputTest, LongSessionNeverGoesSilent) {
  AudioEngine engine(kRate, kChannels);
  AudioOutput output(&engine);
  AudioClip clip = MakeBump(0.3f);
  OutputDevice device(&output);
  std::mt19937 rng(42);
  const int formats[][3] = {{2, 48000, 512}, {1, 24000, 480}, {2, 44100, 441}, {6, 48000, 256}};
  u32 metronome = engine.StartCadence(EvenCadence(&clip, 0.5), device.now());
  ASSERT_NE(metronome, 0u);
  int segment = 0;
  for (int minute = 0; minute < 60; ++minute) {
    const int* f = formats[minute % 4];
    // A tracking hold for most of the minute.
    u32 hold = engine.StartCadence(EvenCadence(&clip, 1.0 / 15), device.now());
    ASSERT_NE(hold, 0u) << "a cadence slot leaked by minute " << minute;
    engine.SetCadenceState(hold, 0.0f);
    for (int second = 0; second < 50; ++second) {
      engine.Play(&clip, 1.0f, device.now() + (u64)(rng() % 900'000'000));
      device.Run(1.0, f[0], f[1], f[2]);
      std::vector<u64> onsets = device.Onsets(segment, 0.05f);
      device.Forget(segment++);
      // 15 tracking ticks, 2 metronome beats and the one shot, some of which land together.
      ASSERT_GE(onsets.size(), 12u) << "went quiet at minute " << minute << " second " << second;
    }
    engine.StopCadence(hold, device.now());
    device.Run(10.0, f[0], f[1], f[2]);
    device.Forget(segment++);
  }
  EXPECT_EQ(engine.GetStats().dropped, 0u);
}

TEST(PrepareClipTest, TrimsSilentLeadInAndTail) {
  AudioClip clip;
  clip.channels = 1;
  clip.samples = {0.0f, 0.0001f, 0.0f, 0.5f, 0.25f, 0.00001f, 0.0f};
  PrepareClip(&clip, kRate);
  EXPECT_THAT(clip.samples, testing::ElementsAre(0.5f, 0.25f));
}

TEST(PrepareClipTest, FadesOutATruncatedTail) {
  AudioClip clip;
  clip.channels = 1;
  clip.samples.assign(4800, 0.5f);
  PrepareClip(&clip, kRate);
  ASSERT_EQ(clip.samples.size(), 4800u);
  EXPECT_FLOAT_EQ(clip.samples[0], 0.5f);
  EXPECT_LT(clip.samples.back(), 0.0001f);
  // Monotonic fade over the last 2ms.
  for (size_t i = 4800 - 96; i + 1 < clip.samples.size(); ++i) {
    EXPECT_GE(clip.samples[i], clip.samples[i + 1]);
  }
}

TEST(PrepareClipTest, SilentClipBecomesEmpty) {
  AudioClip clip;
  clip.channels = 2;
  clip.samples.assign(100, 0.0f);
  PrepareClip(&clip, kRate);
  EXPECT_TRUE(clip.samples.empty());
}

}  // namespace
}  // namespace aim
