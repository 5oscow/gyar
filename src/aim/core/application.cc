#include "application.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <filesystem>
#include <set>
#include <fstream>
#include <functional>
#include <future>
#include <list>
#include <typeinfo>
#include <memory>

#include "SDL3/SDL.h"  // IWYU pragma: keep
#include "SDL3/SDL_gpu.h"
#include "SDL3/SDL_video.h"
#include "SDL3_mixer/SDL_mixer.h"

#ifdef __APPLE__
#include <objc/NSObjCRuntime.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif

#include "absl/cleanup/cleanup.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "aim/common/boot_trace.h"
#include "aim/core/mac_input.h"
#include "aim/core/display_clock.h"
#include "aim/core/frame_trace.h"
#include "aim/core/sensitivity.h"
#include "aim/common/backup.h"
#include "aim/common/files.h"
#include "aim/common/http.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/log.h"
#include "aim/common/times.h"
#include "aim/common/ui_scale.h"
#include "aim/core/bundle_manager.h"
#include "aim/kovaaks/kovaaks_importer.h"
#include "aim/core/bundle_pack_update_manager.h"
#include "aim/core/displays.h"
#include "aim/core/guide_manager.h"
#include "aim/core/history_manager.h"
#include "aim/core/labels_manager.h"
#include "aim/core/local_store.h"
#include "aim/core/msaa.h"
#include "aim/core/play_time_manager.h"
#include "aim/core/playlist_manager.h"
#include "aim/core/replay_manager.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/settings_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/core/version.h"
#include "aim/database/aim_db.h"
#include "aim/graphics/image.h"
#include "aim/graphics/renderer.h"
#include "aim/proto/settings.pb.h"
#include "aim/scenario/scenario.h"
#include "aim/scenario/scenario_details.h"
#include "aim/ui/app_shell.h"
#include "aim/ui/crosshair_editor_screen.h"
#include "aim/ui/customize_page.h"
#include "aim/ui/editor/scenario_editor_screen.h"
#include "aim/ui/settings_screen.h"
#include "aim/ui/test_hooks.h"
#include "aim/ui/stats/benchmarks_screen.h"
#include "aim/ui/stats/insights_screen.h"
#include "aim/ui/stats/stats_screen.h"
#include "aim/ui/theme_editor_screen.h"
#include "aim/ui/ui_style.h"
#include "absl/flags/flag.h"
#include "absl/strings/str_split.h"
#include "glm/common.hpp"  // IWYU pragma: keep
#include "imgui.h"
#include "imgui/backends/imgui_impl_sdl3.h"
#include "imgui/backends/imgui_impl_sdlgpu3.h"
#include "implot.h"
#include "spdlog/sinks/rotating_file_sink.h"
#include "spdlog/spdlog.h"

ABSL_FLAG(std::string,
          gyar_capture_dir,
          "",
          "Headless screenshots: run with a hidden window, save a PNG of each capture step here "
          "and exit.");
ABSL_FLAG(std::string,
          gyar_capture_steps,
          "home,scenarios,playlists,guides,create,customize,bundles,benchmarks,insights,results,"
          "palette,settings,crosshair,theme,editor",
          "Comma separated pages to capture.");
ABSL_FLAG(int, gyar_capture_width, 1280, "Window width for captures.");
ABSL_FLAG(int, gyar_capture_height, 720, "Window height for captures.");
ABSL_FLAG(int, gyar_capture_frames, 100, "Frames to run each capture step before saving it.");
ABSL_FLAG(std::string,
          gyar_capture_script,
          "",
          "With --gyar_capture_dir: a file of UI actions to play (goto, click, rclick, dclick, move, "
          "drag, scroll, key, type, wait, shot, dump, log, scenario, sounds, sweep, autoplay), one "
          "per line, for headless end to end tests. Coordinates are in window points.");

namespace aim {
namespace {

#ifdef __APPLE__
// Returns the CAMetalLayer of the window's Metal view, or nil.
id GetMetalLayer(SDL_Window* window) {
  SDL_PropertiesID props = SDL_GetWindowProperties(window);
  id nswindow = static_cast<id>(
      SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr));
  NSInteger tag = static_cast<NSInteger>(
      SDL_GetNumberProperty(props, SDL_PROP_WINDOW_COCOA_METAL_VIEW_TAG_NUMBER, 0));
  if (nswindow == nullptr || tag == 0) {
    return nullptr;
  }

  auto content_view_msg = reinterpret_cast<id (*)(id, SEL)>(objc_msgSend);
  id content_view = content_view_msg(nswindow, sel_registerName("contentView"));
  if (content_view == nullptr) {
    return nullptr;
  }

  auto view_with_tag_msg = reinterpret_cast<id (*)(id, SEL, NSInteger)>(objc_msgSend);
  id view = view_with_tag_msg(content_view, sel_registerName("viewWithTag:"), tag);
  if (view == nullptr) {
    return nullptr;
  }
  return content_view_msg(view, sel_registerName("layer"));
}

// Sets an opaque flag through `setOpaque:` only if `isOpaque` differs. Writing a window or layer
// property, even to the value it already has, can make AppKit/Core Animation commit a
// transaction to WindowServer, which can cost a frame.
void SetOpaqueIfChanged(id object, bool opaque) {
  if (object == nullptr) {
    return;
  }
  auto is_opaque_msg = reinterpret_cast<BOOL (*)(id, SEL)>(objc_msgSend);
  if ((bool)is_opaque_msg(object, sel_registerName("isOpaque")) == opaque) {
    return;
  }
  auto set_opaque_msg = reinterpret_cast<void (*)(id, SEL, BOOL)>(objc_msgSend);
  set_opaque_msg(object, sel_registerName("setOpaque:"), opaque ? YES : NO);
}
#endif

void InitializeImGui(const std::string& imgui_ini_filename,
                     SDL_Window* sdl_window,
                     SDL_GPUDevice* gpu_device,
                     SDL_GPUSampleCount msaa_sample_count) {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImPlot::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  (void)io;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;  // Enable Keyboard Controls
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;   // Enable Gamepad Controls
  // Keys like Esc and Space drive the app, so don't let them pop up ImGui's focus frame.
  io.ConfigNavCursorVisibleAuto = false;

  io.IniFilename = imgui_ini_filename.c_str();
  // io.IniFilename = nullptr;

  ui::ApplyStyle();

  // Setup Platform/Renderer backends
  ImGui_ImplSDL3_InitForSDLGPU(sdl_window);
  ImGui_ImplSDLGPU3_InitInfo init_info = {};
  init_info.Device = gpu_device;
  init_info.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(gpu_device, sdl_window);
  init_info.MSAASamples = msaa_sample_count;
  init_info.SwapchainComposition = SDL_GPU_SWAPCHAINCOMPOSITION_SDR;
  init_info.PresentMode = SDL_GPU_PRESENTMODE_VSYNC;
  ImGui_ImplSDLGPU3_Init(&init_info);
}

class AimAbslLogSink : public absl::LogSink {
 public:
  AimAbslLogSink(std::shared_ptr<spdlog::logger> logger) : logger_(std::move(logger)) {}
  void Send(const absl::LogEntry& entry) override;

 private:
  std::shared_ptr<spdlog::logger> logger_;
};

constexpr const int kMaxEventsToProcessPerFrame = 500;

const char* kImguiIniFile = "imgui.ini";

void CopyBundleFileIfNotExists(const char* file_name, FileSystem* fs) {
  auto src = fs->GetBasePath("resources/bundles") / file_name;
  auto dest = fs->GetUserDataPath("bundles") / file_name;
  if (!std::filesystem::exists(dest) && std::filesystem::exists(src)) {
    std::filesystem::copy(src, dest);
  }
}

void CopyInitialDirIfNotExists(const std::string& dir_name,
                               const std::string& dest_dir,
                               FileSystem* fs) {
  auto user_path = fs->GetUserDataPath(dest_dir);
  if (std::filesystem::exists(user_path)) {
    return;
  }
  CreateDirectories(user_path);
  auto base_path = fs->GetBasePath("resources/" + dir_name);
  if (std::filesystem::exists(base_path)) {
    std::filesystem::copy(base_path, user_path, std::filesystem::copy_options::recursive);
  }
}

// Gives existing users presets added in later versions: copies each built-in file that hasn't
// been offered to this user before, then remembers it (in a hidden list in the folder) so a preset
// the user deleted doesn't come back. Files from before the list existed count as offered.
void InstallNewPresets(const std::string& dir_name,
                       const std::string& dest_dir,
                       const std::vector<std::string>& legacy_files,
                       bool fresh_install,
                       FileSystem* fs) {
  auto user_path = fs->GetUserDataPath(dest_dir);
  auto base_path = fs->GetBasePath("resources/" + dir_name);
  std::error_code ec;
  if (!std::filesystem::exists(user_path, ec) || !std::filesystem::exists(base_path, ec)) {
    return;
  }
  auto list_path = user_path / ".offered_presets";
  std::set<std::string> offered;
  bool had_list = std::filesystem::exists(list_path, ec);
  if (had_list) {
    std::ifstream in(list_path);
    std::string line;
    while (std::getline(in, line)) {
      if (!line.empty()) {
        offered.insert(line);
      }
    }
  } else if (!fresh_install) {
    offered.insert(legacy_files.begin(), legacy_files.end());
  }
  bool changed = !had_list;
  for (const auto& entry : std::filesystem::directory_iterator(base_path, ec)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    std::string name = entry.path().filename().string();
    if (name.empty() || name[0] == '.' || offered.contains(name)) {
      continue;
    }
    auto dest = user_path / name;
    if (!std::filesystem::exists(dest, ec)) {
      std::filesystem::copy_file(entry.path(), dest, ec);
    }
    offered.insert(name);
    changed = true;
  }
  if (changed) {
    std::ofstream out(list_path, std::ios::trunc);
    for (const std::string& name : offered) {
      out << name << "\n";
    }
  }
}

std::optional<std::string> InitializeUserFolder(FileSystem* fs) {
  auto resources_path = fs->GetUserDataPath("resources");
  if (!CreateDirectories(resources_path)) {
    return std::format("Unable to create folder \"{}\"", resources_path.string());
  }

  auto db_path = fs->GetUserDataPath("db");
  if (!CreateDirectories(db_path)) {
    return std::format("Unable to create folder \"{}\"", db_path.string());
  }

  auto db_backups_path = fs->GetUserDataPath("db/backups");
  if (!CreateDirectories(db_backups_path)) {
    return std::format("Unable to create folder \"{}\"", db_backups_path.string());
  }

  auto bundles_path = fs->GetUserDataPath("bundles");
  if (!CreateDirectories(bundles_path)) {
    return std::format("Unable to create folder \"{}\"", bundles_path.string());
  }

  // Copy Default.pack.bin to bundles folder if it does not exist.
  CopyBundleFileIfNotExists(kDefaultBundlePackFilename, fs);

  bool fresh_themes = !std::filesystem::exists(fs->GetUserDataPath("resources/themes"));
  bool fresh_crosshairs = !std::filesystem::exists(fs->GetUserDataPath("resources/crosshairs"));
  CopyInitialDirIfNotExists("themes", "resources/themes", fs);
  CopyInitialDirIfNotExists("textures", "resources/textures", fs);
  CopyInitialDirIfNotExists("sounds", "resources/sounds", fs);
  CopyInitialDirIfNotExists("crosshairs", "resources/crosshairs", fs);
  InstallNewPresets("themes", "resources/themes",
                    {"Brick.json", "Concrete Dark.json", "Concrete.json", "Dark Grid.json",
                     "Dust.json", "Marble Dark.json", "Marble.json", "Solarized Grid.json",
                     "Solarized.json", "Static.json", "Stone.json"},
                    fresh_themes, fs);
  InstallNewPresets("crosshairs", "resources/crosshairs",
                    {"AlphaDot.json", "Ascended.json", "AscendedColor.json", "Circle.json",
                     "Dot.json", "Plus.json", "SoftCross.json", "SolidDot.json", "ascended.png",
                     "ascended_inner.png", "ascended_outline.png", "ascended_solid.png",
                     "snowi_softcross.png"},
                    fresh_crosshairs, fs);

  return {};
}

class ApplicationImpl : public Application {
 public:
  ApplicationImpl() {
    BootTrace("ctor start");
    application_start_time_micros_ = GetNowEpochMicros();
    state_ = std::make_unique<ApplicationState>();
    file_system_ = std::make_unique<FileSystem>();

    CreateDirectories(file_system_->GetUserDataPath("db"));
    local_store_ = std::make_unique<LocalStore>(file_system_.get());

    scenario_manager_ = CreateScenarioManager();
    playlist_manager_ = CreatePlaylistManager();
    guide_manager_ = CreateGuideManager();
    BootTrace("ctor managers");
    settings_path_ = file_system_->GetUserDataPath("settings.json");

    {
      auto max_size = 1048576 * 2;
      auto max_files = 3;
      const std::string logger_name = "aim";
      logger_ = spdlog::get(logger_name);
      if (!logger_) {
        logger_ =
            spdlog::rotating_logger_mt(logger_name,
                                       file_system_->GetUserDataPath("logs/log_file.txt").string(),
                                       max_size,
                                       max_files);
        logger_->flush_on(spdlog::level::warn);
      }
      Logger::getInstance().SetLogger(logger_);

      absl_log_sink_ = std::make_unique<AimAbslLogSink>(logger_);
      absl::AddLogSink(absl_log_sink_.get());
      BootTrace("ctor logger");
    }
  }

  ~ApplicationImpl() override {
    BootTrace("dtor start");
    // Startup can fail before the audio device worker is joined. Wait for it so the mixer is not
    // shut down while it is still being opened.
    if (mixer_device_open_.valid()) {
      sdl_mixer_ = mixer_device_open_.get();
    }
    // Clear anything holding onto screens before shutting down SDL.
    screen_stack_.clear();
    if (scenario_manager_) {
      // Ensure that the currently running scenario is cleared so the shared_ptr can be released.
      scenario_manager_->ClearCurrentScenario();
      BootTrace("dtor screens+scenario");
    }
    if (logo_texture_) {
      logo_texture_ = {};
    }

    if (logger_) {
      logger_->flush();
    }
    if (absl_log_sink_) {
      absl::RemoveLogSink(absl_log_sink_.get());
    }
    if (gpu_device_ != nullptr) {
      SDL_WaitForGPUIdle(gpu_device_);
      BootTrace("dtor gpu idle");
    }

    auto implot_ctx = ImPlot::GetCurrentContext();
    if (implot_ctx != nullptr) {
      ImPlot::DestroyContext(implot_ctx);
    }
    if (imgui_initialized_) {
      ImGui_ImplSDLGPU3_Shutdown();
      ImGui_ImplSDL3_Shutdown();
      ImGui::DestroyContext();
      BootTrace("dtor imgui");
    }

    if (gpu_device_ != nullptr) {
      if (crosshair_renderer_) {
        crosshair_renderer_ = {};
      }
      if (renderer_) {
        renderer_->Cleanup();
      }
      if (sdl_window_ != nullptr) {
        SDL_ReleaseWindowFromGPUDevice(gpu_device_, sdl_window_);
      }
      SDL_DestroyGPUDevice(gpu_device_);
      BootTrace("dtor gpu device");
    }
    if (sdl_window_ != nullptr) {
      SDL_DestroyWindow(sdl_window_);
      BootTrace("dtor window");
    }
    if (icon_ != nullptr) {
      SDL_DestroySurface(icon_);
    }

    // Detaches the audio engine from the mixer, so it must go before the mixer does.
    sound_manager_ = {};
    BootTrace("dtor sound manager");
    MIX_Quit();
    BootTrace("dtor MIX_Quit");
    SDL_Quit();
    BootTrace("dtor SDL_Quit");

    if (http_initialized_) {
      GlobalCleanupHttp();
      BootTrace("dtor http");
    }

    Logger::getInstance().ResetToDefault();
    if (logger_) {
      logger_->flush();
    }
  }

  SDL_Window* sdl_window() override {
    return sdl_window_;
  }

  SDL_GPUDevice* gpu_device() override {
    return gpu_device_;
  }

  MsaaLevel GetCurrentMsaaLevel() override {
    return SampleCountToMsaaLevel(msaa_sample_count_);
  }

  bool HasInputFocus() override {
    if (IsCapturing()) {
      return true;
    }
    return SDL_GetWindowFlags(sdl_window()) & SDL_WINDOW_INPUT_FOCUS;
  }

  ScreenInfo screen_info() override {
    return ScreenInfo(window_width_, window_height_);
  }

  Random& rand() override {
    return rand_;
  }

  SoundManager& sound_manager() override {
    return *sound_manager_.get();
  }

  StatsManager& stats_manager() override {
    return *stats_manager_;
  }

  PlayTimeManager& play_time_manager() override {
    return *play_time_manager_;
  }

  Renderer& renderer() override {
    return *renderer_.get();
  }

  FileSystem& file_system() override {
    return *file_system_.get();
  }

  FontManager& font_manager() override {
    return *font_manager_;
  }

  SettingsManager& settings_manager() override {
    return *settings_manager_;
  }

  ScenarioManager& scenario_manager() override {
    return *scenario_manager_;
  }

  PlaylistManager& playlist_manager() override {
    return *playlist_manager_;
  }

  GuideManager& guide_manager() override {
    return *guide_manager_;
  }

  BundleManager& bundle_manager() override {
    return *bundle_manager_;
  }

  BundlePackUpdateManager& bundle_pack_update_manager() override {
    return *bundle_pack_update_manager_;
  }

  HistoryManager& history_manager() override {
    return *history_manager_;
  }

  LabelsManager& labels_manager() override {
    return *labels_manager_;
  }

  LocalStore& local_store() override {
    return *local_store_;
  }

  CrosshairRenderer& crosshair_renderer() override {
    return *crosshair_renderer_;
  }

  ReplayManager& replay_manager() override {
    return *replay_manager_;
  }

  AimDb& db() override {
    return *db_;
  }

  spdlog::logger* logger() override {
    return logger_.get();
  }

  ApplicationState& state() override {
    return *state_.get();
  }

  Texture& logo_texture() override {
    return *logo_texture_;
  }

  bool is_audio_available() override {
    return sdl_mixer_ != nullptr;
  }

  float GetAppRunTimeSeconds() const override {
    i64 duration_micros = GetNowEpochMicros() - application_start_time_micros_;
    if (duration_micros > 0) {
      float duration_seconds = static_cast<float>(duration_micros) / 1000000.0f;
      return duration_seconds;
    }
    return 0.0f;
  }

  void EnableVsync() override {
    ApplyPresentMode(SDL_GPU_PRESENTMODE_VSYNC, false);
    if (renderer_) {
      renderer_->SetPacedPresentation(false, /*synced=*/true, /*composited=*/false);
      renderer_->SetScanlineSync(false);
    }
  }

  void SetPresentMode(PresentMode present_mode) override {
    SDL_GPUPresentMode gpu_present_mode = SDL_GPU_PRESENTMODE_IMMEDIATE;
    bool force_composited = false;
    switch (present_mode) {
      case PRESENT_MODE_IMMEDIATE:
      case PRESENT_MODE_SCANLINE_SYNC:
        // Scanline sync flips frames straight to the display too, only timed (see the renderer).
        gpu_present_mode = SDL_GPU_PRESENTMODE_IMMEDIATE;
        break;
      case PRESENT_MODE_MAILBOX:
#ifdef __APPLE__
        if (is_metal_) {
          gpu_present_mode = SDL_GPU_PRESENTMODE_IMMEDIATE;
          force_composited = true;
        } else {
          gpu_present_mode = SDL_GPU_PRESENTMODE_MAILBOX;
        }
#else
        gpu_present_mode = SDL_GPU_PRESENTMODE_MAILBOX;
#endif
        break;
      case PRESENT_MODE_VSYNC:
      case PRESENT_MODE_PACED_VSYNC:
        // Paced vsync is plain vsync (the display swaps whole frames between refreshes, whether
        // it scans the window out directly or composites it) with the renderer deciding when
        // frames are made.
        gpu_present_mode = SDL_GPU_PRESENTMODE_VSYNC;
        break;
      default:
        break;
    }
    ApplyPresentMode(gpu_present_mode, force_composited);
    if (renderer_) {
      renderer_->SetPacedPresentation(present_mode == PRESENT_MODE_PACED_VSYNC,
                                      gpu_present_mode == SDL_GPU_PRESENTMODE_VSYNC,
                                      present_mode == PRESENT_MODE_MAILBOX);
      renderer_->SetScanlineSync(present_mode == PRESENT_MODE_SCANLINE_SYNC);
    }
  }

  void RequestExit() override {
    should_exit_ = true;
  }

  void RequestRestart() override {
    should_restart_ = true;
  }

  void SaveForExit() override {
    BootTrace("save for exit");
    // Destroying the screens and the running scenario saves its play time.
    screen_stack_.clear();
    if (scenario_manager_) {
      scenario_manager_->ClearCurrentScenario();
    }
    // Writes any settings change that is still pending. Uses the database, so it goes first.
    settings_manager_ = {};
    local_store_ = {};
    db_ = {};
    if (logger_) {
      logger_->flush();
    }
    trace::Dump();
    if (renderer_) {
      renderer_->DumpTraces();
    }
    BootTrace("saved");
  }

  // Returns whether the program should exit.
  bool RunMainLoop() override {
    std::vector<SDL_Event> events;
    events.resize(kMaxEventsToProcessPerFrame);

    BootTrace("main loop start");
    while (true) {
      if (should_exit_) {
        BootTrace("exit requested, leaving main loop");
        return true;
      }
      if (should_restart_) {
        return false;
      }
      if (screen_stack_.size() == 0) {
        return true;
      }
      std::shared_ptr<Screen> current_screen = screen_stack_.back();
      for (size_t i = 0; i < screen_stack_.size() - 1; ++i) {
        screen_stack_[i]->EnsureDetached();
      }
      current_screen->EnsureAttached();
      trace::BeginLoop();
      current_screen->OnTickStart();
      trace::Mark(trace::kTickStart);

      if (!IsCapturing()) {
        // While the mouse is locked (a scenario is running): read raw mouse counts, and keep the
        // menu bar and Dock from sliding out over a fullscreen window.
        bool mouse_locked = SDL_GetWindowRelativeMouseMode(sdl_window_) && HasInputFocus();
        SetRawMouseCapture(mouse_locked);
        SetFullscreenChromeHidden(sdl_window_, mouse_locked);
      }
      trace::Mark(trace::kRawMouse);

      if (current_screen->ShouldContinue()) {
        SDL_PumpEvents();
        // First see how many events are currently pending
        int current_event_count =
            SDL_PeepEvents(nullptr, 0, SDL_PEEKEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST);
        int num_events = 0;
        if (current_event_count > 0) {
          int max_to_read = std::min<int>(events.size(), current_event_count);
          num_events = SDL_PeepEvents(
              events.data(), max_to_read, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST);
#ifdef __APPLE__
          for (int i = 0; i < num_events; ++i) {
            if (IsScanoutAffectingEvent(events[i])) {
              ApplyCompositingMode();
              break;
            }
          }
#endif
        }
        trace::Mark(trace::kPump);
        // Called even with no events: raw mouse movement arrives outside SDL's event queue.
        current_screen->OnEvents(std::span(events).subspan(0, std::max(num_events, 0)));
        trace::Mark(trace::kEvents);
      }

      UpdateWindowSize();
      trace::Mark(trace::kWindowSize);
      if (settings_manager_) {
        ui::ApplyInterfaceSettings(settings_manager_->GetCurrentSettingsRef().appearance());
      }
      trace::Mark(trace::kInterface);

#ifdef __APPLE__
      // WindowServer can re-evaluate scanout eligibility asynchronously, so
      // periodically re-assert the compositing related window state.
      if (force_composited_ && is_metal_) {
        i64 now_micros = GetNowEpochMicros();
        if (now_micros - last_compositing_reapply_micros_ > 500000) {
          last_compositing_reapply_micros_ = now_micros;
          ApplyCompositingMode();
        }
      }
#endif
      trace::Mark(trace::kCompositing);

      if (should_exit_) {
        BootTrace("exit requested, leaving main loop");
        return true;
      }

      if (current_screen->ShouldContinue()) {
        current_screen->OnTick();
      }
      trace::Mark(trace::kTickRest);

      current_screen->UpdateScreenStack();
      trace::Mark(trace::kScreenStack);
      TickCapture();
      trace::Mark(trace::kCapture);
      trace::EndLoop();
      if (BootTraceEnabled() && boot_trace_frames_ < 3) {
        ++boot_trace_frames_;
        BootTrace(std::format("frame {} done", boot_trace_frames_).c_str());
      }
      if (!gamepads_initialized_) {
        // Deferred from startup so finding gamepads never holds up the first frame.
        gamepads_initialized_ = true;
        SDL_InitSubSystem(SDL_INIT_GAMEPAD);
        BootTrace("gamepads ready");
      }
    }

    return true;
  }

  static bool IsCapturing() {
    // Asked several times a frame. Reading a string flag locks and copies it, and flags are
    // parsed before the application starts.
    static const bool capturing = !absl::GetFlag(FLAGS_gyar_capture_dir).empty();
    return capturing;
  }

  // GYAR_CAPTURE_VISIBLE=1: a capture script runs in a real fullscreen window that presents to
  // the display (for frame pacing tests), instead of a hidden one.
  static bool IsVisibleCapture() {
    static const bool visible = IsCapturing() && std::getenv("GYAR_CAPTURE_VISIBLE") != nullptr;
    return visible;
  }

  void TickCapture() {
    if (!IsCapturing()) {
      return;
    }
    if (!absl::GetFlag(FLAGS_gyar_capture_script).empty()) {
      TickScript();
      return;
    }
    if (capture_steps_.empty() && capture_step_ == 0) {
      for (std::string_view step :
           absl::StrSplit(absl::GetFlag(FLAGS_gyar_capture_steps), ',', absl::SkipEmpty())) {
        capture_steps_.emplace_back(step);
      }
    }
    if (capture_step_ >= (int)capture_steps_.size()) {
      should_exit_ = true;
      return;
    }
    std::string step = capture_steps_[capture_step_];
    ++capture_frame_;
    int frames = std::max(10, absl::GetFlag(FLAGS_gyar_capture_frames));
    // "step#N" captures after N frames instead.
    if (size_t hash = step.find('#'); hash != std::string::npos) {
      frames = std::max(10, std::atoi(step.c_str() + hash + 1));
      step = step.substr(0, hash);
    }
    if (step == "run" && (capture_frame_ == 40 || capture_frame_ == 41)) {
      // Click to start the run.
      SDL_Event event{};
      event.type = capture_frame_ == 40 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
      event.button.button = SDL_BUTTON_LEFT;
      event.button.down = capture_frame_ == 40;
      event.button.timestamp = SDL_GetTicksNS();
      SDL_PushEvent(&event);
    }
    if (capture_frame_ == 1) {
      ReturnToHomeScreen();
    }
    if (capture_frame_ == 3) {
      ApplyCaptureStep(step);
    }
    if (capture_frame_ == frames) {
      std::filesystem::path path =
          std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) / (step + ".png");
      renderer_->RequestUiCapture(path.string());
    }
    if (capture_frame_ > frames && !renderer_->HasPendingUiCapture()) {
      Logger::get()->info("Captured {}", step);
      ++capture_step_;
      capture_frame_ = 0;
    }
  }

  // --- Scripted UI tests ------------------------------------------------------------------------

  void PushScriptMouse(SDL_EventType type, float x, float y, int button = 0, float wheel = 0) {
    SDL_Event event{};
    event.type = type;
    Uint32 window_id = SDL_GetWindowID(sdl_window_);
    Uint64 now = SDL_GetTicksNS();
    if (type == SDL_EVENT_MOUSE_MOTION) {
      event.motion.windowID = window_id;
      event.motion.timestamp = now;
      event.motion.xrel = x - script_mouse_.x;
      event.motion.yrel = y - script_mouse_.y;
      event.motion.x = x;
      event.motion.y = y;
      event.motion.state = script_buttons_;
      script_mouse_ = ImVec2(x, y);
    } else if (type == SDL_EVENT_MOUSE_WHEEL) {
      event.wheel.windowID = window_id;
      event.wheel.timestamp = now;
      event.wheel.y = wheel;
      event.wheel.mouse_x = x;
      event.wheel.mouse_y = y;
    } else {
      bool down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
      event.button.windowID = window_id;
      event.button.timestamp = now;
      event.button.button = (Uint8)button;
      event.button.down = down;
      event.button.clicks = 1;
      event.button.x = x;
      event.button.y = y;
      Uint32 mask = SDL_BUTTON_MASK(button);
      script_buttons_ = down ? (script_buttons_ | mask) : (script_buttons_ & ~mask);
    }
    SDL_PushEvent(&event);
  }

  void PushScriptKey(const std::string& spec, bool down) {
    SDL_Keymod mod = SDL_KMOD_NONE;
    std::string name = spec;
    while (true) {
      size_t plus = name.find('+');
      if (plus == std::string::npos || plus + 1 >= name.size()) {
        break;
      }
      std::string m = name.substr(0, plus);
      name = name.substr(plus + 1);
      if (m == "cmd" || m == "gui") {
        mod |= SDL_KMOD_LGUI;
      } else if (m == "ctrl") {
        mod |= SDL_KMOD_LCTRL;
      } else if (m == "shift") {
        mod |= SDL_KMOD_LSHIFT;
      } else if (m == "alt") {
        mod |= SDL_KMOD_LALT;
      }
    }
    SDL_Keycode key = SDL_GetKeyFromName(name.c_str());
    if (key == SDLK_UNKNOWN) {
      Logger::get()->warn("Script: unknown key \"{}\"", name);
      return;
    }
    SDL_Event event{};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.windowID = SDL_GetWindowID(sdl_window_);
    event.key.timestamp = SDL_GetTicksNS();
    event.key.key = key;
    event.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
    // Modifiers are let go with the key, so they never stay held.
    event.key.mod = down ? mod : SDL_KMOD_NONE;
    event.key.down = down;
    SDL_PushEvent(&event);
  }

  void PushScriptText(const std::string& text) {
    script_text_storage_.push_back(text);
    SDL_Event event{};
    event.type = SDL_EVENT_TEXT_INPUT;
    event.text.windowID = SDL_GetWindowID(sdl_window_);
    event.text.timestamp = SDL_GetTicksNS();
    event.text.text = script_text_storage_.back().c_str();
    SDL_PushEvent(&event);
  }

  void WriteScriptDump(const std::string& name) {
    std::filesystem::path dir(absl::GetFlag(FLAGS_gyar_capture_dir));
    WriteJsonMessageToFile(dir / (name + ".settings.json"), settings_manager_->GetCurrentSettings());
    std::ofstream out(dir / (name + ".state.txt"));
    auto current = scenario_manager_->GetCurrentScenario();
    out << "current_scenario: " << (current ? current->name : "") << "\n";
    out << "running_scenario: " << (scenario_manager_->has_running_scenario() ? "yes" : "no")
        << "\n";
    out << "screen_stack: " << screen_stack_.size() << "\n";
    for (auto& screen : screen_stack_) {
      Screen* raw = screen.get();
      out << "  screen: " << typeid(*raw).name() << "\n";
    }
    out << "crosshair: " << settings_manager_->GetCurrentSettings().current_crosshair_name()
        << " size " << settings_manager_->GetCurrentSettings().crosshair_size() << "\n";
    out << "theme: " << settings_manager_->GetCurrentSettings().theme_name() << "\n";
    out << "user_scenarios:";
    for (const std::string& bundle : bundle_manager_->GetWritableBundleNames()) {
      for (const std::string& rel : scenario_manager_->GetAllRelativeNamesInBundle(bundle)) {
        out << " [" << bundle << " " << rel << "]";
      }
    }
    out << "\n";
    out << "crosshairs:";
    for (const std::string& c : settings_manager_->ListCrosshairs()) {
      out << " [" << c << "]";
    }
    out << "\n";
    out << "themes:";
    for (const std::string& t : settings_manager_->ListThemes()) {
      out << " [" << t << "]";
    }
    out << "\n";
    out << "clipboard: " << (SDL_HasClipboardText() ? "set" : "empty") << "\n";
    out << "imgui_want_text_input: " << ImGui::GetIO().WantTextInput << "\n";
  }

  // UI layout coordinates (the UI may be laid out scaled) to window points.
  float ScriptUiToWindow() {
    int w = 0, h = 0;
    SDL_GetWindowSize(sdl_window_, &w, &h);
    float ui_w = ImGui::GetIO().DisplaySize.x;
    return ui_w > 0 && w > 0 ? w / ui_w : 1.0f;
  }

  // The centre of the visible widget whose label matches text (see TickScript).
  std::optional<ImVec2> FindScriptItem(std::string text) {
    int wanted = 1;
    if (size_t at = text.rfind(" @"); at != std::string::npos) {
      wanted = std::max(1, std::atoi(text.c_str() + at + 2));
      text = text.substr(0, at);
    }
    auto lower = [](std::string v) {
      std::transform(v.begin(), v.end(), v.begin(), ::tolower);
      return v;
    };
    std::string needle = lower(text);
    for (int pass = 0; pass < 2; ++pass) {
      int seen = 0;
      for (const auto& item : testing::LastFrameItems()) {
        if (!item.visible || item.max.x - item.min.x < 1 || item.max.y - item.min.y < 1) {
          continue;
        }
        std::string label = lower(item.label);
        std::string shown = label.substr(0, label.find("##"));
        // Drop leading icon glyphs and spaces.
        size_t start = 0;
        while (start < shown.size() && ((unsigned char)shown[start] >= 0x80 || shown[start] == ' ')) {
          ++start;
        }
        shown = shown.substr(start);
        bool match = pass == 0 ? (shown == needle || label == needle)
                               : label.find(needle) != std::string::npos;
        if (match && ++seen == wanted) {
          float k = ScriptUiToWindow();
          return ImVec2(std::round((item.min.x + item.max.x) * 0.5f * k),
                        std::round((item.min.y + item.max.y) * 0.5f * k));
        }
      }
    }
    return std::nullopt;
  }

  // Plays one script action over as many frames as it needs.
  void TickScript() {
    if (script_.empty() && script_index_ == 0) {
      std::ifstream in(absl::GetFlag(FLAGS_gyar_capture_script));
      std::string line;
      while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
          line.pop_back();
        }
        size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') {
          continue;
        }
        script_.push_back(line.substr(first));
      }
      int w = 0, h = 0, pw = 0, ph = 0;
      SDL_GetWindowSize(sdl_window_, &w, &h);
      SDL_GetWindowSizeInPixels(sdl_window_, &pw, &ph);
      Logger::get()->info("Script: {} actions, window {}x{} points, {}x{} pixels", script_.size(),
                          w, h, pw, ph);
      script_frame_ = 0;
      testing::EnableItemRecording();
    }
    if (script_index_ >= (int)script_.size()) {
      should_exit_ = true;
      return;
    }
    const std::string& line = script_[script_index_];
    std::vector<std::string> args = absl::StrSplit(line, ' ', absl::SkipEmpty());
    const std::string& op = args[0];
    auto num = [&](int i) { return i < (int)args.size() ? (float)std::atof(args[i].c_str()) : 0.0f; };
    int f = script_frame_++;
    bool done = false;
    // "clickon TEXT", "rclickon", "dclickon", "hoveron", "dragon TEXT dx dy": act on the widget
    // whose label matches TEXT (exactly, else containing it, ignoring case; "TEXT @2" for the
    // second match) instead of a position.
    if (op == "clickon" || op == "rclickon" || op == "dclickon" || op == "hoveron" ||
        op == "dragon") {
      if (f == 0) {
        std::string text = line.size() > op.size() + 1 ? line.substr(op.size() + 1) : "";
        float dx = 0, dy = 0;
        if (op == "dragon") {
          std::vector<std::string> parts = absl::StrSplit(text, ' ');
          if (parts.size() >= 3) {
            dx = std::atof(parts[parts.size() - 2].c_str());
            dy = std::atof(parts[parts.size() - 1].c_str());
            text = text.substr(0, text.rfind(' '));
            text = text.substr(0, text.rfind(' '));
          }
        }
        std::optional<ImVec2> center = FindScriptItem(text);
        if (!center) {
          Logger::get()->warn("Script: no widget matches \"{}\"", text);
          std::ofstream fail(std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) /
                                 "failures.txt",
                             std::ios::app);
          fail << "line " << script_index_ + 1 << ": no widget matches \"" << text << "\"\n";
          ++script_index_;
          script_frame_ = 0;
          return;
        }
        std::string verb = op == "clickon"    ? "click"
                           : op == "rclickon" ? "rclick"
                           : op == "dclickon" ? "dclick"
                           : op == "hoveron"  ? "move"
                                              : "drag";
        std::string resolved = std::format("{} {} {}", verb, center->x, center->y);
        if (op == "dragon") {
          resolved += std::format(" {} {}", center->x + dx, center->y + dy);
        }
        script_[script_index_] = resolved;
        script_frame_ = 0;
      }
      return;
    }
    if (op == "items") {
      std::ofstream out(std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) /
                        ((args.size() > 1 ? args[1] : std::string("items")) + ".items.txt"));
      float k = ScriptUiToWindow();
      for (const auto& item : testing::LastFrameItems()) {
        if (!item.visible) {
          continue;
        }
        out << std::format("{:6.0f} {:6.0f} {:6.0f} {:6.0f}  {}\n", item.min.x * k, item.min.y * k,
                           item.max.x * k, item.max.y * k, item.label);
      }
      ++script_index_;
      script_frame_ = 0;
      return;
    }
    if (op == "goto") {
      if (f == 0) {
        ReturnToHomeScreen();
      } else if (f == 2) {
        ApplyCaptureStep(args.size() > 1 ? args[1] : "home");
      }
      done = f >= 30;
    } else if (op == "wait") {
      done = f >= (int)num(1);
    } else if (op == "waitsec") {
      if (f == 0) {
        script_wait_start_ns_ = SDL_GetTicksNS();
      }
      done = (SDL_GetTicksNS() - script_wait_start_ns_) / 1e9 >= num(1);
    } else if (op == "waitfor") {
      // "waitfor TEXT": until a widget matching TEXT shows (gives up after 120 seconds).
      if (f == 0) {
        script_wait_start_ns_ = SDL_GetTicksNS();
      }
      std::string text = line.size() > 8 ? line.substr(8) : "";
      bool found = f > 2 && FindScriptItem(text).has_value();
      bool timed_out = (SDL_GetTicksNS() - script_wait_start_ns_) / 1e9 >= 120;
      if (timed_out && !found) {
        std::ofstream fail(std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) /
                               "failures.txt",
                           std::ios::app);
        fail << "line " << script_index_ + 1 << ": timed out waiting for \"" << text << "\"\n";
      }
      done = found || timed_out;
    } else if (op == "move") {
      if (f == 0) {
        PushScriptMouse(SDL_EVENT_MOUSE_MOTION, num(1), num(2));
      }
      done = f >= 4;
    } else if (op == "click" || op == "rclick" || op == "dclick") {
      int button = op == "rclick" ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
      if (f == 0) {
        PushScriptMouse(SDL_EVENT_MOUSE_MOTION, num(1), num(2));
      } else if (f == 3 || (op == "dclick" && f == 7)) {
        PushScriptMouse(SDL_EVENT_MOUSE_BUTTON_DOWN, num(1), num(2), button);
      } else if (f == 5 || (op == "dclick" && f == 9)) {
        PushScriptMouse(SDL_EVENT_MOUSE_BUTTON_UP, num(1), num(2), button);
      }
      done = f >= (op == "dclick" ? 20 : 16);
    } else if (op == "drag") {
      // drag x1 y1 x2 y2
      float x1 = num(1), y1 = num(2), x2 = num(3), y2 = num(4);
      constexpr int kSteps = 12;
      if (f == 0) {
        PushScriptMouse(SDL_EVENT_MOUSE_MOTION, x1, y1);
      } else if (f == 3) {
        PushScriptMouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x1, y1, SDL_BUTTON_LEFT);
      } else if (f > 4 && f <= 4 + kSteps) {
        float t = (f - 4) / (float)kSteps;
        PushScriptMouse(SDL_EVENT_MOUSE_MOTION, x1 + (x2 - x1) * t, y1 + (y2 - y1) * t);
      } else if (f == 6 + kSteps) {
        PushScriptMouse(SDL_EVENT_MOUSE_BUTTON_UP, x2, y2, SDL_BUTTON_LEFT);
      }
      done = f >= 20 + kSteps;
    } else if (op == "scroll") {
      // scroll x y ticks (negative scrolls down)
      if (f == 0) {
        PushScriptMouse(SDL_EVENT_MOUSE_MOTION, num(1), num(2));
      } else if (f >= 2 && f < 2 + std::abs((int)num(3))) {
        PushScriptMouse(SDL_EVENT_MOUSE_WHEEL, num(1), num(2), 0, num(3) > 0 ? 1.0f : -1.0f);
      }
      done = f >= 10 + std::abs((int)num(3));
    } else if (op == "key") {
      if (f == 0) {
        PushScriptKey(args.size() > 1 ? args[1] : "", true);
      } else if (f == 2) {
        PushScriptKey(args.size() > 1 ? args[1] : "", false);
      }
      done = f >= 12;
    } else if (op == "keydown" || op == "keyup") {
      if (f == 0) {
        PushScriptKey(args.size() > 1 ? args[1] : "", op == "keydown");
      }
      done = f >= 4;
    } else if (op == "type") {
      if (f == 0) {
        PushScriptText(line.size() > 5 ? line.substr(5) : "");
      }
      done = f >= 6;
    } else if (op == "shot") {
      if (f == 0) {
        std::filesystem::path path =
            std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) / (args[1] + ".png");
        renderer_->RequestUiCapture(path.string());
      }
      done = f >= 2 && !renderer_->HasPendingUiCapture();
    } else if (op == "scenario") {
      // "scenario NAME": selects the scenario.
      std::string name = line.size() > 9 ? line.substr(9) : "";
      if (!scenario_manager_->SetCurrentScenario(name)) {
        std::ofstream fail(std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) /
                               "failures.txt",
                           std::ios::app);
        fail << "line " << script_index_ + 1 << ": no scenario \"" << name << "\"\n";
      }
      done = true;
    } else if (op == "sounds") {
      // "sounds reset", or "sounds NAME": writes what the sound system did since the last reset
      // to NAME.sounds.txt.
      if (args.size() > 1 && args[1] == "reset") {
        sound_manager_->ResetStats();
        sweep_engine_base_ = SweepEngineStats();
      } else {
        std::ofstream out(std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) /
                          ((args.size() > 1 ? args[1] : "sounds") + ".sounds.txt"));
        out << SweepHeader() << "\n" << SweepLine("DUMP", scenario_manager_->GetCurrentScenarioName(), 0)
            << "\n";
      }
      done = true;
    } else if (op == "sweep") {
      // "sweep SECONDS [SHARD SHARDS [FILTER]]": the bot plays every scenario (or every
      // SHARDS-th one starting at SHARD, whose name contains FILTER, or is one of FILTER's
      // "=NAME|NAME|...") for SECONDS, and what the sound system did in each is written to
      // sweep.tsv.
      std::string filter;
      for (size_t i = 4; i < args.size(); ++i) {
        filter += (i > 4 ? " " : "") + args[i];
      }
      done = TickSoundSweep(num(1), (int)num(2), std::max(1, (int)num(3)), filter);
    } else if (op == "sweeplevel") {
      // "sweeplevel N": later sweeps play every scenario at level N ("NAME LN"); 0 for as is.
      int level = (int)num(1);
      sweep_suffix_ = level > 0 ? std::format(" L{}", level) : "";
      done = true;
    } else if (op == "autoplay") {
      // "autoplay on|off": a bot aims and shoots in runs.
      testing::SetAutoplay(args.size() < 2 || args[1] != "off");
      done = true;
    } else if (op == "aim") {
      // "aim DX DY [N]": mouse movement of DX, DY counts in N reports (default 1), as a mouse
      // sends it while the cursor is locked.
      if (f == 0) {
        int n = std::max(1, args.size() > 3 ? (int)num(3) : 1);
        // Parsed in double: counts for a full turn need more digits than a float keeps.
        auto dnum = [&](int i) { return i < (int)args.size() ? std::strtod(args[i].c_str(), nullptr) : 0.0; };
        Uint32 window_id = SDL_GetWindowID(sdl_window_);
        for (int i = 0; i < n; ++i) {
          SDL_Event event{};
          event.type = SDL_EVENT_MOUSE_MOTION;
          event.motion.windowID = window_id;
          event.motion.timestamp = SDL_GetTicksNS();
          event.motion.xrel = (float)(dnum(1) / n);
          event.motion.yrel = (float)(dnum(2) / n);
          event.motion.x = script_mouse_.x;
          event.motion.y = script_mouse_.y;
          SDL_PushEvent(&event);
        }
      }
      done = f >= 2;
    } else if (op == "aimdump") {
      // "aimdump NAME": the running scenario's aim (testing::AimProbe) to NAME.aim.txt.
      const testing::AimProbe& p = testing::GetAimProbe();
      std::ofstream out(std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) /
                        ((args.size() > 1 ? args[1] : std::string("aim")) + ".aim.txt"));
      out << std::format(
          "valid {}\nscenario {}\nyaw_degrees {:.12f}\npitch_degrees {:.12f}\n"
          "x_degrees_per_count {:.15g}\ny_degrees_per_count {:.15g}\ncm_per_360 {:.9g}\n"
          "dpi {:.9g}\nview_horizontal {:.9f}\nview_vertical {:.9f}\nmotion_reports {}\n"
          "total_x_counts {:.9f}\ntotal_y_counts {:.9f}\nscreen {}x{}\n",
          p.valid ? 1 : 0, p.scenario, p.yaw_degrees, p.pitch_degrees, p.x_degrees_per_count,
          p.y_degrees_per_count, p.cm_per_360, p.dpi, p.view_horizontal, p.view_vertical,
          p.motion_reports, p.total_x_counts, p.total_y_counts, screen_info().width,
          screen_info().height);
      done = true;
    } else if (op == "dump") {
      WriteScriptDump(args.size() > 1 ? args[1] : "dump");
      done = true;
    } else if (op == "defdump") {
      // "defdump NAME": the scenario's evaluated definition to NAME.def.json.
      std::string name = line.size() > 8 ? line.substr(8) : "";
      std::optional<ScenarioDef> def = scenario_manager_->GetEvaluatedScenarioDef(name);
      std::ofstream out(std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) /
                        (name + ".def.json"));
      out << (def ? MessageToJson(*def) : std::string("{}")) << "\n";
      done = true;
    } else if (op == "defdumpall") {
      // "defdumpall": every scenario's evaluated definition, one JSON object per line, to
      // all.defs.jsonl as {"name": ..., "def": ...}.
      std::vector<std::string> names = *scenario_manager_->scenario_names();
      std::sort(names.begin(), names.end());
      std::ofstream out(std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) /
                        "all.defs.jsonl");
      for (const std::string& name : names) {
        std::optional<ScenarioDef> def = scenario_manager_->GetEvaluatedScenarioDef(name);
        std::string json = def ? MessageToJson(*def) : std::string("{}");
        json.erase(std::remove(json.begin(), json.end(), '\n'), json.end());
        std::string quoted;
        for (char c : name) {
          if (c == '"' || c == '\\') {
            quoted += '\\';
          }
          quoted += c;
        }
        out << "{\"name\": \"" << quoted << "\", \"def\": " << json << "}\n";
      }
      done = true;
    } else if (op == "log") {
      Logger::get()->info("Script: {}", line);
      done = true;
    } else {
      Logger::get()->warn("Script: unknown action \"{}\"", line);
      done = true;
    }
    if (done) {
      ++script_index_;
      script_frame_ = 0;
    }
  }

  AudioEngineStats SweepEngineStats() {
    AudioEngine* engine = sound_manager_->engine();
    return engine != nullptr ? engine->GetStats() : AudioEngineStats();
  }

  std::string SweepHeader() {
    std::string header =
        "status\tname\ttype\tshot_type\tkovaaks\tfull_auto\tprojectile\tscore\tkills";
    for (int i = 1; i < kNumSoundTypes; ++i) {
      header += std::format("\t{}", SoundTypeName((SoundType)i));
    }
    header += "\tvoices\taudible_frames\tpeak\tdropped\tlate\tvoices_after_exit";
    header +=
        "\taudit_checks\ton_live\ton_ghost\ton_nothing\tedge\tunmodeled\tthrough_ghost\toverlap"
        "\twrong_target\tmissed_drawn\tphantom_hit\tfirst_problem";
    return header;
  }

  // One row of sound results. Each sound type is requested/played/missing/muted/cadence ticks.
  std::string SweepLine(const std::string& status, const std::string& name, u64 voices_after_exit) {
    std::optional<ScenarioDef> def = scenario_manager_->GetEvaluatedScenarioDef(name);
    int type = 0, shot_type = 0, kovaaks = 0, full_auto = 0, projectile = 0;
    if (def) {
      type = (int)def->type_case();
      shot_type = (int)GetEffectiveShotType(*def);
      kovaaks = def->has_kovaaks_def();
      full_auto = def->kovaaks_def().weapon().full_auto();
      projectile = def->kovaaks_def().weapon().has_projectile();
    }
    std::string line = std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", status, name, type,
                                   shot_type, kovaaks, full_auto, projectile,
                                   sweep_score_ ? std::format("{:.2f}", *sweep_score_) : "-",
                                   sweep_kills_);
    const auto& stats = sound_manager_->stats();
    for (int i = 1; i < kNumSoundTypes; ++i) {
      const SoundTypeStats& t = stats[i];
      line += std::format("\t{}/{}/{}/{}/{}", t.requested, t.played, t.missing, t.muted,
                          t.cadence_ticks);
    }
    AudioEngineStats now = SweepEngineStats();
    line += std::format("\t{}\t{}\t{:.3f}\t{}\t{}\t{}",
                        now.voices_started - sweep_engine_base_.voices_started,
                        now.audible_frames - sweep_engine_base_.audible_frames, now.peak,
                        now.dropped - sweep_engine_base_.dropped,
                        now.late_starts - sweep_engine_base_.late_starts, voices_after_exit);
    const testing::ShotAudit& audit = testing::GetShotAudit();
    line += std::format("\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", audit.checks,
                        audit.on_live, audit.on_ghost, audit.on_nothing, audit.edge,
                        audit.unmodeled, audit.through_ghost, audit.overlap, audit.wrong_target,
                        audit.missed_drawn, audit.phantom_hit,
                        audit.first_problem.empty() ? "-" : audit.first_problem);
    return line;
  }

  SoundTypeStats SweepSoundTotals() {
    SoundTypeStats total;
    for (const SoundTypeStats& t : sound_manager_->stats()) {
      total.requested += t.requested;
      total.played += t.played;
      total.missing += t.missing;
      total.muted += t.muted;
      total.cadence_ticks += t.cadence_ticks;
    }
    return total;
  }

  // Appends what the sound system did since the last row to sweep_timeline.tsv: a run whose sound
  // stops part way shows rows where sounds are asked for (or the cadence should tick) but no
  // voice starts or nothing is heard.
  void WriteSweepTimeline(const std::string& name, double elapsed, bool start) {
    SoundTypeStats sounds = SweepSoundTotals();
    AudioEngineStats engine = SweepEngineStats();
    if (!start) {
      std::filesystem::path path =
          std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) / "sweep_timeline.tsv";
      bool header = !std::filesystem::exists(path);
      std::ofstream out(path, std::ios::app);
      if (header) {
        out << "name\tt\trequested\tplayed\tmissing\tmuted\tcadence_ticks\tcallbacks\tvoices"
               "\taudible_frames\tdropped\tlate\toutput\thit_ticks\tmiss_ticks\theld\n";
      }
      AudioOutputStats format;
      if (sound_manager_->output() != nullptr) {
        format = sound_manager_->output()->GetStats();
      }
      const auto& types = sound_manager_->stats();
      u64 hit_ticks = types[(int)SoundType::TRACKING_HIT].cadence_ticks;
      u64 miss_ticks = types[(int)SoundType::TRACKING_MISS].cadence_ticks;
      const testing::AutoplayCounters& bot = testing::GetAutoplayCounters();
      double held = bot.updates > sweep_timeline_updates_
                        ? (double)(bot.held - sweep_timeline_held_) /
                              (bot.updates - sweep_timeline_updates_)
                        : 0.0;
      const SoundTypeStats& a = sweep_timeline_sounds_;
      const AudioEngineStats& b = sweep_timeline_engine_;
      out << std::format("{}\t{:.2f}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}ch@{}\t{}\t{}\t{:.2f}\n", name, elapsed,
                         sounds.requested - a.requested, sounds.played - a.played,
                         sounds.missing - a.missing, sounds.muted - a.muted,
                         sounds.cadence_ticks - a.cadence_ticks, engine.callbacks - b.callbacks,
                         engine.voices_started - b.voices_started,
                         engine.audible_frames - b.audible_frames, engine.dropped - b.dropped,
                         engine.late_starts - b.late_starts, format.channels,
                         format.sample_rate, hit_ticks - sweep_timeline_hit_ticks_,
                         miss_ticks - sweep_timeline_miss_ticks_, held);
    }
    {
      const auto& types = sound_manager_->stats();
      sweep_timeline_hit_ticks_ = types[(int)SoundType::TRACKING_HIT].cadence_ticks;
      sweep_timeline_miss_ticks_ = types[(int)SoundType::TRACKING_MISS].cadence_ticks;
      sweep_timeline_updates_ = testing::GetAutoplayCounters().updates;
      sweep_timeline_held_ = testing::GetAutoplayCounters().held;
    }
    sweep_timeline_sounds_ = sounds;
    sweep_timeline_engine_ = engine;
    sweep_timeline_last_ns_ = SDL_GetTicksNS();
  }

  bool TickSoundSweep(float seconds, int shard, int shards, const std::string& filter) {
    std::filesystem::path path =
        std::filesystem::path(absl::GetFlag(FLAGS_gyar_capture_dir)) / "sweep.tsv";
    if (!sweep_started_) {
      sweep_started_ = true;
      std::vector<std::string> names = *scenario_manager_->scenario_names();
      std::sort(names.begin(), names.end());
      // FILTER is part of a name, or "=NAME|NAME|..." for exactly those.
      std::vector<std::string> exact;
      if (filter.starts_with("=")) {
        std::string rest = filter.substr(1);
        for (size_t start = 0; start <= rest.size();) {
          size_t bar = rest.find('|', start);
          size_t stop = bar == std::string::npos ? rest.size() : bar;
          exact.push_back(rest.substr(start, stop - start));
          start = stop + 1;
        }
      }
      auto matches = [&](const std::string& name) {
        if (!exact.empty()) {
          return std::find(exact.begin(), exact.end(), name) != exact.end();
        }
        return filter.empty() || name.find(filter) != std::string::npos;
      };
      for (size_t i = 0; i < names.size(); ++i) {
        if ((int)(i % shards) == shard && matches(names[i])) {
          sweep_names_.push_back(names[i] + sweep_suffix_);
        }
      }
      sweep_index_ = 0;
      sweep_phase_ = 0;
      testing::SetAutoplay(true);
      std::ofstream out(path);
      out << SweepHeader() << "\n";
      Logger::get()->info("Sweep: {} scenarios", sweep_names_.size());
    }
    Uint64 now = SDL_GetTicksNS();
    double elapsed = (now - sweep_phase_start_ns_) / 1e9;
    auto next_phase = [&](int phase) {
      sweep_phase_ = phase;
      sweep_phase_start_ns_ = now;
      sweep_frame_ = 0;
    };
    auto scenario =
        std::dynamic_pointer_cast<Scenario>(scenario_manager_->GetCurrentRunningScenario());
    if (sweep_phase_ == 0) {
      if (sweep_index_ >= (int)sweep_names_.size()) {
        sweep_started_ = false;
        sweep_names_.clear();
        return true;
      }
      const std::string& name = sweep_names_[sweep_index_];
      Logger::get()->info("Sweep {}/{}: {}", sweep_index_ + 1, sweep_names_.size(), name);
      sweep_score_ = {};
      sweep_kills_ = 0;
      testing::GetShotAudit() = {};
      sound_manager_->ResetStats();
      sweep_engine_base_ = SweepEngineStats();
      if (!scenario_manager_->SetCurrentScenario(name)) {
        std::ofstream(path, std::ios::app) << SweepLine("NOSELECT", name, 0) << "\n";
        ++sweep_index_;
        return false;
      }
      state_->scenario_run_option = ScenarioRunOption::START_CURRENT;
      next_phase(1);
      return false;
    }
    const std::string& name = sweep_names_[sweep_index_];
    if (sweep_phase_ == 1) {
      // Waiting for the run to start.
      if (scenario && scenario->is_running()) {
        next_phase(2);
        WriteSweepTimeline(name, 0, /*start=*/true);
        return false;
      }
      // GYAR_SWEEP_CLICK_AFTER=SECONDS: wait that long at "click to start" first, as a player
      // does (the paced vsync pacer measures the display meanwhile).
      static const double click_after = [] {
        const char* value = std::getenv("GYAR_SWEEP_CLICK_AFTER");
        return value != nullptr ? std::strtod(value, nullptr) : 0.0;
      }();
      if (scenario && scenario->is_waiting_for_click_to_start() && elapsed >= click_after) {
        int w = 0, h = 0;
        SDL_GetWindowSize(sdl_window_, &w, &h);
        int f = sweep_frame_++ % 30;
        if (f == 10) {
          PushScriptMouse(SDL_EVENT_MOUSE_BUTTON_DOWN, w * 0.5f, h * 0.5f, SDL_BUTTON_LEFT);
        } else if (f == 12) {
          PushScriptMouse(SDL_EVENT_MOUSE_BUTTON_UP, w * 0.5f, h * 0.5f, SDL_BUTTON_LEFT);
        }
      }
      if (elapsed > 15) {
        std::ofstream(path, std::ios::app) << SweepLine("NOSTART", name, 0) << "\n";
        ReturnToHomeScreen();
        next_phase(3);
      }
      return false;
    }
    if (sweep_phase_ == 2) {
      if (scenario) {
        sweep_score_ = scenario->CurrentScoreForTesting();
        sweep_kills_ = scenario->hud_kills();
      }
      bool over = !scenario || scenario->is_done();
      if ((now - sweep_timeline_last_ns_) >= 500'000'000 || over || elapsed >= seconds) {
        WriteSweepTimeline(name, elapsed, /*start=*/false);
      }
      if (over || elapsed >= seconds) {
        sweep_status_ = over ? "ENDED" : "OK";
        sweep_exit_stats_ = {};
        ReturnToHomeScreen();
        next_phase(3);
      }
      return false;
    }
    // Back on the home screen. A run that ends on the frame it was sent home also pushes its
    // stats screen on top of home, where the next run could never start: go home again.
    if (GetScreenStackSize() > 1) {
      ReturnToHomeScreen();
    }
    // Nothing may still be making sound after a moment.
    if (elapsed >= 0.35 && sweep_frame_ == 0) {
      sweep_frame_ = 1;
      sweep_exit_stats_ = SweepEngineStats();
    }
    if (elapsed >= 0.8) {
      u64 after = sweep_frame_ == 1
                      ? SweepEngineStats().voices_started - sweep_exit_stats_.voices_started
                      : 0;
      if (!sweep_status_.empty()) {
        std::ofstream(path, std::ios::app) << SweepLine(sweep_status_, name, after) << "\n";
        sweep_status_.clear();
      }
      ++sweep_index_;
      next_phase(0);
    }
    return false;
  }

  void ApplyCaptureStep(const std::string& step) {
    const std::pair<const char*, AppScreen> home_pages[] = {
        {"home", AppScreen::HOME},
        {"scenarios", AppScreen::SCENARIOS},
        {"playlists", AppScreen::PLAYLISTS},
        {"guides", AppScreen::GUIDES},
        {"create", AppScreen::CREATE},
        {"customize", AppScreen::CUSTOMIZE},
        {"bundles", AppScreen::BUNDLES},
        {"palette", AppScreen::HOME},
    };
    for (const auto& [name, screen] : home_pages) {
      if (step == name) {
        state_->go_to_app_screen = screen;
      }
    }
    if (step == "palette") {
      RequestOpenCommandPalette();
    }
    if (step == "start" || step == "run") {
      state_->scenario_run_option = ScenarioRunOption::START_CURRENT;
    }
    if (step.starts_with("customize-")) {
      state_->go_to_app_screen = AppScreen::CUSTOMIZE;
      RequestCustomizeSection(step.substr(std::string("customize-").size()));
    }
    auto current = scenario_manager_->GetCurrentScenario();
    std::string current_name = current ? current->name : "";
    if (step == "benchmarks") {
      PushNextScreen(CreateBenchmarksScreen());
    } else if (step == "insights") {
      PushNextScreen(CreateInsightsScreen());
    } else if (step == "results") {
      auto latest = stats_manager_->GetLatestRun();
      if (latest) {
        PushNextScreen(CreateStatsScreen(latest->scenario_name, latest->run_id, false));
      }
    } else if (step == "settings") {
      PushNextScreen(CreateSettingsScreen(current_name));
    } else if (step == "crosshair") {
      PushNextScreen(CreateCrosshairEditorScreen());
    } else if (step == "theme") {
      PushNextScreen(CreateThemeEditorScreen());
    } else if (step == "editor") {
      ScenarioEditorOptions options;
      options.scenario_name = current_name;
      PushNextScreen(CreateScenarioEditorScreen(options));
    }
  }

  std::shared_ptr<Screen> PopScreenInternal() override {
    if (screen_stack_.size() == 0) {
      return {};
    }
    std::shared_ptr<Screen> screen = screen_stack_.back();
    screen_stack_.pop_back();
    screen->EnsureDetached();
    return screen;
  }

  void PushScreenInternal(std::shared_ptr<Screen> screen) override {
    screen_stack_.push_back(std::move(screen));
  }

  std::shared_ptr<Screen> GetCurrentScreen() override {
    return screen_stack_.size() > 0 ? screen_stack_.back() : nullptr;
  }

  void ReturnToHomeScreen() override {
    GetCurrentScreen()->ReturnHome();
  }

  void PushNextScreen(std::shared_ptr<Screen> next_screen) override {
    GetCurrentScreen()->PushNextScreen(std::move(next_screen));
  }

  void PopCurrentScreen() override {
    GetCurrentScreen()->PopSelf();
  }

  int GetScreenStackSize() const override {
    return screen_stack_.size();
  }

  bool BeginFullscreenWindow(const std::string& id) override {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2((float)window_width_, (float)window_height_));
    return ImGui::Begin(id.c_str(),
                        nullptr,
                        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                            ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoResize |
                            ImGuiWindowFlags_NoScrollbar);
    // ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings);
  }

  std::optional<std::string> InitializeWindow(const Stopwatch& stopwatch) {
    auto& trace = state_->initialization_times.window_trace;

    state_->initialization_times.window.start = stopwatch.GetElapsedMicros();
    auto init_done_cleanup = absl::MakeCleanup(
        [&]() { state_->initialization_times.window.end = stopwatch.GetElapsedMicros(); });

    state_->initialization_times.sdl.start = stopwatch.GetElapsedMicros();

    trace.Add("SDL_Init");
    // Small device buffers keep the audio latency low. SDL queues enough of them on its own to
    // keep playback glitch free, and the audio engine schedules every sound sample accurately
    // regardless of the buffer size.
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "128");
    if (IsCapturing() && !IsVisibleCapture()) {
      // Never take focus or show in the Dock while taking headless screenshots.
      SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
    }
    // Gamepads are set up after the first frame (see RunMainLoop): finding them takes ~12 ms and
    // nothing on the first screen needs them.
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
      return std::format("SDL initialization failed: {}", SDL_GetError());
    }

    BootTrace("SDL_Init");
    if (!IsCapturing()) {
      // Mice show up a moment later, so start watching for them early.
      StartRawMouseInput();
    }
    state_->initialization_times.audio.start = stopwatch.GetElapsedMicros();
    trace.Add("MIX_Init");
    if (!MIX_Init()) {
      return std::format("SDL audio initialization failed: {}", SDL_GetError());
    }

    // Opening the audio device can take tens of milliseconds (more for Bluetooth), so it opens on a
    // worker while the window, GPU device and ImGui are created. The SDL audio subsystem is
    // already up on this thread, and window creation never touches it. Joined in
    // InitializeCritical before anything uses the mixer.
    trace.Add("MIX_CreateMixerDevice");
    mixer_device_open_ = std::async(std::launch::async, []() {
      return MIX_CreateMixerDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
    });

    state_->initialization_times.audio.end = stopwatch.GetElapsedMicros();

    std::optional<Settings> settings_from_file;
    if (!ReadSettingsFile(settings_path_, &settings_from_file)) {
      return std::format("Settings file is invalid: {}", settings_path_.string());
    }

    BootTrace("read settings");
    {
      auto display = SelectDisplay(settings_from_file);
      if (!display) {
        return "Unable to find display";
      }
      display_ = *display;

      SDL_Rect usable_bounds;
      SDL_GetDisplayUsableBounds(display_.display_id, &usable_bounds);
      int width = 1280;
      int height = 720;
      if (IsCapturing()) {
        width = absl::GetFlag(FLAGS_gyar_capture_width);
        height = absl::GetFlag(FLAGS_gyar_capture_height);
      }
      if (usable_bounds.w > 0 && usable_bounds.w < width) {
        width = usable_bounds.w;
      }
      if (usable_bounds.h > 0 && usable_bounds.h < height) {
        height = usable_bounds.h;
      }

      SDL_PropertiesID props = SDL_CreateProperties();
      SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "gyar");
      SDL_SetNumberProperty(props,
                            SDL_PROP_WINDOW_CREATE_X_NUMBER,
                            SDL_WINDOWPOS_CENTERED_DISPLAY(display_.display_id));
      SDL_SetNumberProperty(props,
                            SDL_PROP_WINDOW_CREATE_Y_NUMBER,
                            SDL_WINDOWPOS_CENTERED_DISPLAY(display_.display_id));
      SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width);
      SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height);
      SDL_WindowFlags window_flags =
          (SDL_WindowFlags)(SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
      if (IsCapturing() && !IsVisibleCapture()) {
        window_flags |= SDL_WINDOW_HIDDEN;
      }
      SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, window_flags);

      sdl_window_ = SDL_CreateWindowWithProperties(props);
      SDL_DestroyProperties(props);
      if (sdl_window_ == nullptr) {
        return std::format("Failed to create window: {}", SDL_GetError());
      }
      SDL_SetWindowMinimumSize(sdl_window_, 320, 240);
      if (IsVisibleCapture()) {
        SDL_SetWindowFullscreen(sdl_window_, true);
      }
      BootTrace("create window");
    }

    trace.Add("SDL_CreateGPUDevice");
    // SDL_SetHint(SDL_HINT_GPU_DRIVER, "vulkan");
#ifdef __APPLE__
    // Metal only: the Mac build has no Vulkan (see vendor/CMakeLists.txt).
    bool prefer_vulkan = false;
#else
    bool prefer_vulkan = true;
#endif
    if (prefer_vulkan) {
      gpu_device_ = SDL_CreateGPUDevice(
          SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL | SDL_GPU_SHADERFORMAT_MSL,
          kIsDebugBuild,
          "vulkan");
    }
    if (gpu_device_ == nullptr) {
      // Fallback to search for any renderer
      gpu_device_ = SDL_CreateGPUDevice(
          SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL | SDL_GPU_SHADERFORMAT_MSL,
          kIsDebugBuild,
          nullptr);
    }
    if (gpu_device_ == nullptr) {
      return std::format("Failed to create GPU device: {}", SDL_GetError());
    }
    BootTrace("create gpu device");
    const char* gpu_driver_name = SDL_GetGPUDeviceDriver(gpu_device_);
    is_metal_ = gpu_driver_name != nullptr && SDL_strcmp(gpu_driver_name, "metal") == 0;

    trace.Add("SDL_ClaimWindowForGPUDevice");
    if (!SDL_ClaimWindowForGPUDevice(gpu_device_, sdl_window_)) {
      return std::format("Failed to claim window for GPU device: {}", SDL_GetError());
    }
    EnableVsync();
    BootTrace("claim window + vsync");

    trace.Add("SDL_GetWindowSize");
    UpdateWindowSize();

    state_->initialization_times.sdl.end = stopwatch.GetElapsedMicros();

    bool set_icon = true;
#if defined(_WIN32) || defined(__APPLE__)
    // On macOS the app bundle's icon is what the Dock shows. Setting one here would cost ~5 ms at
    // startup and swap the Dock icon for the smaller PNG.
    set_icon = false;
#endif
    if (set_icon) {
      trace.Add("SetIcon");
      auto logo_path = file_system_->GetBasePath("resources/images/logo.png");
      icon_ = LoadImageSurface(logo_path.string().c_str());
      if (icon_ != nullptr) {
        SDL_SetWindowIcon(sdl_window_, icon_);
      } else {
        logger_->warn(
            "Could not load icon at {}. SDL_Error: {}", logo_path.string(), SDL_GetError());
      }
    }

    BootTrace("icon");
    auto msaa_level = MsaaLevel::MSAA_LEVEL_UNKNOWN;
    if (settings_from_file) {
      msaa_level = settings_from_file->msaa_level();
    }
    msaa_sample_count_ = GetMsaaSampleCount(sdl_window_, gpu_device_, msaa_level);
    BootTrace("msaa");

    imgui_ini_filename_ = file_system_->GetUserDataPath(kImguiIniFile).string();
    InitializeImGui(imgui_ini_filename_, sdl_window_, gpu_device_, msaa_sample_count_);
    imgui_initialized_ = true;
    BootTrace("imgui");

    trace.Add("InitDone");
    return {};
  }

  // Initialization that should not fail unless the application can not realistically function.
  // Should be fast and able to use UiScreen after this is called.
  std::optional<std::string> InitializeCritical(const Stopwatch& stopwatch) {
    GlobalInitializeHttp();
    http_initialized_ = true;
    BootTrace("http init");

    bool is_new_user = !std::filesystem::exists(file_system_->GetUserDataPath());

    auto maybe_error = InitializeUserFolder(file_system_.get());
    BootTrace("user folder");
    if (maybe_error) {
      logger_->warn("Failed to initialize the user folder. {}", *maybe_error);
      return maybe_error;
    }
    db_ = CreateAimDb(file_system_->GetUserDataPath("db/aim.db"));
    BootTrace("aim db");
    maybe_error = db_->GetInitializationError();
    if (maybe_error) {
      return maybe_error;
    }
    replay_manager_ = CreateReplayManager();

    play_time_manager_ = std::make_unique<PlayTimeManager>(db_.get());
    bundle_manager_ = CreateBundleManager(
        file_system_.get(), playlist_manager_.get(), scenario_manager_.get(), guide_manager_.get());
    stats_manager_ = CreateStatsManager(db_.get());
    history_manager_ = CreateHistoryManager(db_.get());
    labels_manager_ = CreateLabelsManager(db_.get());
    settings_manager_ = CreateSettingsManager(settings_path_,
                                              file_system_->GetUserDataPath("resources/themes"),
                                              file_system_->GetUserDataPath("resources/textures"),
                                              file_system_->GetUserDataPath("resources/crosshairs"),
                                              db_.get(),
                                              history_manager_.get());
                                              BootTrace("managers");
    std::vector<std::filesystem::path> sound_dirs = {
        file_system_->GetUserDataPath("resources/sounds"),
        file_system_->GetBasePath("resources/sounds"),
    };
    if (mixer_device_open_.valid()) {
      sdl_mixer_ = mixer_device_open_.get();
      BootTrace("audio device ready");
    }
    sound_manager_ = std::make_unique<SoundManager>(sdl_mixer_, sound_dirs);
    BootTrace("sound manager");
    bundle_pack_update_manager_ = CreateBundlePackUpdateManager(
        file_system_.get(), bundle_manager_.get(), local_store_.get());

    auto settings_status = settings_manager_->Initialize();
    BootTrace("settings manager init");
    // The player's own sensitivity and FOV scales, in KovaaK's FovSensConfigPersonal.json format.
    LoadUserSensScales(file_system_->GetUserDataPath("sens_scales.json"));
    if (!settings_status.ok()) {
      return "Unable to load settings.json";
    }

    std::vector<std::filesystem::path> texture_dirs = {
        file_system_->GetUserDataPath("resources/textures"),
        file_system_->GetBasePath("resources/textures"),
    };
    std::filesystem::path shader_dir = file_system_->GetBasePath("shaders/compiled");
    if (!std::filesystem::exists(shader_dir)) {
      return std::format("Compiled shader folder missing at \"{}\".", shader_dir.string());
    }
    renderer_ =
        CreateRenderer(texture_dirs, shader_dir, msaa_sample_count_, gpu_device_, sdl_window_);
    if (!renderer_) {
      return "Failed to initialize renderer.";
    }
    renderer_->SetHeadless(IsCapturing() && !IsVisibleCapture());
    BootTrace("renderer");

    crosshair_renderer_ = std::make_unique<CrosshairRenderer>(
        file_system_->GetUserDataPath("resources/crosshairs"), gpu_device_);
        BootTrace("crosshair renderer");

    logo_texture_ = std::make_unique<Texture>(
        file_system_->GetBasePath("resources/images/logo.png"), gpu_device_);
        BootTrace("logo texture");

    auto fonts_path = file_system_->GetBasePath("resources/fonts");
    font_manager_ = std::make_unique<FontManager>(fonts_path);
    if (!font_manager_->LoadFonts()) {
      return std::format("Unable to load fonts from \"{}\"", fonts_path.string());
    }

    BootTrace("fonts");
    MaybeBackupAimDb(settings_manager_->GetCurrentSettings().db_backups());

    BootTrace("db backup");
    return {};
  }

  void MaybeBackupAimDb(const BackupSettings& settings) {
    if (settings.disable_backups()) {
      return;
    }

    auto backup_dir = file_system_->GetUserDataPath("db/backups");
    std::string now_date = GetNowBackupDate();

    BackupOptions options;
    options.backup_every_n_days = 1;
    options.max_backups = 12;
    if (settings.has_max_backups_to_keep()) {
      options.max_backups = settings.max_backups_to_keep();
    }
    if (settings.has_backup_every_n_days()) {
      options.max_backups = settings.backup_every_n_days();
    }

    BackupActions actions = GetBackupActions(backup_dir, "aim_", options, now_date);
    for (const std::filesystem::path& delete_backup : actions.delete_backups) {
      std::error_code ec;
      bool removed = std::filesystem::remove(delete_backup, ec);
      if (!removed) {
        Logger::get()->warn("Failed to delete aim.db backup: {}", delete_backup.string());
      }
    }
    if (actions.make_new_backup) {
      auto db_path = file_system_->GetUserDataPath("db/aim.db");
      std::error_code ec;

      auto backup_path =
          file_system_->GetUserDataPath(std::format("db/backups/aim_{}.db", now_date));
      bool copied = std::filesystem::copy_file(db_path, backup_path, ec);
      if (!copied) {
        Logger::get()->warn(
            "Failed to create aim.db backup: {} -> {}", db_path.string(), backup_path.string());
      }
    }
  }

  void Initialize() {
    Stopwatch stopwatch;
    stopwatch.Start();

    auto settings = settings_manager_->GetCurrentSettings();
    if (settings.max_render_fps() <= 0) {
      auto updater = settings_manager_->CreateUpdater();
      float fps = std::round(display_.refresh_rate * 2);
      updater.settings.set_max_render_fps(fps);
      updater.settings.set_present_mode(PresentMode::PRESENT_MODE_PACED_VSYNC);
      updater.SaveIfChangesMade("");
    }

    sound_manager_->LoadSounds(settings_manager_->GetCurrentSettings());
    BootTrace("load sounds");

    state_->initialization_times.load_bundles.start = stopwatch.GetElapsedMicros();
    ImportKovaaksScenarios();
    BootTrace("kovaaks import");
    // TODO: Show error messages in dialog.
    bundle_manager_->LoadBundlesFromDisk();
    BootTrace("load bundles");
    state_->initialization_times.load_bundles.end = stopwatch.GetElapsedMicros();

    playlist_manager_->RegisterDependencies(settings_manager_.get(), scenario_manager_.get());
    guide_manager_->RegisterSetttingManager(settings_manager_.get());

    scenario_manager_->RegisterRenameListener(
        std::bind_front(&PlaylistManager::RenameScenarioInAllPlaylists, playlist_manager_.get()));
    scenario_manager_->RegisterRenameListener(
        std::bind_front(&SettingsManager::RenameScenario, settings_manager_.get()));

    scenario_manager_->RegisterRenameListener(std::bind_front(&AimDb::RenameScenario, db_.get()));
    playlist_manager_->RegisterRenameListener(std::bind_front(&AimDb::RenamePlaylist, db_.get()));
    guide_manager_->RegisterRenameListener(std::bind_front(&AimDb::RenameGuide, db_.get()));

    auto clear_caches_on_rename = [this](const std::string& old_name, const std::string& new_name) {
      history_manager_->ClearCache();
      labels_manager_->ClearCache();
    };
    scenario_manager_->RegisterRenameListener(clear_caches_on_rename);
    playlist_manager_->RegisterRenameListener(clear_caches_on_rename);
    guide_manager_->RegisterRenameListener(clear_caches_on_rename);

    bool no_recent_playlist = history_manager_->GetCachedRecentNames(ObjectType::PLAYLIST)->empty();
    BootTrace("recents");
    if (no_recent_playlist) {
      // Initialize first startup to have a playlist selected and in recents.
      history_manager_->UpdateRecentView(ObjectType::PLAYLIST, "VDIM Intermediate S5 - Clicking I");
      history_manager_->UpdateRecentView(ObjectType::PLAYLIST, "AF Static Speed Ladder Levels");
      history_manager_->UpdateRecentView(ObjectType::PLAYLIST, "AF Clicking");
      history_manager_->UpdateRecentView(ObjectType::SCENARIO, "AF Static3");
    }
  }

  std::string GetDebugInfoString() override {
    std::string result;

    auto add = [&](const std::string& line) { result += (line + "\n"); };

    add(std::format("Version: {}", kGyarVersion));
    add("");

    {
      add(std::format("Display info ({})", display_.name));

      add(std::format("Refresh rate: {}", display_.refresh_rate));
      add(std::format("Display size: w={}, h={}", display_.width, display_.height));

      SDL_Rect safe_area;
      SDL_GetDisplayUsableBounds(display_.display_id, &safe_area);
      add(std::format("Display usable bounds: w={}, h={}, x={}, y={}",
                      safe_area.w,
                      safe_area.h,
                      safe_area.x,
                      safe_area.y));
    }

    add("");

    {
      int width = 0;
      int height = 0;
      SDL_GetWindowSize(sdl_window_, &width, &height);
      add(std::format("Window size: w={}, h={}", width, height));

      width = 0;
      height = 0;
      SDL_GetWindowSizeInPixels(sdl_window_, &width, &height);
      add(std::format("Window size in pixels: w={}, h={}", width, height));

      add(std::format("Pixel density: {}", SDL_GetWindowPixelDensity(sdl_window_)));

      SDL_Rect safe_area;
      SDL_GetWindowSafeArea(sdl_window_, &safe_area);
      add(std::format("Window safe area: w={}, h={}, x={}, y={}",
                      safe_area.w,
                      safe_area.h,
                      safe_area.x,
                      safe_area.y));
    }

    add("");

    add(std::format("MSAA sample count: {}", SampleCountToInt(msaa_sample_count_)));
    const char* driver_name_ptr = SDL_GetGPUDeviceDriver(gpu_device_);
    std::string driver_name = driver_name_ptr != nullptr ? driver_name_ptr : "invalid";
    add(std::format("GPU device driver: {}", driver_name));

    add("");
    add("Settings");
    add(MessageToJson(settings_manager_->GetCurrentSettings()));

    return result;
  }

 private:
  // Converts the KovaaK's scenarios placed in <user data>/kovaaks-import into the KovaaKs bundle.
  void ImportKovaaksScenarios() {
    std::filesystem::path import_dir = file_system_->GetUserDataPath("kovaaks-import");
    std::error_code ec;
    if (!std::filesystem::is_directory(import_dir, ec)) {
      return;
    }
    Stopwatch import_stopwatch;
    import_stopwatch.Start();
    auto error = kovaaks::ImportKovaaksFolder(
        import_dir,
        file_system_->GetUserDataPath(
            std::format("bundles/{}.bundle.json", kovaaks::kKovaaksBundleName)),
        import_dir / "import_report.txt");
    if (error) {
      logger_->warn("KovaaK's import failed: {}", *error);
    }
    logger_->info("KovaaK's import took {:.0f}ms", import_stopwatch.GetElapsedSeconds() * 1000);
  }

  // Runs every loop iteration, so the display is only looked at when the window changes size
  // (and now and then, in case it moved to another display).
  void UpdateWindowSize() {
    int width = 0;
    int height = 0;
    SDL_GetWindowSize(sdl_window_, &width, &height);
    if (width <= 0 || height <= 0) {
      return;
    }
    i64 now_micros = GetNowEpochMicros();
    if (width == raw_window_width_ && height == raw_window_height_ &&
        now_micros - last_ui_scale_check_micros_ < 1000000) {
      return;
    }
    raw_window_width_ = width;
    raw_window_height_ = height;
    last_ui_scale_check_micros_ = now_micros;
    // Follows the display the window is on, for frame timing.
    UpdateDisplayClock(sdl_window_);

    // Laid out for a window filling the display's usable area, shrunk to fit smaller windows.
    SDL_Rect usable{};
    SDL_DisplayID display = SDL_GetDisplayForWindow(sdl_window_);
    if (display == 0 || !SDL_GetDisplayUsableBounds(display, &usable)) {
      usable = {};
    }
    float scale = ComputeUiScale(width, height, usable.w, usable.h);
    ImGui::SetUiScale(scale);
    // Everything positioned in UI coordinates (screen_info()) uses the laid out size.
    window_width_ = static_cast<int>(std::round(width / scale));
    window_height_ = static_cast<int>(std::round(height / scale));
  }

  void ApplyPresentMode(SDL_GPUPresentMode mode, bool force_composited) {
    SDL_SetGPUSwapchainParameters(
        gpu_device_, sdl_window_, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode);
#ifdef __APPLE__
    force_composited_ = force_composited;
    ApplyCompositingMode();
#endif
  }

#ifdef __APPLE__
  // macOS can scan an opaque fullscreen layer out directly, bypassing the
  // compositor. That is what allows tearing. When compositing is forced
  // (mailbox-style presentation) the layer must stay non-opaque so every frame
  // goes through WindowServer, which can only present complete frames.
  // WindowServer re-evaluates scanout eligibility on window state changes, so
  // this is reapplied on fullscreen/resize/display events too.
  void ApplyCompositingMode() {
    if (!is_metal_ || sdl_window_ == nullptr) {
      return;
    }
    // Only writes what differs, so re-asserting this periodically mid-run is free.
    SetOpaqueIfChanged(GetMetalLayer(sdl_window_), !force_composited_);
#ifdef __APPLE__
    // The layer property alone is not enough to keep macOS from scanning the
    // window out directly in fullscreen. Direct scanout of a vsync-unsynced
    // layer is what produces tearing, so when compositing is forced we also
    // mark the NSWindow itself non-opaque and use a nearly imperceptible
    // window alpha. Both force WindowServer to composite the display, which
    // can only ever present complete frames.
    SDL_PropertiesID props = SDL_GetWindowProperties(sdl_window_);
    id nswindow = static_cast<id>(
        SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr));
    SetOpaqueIfChanged(nswindow, !force_composited_);
    float opacity = force_composited_ ? 0.999f : 1.0f;
    double current_opacity = opacity;
    if (nswindow != nullptr) {
      auto alpha_msg = reinterpret_cast<double (*)(id, SEL)>(objc_msgSend);
      current_opacity = alpha_msg(nswindow, sel_registerName("alphaValue"));
    }
    if (nswindow == nullptr || std::abs(current_opacity - opacity) > 0.0001) {
      SDL_SetWindowOpacity(sdl_window_, opacity);
    }
#endif
  }

  static bool IsScanoutAffectingEvent(const SDL_Event& event) {
    switch (event.type) {
      case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
      case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
      case SDL_EVENT_WINDOW_RESIZED:
      case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
      case SDL_EVENT_WINDOW_MOVED:
      case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
      case SDL_EVENT_WINDOW_SHOWN:
        return true;
      default:
        return false;
    }
  }
#endif

  SDL_Window* sdl_window_ = nullptr;
  SDL_Surface* icon_ = nullptr;
  SDL_GPUDevice* gpu_device_ = nullptr;
  MIX_Mixer* sdl_mixer_ = nullptr;
  std::future<MIX_Mixer*> mixer_device_open_;
  SDL_GPUSampleCount msaa_sample_count_;
  DisplayInfo display_;

  // In UI coordinates: the window's size divided by the UI scale.
  int window_width_ = -1;
  int window_height_ = -1;
  int raw_window_width_ = -1;
  int raw_window_height_ = -1;
  i64 last_ui_scale_check_micros_ = 0;

  Random rand_;

  std::unique_ptr<SoundManager> sound_manager_;
  std::unique_ptr<StatsManager> stats_manager_;
  std::unique_ptr<SettingsManager> settings_manager_;
  std::unique_ptr<LabelsManager> labels_manager_;
  std::unique_ptr<HistoryManager> history_manager_;
  std::unique_ptr<Renderer> renderer_;
  std::unique_ptr<CrosshairRenderer> crosshair_renderer_;
  std::unique_ptr<FileSystem> file_system_;
  std::unique_ptr<ScenarioManager> scenario_manager_;
  std::unique_ptr<BundleManager> bundle_manager_;
  std::unique_ptr<BundlePackUpdateManager> bundle_pack_update_manager_;
  std::unique_ptr<PlaylistManager> playlist_manager_;
  std::unique_ptr<GuideManager> guide_manager_;
  std::unique_ptr<PlayTimeManager> play_time_manager_;
  std::unique_ptr<FontManager> font_manager_;
  std::unique_ptr<LocalStore> local_store_;
  std::unique_ptr<ReplayManager> replay_manager_;
  std::unique_ptr<AimDb> db_;
  std::shared_ptr<spdlog::logger> logger_;
  std::unique_ptr<AimAbslLogSink> absl_log_sink_;
  std::string imgui_ini_filename_;
  std::unique_ptr<Texture> logo_texture_;

  std::vector<std::shared_ptr<Screen>> screen_stack_;
  std::unique_ptr<ApplicationState> state_;

  bool should_exit_ = false;
  int boot_trace_frames_ = 0;
  bool gamepads_initialized_ = false;
  std::vector<std::string> capture_steps_;
  std::vector<std::string> script_;
  int script_index_ = 0;
  Uint64 script_wait_start_ns_ = 0;
  bool sweep_started_ = false;
  std::vector<std::string> sweep_names_;
  // Appended to every scenario name a sweep plays (see "sweeplevel").
  std::string sweep_suffix_;
  int sweep_index_ = 0;
  int sweep_phase_ = 0;
  int sweep_frame_ = 0;
  Uint64 sweep_phase_start_ns_ = 0;
  std::optional<float> sweep_score_;
  int sweep_kills_ = 0;
  std::string sweep_status_;
  AudioEngineStats sweep_engine_base_;
  AudioEngineStats sweep_exit_stats_;
  // Timeline of the run being swept: what the sound system did in each half second.
  Uint64 sweep_timeline_last_ns_ = 0;
  SoundTypeStats sweep_timeline_sounds_;
  AudioEngineStats sweep_timeline_engine_;
  u64 sweep_timeline_hit_ticks_ = 0;
  u64 sweep_timeline_miss_ticks_ = 0;
  long long sweep_timeline_updates_ = 0;
  long long sweep_timeline_held_ = 0;
  int script_frame_ = 0;
  ImVec2 script_mouse_{0, 0};
  Uint32 script_buttons_ = 0;
  std::list<std::string> script_text_storage_;
  int capture_step_ = 0;
  int capture_frame_ = 0;
  bool should_restart_ = false;
  i64 application_start_time_micros_ = 0;
  bool imgui_initialized_ = false;
  bool http_initialized_ = false;
  bool is_metal_ = false;
  bool force_composited_ = false;
  i64 last_compositing_reapply_micros_ = 0;
  std::filesystem::path settings_path_;
};

}  // namespace

void AimAbslLogSink::Send(const absl::LogEntry& entry) {
  auto message = entry.text_message();
  absl::LogSeverity severity = entry.log_severity();
  if (severity > absl::LogSeverity::kWarning) {
    logger_->error(message);
  } else if (severity == absl::LogSeverity::kWarning) {
    logger_->warn(message);
  } else {
    logger_->info(message);
  }
}

std::unique_ptr<Application> CreateNewApplication() {
  Stopwatch stopwatch;
  stopwatch.Start();
  auto application = std::unique_ptr<ApplicationImpl>(new ApplicationImpl());
  application->state().initialization_times.total.start = stopwatch.GetElapsedMicros();

  auto maybe_error = application->InitializeWindow(stopwatch);
  if (maybe_error) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                             "gyar Window Initialization Error",
                             maybe_error->c_str(),
                             nullptr);
    return {};
  }

  maybe_error = application->InitializeCritical(stopwatch);
  if (maybe_error) {
    SDL_ShowSimpleMessageBox(
        SDL_MESSAGEBOX_ERROR, "gyar Initialization Error", maybe_error->c_str(), nullptr);
    return {};
  }

  application->Initialize();
  application->logger()->flush();
  application->state().initialization_times.total.end = stopwatch.GetElapsedMicros();

  return application;
}

}  // namespace aim
