#include "scenario.h"

#include <numbers>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <format>
#include <limits>
#include <memory>

#include "SDL3/SDL.h"  // IWYU pragma: keep
#include "absl/cleanup/cleanup.h"
#include "absl/strings/ascii.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/name_util.h"
#include "aim/common/times.h"
#include "aim/common/util.h"
#include "aim/core/frame_trace.h"
#include "aim/graphics/present_timing.h"
#include "aim/core/application.h"
#include "aim/core/stats_manager.h"
#include "aim/ui/run_hud.h"
#include "aim/ui/test_hooks.h"
#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "aim/ui/ui_style.h"
#include "aim/core/camera.h"
#include "aim/core/play_time_manager.h"
#include "aim/core/playlist_manager.h"
#include "aim/core/replay_manager.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/settings_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/graphics/crosshair_renderer.h"
#include "aim/graphics/renderer.h"
#include "aim/proto/common.pb.h"
#include "aim/proto/settings.pb.h"
#include "aim/scenario/metronome.h"
#include "aim/scenario/run_analysis.h"
#include "aim/scenario/scenario_details.h"
#include "aim/scenario/scenario_factory.h"
#include "aim/scenario/scenario_timer.h"
#include "aim/ui/editor/scenario_editor_common.h"
#include "aim/ui/editor/scenario_editor_screen.h"
#include "aim/ui/quick_settings_screen.h"
#include "aim/ui/stats/stats_screen.h"
#include "aim/ui/ui_app.h"
#include "glm/common.hpp"
#include "glm/mat4x4.hpp"  // IWYU pragma: keep
#include "glm/vec2.hpp"    // IWYU pragma: keep
#include "glm/vec3.hpp"    // IWYU pragma: keep
#include "imgui.h"

ABSL_DECLARE_FLAG(std::string, gyar_capture_dir);

namespace aim {
namespace {

constexpr const i16 kReplayFps = 240;
constexpr const i16 kStaticReplayFps = 480;
constexpr const int kDefaultTargetRenderFps = 1200;
constexpr const i64 kClickDebounceMicros = 3 * 1000;
// Maximum amount of time on "click to start" screen before exiting back to menu.
constexpr const i64 kMaxWaitTimeMicros = SecondsToMicros(60 * 2);

bool RequiresPerFrameTargetData(const ScenarioDef& def) {
  // Does the scenario require position, radius, health to change after the target has been added?

  if (!def.has_static_def()) {
    // Only static doesn't need target positions that update over time.
    return true;
  }

  bool has_health = def.shot_type().type_case() == ShotType::kTrackingKill ||
                    def.shot_type().type_case() == ShotType::kClickMulti;
  if (has_health) {
    return true;
  }

  // See if the radius of the targets changes over time.
  for (const TargetProfile& p : def.target_def().profiles()) {
    if (p.target_radius_growth_time_seconds() > 0) {
      return true;
    }
    if (p.target_radius_at_kill() > 0) {
      return true;
    }
  }

  return false;
}

bool ShouldRecordReplay(ScenarioDef& def,
                        bool requires_per_frame_target_data,
                        const Settings& settings) {
  if (settings.disable_replays()) {
    return false;
  }
  if (def.duration_seconds() > 80 || def.target_def().num_targets() <= 0) {
    return false;
  }
  if (requires_per_frame_target_data) {
    return def.target_def().num_targets() < 20;
  }
  return true;
}

}  // namespace

Scenario::~Scenario() {
  FlushPlayTime();
}

void Scenario::FlushPlayTime() {
  if (play_time_flushed_ || is_preview()) {
    return;
  }
  play_time_flushed_ = true;
  float elapsed = timer_.GetElapsedSeconds();
  if (elapsed > 0) {
    PlayTimeDetails details;
    details.is_complete_run = is_done();
    details.shot_type = GetShotType();
    details.cm_per_360 = effective_cm_per_360_;
    app_.play_time_manager().AddPlayTime(scenario_name_, elapsed, details);
  }
}

Scenario::Scenario(const CreateScenarioParams& params)
    : Screen(GetUiApp()),
      scenario_name_(params.name),
      def_(params.def),
      timer_(kReplayFps),
      camera_(Camera(CameraParams(params.def.room()))),
      target_manager_(params.def.room()),
      force_start_immediately_(params.force_start_immediately),
      from_scenario_editor_(params.from_scenario_editor),
      create_params_(params) {
  delayed_tasks_.reserve(50);
  // A preview shows the scenario as it would play without making its settings the current ones.
  settings_ = params.preview ? app_.settings_manager().PeekSettingsForScenario(scenario_name_)
                             : app_.settings_manager().GetCurrentSettingsForScenario(scenario_name_);
  theme_ = app_.settings_manager().GetTheme(settings_.theme_name());

  NameInfo name_info = GetNameInfo(scenario_name_);
  force_enable_movement_ = name_info.is_move;

  target_score_ = GetTargetScore(scenario_name_, def_, app_.playlist_manager().GetCurrentRun());
  if (!params.preview) {
    AggregateScenarioStats stats = app_.stats_manager().GetAggregateStats(scenario_name_);
    if (stats.total_runs > 0) {
      best_score_ = (float)stats.high_score_stats.score;
    }
  }

  UpdateProjection();
  bool requires_per_frame_target_data = RequiresPerFrameTargetData(def_);
  u16 replay_fps = requires_per_frame_target_data ? kReplayFps : kStaticReplayFps;
  timer_ = ScenarioTimer(replay_fps);
  if (!from_scenario_editor_ && !params.preview &&
      ShouldRecordReplay(def_, requires_per_frame_target_data, settings_)) {
    // Replays are drawn at the field of view the run was played at.
    Room played_room = def_.room();
    played_room.set_horizontal_fov((float)view_.horizontal);
    replay_ = std::make_unique<ReplayRecorder>(scenario_name_,
                                               played_room,
                                               def_.shot_type().type_case(),
                                               replay_fps,
                                               static_cast<i32>(def_.duration_seconds()),
                                               def_.target_def().num_targets(),
                                               requires_per_frame_target_data,
                                               movement_enabled());
  }

  for (auto& entry : kShotTypes) {
    if (entry.first == def_.shot_type().type_case()) {
      shot_type_string_ = entry.second;
      break;
    }
  }
  if (def_.shot_type().has_reload()) {
    shot_type_string_ += " (Reload)";
  }
}

bool Scenario::movement_enabled() {
  return settings_.movement().enable_movement() || force_enable_movement_;
}

bool Scenario::ShouldRenderFrame(bool force) {
  Renderer& renderer = app_.renderer();
  // The pacer measures the display only while nothing is being aimed ("click to start").
  renderer.SetPacerCalibrationAllowed(!is_running() && !is_start_countdown());
  // Frames are timed on the display's refreshes when they are known, so the frame rate is an
  // exact multiple of the refresh rate and never drifts against it (see RefreshLockedCadence).
  std::optional<Renderer::FrameGrid> grid = renderer.GetFrameGrid(HostSeconds());
  if (!grid) {
    renderer.SetFrameCadence(0);
  }
  auto frames_per_refresh = [&]() {
    int frames = renderer.IsScanlineSync()
                     ? RefreshLockedCadence::ScanlineSyncFramesPerRefresh(render_fps_, grid->period)
                     : RefreshLockedCadence::FramesPerRefresh(render_fps_, grid->period);
    if (int limit = renderer.MaxFramesPerRefresh(); limit > 0) {
      frames = std::min(frames, limit);
    }
    return frames;
  };
  auto slot_due = [&](bool centered) {
    const int frames = frames_per_refresh();
    renderer.SetFrameCadence(frames);
    // Read now, not before asking the renderer: a present it just granted is at or after its slot.
    return cadence_.ShouldStart(
        HostSeconds(), grid->refresh, grid->period, frames, grid->lead, centered);
  };
  if (!renderer.IsPacedPresentation()) {
    if (grid && renderer.IsScanlineSync()) {
      // Only the frame whose slot is on a refresh is shown: started `lead` before the refresh, it
      // flips as the refresh starts, so its tear line sits at the screen's edge. A forced frame
      // (a kill) waits for it too, since shown now it would tear mid-screen. The frames between
      // feed the motion blur.
      if (!slot_due(/*centered=*/false)) {
        return false;
      }
      const double phase = (cadence_.last_slot() + grid->lead - grid->refresh) / grid->period;
      if (RefreshLockedCadence::IsRefreshSlot(phase, frames_per_refresh())) {
        return true;
      }
      if (settings_.motion_blur() > 0.001f) {
        AccumulateBlurFrame(GetNowEpochMicros());
      }
      return false;
    }
    if (grid) {
      return slot_due(/*centered=*/true) || force;
    }
    return force || timer_.LastFrameRenderStartedMicrosAgo() > max_render_age_micros_;
  }
  // A forced render would only queue an extra frame for the same refresh, adding latency.
  if (renderer.ShouldPresentFrame()) {
    if (grid) {
      // The presented frame takes the slot it starts in.
      slot_due(/*centered=*/false);
    }
    return true;
  }
  if (settings_.motion_blur() <= 0.001f) {
    return false;
  }
  i64 now_micros = GetNowEpochMicros();
  bool accumulate = false;
  if (grid) {
    // The slot just before each refresh belongs to the presented frame (the pacer starts it
    // exactly then, possibly a few microseconds after this check).
    if (slot_due(/*centered=*/false)) {
      double x = (cadence_.last_slot() + grid->lead - grid->refresh) / grid->period;
      int frames_per_refresh = RefreshLockedCadence::FramesPerRefresh(render_fps_, grid->period);
      accumulate = std::abs(x - std::round(x)) > 0.25 / frames_per_refresh;
    }
  } else {
    accumulate = now_micros - last_accumulate_micros_ > max_render_age_micros_;
  }
  if (accumulate) {
    AccumulateBlurFrame(now_micros);
  }
  return false;
}

void Scenario::AccumulateBlurFrame(i64 now_micros) {
  trace::SetAccumulated();
  last_accumulate_micros_ = now_micros;
  UpdateProjection();
  app_.renderer().AccumulateScenario(projection_,
                                     def_.room(),
                                     def_.shot_type().type_case(),
                                     theme_,
                                     settings_.health_bar(),
                                     target_manager_.GetTargets(),
                                     look_at_,
                                     settings_.motion_blur());
}

void Scenario::UpdateProjection() {
  const ScreenInfo& screen = app_.screen_info();
  double aspect = screen.height > 0 ? (double)screen.width / screen.height : 16.0 / 9.0;
  view_ = GetEffectiveView(def_.room(), settings_.fov(), aspect);
  projection_ = GetPerspectiveTransformation(view_, def_.room().view_distance());
}

void Scenario::ReconcileFireHeld() {
  // Only for a person playing: scripted runs and the bot press buttons with synthetic events.
  static const bool scripted = !absl::GetFlag(FLAGS_gyar_capture_dir).empty();
  if (scripted || testing::Autoplay() || !is_running()) {
    return;
  }
  u64 now = SDL_GetTicksNS();
  if (now - fire_poll_ns_ < 4'000'000) {
    return;
  }
  fire_poll_ns_ = now;
  if ((SDL_GetWindowFlags(app_.sdl_window()) & SDL_WINDOW_INPUT_FOCUS) == 0) {
    return;
  }
  const KeyMapping& fire = settings_.keybinds().fire();
  SDL_MouseButtonFlags buttons = SDL_GetGlobalMouseState(nullptr, nullptr);
  int num_keys = 0;
  const bool* keys = SDL_GetKeyboardState(&num_keys);
  bool any_mapping = false;
  bool held = false;
  for (const std::string& name : {fire.mapping1(), fire.mapping2(), fire.mapping3(), fire.mapping4()}) {
    if (name.empty()) {
      continue;
    }
    any_mapping = true;
    std::optional<bool> down;
    for (u8 button : {SDL_BUTTON_LEFT, SDL_BUTTON_MIDDLE, SDL_BUTTON_RIGHT, SDL_BUTTON_X1, SDL_BUTTON_X2}) {
      if (absl::AsciiStrToLower(GetMouseButtonName(button)) == absl::AsciiStrToLower(name)) {
        down = (buttons & SDL_BUTTON_MASK(button)) != 0;
      }
    }
    if (!down) {
      SDL_Scancode scancode = SDL_GetScancodeFromKey(SDL_GetKeyFromName(name.c_str()), nullptr);
      if (scancode == SDL_SCANCODE_UNKNOWN || scancode >= num_keys) {
        return;  // Not a button this can check: trust the events.
      }
      down = keys[scancode];
    }
    held = held || *down;
  }
  if (!any_mapping) {
    return;
  }
  if (held && !is_click_held_) {
    is_click_held_ = true;
    fire_held_from_poll_ = true;
    fire_down_time_ns_ = now;
  } else if (!held && is_click_held_ && fire_held_from_poll_) {
    is_click_held_ = false;
    fire_held_from_poll_ = false;
  }
}

void Scenario::RefreshState() {
  settings_ = create_params_.preview
                  ? app_.settings_manager().PeekSettingsForScenario(scenario_name_)
                  : app_.settings_manager().GetCurrentSettingsForScenario(scenario_name_);
  app_.sound_manager().LoadSounds(settings_);
  float render_fps = FirstGreaterThanZero(settings_.max_render_fps(), kDefaultTargetRenderFps);
  max_render_age_micros_ = (1 / (float)(render_fps + 1)) * 1000 * 1000;
  render_fps_ = render_fps;
  UpdateProjection();

  float dpi = app_.settings_manager().GetDpi();
  metronome_ =
      std::make_unique<Metronome>(settings_.enable_metronome() ? settings_.metronome_bpm() : 0,
                                  settings_.sounds().metronome(),
                                  &app_);

  effective_cm_per_360_ = settings_.cm_per_360();

  NameInfo name_info = GetNameInfo(scenario_name_);
  if (name_info.cm_per_360) {
    effective_cm_per_360_ = *name_info.cm_per_360;
  }
  force_enable_movement_ = name_info.is_move;

  if (effective_cm_per_360_ <= 0) {
    effective_cm_per_360_ = 0.1;
  }
  turn_rates_ = GetTurnRates(settings_, effective_cm_per_360_, dpi);
  UpdateAimProbe();

  is_click_held_ = false;
  fire_held_from_poll_ = false;
  crosshair_ = app_.settings_manager().GetCrosshair(settings_.current_crosshair_name());
  crosshair_size_ = settings_.crosshair_size();
  theme_ = app_.settings_manager().GetTheme(settings_.theme_name());
  on_target_crosshair_ = crosshair_;
  for (auto& layer : *on_target_crosshair_.mutable_layers()) {
    layer.clear_override_color();
  }
  on_target_theme_ = theme_;
  {
    ImU32 c = OnTargetColor(settings_.hit_feedback());
    *on_target_theme_.mutable_crosshair()->mutable_color() = ToStoredColor(
        (int)(c >> IM_COL32_R_SHIFT) & 0xFF, (int)(c >> IM_COL32_G_SHIFT) & 0xFF,
        (int)(c >> IM_COL32_B_SHIFT) & 0xFF);
  }

  {
    auto& h = theme_.health_bar();
    auto health_rgb = ToStoredRgb(h.health_color());
    auto background_rgb = ToStoredRgb(h.background_color());
    health_color_ = IM_COL32(health_rgb.r(),
                             health_rgb.g(),
                             health_rgb.b(),
                             (h.has_health_alpha() ? h.health_alpha() : 1.0f) * 255);
    health_background_color_ =
        IM_COL32(background_rgb.r(),
                 background_rgb.g(),
                 background_rgb.b(),
                 (h.has_background_alpha() ? h.background_alpha() : 1.0f) * 255);
  }
}

void Scenario::OnEvents(std::span<SDL_Event> events) {
  current_times_.events_count = events.size();
  bool aiming = is_running() || is_start_countdown();
  frame_motion_.clear();
  // Movement the last frame already showed (LateLookAt) comes first, then what arrived since.
  frame_motion_.swap(latched_motion_);
  // Raw mouse counts when available (macOS), otherwise SDL's motion events.
  bool use_raw = DrainRawMouseMotion(&frame_motion_);
  if (!use_raw) {
    // Raw input stopped: SDL's motion events cover that movement too.
    frame_motion_.clear();
  }
  for (const SDL_Event& event : events) {
    if (event.type == SDL_EVENT_MOUSE_MOTION && aiming && !use_raw) {
      frame_motion_.push_back({event.common.timestamp, event.motion.xrel, event.motion.yrel});
    }
    OnEvent(event);
  }
  if (!aiming || frame_motion_.empty()) {
    return;
  }
  current_times_.mouse_events_count += frame_motion_.size();

  double xrel = 0;
  double yrel = 0;
  double click_xrel = 0;
  double click_yrel = 0;
  bool score_click_here = update_data_.has_click && is_running();
  for (const MouseMotion& motion : frame_motion_) {
    trace::NoteInput(motion.timestamp_ns);
    xrel += motion.dx;
    yrel += motion.dy;
    if (score_click_here && motion.timestamp_ns <= update_data_.click_time_ns) {
      click_xrel += motion.dx;
      click_yrel += motion.dy;
    }
  }
  if (score_click_here) {
    // The shot goes where the crosshair was when the button went down, not where the rest of
    // this frame's movement (the end of a flick) takes it.
    Camera at_click = camera_;
    at_click.Update(click_xrel, click_yrel, turn_rates_.x, turn_rates_.y);
    update_data_.click_front = at_click.GetLookAt().front;
  }
  camera_.Update(xrel, yrel, turn_rates_.x, turn_rates_.y);
  aim_probe_counts_x_ += xrel;
  aim_probe_counts_y_ += yrel;
  aim_probe_reports_ += (long long)frame_motion_.size();
  UpdateAimProbe();
}

LookAtInfo Scenario::LateLookAt() {
  // Only raw input arrives between ticks; without it, or with no new movement, the frame shows
  // this tick's camera.
  if (!is_running() || !DrainRawMouseMotion(&latched_motion_) || latched_motion_.empty()) {
    return look_at_;
  }
  double xrel = 0;
  double yrel = 0;
  for (const MouseMotion& motion : latched_motion_) {
    xrel += motion.dx;
    yrel += motion.dy;
  }
  Camera camera = camera_;
  // Where this tick's frame is (movement keys move camera_ after look_at_ is taken).
  camera.UpdatePosition(look_at_.position);
  camera.Update(xrel, yrel, turn_rates_.x, turn_rates_.y);
  return camera.GetLookAt();
}

void Scenario::UpdateAimProbe() {
  testing::AimProbe probe;
  probe.valid = true;
  probe.scenario = scenario_name_;
  probe.yaw_degrees = camera_.GetYawPrecise() * 180.0 / std::numbers::pi;
  probe.pitch_degrees = camera_.GetPitchPrecise() * 180.0 / std::numbers::pi;
  probe.x_degrees_per_count = turn_rates_.x * 180.0 / std::numbers::pi;
  probe.y_degrees_per_count = turn_rates_.y * 180.0 / std::numbers::pi;
  probe.cm_per_360 = effective_cm_per_360_;
  probe.dpi = app_.settings_manager().GetDpi();
  probe.view_horizontal = view_.horizontal;
  probe.view_vertical = view_.vertical;
  probe.motion_reports = aim_probe_reports_;
  probe.total_x_counts = aim_probe_counts_x_;
  probe.total_y_counts = aim_probe_counts_y_;
  testing::SetAimProbe(probe);
}

void Scenario::OnEvent(const SDL_Event& event) {
  if (IsQuitEvent(event)) {
    app_.RequestExit();
  }
  if (is_adjusting_crosshair_) {
    if (event.type == SDL_EVENT_MOUSE_WHEEL) {
      if (event.wheel.y != 0) {
        crosshair_size_ += event.wheel.y;
      }
    }
  }
  if (is_adjusting_health_bar_size_) {
    if (event.type == SDL_EVENT_MOUSE_WHEEL) {
      if (event.wheel.y != 0) {
        float health_bar_scale = 0.05;
        settings_.mutable_health_bar()->set_size(settings_.health_bar().size() +
                                                 health_bar_scale * event.wheel.y);
      }
    }
  }

  if (IsMappableKeyDownEvent(event)) {
    std::string event_name = absl::AsciiStrToLower(GetKeyNameForEvent(event));

    if (KeyMappingMatchesEvent(event_name, settings_.keybinds().fire())) {
      is_click_held_ = true;
      fire_held_from_poll_ = false;
      fire_down_time_ns_ = event.common.timestamp;
      if (is_running()) {
        if (KeyMappingMatchesEvent(event_name, settings_.keybinds().fire())) {
          i64 now_micros = timer_.GetElapsedMicros();
          if (now_micros - last_click_time_micros_ > kClickDebounceMicros) {
            update_data_.has_click = true;
            update_data_.click_time_ns = event.common.timestamp;
            last_click_time_micros_ = now_micros;
          }
        }
      } else if (is_waiting_for_click_to_start()) {
        update_data_.has_click = true;
        update_data_.click_time_ns = event.common.timestamp;
      }
    }

    if (KeyMappingMatchesEvent(event_name, settings_.keybinds().edit_scenario())) {
      if (from_scenario_editor_) {
        PopSelf();
      } else {
        ReturnHome();
        ScenarioEditorOptions opts;
        opts.scenario_name = scenario_name_;
        PushNextScreen(CreateScenarioEditorScreen(opts));
      }
    }
    if (!is_waiting_for_click_to_start() &&
        KeyMappingMatchesEvent(event_name, settings_.keybinds().restart_scenario())) {
      PopSelf();
      // In scenario editing make the restart kebind just return to the editor.
      if (!from_scenario_editor_) {
        std::shared_ptr<Screen> restart_running_scenario = CreateScenario(create_params_);
        if (restart_running_scenario) {
          app_.scenario_manager().SetCurrentRunningScenario(restart_running_scenario);
          PushNextScreen(restart_running_scenario);
        }
      }
    }
    if (KeyMappingMatchesEvent(event_name, settings_.keybinds().quick_settings())) {
      PushNextScreen(
          CreateQuickSettingsScreen(scenario_name_, QuickSettingsType::DEFAULT, event_name));
    }
    if (KeyMappingMatchesEvent(event_name, settings_.keybinds().quick_metronome())) {
      PushNextScreen(
          CreateQuickSettingsScreen(scenario_name_, QuickSettingsType::METRONOME, event_name));
    }
    if (KeyMappingMatchesEvent(event_name, settings_.keybinds().adjust_crosshair_size())) {
      is_adjusting_crosshair_ = true;
    }
    if (KeyMappingMatchesEvent(event_name, settings_.keybinds().adjust_health_bar_size())) {
      is_adjusting_health_bar_size_ = true;
    }
  }
  if (IsEscapeKeyDown(event)) {
    PopSelf();
  }
  if (IsMappableKeyUpEvent(event)) {
    std::string event_name = absl::AsciiStrToLower(GetKeyNameForEvent(event));
    if (KeyMappingMatchesEvent(event_name, settings_.keybinds().adjust_crosshair_size())) {
      is_adjusting_crosshair_ = false;
      save_crosshair_ = true;
    }
    if (KeyMappingMatchesEvent(event_name, settings_.keybinds().adjust_health_bar_size())) {
      is_adjusting_health_bar_size_ = false;
      save_health_bar_ = true;
    }
    if (KeyMappingMatchesEvent(event_name, settings_.keybinds().fire())) {
      is_click_held_ = false;
      fire_held_from_poll_ = false;
    }
  }

  if (is_running()) {
    OnScenarioEvent(event);
  }
}

void Scenario::BeginRunWithOptionalCountdown() {
  float countdown_seconds = settings_.start_countdown_time();
  if (countdown_seconds > 0) {
    start_countdown_stopwatch_.Start();
    run_state_ = ScenarioRunState::START_COUNTDOWN;
    return;
  }
  run_state_ = ScenarioRunState::RUNNING;
  timer_.ResumeRun();
}

void Scenario::OnAttach() {
  app_.SetPresentMode(settings_.present_mode());
  // Not for a hidden window (headless captures and tests), so the real mouse is never taken.
  if ((SDL_GetWindowFlags(app_.sdl_window()) & SDL_WINDOW_HIDDEN) == 0) {
    SDL_SetWindowRelativeMouseMode(app_.sdl_window(), true);
  }
  RefreshState();
  app_.renderer().PrepareForScenario(settings_.motion_blur());
  timer_.StartLoop();
  if (is_running()) {
    timer_.ResumeRun();
  }
}

void Scenario::OnDetach() {
  if (is_running() && !is_preview() && !from_scenario_editor_) {
    ++app_.state().pause_count;
  }
  // Raw movement is dropped while the mouse is free (SetRawMouseCapture); so is any a frame
  // showed early (LateLookAt) but the run never got.
  latched_motion_.clear();
  timer_.PauseRun();
  if (metronome_) {
    metronome_->Stop();
  }
  OnPause();
}

void Scenario::OnTickStart() {
  update_data_ = {};
  if (run_state_ == ScenarioRunState::DONE) {
    // TODO: Maybe should clear in ApplicationState
    PopSelf();
    return;
  }
  if (!app_.HasInputFocus()) {
    PopSelf();
    return;
  }
  if (timer_.GetElapsedSeconds() >= GetDurationSeconds()) {
    HandleScenarioDone();
    return;
  }
  if (save_crosshair_) {
    DoneAdjustingCrosshairSize();
    save_crosshair_ = false;
  }
  if (save_health_bar_) {
    DoneAdjustingHealthBarSize();
    save_health_bar_ = false;
  }

  if (run_state_ == ScenarioRunState::NOT_STARTED) {
    if (force_start_immediately_) {
      run_state_ = ScenarioRunState::RUNNING;
      timer_.ResumeRun();
    } else if (settings_.disable_click_to_start()) {
      BeginRunWithOptionalCountdown();
    } else {
      run_state_ = ScenarioRunState::WAITING_FOR_CLICK_TO_START;
    }
  }

  if (is_running()) {
    if (!initialized_) {
      Initialize();
      initialized_ = true;
    }
    current_times_ = {};
    current_times_.start = timer_.GetElapsedMicros();
    current_times_.events_start = current_times_.start;
  }
}

void Scenario::OnTick() {
  switch (run_state_) {
    case ScenarioRunState::RUNNING:
      OnRunningTick();
      return;
    case ScenarioRunState::START_COUNTDOWN:
      OnStartCountdownClickTick();
      return;
    case ScenarioRunState::WAITING_FOR_CLICK_TO_START:
      OnWaitingForClickTick();
      return;
    case ScenarioRunState::NOT_STARTED:
    case ScenarioRunState::DONE:
      break;
  }
}

void Scenario::OnWaitingForClickTick() {
  if (waiting_start_time_micros_ < 0) {
    waiting_start_time_micros_ = GetNowEpochMicros();
  }
  i64 wait_time_micros = GetNowEpochMicros() - waiting_start_time_micros_;
  if (wait_time_micros > kMaxWaitTimeMicros) {
    PopSelf();
    return;
  }

  if (update_data_.has_click) {
    BeginRunWithOptionalCountdown();
    return;
  }
  look_at_ = camera_.GetLookAt();
  timer_.OnStartFrame();
  if (!ShouldRenderFrame(false)) {
    return;
  }
  timer_.OnStartRender();
  auto end_render_guard = absl::MakeCleanup([&] { timer_.OnEndRender(); });

  ImGui::NewSdlFrame();
  app_.BeginFullscreenWindow();
  app_.crosshair_renderer().Draw(crosshair_, crosshair_size_, theme_, app_.screen_info().center);
  DrawStartCard();
  ImGui::End();

  UpdateProjection();
  app_.renderer().RenderScenario(projection_,
                                 def_.room(),
                                 def_.shot_type().type_case(),
                                 theme_,
                                 settings_.health_bar(),
                                 target_manager_.GetTargets(),
                                 look_at_,
                                 nullptr,
                                 settings_.motion_blur());
}

void Scenario::OnStartCountdownClickTick() {
  float elapsed_seconds = start_countdown_stopwatch_.GetElapsedSeconds();
  float wait_seconds = settings_.start_countdown_time();
  if (wait_seconds <= 0 || elapsed_seconds >= wait_seconds) {
    run_state_ = ScenarioRunState::RUNNING;
    timer_.ResumeRun();
    start_countdown_stopwatch_.Stop();
    return;
  }

  look_at_ = camera_.GetLookAt();
  timer_.OnStartFrame();
  if (!ShouldRenderFrame(false)) {
    return;
  }
  timer_.OnStartRender();
  auto end_render_guard = absl::MakeCleanup([&] { timer_.OnEndRender(); });

  ImGui::NewSdlFrame();
  app_.BeginFullscreenWindow();
  app_.crosshair_renderer().Draw(crosshair_, crosshair_size_, theme_, app_.screen_info().center);

  DrawCountdown(wait_seconds - elapsed_seconds, wait_seconds);

  ImGui::End();

  // Draw progress bar.
  UpdateProjection();
  app_.renderer().RenderScenario(projection_,
                                 def_.room(),
                                 def_.shot_type().type_case(),
                                 theme_,
                                 settings_.health_bar(),
                                 target_manager_.GetTargets(),
                                 look_at_,
                                 nullptr,
                                 settings_.motion_blur());
}

void Scenario::MaybeHandleMovement() {
  if (!movement_enabled()) {
    return;
  }
  float delta = timer_.GetDeltaSeconds();
  if (delta <= 0) {
    return;
  }

  const bool* keyboard_state = SDL_GetKeyboardState(nullptr);

  auto should_move_direction = [=](const KeyMapping& mapping) {
    auto should_move_direction_single_key = [=](const std::string& key_name) {
      if (key_name.empty()) {
        return false;
      }
      auto scancode = SDL_GetScancodeFromName(key_name.c_str());
      if (scancode != SDL_SCANCODE_UNKNOWN) {
        return keyboard_state[scancode];
      }
      return false;
    };
    return should_move_direction_single_key(mapping.mapping1()) ||
           should_move_direction_single_key(mapping.mapping2()) ||
           should_move_direction_single_key(mapping.mapping3()) ||
           should_move_direction_single_key(mapping.mapping4());
  };

  bool strafe_left = should_move_direction(settings_.keybinds().left());
  bool strafe_right = should_move_direction(settings_.keybinds().right());
  if (strafe_left && strafe_right) {
    // cancel out movement
    strafe_left = false;
    strafe_right = false;
  }

  bool forward = should_move_direction(settings_.keybinds().forward());
  bool back = should_move_direction(settings_.keybinds().back());
  if (forward && back) {
    // cancel out movement
    forward = false;
    back = false;
  }

  float base_speed = 60 * delta;
  if (settings_.movement().speed_multiplier() > 0) {
    base_speed *= settings_.movement().speed_multiplier();
  }
  bool has_strafe = strafe_left || strafe_right;
  bool has_forward_back = forward || back;
  if (!has_strafe && !has_forward_back) {
    return;
  }

  if (has_strafe && has_forward_back) {
    base_speed *= 0.7071;
  }

  if (has_strafe) {
    float value = strafe_right ? 1.0f : -1.0f;
    value *= base_speed;
    camera_.UpdatePosition(camera_.GetPosition() + (value * look_at_.right));
  }
  if (has_forward_back) {
    float value = forward ? 1.0f : -1.0f;
    value *= base_speed;
    glm::vec3 front = look_at_.front;
    front.z = 0;
    if (glm::length(front) > 0) {
      camera_.UpdatePosition(camera_.GetPosition() + (value * glm::normalize(front)));
    }
  }
}

void Scenario::OnRunningTick() {
  current_times_.events_end = timer_.GetElapsedMicros();

  loop_count_++;
  i64 now_micros = GetNowEpochMicros();
  constexpr i64 snapshot_delta_micros = SecondsToMicros(0.5);
  if (loop_count_ == 2000 ||
      (now_micros - last_fps_snapshot_time_micros_) > snapshot_delta_micros) {
    float elapsed_seconds = timer_.GetElapsedSeconds();
    if (elapsed_seconds > 0) {
      state_updates_per_second_ = (num_state_updates_ / elapsed_seconds) / 1000.0;
    }
    fps_ = (int)ImGui::GetIO().Framerate;
    last_fps_snapshot_time_micros_ = now_micros;
  }
  // timer_.ResumeRun();

  // TODO: Should this be in OnTickStart so that it happens before event processing?
  timer_.OnStartFrame();
  current_times_.frame_number = loop_count_;

  if (timer_.IsNewReplayFrame()) {
    // Store the look at vector before the mouse updates for the old frame.
    if (replay_) {
      i64 replay_frame_number = timer_.GetReplayFrameNumber();
      replay_->SetPitchYaw(replay_frame_number, camera_.GetPitch(), camera_.GetYaw());
      if (movement_enabled()) {
        replay_->SetCameraPosition(replay_frame_number, camera_.GetPosition());
      }
      replay_->SnapshotTargets(replay_frame_number, target_manager_.GetTargets());
      RecordTrackingFrame(replay_frame_number);
    }
  }

  // Update state
  trace::Mark(trace::kPreUpdate);
  current_times_.update_start = timer_.GetElapsedMicros();
  if (metronome_) {
    metronome_->DoTick();
  }
  look_at_ = camera_.GetLookAt();
  MaybeHandleMovement();

  bool bot_holds_fire = false;
  if (testing::Autoplay()) {
    // A scripted test plays this run.
    double now = timer_.GetElapsedSeconds();
    PreviewAim(now, std::clamp(now - autoplay_last_seconds_, 0.0, 0.05));
    autoplay_last_seconds_ = now;
    look_at_ = camera_.GetLookAt();
    bot_holds_fire = update_data_.is_click_held;
    // It also fires the odd shot wherever it happens to be looking (even with nothing to aim at),
    // so misses are played through too.
    ShotType::TypeCase shot_type = GetShotType();
    bool clicks = !IsTrackingShotType(shot_type) && shot_type != ShotType::kPoke &&
                  shot_type != ShotType::kPokeInstant;
    if (clicks && !update_data_.has_click && now >= autoplay_next_stray_ &&
        now - preview_last_shot_ >= std::max<double>(0.2, def_.shot_type().click_rate_seconds())) {
      update_data_.has_click = true;
      preview_last_shot_ = now;
      autoplay_next_stray_ = now + 1.0;
    }
  }
  ReconcileFireHeld();
  update_data_.is_click_held =
      bot_holds_fire || is_click_held_ || settings_.auto_hold_tracking();
  if (testing::Autoplay()) {
    testing::AutoplayCounters& counters = testing::GetAutoplayCounters();
    counters.updates++;
    counters.held += update_data_.is_click_held ? 1 : 0;
  }
  RunDueDelayedTasks();
  UpdateState(&update_data_);
  num_state_updates_++;
  current_times_.update_end = timer_.GetElapsedMicros();
  trace::Mark(trace::kUpdate);

  // Render if forced or if the last render was over ~1ms ago (or, paced, when the display wants
  // its next frame).
  bool do_render = ShouldRenderFrame(update_data_.force_render);
  trace::Mark(trace::kShouldRender);
  if (!do_render) {
    current_times_.render.start = 0;
    current_times_.render.end = 0;
    UpdatePerfStats();
    return;
  }

  timer_.OnStartRender();
  trace::SetRendered();
  current_times_.render.start = timer_.GetElapsedMicros();
  auto end_render_guard = absl::MakeCleanup([&] { timer_.OnEndRender(); });

  ImGui::NewSdlFrame();
  app_.BeginFullscreenWindow();

  current_times_.draw_crosshair = timer_.GetElapsedMicros();
  DrawRunCrosshair();

  DrawAdditionalUiElements();
  DrawRunHudAndFeedback();

  ImGui::End();
  trace::Mark(trace::kHud);

  RenderContext ctx;
  ctx.stopwatch = &timer_.run_stopwatch();
  ctx.times = &current_times_;
  ctx.late_look_at = [this] { return LateLookAt(); };
  UpdateProjection();
  app_.renderer().RenderScenario(projection_,
                                 def_.room(),
                                 def_.shot_type().type_case(),
                                 theme_,
                                 settings_.health_bar(),
                                 target_manager_.GetTargets(),
                                 look_at_,
                                 &ctx,
                                 settings_.motion_blur());

  current_times_.render.end = timer_.GetElapsedMicros();
  UpdatePerfStats();
}

void Scenario::DrawRunCrosshair() {
  const ImVec2 center = app_.screen_info().center;
  if (settings_.hit_feedback().color_on_target() && !is_preview()) {
    std::optional<AimTarget> aim = FindAimTarget(look_at_.front, look_at_, nullptr);
    if (aim && glm::length(aim->offset) <= 1.0f) {
      app_.crosshair_renderer().Draw(on_target_crosshair_, crosshair_size_, on_target_theme_, center);
      return;
    }
  }
  app_.crosshair_renderer().Draw(crosshair_, crosshair_size_, theme_, center);
}

void Scenario::DrawRunHudAndFeedback() {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ScreenInfo& screen = app_.screen_info();
  ImVec2 min(0, 0);
  ImVec2 max((float)screen.width, (float)screen.height);
  double elapsed = timer_.GetElapsedSeconds();

  const HitFeedbackSettings& hf = settings_.hit_feedback();
  if (hf.show_hit_marker()) {
    DrawHitMarker(dl, screen.center, hf, (float)(elapsed - last_hit_seconds_), last_hit_kill_);
  }

  // The score is worked out a few times a second; that's plenty for reading it.
  int frame = ImGui::GetFrameCount();
  if (frame - hud_stats_frame_ >= 6) {
    hud_stats_frame_ = frame;
    if (std::optional<StatsDbRow> row = GetStatsRow()) {
      hud_score_ = (float)row->score;
      ShotType::TypeCase shot = GetShotType();
      bool tracking = shot == ShotType::kTrackingInvincible || shot == ShotType::kTrackingProximity;
      float shots = tracking ? (float)elapsed : row->info.num_shots();
      if (shots > 0.05f) {
        hud_accuracy_ = std::clamp(row->info.num_hits() / shots, 0.0f, 1.0f);
      }
    }
  }
  RunHudValues values;
  values.total_seconds = std::max(0.0f, GetDurationSeconds());
  values.seconds_left = values.total_seconds > 0 ? values.total_seconds - (float)elapsed
                                                 : (float)elapsed;
  values.score = hud_score_;
  values.best_score = best_score_;
  values.accuracy = hud_accuracy_;
  values.kills = hud_kills_;
  // Only shown with the debug stats on: formatting it costs every frame an allocation.
  if (settings_.hud().show_debug_stats()) {
    values.debug_line = std::format("{} fps  ·  {:.1f}k ups  ·  {:.0f} cm/360", fps_,
                                    state_updates_per_second_, effective_cm_per_360_);
    if (settings_.enable_metronome() && settings_.metronome_bpm() > 0) {
      values.debug_line += std::format("  ·  {:.0f} bpm", settings_.metronome_bpm());
    }
  }
  DrawRunHud(dl, min, max, settings_.hud(), values, app_.font_manager().display_font());
}

void Scenario::DrawStartCard() {
  using namespace ui::color;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ScreenInfo& screen = app_.screen_info();
  float sw = (float)screen.width;
  float sh = (float)screen.height;
  float u = std::max(0.6f, sh / 1080.0f);
  ImFont* bold = app_.font_manager().semibold_font();
  ImFont* regular = ImGui::GetFont();

  // Dim the room so the card reads, leaving the crosshair area visible. Over the whole viewport
  // and a pixel past it, unclipped: clipped to the window (inside its border) and sized to the
  // screen info, it left a bright line of undimmed pixels around the screen's edges.
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  dl->PushClipRectFullScreen();
  dl->AddRectFilled(ImVec2(viewport->Pos.x - 1, viewport->Pos.y - 1),
                    ImVec2(viewport->Pos.x + viewport->Size.x + 1,
                           viewport->Pos.y + viewport->Size.y + 1),
                    IM_COL32(0, 0, 0, 90));
  dl->PopClipRect();

  float card_w = std::min(sw * 0.86f, 600 * u);
  float pad = std::round(30 * u);
  float name_size = std::round(34 * u);
  float body_size = std::round(17 * u);
  float caption_size = std::round(12 * u);
  float stat_size = std::round(26 * u);

  std::string name = scenario_name_;
  float name_max = card_w - pad * 2;
  if (bold->CalcTextSizeA(name_size, FLT_MAX, 0, name.c_str()).x > name_max) {
    // Cut long names to the card, a whole UTF-8 character at a time.
    std::string base = scenario_name_;
    while (!base.empty() &&
           bold->CalcTextSizeA(name_size, FLT_MAX, 0, (base + "…").c_str()).x > name_max) {
      base.pop_back();
      while (!base.empty() && (base.back() & 0xC0) == 0x80) {
        base.pop_back();
      }
    }
    name = base + "…";
  }

  struct Stat {
    std::string caption;
    std::string value;
    ImU32 color;
  };
  std::vector<Stat> stats;
  if (best_score_) {
    stats.push_back({"Your best", MaybeIntToString(*best_score_, 1), ui::ToU32(kHighlight)});
  }
  if (target_score_ > 0) {
    stats.push_back({"Target", MaybeIntToString(target_score_, 1), ui::ToU32(kAccentSoft)});
  }
  if (GetDurationSeconds() > 0) {
    stats.push_back({"Time", std::format("{}s", MaybeIntToString(GetDurationSeconds(), 1)),
                     ui::ToU32(kText)});
  }
  stats.push_back({"cm/360", MaybeIntToString(effective_cm_per_360_, 1), ui::ToU32(kText)});

  std::vector<std::string> notes;
  if (settings_.enable_metronome() && settings_.metronome_bpm() > 0) {
    notes.push_back(std::format("Metronome {:.0f} bpm", settings_.metronome_bpm()));
  }
  if (movement_enabled()) {
    notes.push_back("Movement on");
  }
  notes.push_back(std::format("Theme {}", settings_.theme_name()));
  std::string note_line;
  for (const std::string& n : notes) {
    note_line += (note_line.empty() ? "" : "  ·  ") + n;
  }

  float stats_h = caption_size + 6 * u + stat_size;
  float card_h = pad + caption_size + 10 * u + name_size + 22 * u + stats_h + 24 * u + 1 +
                 22 * u + body_size * 1.3f + 14 * u + body_size + pad;
  // Above the crosshair, so the crosshair stays in view.
  float cy = sh * 0.5f - card_h * 0.5f - std::min(sh * 0.12f, 120 * u);
  cy = std::max(cy, 24 * u);
  ImVec2 card_min(std::round((sw - card_w) * 0.5f), std::round(cy));
  ImVec2 card_max(card_min.x + card_w, std::round(cy + card_h));
  float rounding = ui::CardRounding() * u * 1.2f;
  dl->AddRectFilled(ImVec2(card_min.x, card_min.y + 6 * u), ImVec2(card_max.x, card_max.y + 10 * u),
                    IM_COL32(0, 0, 0, 70), rounding);
  dl->AddRectFilled(card_min, card_max, ui::ToU32(kChrome, 0.94f), rounding);
  dl->AddRect(card_min, card_max, ui::ToU32(kWhite, 0.08f), rounding);
  // Accent edge along the top.
  dl->AddRectFilled(ImVec2(card_min.x + rounding, card_min.y),
                    ImVec2(card_max.x - rounding, card_min.y + std::max(2.0f, 3 * u)),
                    ui::ToU32(kAccent, 0.9f));

  float x = card_min.x + pad;
  float y = card_min.y + pad;
  std::string kind = shot_type_string_.empty() ? "Scenario" : shot_type_string_;
  ui::DrawCaption(dl, ImVec2(x, y), kind, ui::ToU32(kAccentSoft), caption_size);
  y += caption_size + 10 * u;
  dl->AddText(bold, name_size, ImVec2(x, y), ui::ToU32(kText), name.c_str());
  y += name_size + 22 * u;

  float col_x = x;
  for (size_t i = 0; i < stats.size(); ++i) {
    const Stat& st = stats[i];
    ui::DrawCaption(dl, ImVec2(col_x, y), st.caption, ui::ToU32(kTextFaint), caption_size);
    dl->AddText(bold, stat_size, ImVec2(col_x, y + caption_size + 6 * u), st.color, st.value.c_str());
    float w = std::max(ui::CaptionWidth(st.caption, caption_size),
                       bold->CalcTextSizeA(stat_size, FLT_MAX, 0, st.value.c_str()).x);
    col_x += w + 36 * u;
  }
  y += stats_h + 24 * u;
  dl->AddLine(ImVec2(card_min.x + pad, y), ImVec2(card_max.x - pad, y), ui::ToU32(kWhite, 0.07f));
  y += 22 * u;

  // "Click to start", gently pulsing, with the key hints next to it.
  float pulse = ui::GetInterfaceSettings().reduce_motion()
                    ? 1.0f
                    : 0.72f + 0.28f * (0.5f + 0.5f * std::sin((float)ImGui::GetTime() * 3.2f));
  float cta_size = std::round(body_size * 1.3f);
  dl->AddText(bold, cta_size, ImVec2(x, y), ui::ToU32(kText, pulse), "Click to start");
  float hint_x = card_max.x - pad;
  auto keycap = [&](const char* key, const char* label) {
    float lw = regular->CalcTextSizeA(body_size, FLT_MAX, 0, label).x;
    float kw = bold->CalcTextSizeA(body_size * 0.85f, FLT_MAX, 0, key).x + 14 * u;
    float kh = body_size * 1.35f;
    float ky = y + (cta_size - kh) * 0.5f;
    hint_x -= lw;
    dl->AddText(regular, body_size, ImVec2(hint_x, y + (cta_size - body_size) * 0.5f),
                ui::ToU32(kTextMuted), label);
    hint_x -= 8 * u + kw;
    dl->AddRectFilled(ImVec2(hint_x, ky), ImVec2(hint_x + kw, ky + kh), ui::ToU32(kWhite, 0.08f),
                      5 * u);
    dl->AddRect(ImVec2(hint_x, ky), ImVec2(hint_x + kw, ky + kh), ui::ToU32(kWhite, 0.12f), 5 * u);
    dl->AddText(bold, body_size * 0.85f,
                ImVec2(hint_x + 7 * u, ky + (kh - body_size * 0.85f) * 0.5f), ui::ToU32(kText), key);
    hint_x -= 22 * u;
  };
  keycap("Esc", "Back");
  y += cta_size + 14 * u;
  dl->AddText(regular, body_size * 0.92f, ImVec2(x, y), ui::ToU32(kTextFaint), note_line.c_str());
}

void Scenario::DrawCountdown(float seconds_left, float total_seconds) {
  using namespace ui::color;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ScreenInfo& screen = app_.screen_info();
  float u = std::max(0.6f, screen.height / 1080.0f);
  ImVec2 c(screen.center.x, screen.center.y - 150 * u);
  float r = 44 * u;
  float frac = total_seconds > 0 ? std::clamp(seconds_left / total_seconds, 0.0f, 1.0f) : 0;
  dl->AddCircleFilled(c, r + 10 * u, IM_COL32(0, 0, 0, 110), 64);
  dl->AddCircle(c, r, ui::ToU32(kWhite, 0.12f), 64, 4 * u);
  if (frac > 0) {
    float a0 = -3.14159265f * 0.5f;
    dl->PathArcTo(c, r, a0, a0 + frac * 2 * 3.14159265f, 64);
    dl->PathStroke(ui::ToU32(kAccent), 4 * u);
  }
  std::string n = std::format("{}", (int)std::ceil(std::max(0.0f, seconds_left)));
  ImFont* bold = app_.font_manager().display_font();
  float size = std::round(46 * u);
  ImVec2 ts = bold->CalcTextSizeA(size, FLT_MAX, 0, n.c_str());
  dl->AddText(bold, size, ImVec2(std::round(c.x - ts.x * 0.5f), std::round(c.y - ts.y * 0.5f)),
              ui::ToU32(kText), n.c_str());
}

void Scenario::HandleScenarioDone() {
  if (from_scenario_editor_) {
    PopSelf();
    return;
  }

  run_state_ = ScenarioRunState::DONE;
  if (metronome_) {
    metronome_->Stop();
  }
  OnScenarioDone();

  std::shared_ptr<PlaylistRun> playlist_run = app_.playlist_manager().GetCurrentRun();
  if (playlist_run) {
    playlist_run->IncrementRunDone(scenario_name_);
  }

  FlushPlayTime();

  PopSelf();

  std::optional<StatsDbRow> maybe_stats_row = GetStatsRow();
  if (maybe_stats_row) {
    // Also write the stats for the non fixed cm/360 scenario name.
    // Write this version first so that the real run is still considered latest.
    NameInfo name_info = GetNameInfo(scenario_name_);
    if (name_info.cm_per_360) {
      name_info.cm_per_360 = {};
      StatsDbRow other_stats_row = *maybe_stats_row;
      app_.stats_manager().AddStats(name_info.GetFullName(), &other_stats_row);
    }

    StatsDbRow stats_row = *maybe_stats_row;
    app_.stats_manager().AddStats(scenario_name_, &stats_row);

    if (replay_) {
      replay_->FillInMissingPitchYaws();
      assert(stats_row.stats_id > 0 && "Missing stats id. Make sure it was added to db already.");
      app_.replay_manager().AddReplay(stats_row.stats_id, replay_->replay());
    }
    state_.AddPerformanceStats(scenario_name_, stats_row.stats_id, perf_stats_);
    PushNextScreen(CreateStatsScreen(scenario_name_, stats_row.stats_id, true));
  }
}

ShotType::TypeCase Scenario::GetShotType() {
  return GetEffectiveShotType(def_);
}

void Scenario::UpdatePerfStats() {
  current_times_.end = timer_.GetElapsedMicros();
  current_times_.total = current_times_.end - current_times_.start;

  perf_stats_.total_time_histogram.Increment(current_times_.total);
  perf_stats_.render_time_histogram.Increment(current_times_.render.end -
                                              current_times_.render.start);
  perf_stats_.update_time_histogram.Increment(current_times_.update_end -
                                              current_times_.update_start);
  perf_stats_.events_time_histogram.Increment(current_times_.events_end -
                                              current_times_.events_start);
  if (current_times_.total > perf_stats_.worst_times.total) {
    perf_stats_.worst_times = current_times_;
    perf_stats_.worst_times_micros = timer_.GetElapsedMicros();
  }
  perf_stats_.top_events_count =
      std::max(current_times_.events_count, perf_stats_.top_events_count);
}

void Scenario::DoneAdjustingCrosshairSize() {
  Settings* current_settings = app_.settings_manager().GetMutableCurrentSettings();
  if (current_settings != nullptr) {
    if (crosshair_size_ != current_settings->crosshair_size()) {
      current_settings->set_crosshair_size(crosshair_size_);
      app_.settings_manager().MarkDirty();
      app_.settings_manager().MaybeFlushToDisk(scenario_name_);
      RefreshState();
    }
  }
}

void Scenario::DoneAdjustingHealthBarSize() {
  Settings* current_settings = app_.settings_manager().GetMutableCurrentSettings();
  if (current_settings == nullptr) {
    return;
  }
  float health_bar_size = settings_.health_bar().size();
  if (health_bar_size != current_settings->health_bar().size()) {
    current_settings->mutable_health_bar()->set_size(health_bar_size);
    app_.settings_manager().MarkDirty();
    app_.settings_manager().MaybeFlushToDisk(scenario_name_);
    RefreshState();
  }
}

void Scenario::AddNewTargetEvent(const Target& target) {
  if (replay_) {
    replay_->AddTarget(timer_.GetElapsedMicros(), target);
  }
}

void Scenario::AddRemoveTargetEvent(u16 target_id) {
  if (replay_) {
    replay_->RemoveTarget(timer_.GetElapsedMicros(), target_id);
  }
}

std::optional<Scenario::AimTarget> Scenario::FindAimTarget(const glm::vec3& direction,
                                                           const LookAtInfo& look_at,
                                                           const std::vector<u16>* candidates) {
  std::optional<std::vector<u16>> own_candidates;
  if (candidates == nullptr) {
    own_candidates = GetAimCandidateIds();
    if (own_candidates) {
      candidates = &*own_candidates;
    }
  }
  const glm::vec3 origin = camera_.GetPosition();
  std::optional<AimTarget> closest;
  float closest_size = 0;
  auto consider = [&](Target& target) {
    if (!target.CanHit()) {
      return;
    }
    std::optional<glm::vec2> offset =
        GetShotOffset(origin, direction, look_at.right, look_at.up, GetAimShape(target));
    if (offset && (!closest || glm::length(*offset) < closest_size)) {
      closest = AimTarget{&target, *offset};
      closest_size = glm::length(*offset);
    }
  };
  if (candidates != nullptr) {
    for (u16 id : *candidates) {
      if (Target* target = target_manager_.GetMutableTarget(id)) {
        consider(*target);
      }
    }
  } else {
    for (Target& target : target_manager_.GetMutableTargets()) {
      consider(target);
    }
  }
  return closest;
}

void Scenario::RecordShot(const glm::vec3& direction,
                          std::optional<u16> hit_target_id,
                          bool hit_head,
                          const std::vector<u16>* candidates) {
  if (!replay_) {
    return;
  }
  std::optional<glm::vec2> offset;
  if (hit_target_id) {
    if (Target* target = target_manager_.GetMutableTarget(*hit_target_id)) {
      bool head = hit_head && target->head_radius > 0;
      offset = GetShotOffset(camera_.GetPosition(),
                             direction,
                             look_at_.right,
                             look_at_.up,
                             head ? GetHeadAimShape(*target) : GetAimShape(*target));
    }
  } else if (std::optional<AimTarget> aim = FindAimTarget(direction, look_at_, candidates)) {
    offset = aim->offset;
  }
  replay_->AddShot(timer_.GetElapsedMicros(), hit_target_id.has_value(), offset);
}

void Scenario::RecordTrackingFrame(i64 replay_frame_number) {
  if (!replay_ || !replay_->records_tracking()) {
    return;
  }
  LookAtInfo look_at = camera_.GetLookAt();
  ReplayTrackingFrame frame;
  if (std::optional<AimTarget> aim = FindAimTarget(look_at.front, look_at, nullptr)) {
    frame.valid = true;
    frame.target_id = aim->target->id;
    frame.offset = aim->offset;
    frame.target_angles = camera_.GetPitchYawLookingAt(aim->target->position);
  }
  replay_->SetTrackingFrame(replay_frame_number, frame);
}

void Scenario::RecordKill(u16 target_id) {
  if (replay_) {
    replay_->AddKill(timer_.GetElapsedMicros(), target_id);
  }
}

namespace {

// A shape as drawn, seen from the eye looking along a direction: a polygon on the plane one unit in
// front of the eye, where the crosshair is the origin.
struct DrawnOutline {
  std::vector<glm::vec2> points;
  float depth = 0;
  // The drawn radius on that plane, to judge distances in target sizes.
  float scale = 1;
};

// How far inside (positive) or outside (negative) the origin is, in units of the outline's scale.
float CrosshairInset(const DrawnOutline& outline) {
  bool inside = false;
  float nearest = std::numeric_limits<float>::max();
  const auto& p = outline.points;
  for (size_t i = 0, j = p.size() - 1; i < p.size(); j = i++) {
    const glm::vec2& a = p[j];
    const glm::vec2& b = p[i];
    if ((a.y > 0) != (b.y > 0) && 0 < (b.x - a.x) * (0 - a.y) / (b.y - a.y) + a.x) {
      inside = !inside;
    }
    glm::vec2 ab = b - a;
    float t = glm::clamp(glm::dot(-a, ab) / std::max(glm::dot(ab, ab), 1e-20f), 0.0f, 1.0f);
    nearest = std::min(nearest, glm::length(a + ab * t));
  }
  float inset = nearest / std::max(outline.scale, 1e-9f);
  return inside ? inset : -inset;
}

struct DrawnView {
  glm::vec3 eye{0};
  glm::vec3 forward{0, 1, 0};
  glm::vec3 right{1, 0, 0};
  glm::vec3 up{0, 0, 1};

  // Where a world point lands on the plane one unit in front, if in front of the eye.
  std::optional<glm::vec2> Project(const glm::vec3& p) const {
    glm::vec3 v = p - eye;
    float z = glm::dot(v, forward);
    if (z <= 1e-4f) {
      return {};
    }
    return glm::vec2(glm::dot(v, right) / z, glm::dot(v, up) / z);
  }

  // A disc of radius r at center, turned to face the eye (AddDrawSphereCircle).
  std::optional<DrawnOutline> Disc(const glm::vec3& center, float r) const {
    glm::vec3 n = eye - center;
    if (glm::length(n) < 1e-4f) {
      return {};
    }
    n = glm::normalize(n);
    glm::vec3 a = glm::cross(n, glm::vec3(0, 0, 1));
    a = glm::length(a) < 1e-4f ? glm::vec3(1, 0, 0) : glm::normalize(a);
    glm::vec3 b = glm::cross(n, a);
    DrawnOutline outline;
    constexpr int kPoints = 96;
    for (int i = 0; i < kPoints; ++i) {
      float t = 2 * std::numbers::pi_v<float> * i / kPoints;
      std::optional<glm::vec2> q = Project(center + r * (std::cos(t) * a + std::sin(t) * b));
      if (!q) {
        return {};
      }
      outline.points.push_back(*q);
    }
    // The disc's plane faces the eye: the crosshair ray meets it this far along.
    float along = glm::dot(forward, glm::normalize(center - eye));
    if (along <= 1e-6f) {
      return {};
    }
    outline.depth = glm::length(center - eye) / along;
    outline.scale = r / glm::dot(center - eye, forward);
    return outline;
  }

  // A real sphere (targets with health): its outline as seen from the eye, and where the crosshair
  // ray enters it.
  std::optional<DrawnOutline> Sphere(const glm::vec3& center, float r) const {
    glm::vec3 v = center - eye;
    float d = glm::length(v);
    if (d <= r * 1.001f) {
      return {};
    }
    glm::vec3 n = v / d;
    glm::vec3 rim_center = eye + v * (1 - r * r / (d * d));
    float rim_radius = r * std::sqrt(d * d - r * r) / d;
    glm::vec3 a = glm::cross(n, glm::vec3(0, 0, 1));
    a = glm::length(a) < 1e-4f ? glm::vec3(1, 0, 0) : glm::normalize(a);
    glm::vec3 b = glm::cross(n, a);
    DrawnOutline outline;
    constexpr int kPoints = 96;
    for (int i = 0; i < kPoints; ++i) {
      float t = 2 * std::numbers::pi_v<float> * i / kPoints;
      std::optional<glm::vec2> q =
          Project(rim_center + rim_radius * (std::cos(t) * a + std::sin(t) * b));
      if (!q) {
        return {};
      }
      outline.points.push_back(*q);
    }
    float along = glm::dot(v, forward);
    float under_root = along * along - (d * d - r * r);
    outline.depth = under_root >= 0 ? along - std::sqrt(under_root) : along;
    outline.scale = r / along;
    return outline;
  }

  // The flat middle of an upright pill, turned about its axis to face the eye
  // (AddDrawCylinderQuad).
  std::optional<DrawnOutline> PillMiddle(const glm::vec3& center, float r, float half_height) const {
    glm::vec3 n = eye - center;
    n.z = 0;
    if (glm::length(n) < 1e-4f) {
      return {};
    }
    glm::vec3 side = glm::normalize(glm::cross(glm::vec3(0, 0, 1), glm::normalize(n)));
    glm::vec3 vertical(0, 0, half_height);
    DrawnOutline outline;
    for (const glm::vec3& corner : {center - side * r - vertical, center + side * r - vertical,
                                    center + side * r + vertical, center - side * r + vertical}) {
      std::optional<glm::vec2> q = Project(corner);
      if (!q) {
        return {};
      }
      outline.points.push_back(*q);
    }
    // The quad's plane faces the eye horizontally: the crosshair ray meets it this far along.
    glm::vec3 normal = -glm::normalize(n);
    float along = glm::dot(forward, normal);
    if (along <= 1e-6f) {
      return {};
    }
    outline.depth = glm::dot(center - eye, normal) / along;
    outline.scale = r / glm::dot(center - eye, forward);
    return outline;
  }
};

// Within this many target radii of an outline it is too close to call.
constexpr float kAuditEdge = 0.04f;

}  // namespace

void Scenario::AuditShot(const glm::vec3& direction, std::optional<u16> hit_target_id) {
  if (!testing::Autoplay() || glm::length(direction) < 1e-6f) {
    return;
  }
  testing::ShotAudit& audit = testing::GetShotAudit();
  audit.checks++;

  DrawnView view;
  view.eye = camera_.GetPosition();
  view.forward = glm::normalize(direction);
  glm::vec3 right = glm::cross(view.forward, glm::vec3(0, 0, 1));
  view.right = glm::length(right) < 1e-4f ? glm::vec3(1, 0, 0) : glm::normalize(right);
  view.up = glm::cross(view.right, view.forward);

  // The nearest drawn target under the crosshair, and the nearest live one.
  struct Drawn {
    const Target* target = nullptr;
    float depth = 0;
  };
  std::optional<Drawn> front;
  std::optional<Drawn> front_live;
  bool edge = false;
  float hit_inset = -1;
  float hit_depth = 0;
  int drawn_count = 0;
  for (const Target& t : target_manager_.GetTargets()) {
    if (!t.ShouldDraw()) {
      continue;
    }
    if (t.box_half_extents != glm::vec3(0) || t.head_radius > 0 || t.vertical_scale != 1 ||
        (t.is_pill && t.height >= 2 * t.radius && t.pill_up != glm::vec3(0, 0, 1) &&
         t.pill_up != glm::vec3(0, 0, -1))) {
      audit.unmodeled++;
      return;
    }
    std::vector<DrawnOutline> outlines;
    if (t.HasHealth() && !(t.is_pill && t.height >= 2 * t.radius)) {
      if (std::optional<DrawnOutline> o = view.Sphere(t.position, t.radius)) {
        outlines.push_back(*o);
      }
    } else if (t.is_pill && t.height >= 2 * t.radius) {
      float half_middle = 0.5f * (t.height - 2 * t.radius);
      for (std::optional<DrawnOutline> o :
           {view.PillMiddle(t.position, t.radius, half_middle),
            view.Disc(t.position + glm::vec3(0, 0, half_middle), t.radius),
            view.Disc(t.position - glm::vec3(0, 0, half_middle), t.radius)}) {
        if (o) {
          outlines.push_back(*o);
        }
      }
    } else if (std::optional<DrawnOutline> o = view.Disc(t.position, t.radius)) {
      outlines.push_back(*o);
    }
    // A pill is drawn as several parts: the one nearest along the ray among those the crosshair is
    // in is what shows.
    float best_inset = -std::numeric_limits<float>::max();
    float depth = std::numeric_limits<float>::max();
    for (const DrawnOutline& o : outlines) {
      float inset = CrosshairInset(o);
      best_inset = std::max(best_inset, inset);
      if (inset >= kAuditEdge) {
        depth = std::min(depth, o.depth);
      }
    }
    if (hit_target_id && *hit_target_id == t.id) {
      hit_inset = best_inset;
      hit_depth = depth;
    }
    if (outlines.empty() || best_inset < -kAuditEdge) {
      continue;
    }
    if (best_inset < kAuditEdge) {
      edge = true;
      continue;
    }
    // Two parts of the drawn shapes nearly as deep as each other are too close to call as well.
    for (const std::optional<Drawn>& other : {front, front_live}) {
      if (other && other->target != &t && std::abs(other->depth - depth) < 1e-3f * depth) {
        edge = true;
      }
    }
    drawn_count++;
    if (!front || depth < front->depth) {
      front = Drawn{&t, depth};
    }
    if (t.CanHit() && (!front_live || depth < front_live->depth)) {
      front_live = Drawn{&t, depth};
    }
  }
  if (edge) {
    audit.edge++;
    return;
  }
  if (drawn_count > 1) {
    audit.overlap++;
  }

  auto problem = [&](long long& counter, const std::string& what) {
    counter++;
    if (audit.first_problem.empty()) {
      audit.first_problem = std::format("{:.2f}s {}", timer_.GetElapsedSeconds(), what);
    }
  };
  if (!front) {
    audit.on_nothing++;
    if (hit_target_id) {
      problem(audit.phantom_hit, std::format("hit target {} with nothing drawn there", *hit_target_id));
    }
    return;
  }
  if (front->target->is_ghost) {
    audit.on_ghost++;
  } else {
    audit.on_live++;
  }
  if (!front_live) {
    if (hit_target_id) {
      problem(audit.phantom_hit, std::format("hit target {} with only a ghost drawn there",
                                             *hit_target_id));
    }
    return;
  }
  if (front->target != front_live->target) {
    audit.through_ghost++;
  }
  if (!hit_target_id) {
    problem(audit.missed_drawn,
            std::format("missed target {} drawn under the crosshair", front_live->target->id));
  } else if (*hit_target_id != front_live->target->id) {
    problem(audit.wrong_target,
            std::format("hit target {} ({} its edge, at {:.3f}) but target {} was drawn in front "
                        "(at {:.3f})",
                        *hit_target_id, hit_inset >= 0 ? "inside" : "outside", hit_depth,
                        front_live->target->id, front_live->depth));
  }
}

namespace {

// Input timestamps older than this are not trusted for scheduling sounds.
constexpr u64 kMaxInputAgeNs = 50'000'000;

u64 RecentInputTimeOrZero(u64 input_time_ns) {
  u64 now_ns = SDL_GetTicksNS();
  if (input_time_ns == 0 || input_time_ns > now_ns || now_ns - input_time_ns > kMaxInputAgeNs) {
    return 0;
  }
  return input_time_ns;
}

}  // namespace

u64 Scenario::GetHoldStartTimeNs() const {
  return RecentInputTimeOrZero(fire_down_time_ns_);
}

void Scenario::PlaySound(SoundType type) {
  if (is_preview()) {
    return;
  }
  {
    // Hit feedback and the kill count follow the sounds, which every scenario type plays.
    double now = timer_.GetElapsedSeconds();
    if (type == SoundType::CLICK_KILL || type == SoundType::TRACKING_KILL) {
      ++hud_kills_;
      last_hit_seconds_ = now;
      last_hit_kill_ = true;
    } else if (type == SoundType::CLICK_HIT && !(last_hit_kill_ && last_hit_seconds_ == now)) {
      last_hit_seconds_ = now;
      last_hit_kill_ = false;
    }
  }
  // A sound caused by this frame's click is heard relative to the click itself, not to when the
  // frame got around to it, so every shot sounds with the same delay.
  u64 time_ns = update_data_.has_click ? RecentInputTimeOrZero(update_data_.click_time_ns) : 0;
  app_.sound_manager().PlayLoadedSound(settings_.sounds(), type, 1.0f, time_ns);
  if (replay_) {
    replay_->PlaySound(timer_.GetElapsedMicros(), type);
  }
}

TargetProfile Scenario::GetNextTargetProfile() {
  return target_manager_.GetTargetProfile(def_.target_def(), app_.rand());
}

Target Scenario::GetTargetTemplate(const TargetProfile& profile) {
  Target target;
  target.radius = app_.rand().GetJittered(profile.target_radius(), profile.target_radius_jitter());
  if (profile.target_radius_at_kill() > 0) {
    RadiusAtKill k;
    k.start_radius = target.radius;
    k.end_radius = profile.target_radius_at_kill();
    target.radius_at_kill = k;
  }
  if (profile.target_radius_growth_time_seconds() > 0) {
    TargetGrowthInfo g;
    if (profile.target_radius_growth_initial_delay_seconds() > 0) {
      g.initial_delay_seconds =
          app_.rand().GetJittered(profile.target_radius_growth_initial_delay_seconds(),
                                  profile.target_radius_growth_initial_delay_seconds_jitter());
    }
    g.start_time_seconds = timer_.GetElapsedSeconds() + g.initial_delay_seconds;
    g.grow_time_seconds = profile.target_radius_growth_time_seconds();
    g.time_at_final_size_seconds = profile.target_radius_growth_final_size_time_seconds();
    g.start_radius = target.radius;
    if (g.grow_time_seconds > 0) {
      float start_radius = target.radius;
      float end_radius = profile.target_radius_growth_size();

      float radius_range = std::abs(start_radius - end_radius);
      g.is_positive_growth = end_radius > start_radius;

      float linear_rate = radius_range / g.grow_time_seconds;
      float accel_factor =
          glm::clamp(profile.target_radius_growth_acceleration_factor(), 0.0f, 1.0f);
      if (accel_factor > 0) {
        g.speed = linear_rate * (1.0f - accel_factor);
        // Figure out how much acceleration is needed to cover radius_range in grow time.
        g.acceleration =
            GetAccelerationForDistanceInTime(g.speed, radius_range, g.grow_time_seconds);
      } else {
        // No acceleration.
        g.speed = linear_rate;
        g.acceleration = 0.0f;
      }

      target.growth_info = g;
    }
  }

  target.speed = app_.rand().GetJittered(profile.speed(), profile.speed_jitter());
  target.acceleration =
      app_.rand().GetJittered(profile.acceleration(), profile.acceleration_jitter());
  target.health_seconds = def_.shot_type().health_seconds();
  if (def_.shot_type().has_health_clicks()) {
    target.health_clicks = def_.shot_type().health_clicks();
  }
  if (profile.has_pill()) {
    target.is_pill = true;
    target.height = profile.pill().height();
  }
  target.health_regen_rate = def_.shot_type().health_regen_rate();
  return target;
}

void Scenario::RunDueDelayedTasks() {
  for (auto& task : delayed_tasks_) {
    if (task.fn.has_value() && task.run_time_seconds < timer_.GetElapsedSeconds()) {
      std::function<void()> fn = std::move(*task.fn);
      task.fn = {};
      fn();
    }
  }
}

namespace {

// How long the preview bot takes to react to a new target before moving.
constexpr double kPreviewReactionSeconds = 0.12;
// How fast the preview bot closes in on its target (per second, exponential).
constexpr float kPreviewFlickRate = 11;
constexpr float kPreviewTrackRate = 14;
// It fires when this close to the target's centre (in target sizes), at most this often.
constexpr float kPreviewFireOffset = 0.6f;
constexpr double kPreviewShotInterval = 0.2;
// Previews simulate in steps this long (the run clock counts whole milliseconds), catching up
// on at most this much real time per frame.
constexpr double kPreviewStepSeconds = 0.001;
constexpr double kPreviewMaxFrameSeconds = 0.1;

}  // namespace

void Scenario::RefreshPreviewLook() {
  settings_ = app_.settings_manager().PeekSettingsForScenario(scenario_name_);
  theme_ = app_.settings_manager().GetTheme(settings_.theme_name());
}

void Scenario::StartPreview() {
  if (preview_started_) {
    return;
  }
  preview_started_ = true;
  run_state_ = ScenarioRunState::RUNNING;
  timer_.StartLoop();
  timer_.StartManualRun();
  look_at_ = camera_.GetLookAt();
  Initialize();
  initialized_ = true;
  preview_wall_clock_.Start();
}

void Scenario::PreviewAdvance(double seconds) {
  StartPreview();
  double remaining = seconds;
  while (remaining >= kPreviewStepSeconds) {
    float duration = GetDurationSeconds();
    if (duration > 0 && timer_.GetElapsedSeconds() >= duration) {
      return;
    }
    remaining -= kPreviewStepSeconds;
    timer_.AdvanceManualRun(static_cast<float>(kPreviewStepSeconds));
    timer_.OnStartFrame();
    update_data_ = {};
    double now = timer_.GetElapsedSeconds();
    look_at_ = camera_.GetLookAt();
    PreviewAim(now, kPreviewStepSeconds);
    look_at_ = camera_.GetLookAt();
    RunDueDelayedTasks();
    UpdateState(&update_data_);
  }
}

void Scenario::BackdropTick(double degrees_per_second) {
  StartPreview();
  double wall_seconds = std::chrono::duration<double>(preview_wall_clock_.GetElapsed()).count();
  preview_unsimulated_seconds_ +=
      std::clamp(wall_seconds - preview_last_wall_seconds_, 0.0, kPreviewMaxFrameSeconds);
  preview_last_wall_seconds_ = wall_seconds;
  // Coarser steps than a preview: nothing is aimed or shot, so only the target motion needs them.
  constexpr double kStep = 0.004;
  const float turn = static_cast<float>(degrees_per_second * std::numbers::pi / 180.0 * kStep);
  while (preview_unsimulated_seconds_ >= kStep) {
    preview_unsimulated_seconds_ -= kStep;
    timer_.AdvanceManualRun(static_cast<float>(kStep));
    timer_.OnStartFrame();
    update_data_ = {};
    camera_.UpdatePitchYaw(
        {camera_.GetPitch(), std::remainder(camera_.GetYaw() + turn, 2 * std::numbers::pi_v<float>)});
    look_at_ = camera_.GetLookAt();
    RunDueDelayedTasks();
    UpdateState(&update_data_);
  }
}

bool Scenario::PreviewTick() {
  StartPreview();
  // The UI draws at most ~100 times a second (and far less when idle), while a real run updates
  // thousands of times a second. Simulating in small fixed steps of the run's own clock keeps
  // target movement, collisions, spawns and timers the same as when playing it.
  double wall_seconds = std::chrono::duration<double>(preview_wall_clock_.GetElapsed()).count();
  preview_unsimulated_seconds_ +=
      std::clamp(wall_seconds - preview_last_wall_seconds_, 0.0, kPreviewMaxFrameSeconds);
  preview_last_wall_seconds_ = wall_seconds;

  while (preview_unsimulated_seconds_ >= kPreviewStepSeconds) {
    // With no duration it runs until the caller starts it over.
    float duration = GetDurationSeconds();
    if (duration > 0 && timer_.GetElapsedSeconds() >= duration) {
      return false;
    }
    preview_unsimulated_seconds_ -= kPreviewStepSeconds;
    timer_.AdvanceManualRun(static_cast<float>(kPreviewStepSeconds));
    timer_.OnStartFrame();
    update_data_ = {};
    double now = timer_.GetElapsedSeconds();
    look_at_ = camera_.GetLookAt();
    PreviewAim(now, kPreviewStepSeconds);
    look_at_ = camera_.GetLookAt();
    RunDueDelayedTasks();
    UpdateState(&update_data_);
  }
  float duration = GetDurationSeconds();
  return duration <= 0 || timer_.GetElapsedSeconds() < duration;
}

void Scenario::PreviewAim(double now, double dt) {
  ShotType::TypeCase shot_type = GetShotType();
  const bool tracking = IsTrackingShotType(shot_type);
  const bool poke = shot_type == ShotType::kPoke || shot_type == ShotType::kPokeInstant;
  update_data_.is_click_held = tracking;

  // GYAR_AUTOPLAY_AUDIT=1 (scripted tests only): the bot also aims at ghosts, and at points on and
  // around each target's outline rather than its middle, snapping straight to them, so the shot
  // audit (AuditShot) sees shots land wherever what is drawn and what is hit could disagree.
  static const bool audit_env = std::getenv("GYAR_AUTOPLAY_AUDIT") != nullptr;
  const bool audit = audit_env && testing::Autoplay();
  auto audit_random = [this]() {
    audit_random_ = audit_random_ * 1664525u + 1013904223u;
    return (float)(audit_random_ >> 8) / (float)(1u << 24);
  };

  Target* target =
      preview_target_id_ ? target_manager_.GetMutableTarget(*preview_target_id_) : nullptr;
  bool keep = target != nullptr &&
              (target->CanHit() || (audit && target->ShouldDraw() && target->is_ghost &&
                                    now - preview_target_since_ < 0.5));
  if (!keep) {
    // The next target: the one nearest the crosshair, or any if none is in front.
    target = nullptr;
    if (audit && audit_random() < 0.3f) {
      for (Target& t : target_manager_.GetMutableTargets()) {
        if (t.ShouldDraw() && t.is_ghost) {
          target = &t;
          break;
        }
      }
    }
    if (target != nullptr) {
      // A ghost to aim at.
    } else if (std::optional<AimTarget> aim = FindAimTarget(look_at_.front, look_at_, nullptr)) {
      target = aim->target;
    } else {
      std::optional<std::vector<u16>> candidates = GetAimCandidateIds();
      for (Target& t : target_manager_.GetMutableTargets()) {
        bool allowed = !candidates || std::find(candidates->begin(), candidates->end(), t.id) !=
                                          candidates->end();
        if (allowed && t.CanHit()) {
          target = &t;
          break;
        }
      }
    }
    preview_target_id_ = target ? std::optional<u16>(target->id) : std::nullopt;
    preview_target_since_ = now;
    audit_aim_since_ = -1;
  }
  if (target == nullptr) {
    return;
  }

  glm::vec3 aim_point = target->position;
  if (audit) {
    if (audit_aim_since_ < 0 || ((tracking || poke) && now - audit_aim_since_ > 0.25)) {
      // Anywhere within 1.6 radii of the middle, so about 60% of shots land on the target and the
      // rest around it, many close to the outline.
      float angle = audit_random() * 2 * std::numbers::pi_v<float>;
      float distance = 1.6f * std::sqrt(audit_random());
      audit_aim_offset_ = distance * glm::vec2(std::cos(angle), std::sin(angle));
      audit_aim_since_ = now;
    }
    // Pills over their whole height, ends included.
    float vertical =
        target->is_pill ? std::max(1.0f, 0.5f * target->height / target->radius) : 1.0f;
    aim_point += target->radius * (audit_aim_offset_.x * look_at_.right +
                                   audit_aim_offset_.y * vertical * look_at_.up);
  }

  if (audit || tracking || now - preview_target_since_ >= kPreviewReactionSeconds) {
    PitchYaw goal = camera_.GetPitchYawLookingAt(aim_point);
    float rate = tracking ? kPreviewTrackRate : kPreviewFlickRate;
    float f = 1 - std::exp(-rate * static_cast<float>(dt));
    // GYAR_AUTOPLAY_SNAP=1 (scripted tests only): the bot aims exactly at the target every update,
    // so any miss it hears is the game's hit detection, not the bot lagging behind.
    static const bool snap = std::getenv("GYAR_AUTOPLAY_SNAP") != nullptr;
    if ((snap && testing::Autoplay()) || audit) {
      f = 1;
    }
    float yaw_step = std::remainder(goal.yaw - camera_.GetYaw(), 2 * static_cast<float>(M_PI));
    float pitch_step = goal.pitch - camera_.GetPitch();
    camera_.UpdatePitchYaw({camera_.GetPitch() + pitch_step * f, camera_.GetYaw() + yaw_step * f});
    look_at_ = camera_.GetLookAt();
  }
  if (tracking || poke) {
    return;
  }
  // Like a player, it waits out the scenario's own fire rate limit.
  double shot_interval =
      std::max<double>(kPreviewShotInterval, def_.shot_type().click_rate_seconds());
  if (audit) {
    // On the chosen point already (it snapped there): fire as fast as the scenario allows, then
    // choose again.
    if (now - preview_last_shot_ >=
        std::max<double>(0.05, def_.shot_type().click_rate_seconds())) {
      update_data_.has_click = true;
      preview_last_shot_ = now;
      preview_target_id_.reset();
    }
    return;
  }
  std::optional<glm::vec2> offset = GetShotOffset(
      camera_.GetPosition(), look_at_.front, look_at_.right, look_at_.up, GetAimShape(*target));
  if (offset && glm::length(*offset) < kPreviewFireOffset &&
      now - preview_last_shot_ >= shot_interval) {
    update_data_.has_click = true;
    preview_last_shot_ = now;
  }
}

void Scenario::RunAfterSeconds(float delay_seconds, std::function<void()>&& fn) {
  for (auto& task : delayed_tasks_) {
    if (!task.fn.has_value()) {
      task.fn = std::move(fn);
      task.run_time_seconds = timer_.GetElapsedSeconds() + delay_seconds;
      return;
    }
  }

  delayed_tasks_.push_back({});
  DelayedTask& task = delayed_tasks_.back();
  task.fn = std::move(fn);
  task.run_time_seconds = timer_.GetElapsedSeconds() + delay_seconds;
}

}  // namespace aim
