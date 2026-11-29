#include "metronome.h"

#include "SDL3/SDL_timer.h"
#include "aim/audio/sound_manager.h"
#include "aim/core/application.h"

namespace aim {

Metronome::Metronome(float target_bpm, const SoundItem& sound, Application* app) {
  if (target_bpm <= 0) {
    return;
  }
  engine_ = app->sound_manager().engine();
  CadenceSound beat = app->sound_manager().GetCadenceSound(sound);
  if (engine_ == nullptr || beat.clip == nullptr) {
    return;
  }
  params_.hit = beat;
  params_.miss = beat;
  params_.fast_interval_seconds = 60.0 / target_bpm;
  params_.slow_interval_seconds = params_.fast_interval_seconds;
  enabled_ = true;
}

Metronome::~Metronome() {
  Stop();
}

void Metronome::DoTick() {
  if (!enabled_ || cadence_id_ != 0) {
    return;
  }
  cadence_id_ = engine_->StartCadence(params_, SDL_GetTicksNS());
}

void Metronome::Stop() {
  if (cadence_id_ != 0) {
    engine_->StopCadence(cadence_id_, SDL_GetTicksNS());
    cadence_id_ = 0;
  }
}

}  // namespace aim
