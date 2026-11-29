#pragma once

#include <memory>

#include "aim/audio/audio_engine.h"
#include "aim/common/simple_types.h"
#include "aim/proto/settings.pb.h"

namespace aim {

class Application;

// Plays the metronome sound on an exact sample grid on the audio thread while the scenario runs.
class Metronome {
 public:
  Metronome(float target_bpm, const SoundItem& sound, Application* app);
  ~Metronome();

  Metronome(const Metronome&) = delete;
  Metronome& operator=(const Metronome&) = delete;

  // Call every frame while the scenario is running. Starts the beat if it is not playing.
  void DoTick();
  // Stops the beat until the next DoTick.
  void Stop();

 private:
  AudioEngine* engine_ = nullptr;
  CadenceParams params_;
  bool enabled_ = false;
  u32 cadence_id_ = 0;
};

}  // namespace aim
