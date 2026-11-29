#pragma once

#include <SDL3/SDL.h>

#include <filesystem>
#include <memory>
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
  const Stopwatch* stopwatch = nullptr;
  FrameTimes* times = nullptr;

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

  virtual void SetPacedPresentation(bool paced) {}
  virtual bool IsPacedPresentation() const {
    return false;
  }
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
