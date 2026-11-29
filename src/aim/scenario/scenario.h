#pragma once

#include <functional>
#include <optional>

#include "aim/audio/sound_manager.h"
#include "aim/core/camera.h"
#include "aim/core/perf.h"
#include "aim/core/screen.h"
#include "aim/core/target.h"
#include "aim/database/aim_db.h"
#include "aim/proto/crosshair.pb.h"
#include "aim/proto/scenario.pb.h"
#include "aim/proto/settings.pb.h"
#include "aim/proto/theme.pb.h"
#include "aim/scenario/metronome.h"
#include "aim/scenario/replay.h"
#include "aim/scenario/scenario_timer.h"
#include "glm/mat4x4.hpp"  // IWYU pragma: keep
#include "glm/vec3.hpp"    // IWYU pragma: keep

namespace aim {

enum ScenarioRunState {
  NOT_STARTED,
  WAITING_FOR_CLICK_TO_START,
  START_COUNTDOWN,
  RUNNING,
  DONE,
};

struct CreateScenarioParams {
  std::string name;
  ScenarioDef def;
  bool force_start_immediately = false;
  bool from_scenario_editor = false;
  // Play the scenario by itself for a preview (see Scenario::PreviewTick).
  bool preview = false;
};

struct UpdateStateData {
  bool has_click = false;
  // SDL timestamp (SDL_GetTicksNS clock) of the input event behind has_click.
  u64 click_time_ns = 0;
  bool is_click_held = false;
  // Set to true to force rendering.
  bool force_render = false;
};

// How long the crosshair rests on a target to kill it in a Poke scenario, unless it says otherwise.
inline constexpr float kPokeBallKillTimeSeconds = 0.1f;

struct DelayedTask {
  std::optional<std::function<void()>> fn;
  float run_time_seconds;
};

class Scenario : public Screen {
 public:
  Scenario(const CreateScenarioParams& params);
  virtual ~Scenario();

  bool is_done() const {
    return run_state_ == ScenarioRunState::DONE;
  }

  bool is_running() {
    return run_state_ == ScenarioRunState::RUNNING;
  }

  bool is_waiting_for_click_to_start() {
    return run_state_ == ScenarioRunState::WAITING_FOR_CLICK_TO_START;
  }

  bool is_start_countdown() {
    return run_state_ == ScenarioRunState::START_COUNTDOWN;
  }

  void OnEvents(std::span<SDL_Event> events) override;

  void OnTick() override;
  void OnTickStart() override;

  // Preview mode (CreateScenarioParams::preview): the scenario plays itself with a simple aim bot,
  // with no input, sound, stats, play time or replay. Call once per frame instead of attaching it
  // as a screen. Returns false once the run is over.
  bool PreviewTick();
  // Simulates the preview forward by this much of its own time at once (for still thumbnails).
  void PreviewAdvance(double seconds);
  // Picks up the current theme and settings (crosshair size, health bars, ...), so a running
  // preview follows changes to them.
  void RefreshPreviewLook();
  bool is_preview() const {
    return create_params_.preview;
  }
  const std::vector<Target>& targets() {
    return target_manager_.GetTargets();
  }
  const LookAtInfo& look_at() const {
    return look_at_;
  }
  const ScenarioDef& def() const {
    return def_;
  }
  const Theme& theme() const {
    return theme_;
  }
  const Settings& settings() const {
    return settings_;
  }
  // The score so far, for scripted tests.
  std::optional<float> CurrentScoreForTesting() {
    std::optional<StatsDbRow> row = GetStatsRow();
    return row ? std::optional<float>(row->score) : std::nullopt;
  }
  int hud_kills() const {
    return hud_kills_;
  }

 protected:
  void OnAttach() override;
  void OnDetach() override;

  virtual void Initialize() {}
  virtual void OnScenarioEvent(const SDL_Event& event) {}
  virtual void UpdateState(UpdateStateData* data) = 0;
  virtual void OnScenarioDone() {}
  virtual void OnPause() {}

  virtual void DrawAdditionalUiElements() {}

  virtual std::optional<StatsDbRow> GetStatsRow() {
    return {};
  }

  // How long a run lasts. Scenarios with a fractional length override this.
  virtual float GetDurationSeconds() {
    return def_.duration_seconds();
  }

  ShotType::TypeCase GetShotType();

  void RunAfterSeconds(float delay_seconds, std::function<void()>&& fn);

  // Replay recording methods
  void AddNewTargetEvent(const Target& target);
  void AddRemoveTargetEvent(u16 target_id);
  // Records a shot fired along direction for the run analysis: where it went relative to the target
  // it hit (its head when hit_head), or for a miss the target it came closest to. candidates limits
  // the targets a miss is measured against (all hittable targets when null).
  void RecordShot(const glm::vec3& direction,
                  std::optional<u16> hit_target_id,
                  bool hit_head = false,
                  const std::vector<u16>* candidates = nullptr);
  void RecordKill(u16 target_id);
  // Records where the crosshair is relative to the nearest target, for tracking runs.
  void RecordTrackingFrame(i64 replay_frame_number);
  // The targets a player aims at, for the run analysis (all hittable targets when empty).
  virtual std::optional<std::vector<u16>> GetAimCandidateIds() {
    return {};
  }

  struct AimTarget {
    Target* target = nullptr;
    glm::vec2 offset{0};
  };
  // The target a shot along direction comes closest to (in target sizes).
  std::optional<AimTarget> FindAimTarget(const glm::vec3& direction,
                                         const LookAtInfo& look_at,
                                         const std::vector<u16>* candidates);

  // Plays the sound. Sounds caused by a click this frame are scheduled for the time of the click.
  void PlaySound(SoundType type);
  // The time to start the tracking sound for a hold that starts this frame. 0 means now.
  u64 GetHoldStartTimeNs() const;

  TargetProfile GetNextTargetProfile();
  Target GetTargetTemplate(const TargetProfile& profile);

  ImU32 GetHealthColor() {
    return health_color_;
  }

  ImU32 GetHealthBackgroundColor() {
    return health_background_color_;
  }

  std::string scenario_name_;
  ScenarioDef def_;
  std::unique_ptr<Metronome> metronome_;
  ScenarioTimer timer_;
  Camera camera_;
  TargetManager target_manager_;
  LookAtInfo look_at_;
  glm::mat4 projection_;

  std::unique_ptr<ReplayRecorder> replay_;
  Theme theme_;
  bool has_started_ = false;
  ScenarioRunState run_state_ = ScenarioRunState::NOT_STARTED;
  Settings settings_;
  float effective_cm_per_360_ = 0;

 private:
  void OnEvent(const SDL_Event& event);
  void OnRunningTick();
  void OnWaitingForClickTick();
  void OnStartCountdownClickTick();

  void BeginRunWithOptionalCountdown();

  void RefreshState();
  void UpdateProjection();

  void DoneAdjustingCrosshairSize();
  void DoneAdjustingHealthBarSize();

  void UpdatePerfStats();
  void HandleScenarioDone();

  void FlushPlayTime();

  void MaybeHandleMovement();

  bool movement_enabled();
  void RunDueDelayedTasks();
  // Turns the view towards a target and decides when to fire, for previews.
  void PreviewAim(double now, double dt);
  // Whether to render a frame this tick. With paced presentation the display's refresh decides,
  // and motion blur sub-frames are accumulated in between.
  bool ShouldRenderFrame(bool force);

  i64 num_state_updates_ = 0;
  float state_updates_per_second_ = 0;
  int fps_ = 0;
  i64 last_fps_snapshot_time_micros_ = 0;
  float radians_per_dot_;
  Crosshair crosshair_;
  float crosshair_size_;
  bool is_click_held_ = false;
  // SDL timestamp of the last fire button press.
  u64 fire_down_time_ns_ = 0;
  std::vector<DelayedTask> delayed_tasks_;
  i64 max_render_age_micros_;
  i64 last_accumulate_micros_ = 0;

  Stopwatch start_countdown_stopwatch_;

  FrameTimes current_times_;
  RunPerformanceStats perf_stats_;
  bool force_start_immediately_ = false;
  bool is_adjusting_crosshair_ = false;
  bool is_adjusting_health_bar_size_ = false;
  bool save_crosshair_ = false;
  bool save_health_bar_ = false;
  bool initialized_ = false;
  i64 last_click_time_micros_ = 0;
  UpdateStateData update_data_;
  i64 loop_count_ = 0;
  bool from_scenario_editor_;
  bool play_time_flushed_ = false;
  const CreateScenarioParams create_params_;
  ImU32 health_color_;
  ImU32 health_background_color_;
  i64 waiting_start_time_micros_ = -1;
  float target_score_ = 0;
  std::string shot_type_string_;
  bool force_enable_movement_ = false;

  // The crosshair (tinted while over a target when that's on), the HUD and hit markers.
  void DrawRunCrosshair();
  void DrawRunHudAndFeedback();
  // The card shown before the run starts and the countdown after the click.
  void DrawStartCard();
  void DrawCountdown(float seconds_left, float total_seconds);
  // Crosshair and theme used while on target (see HitFeedbackSettings::color_on_target).
  Crosshair on_target_crosshair_;
  Theme on_target_theme_;
  // Run time of the last hit or kill, for the hit marker.
  double last_hit_seconds_ = -100;
  bool last_hit_kill_ = false;
  int hud_kills_ = 0;
  int hud_stats_frame_ = -100;
  float hud_score_ = 0;
  std::optional<float> hud_accuracy_;
  std::optional<float> best_score_;

  void StartPreview();
  bool preview_started_ = false;
  Stopwatch preview_wall_clock_;
  double preview_last_wall_seconds_ = 0;
  // Real time not yet simulated (less than one step).
  double preview_unsimulated_seconds_ = 0;
  std::optional<u16> preview_target_id_;
  double preview_target_since_ = 0;
  double autoplay_last_seconds_ = 0;
  double preview_last_shot_ = -1;
  double autoplay_next_stray_ = 0.5;
};

}  // namespace aim
