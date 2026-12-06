#pragma once

#include <SDL3/SDL.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "aim/common/times.h"
#include "aim/core/camera.h"
#include "aim/core/perf.h"
#include "aim/core/target.h"
#include "aim/proto/scenario.pb.h"
#include "aim/proto/settings.pb.h"
#include "aim/proto/theme.pb.h"

namespace aim {

struct RenderContext {
  RenderContext() {
    stopwatch = &default_stopwatch_;
    times = &default_times_;
  }

  SDL_GPUCommandBuffer* command_buffer = nullptr;
  SDL_GPUTexture* swapchain_texture = nullptr;
  SDL_GPURenderPass* render_pass = nullptr;
  // The open render_pass has the depth target (the scene's pass, left open for the UI).
  bool render_pass_has_depth = false;
  const Stopwatch* stopwatch = nullptr;
  FrameTimes* times = nullptr;
  // Optional. Called once the frame has its drawable, right before the scene is drawn: returns
  // the camera to draw from, with the mouse movement that arrived since the look_at passed to
  // RenderScenario was taken. Waiting for the drawable then adds nothing to the input lag.
  std::function<LookAtInfo()> late_look_at;

 private:
  Stopwatch default_stopwatch_;
  FrameTimes default_times_;
};

// Textures a scenario can be drawn into instead of the window, e.g. for previews. Owned by the
// caller, who releases them with Renderer::ReleaseOffscreenTarget.
struct OffscreenTarget {
  // What to show: the finished image.
  SDL_GPUTexture* color = nullptr;
  SDL_GPUTexture* msaa = nullptr;
  SDL_GPUTexture* depth = nullptr;
  u32 width = 0;
  u32 height = 0;
  int sample_count = 0;
};

// Textures a blur is drawn through and into (see Renderer::BlurTexture).
struct BlurTarget {
  SDL_GPUTexture* a = nullptr;
  SDL_GPUTexture* b = nullptr;
  u32 width = 0;
  u32 height = 0;
};

class Renderer {
 public:
  Renderer() {}
  virtual ~Renderer() {}

  virtual void RenderImGui(std::optional<ImVec4> explicit_clear_color = {}) = 0;

  virtual void RenderScenario(const glm::mat4& projection,
                              const Room& room,
                              ShotType::TypeCase shot_type,
                              const Theme& theme,
                              const HealthBarSettings& health_bar,
                              const std::vector<Target>& targets,
                              const LookAtInfo& look_at,
                              RenderContext* ctx = nullptr,
                              float motion_blur = 0) = 0;

  // Allocates what a scenario with this much motion blur will render with, so the first frame of
  // the run doesn't pay for it.
  virtual void PrepareForScenario(float motion_blur) {}

  // Paced presentation (vsync without its latency): one frame per display refresh, rendered just
  // before the refresh. See FramePacer.
  // Draws the scenario into target (sized width x height, (re)creating its textures as needed) and
  // returns the texture to show, or null on failure.
  virtual SDL_GPUTexture* RenderScenarioOffscreen(OffscreenTarget* target,
                                                  u32 width,
                                                  u32 height,
                                                  const glm::mat4& projection,
                                                  const Room& room,
                                                  ShotType::TypeCase shot_type,
                                                  const Theme& theme,
                                                  const HealthBarSettings& health_bar,
                                                  const std::vector<Target>& targets,
                                                  const LookAtInfo& look_at) {
    return nullptr;
  }
  virtual void ReleaseOffscreenTarget(OffscreenTarget* target) {}
  // A soft copy of source (width x height): a Gaussian blur with this sigma in source pixels,
  // made at half the size in target's textures. Returns the texture to show, or null when blurring
  // isn't available (show source then).
  virtual SDL_GPUTexture* BlurTexture(SDL_GPUTexture* source,
                                      u32 width,
                                      u32 height,
                                      float sigma_pixels,
                                      BlurTarget* target) {
    return nullptr;
  }
  virtual void ReleaseBlurTarget(BlurTarget* target) {}
  // A copy of a target's finished image in a texture of its own (for keeping a still, e.g. a
  // thumbnail, without holding the target). Release it with ReleaseTexture.
  virtual SDL_GPUTexture* CopyOffscreenImage(const OffscreenTarget& target) {
    return nullptr;
  }
  // Frees a texture once the frame being built (which may still show it) is submitted.
  virtual void ReleaseTexture(SDL_GPUTexture* texture) {}
  // Saves the next UI frame as a PNG (for headless screenshots; works with a hidden window).
  virtual void RequestUiCapture(const std::string& png_path) {}
  // Renders without presenting (a hidden window for headless screenshots).
  virtual void SetHeadless(bool headless) {}
  virtual bool HasPendingUiCapture() const {
    return false;
  }

  // The refresh grid frames are timed on, in HostSeconds (present_timing.h): a refresh time, the
  // refresh period and how long before its slot a frame starts. Paced: the pacer's (the next
  // refresh, its margin); otherwise the display clock's. Empty when unknown.
  struct FrameGrid {
    double refresh = 0;
    double period = 0;
    double lead = 0;
  };
  virtual std::optional<FrameGrid> GetFrameGrid(double now) {
    return std::nullopt;
  }

  // paced: paced vsync. synced: the display only swaps whole frames between refreshes (any vsync),
  // so the frames it has not shown yet queue up. composited: unsynced, but never torn (mailbox).
  virtual void SetPacedPresentation(bool paced, bool synced, bool composited) {}
  // Writes timing traces requested by the environment (GYAR_PACER_TRACE).
  virtual void DumpTraces() {}

  // Whether the paced vsync pacer may measure the display now (its frames are paced unevenly
  // meanwhile, so only while the player isn't aiming).
  virtual void SetPacerCalibrationAllowed(bool allowed) {}

  // The paced vsync pacer is measuring the display: the loop should run without sleeping.
  virtual bool IsCalibratingPacer() const {
    return false;
  }

  virtual bool IsPacedPresentation() const {
    return false;
  }
  // Scanline sync: immediate presentation, but only the frame on each refresh is shown, flipped
  // as the refresh starts (see PRESENT_MODE_SCANLINE_SYNC). Set after SetPacedPresentation.
  virtual void SetScanlineSync(bool enabled) {}
  virtual bool IsScanlineSync() const {
    return false;
  }
  // Immediate and mailbox: the most frames per refresh worth starting, since frames started
  // faster than the display hands drawables back only queue up (see DrawableRateLimit). 0: no
  // limit.
  virtual int MaxFramesPerRefresh() const {
    return 0;
  }
  // How many frames per refresh the scenario starts, locked to the refreshes (see
  // RefreshLockedCadence). 0: not locked to them.
  virtual void SetFrameCadence(int frames_per_refresh) {}
  // Whether a frame should be rendered and presented now. Always true unless paced. Once it
  // returns true it keeps doing so until that frame is presented.
  virtual bool ShouldPresentFrame() {
    return true;
  }
  // Renders a motion blur sub-frame of the scene without presenting it, so the blur keeps its
  // full temporal resolution between paced presents. Does nothing without motion blur.
  virtual void AccumulateScenario(const glm::mat4& projection,
                                  const Room& room,
                                  ShotType::TypeCase shot_type,
                                  const Theme& theme,
                                  const HealthBarSettings& health_bar,
                                  const std::vector<Target>& targets,
                                  const LookAtInfo& look_at,
                                  float motion_blur) {}

  virtual void Cleanup() = 0;
};

std::unique_ptr<Renderer> CreateRenderer(const std::vector<std::filesystem::path>& texture_dirs,
                                         const std::filesystem::path& shader_dir,
                                         SDL_GPUSampleCount msaa_sample_count,
                                         SDL_GPUDevice* device,
                                         SDL_Window* sdl_window);

}  // namespace aim
