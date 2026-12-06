#include "renderer.h"

#include "aim/common/imgui_ext.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <deque>
#include <format>
#include <string>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "SDL3/SDL.h"  // IWYU pragma: keep
#include "SDL3/SDL_gpu.h"
#include "aim/common/log.h"
#include "aim/core/display_clock.h"
#include "aim/core/frame_trace.h"
#include "miniz.h"
#include "aim/common/simple_types.h"
#include "aim/graphics/draw_data.h"
#include "aim/graphics/frame_pacer.h"
#include "aim/graphics/motion_blur.h"
#include "aim/graphics/present_timing.h"
#include "aim/graphics/shapes.h"
#include "aim/graphics/textures.h"
#include "glm/mat4x4.hpp"  // IWYU pragma: keep
#include "imgui/backends/imgui_impl_sdlgpu3.h"

namespace aim {
namespace {

constexpr const int kQuadNumVertices = 6;
constexpr const float kMaxDistance = 1500.0f;
constexpr const u32 kMaxSolidColorInstances = 1500;

// Linear light accumulation needs more precision than 8 bits.
constexpr SDL_GPUTextureFormat kMotionBlurSlotFormat = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
// Spacing of the smear taps along the camera rotation path. With bilinear filtering and the
// per frame tap offsets this is visually continuous.
constexpr float kMotionBlurTapSpacingPixels = 1.25f;
// Scanline sync's late camera warp turns the finished frame by at most this many pixels anywhere
// on screen: past what was drawn, the screen's edge repeats for that far. Turns faster than that
// over the warp's ~1.2 ms (about 200 degrees a second at 1920 pixels and a 103 degree field of
// view) are warped only part of the way.
constexpr float kLateWarpMaxPixels = 4.0f;
// While the late warp may run, the scene (and its blur) is drawn this many pixels past each edge
// of the screen, more than the warp's limit: its turn then always lands on drawn scene, where it
// would otherwise repeat the screen's edge pixels.
constexpr Uint32 kLateWarpGuardPixels = 6;

// Late warped frames aim their flips this share of a refresh period after the refresh timestamp:
// into the vertical blank (82 of 1682 lines, ~0.8 ms, on the 60 Hz panel this was measured on),
// where a flip tears nowhere. The display controller also holds more of the flips requested just
// before the refresh until it, and the camera is read later (crosshair p50 -0.2 ms).
constexpr double kLateWarpFlipAfterRefresh = 0.024;

// The last 64 values of something measured per frame, with order statistics.
class RunningSamples {
 public:
  void Add(double value) {
    values_[count_++ % values_.size()] = value;
  }
  int count() const {
    return count_;
  }
  // The `fraction` quantile (0.5: the median) of the values kept.
  double Quantile(double fraction) const {
    const int n = std::min<int>(count_, values_.size());
    if (n == 0) {
      return 0;
    }
    std::array<double, 64> sorted = values_;
    const int k = std::clamp(static_cast<int>(fraction * n), 0, n - 1);
    std::nth_element(sorted.begin(), sorted.begin() + k, sorted.begin() + n);
    return sorted[k];
  }

 private:
  std::array<double, 64> values_{};
  int count_ = 0;
};
// Smear taps per displayed frame, shared by all sub-frames of the shutter (see SmearTapLimit).
constexpr int kMotionBlurTapsPerShutter = 64;
constexpr int kMotionBlurMaxTaps = 48;
// With tearing, a sub-frame piece shorter than this many blur cells joins its neighbour instead
// of costing a full screen pass of its own (see MotionBlurTimeline::SetSliverCells). Elsewhere
// every piece keeps to its cell, so that each displayed frame gets the same temporal kernel.
constexpr double kMotionBlurTearingSliverCells = 0.25;
// Paced vsync: the blur takes the same number of taps every frame, moving or not. A tap is a
// full screen texture read (about 0.15ms on an M1 at 1080p), so with taps following the camera's
// speed a flick would suddenly make frames several milliseconds slower than the pacer planned
// for, and every one of them would miss its refresh. How many taps fit is measured: calibration
// frames (shown while the player isn't aiming) alternate one tap and kPacedBlurProbeTaps, and
// the taps that fit in what the lead leaves after the display's part are used until the next
// calibration (fewer straight away if the display's part grows).
constexpr int kPacedBlurInitialTaps = 2;
constexpr int kPacedBlurProbeTaps = 17;
// A drawable not reported shown after this long is taken as gone (see QueuedDrawables).
constexpr double kQueuedDrawableMaxAgeSeconds = 0.1;
// Every tap a frame takes is time added to the input lag (the lead covers it), so even with room
// for more: 8 taps blur a smear of 10 pixels a frame without gaps, and wider smears (fast flicks)
// with a fine grain that changes every frame.
constexpr int kPacedBlurMaxTaps = 8;
// The GPU takes a while to come up to speed after the scenario loads: only the calibration's
// last frames of each kind count.
constexpr size_t kPacedBlurProbeSamples = 12;
// Kept free in the lead when choosing from the measured GPU times: the CPU's part of a frame,
// the spread of GPU times, the pacer's hysteresis.
constexpr double kPacedBlurMarginSeconds = 0.00075;
constexpr double kPacedBlurCpuSeconds = 0.00015;
// Kept free when adjusting from the pacer's estimate of the frame cost (which has the CPU's part
// and the spread in it).
constexpr double kPacedBlurLiveMarginSeconds = 0.0004;

// The sRGB variant of an 8 bit format, or SDL_GPU_TEXTUREFORMAT_INVALID.
SDL_GPUTextureFormat SrgbVariant(SDL_GPUTextureFormat format) {
  switch (format) {
    case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM:
      return SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM:
      return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB;
    default:
      return SDL_GPU_TEXTUREFORMAT_INVALID;
  }
}

SDL_GPUShader* LoadShader(SDL_GPUDevice* device,
                          const std::filesystem::path& shader_dir,
                          const std::string& shader_name,
                          SDL_GPUShaderStage stage,
                          Uint32 uniform_buffer_count = 0,
                          Uint32 sampler_count = 0,
                          Uint32 storage_buffer_count = 0,
                          Uint32 storage_texture_count = 0) {
  const char* entrypoint;
  SDL_GPUShaderFormat backend_formats = SDL_GetGPUShaderFormats(device);
  SDL_GPUShaderFormat format = SDL_GPU_SHADERFORMAT_INVALID;

  std::string shader_extension;
  if (backend_formats & SDL_GPU_SHADERFORMAT_DXIL) {
    shader_extension = "dxil";
    format = SDL_GPU_SHADERFORMAT_DXIL;
    entrypoint = "main";
  } else if (backend_formats & SDL_GPU_SHADERFORMAT_SPIRV) {
    shader_extension = "spv";
    format = SDL_GPU_SHADERFORMAT_SPIRV;
    entrypoint = "main";
  } else if (backend_formats & SDL_GPU_SHADERFORMAT_MSL) {
    shader_extension = "msl";
    format = SDL_GPU_SHADERFORMAT_MSL;
    entrypoint = "main0";
  } else {
    Logger::get()->warn("Unrecognized backend shader format!");
    return nullptr;
  }

  std::filesystem::path shader_path =
      shader_dir / std::format("{}.{}", shader_name, shader_extension);
  std::string filename = shader_path.string();

  size_t code_size;
  void* code = SDL_LoadFile(filename.c_str(), &code_size);
  if (code == nullptr) {
    Logger::get()->error("Unable to load shader {}, SDL_GetError(): {}", filename, SDL_GetError());
    return nullptr;
  }

  SDL_GPUShaderCreateInfo shader_info;
  shader_info.code_size = code_size;
  shader_info.code = (Uint8*)code;
  shader_info.entrypoint = entrypoint;
  shader_info.format = format;
  shader_info.stage = stage;
  shader_info.num_samplers = sampler_count;
  shader_info.num_uniform_buffers = uniform_buffer_count;
  shader_info.num_storage_textures = storage_texture_count;
  shader_info.num_storage_buffers = storage_buffer_count;

  SDL_GPUShader* shader = SDL_CreateGPUShader(device, &shader_info);

  if (shader == nullptr) {
    Logger::get()->error("ERROR: SDL_CreateGPUShader failed: {}", SDL_GetError());
    SDL_free(code);
    return nullptr;
  }
  SDL_free(code);
  return shader;
}

class RendererImpl : public Renderer {
 public:
  RendererImpl(const std::vector<std::filesystem::path>& texture_dirs,
               SDL_GPUSampleCount msaa_sample_count,
               SDL_GPUDevice* device,
               SDL_Window* sdl_window)
      : device_(device),
        sdl_window_(sdl_window),
        msaa_sample_count_(msaa_sample_count),
        texture_manager_(texture_dirs, device) {}

  ~RendererImpl() override {
    Cleanup();
  }

  void Cleanup() override {
    DumpPacerTrace();
    ReleasePendingTextures();
    for (const FrameFence& f : frame_fences_) {
      SDL_ReleaseGPUFence(device_, f.fence);
    }
    frame_fences_.clear();
    if (accumulate_fence_ != nullptr) {
      SDL_ReleaseGPUFence(device_, accumulate_fence_);
      accumulate_fence_ = nullptr;
    }
    CleanupShaders();
    if (solid_color_pipeline_ != nullptr) {
      SDL_ReleaseGPUGraphicsPipeline(device_, solid_color_pipeline_);
      solid_color_pipeline_ = nullptr;
    }
    if (texture_quad_pipeline_ != nullptr) {
      SDL_ReleaseGPUGraphicsPipeline(device_, texture_quad_pipeline_);
      texture_quad_pipeline_ = nullptr;
    }
    if (imgui_depth_pipeline_ != nullptr) {
      SDL_ReleaseGPUGraphicsPipeline(device_, imgui_depth_pipeline_);
      imgui_depth_pipeline_ = nullptr;
    }
    if (packed_vertex_buffer_ != nullptr) {
      SDL_ReleaseGPUBuffer(device_, packed_vertex_buffer_);
      packed_vertex_buffer_ = nullptr;
    }
    if (packed_textured_vertex_buffer_ != nullptr) {
      SDL_ReleaseGPUBuffer(device_, packed_textured_vertex_buffer_);
      packed_textured_vertex_buffer_ = nullptr;
    }
    if (solid_color_instance_buffer_ != nullptr) {
      SDL_ReleaseGPUBuffer(device_, solid_color_instance_buffer_);
      solid_color_instance_buffer_ = nullptr;
    }
    if (solid_color_instance_transfer_buffer_ != nullptr) {
      SDL_ReleaseGPUTransferBuffer(device_, solid_color_instance_transfer_buffer_);
      solid_color_instance_transfer_buffer_ = nullptr;
    }
    if (depth_texture_ != nullptr) {
      SDL_ReleaseGPUTexture(device_, depth_texture_);
      depth_texture_ = nullptr;
    }
    if (msaa_render_texture_ != nullptr) {
      SDL_ReleaseGPUTexture(device_, msaa_render_texture_);
      msaa_render_texture_ = nullptr;
    }
    ReleaseMotionBlurTargets();
    ReleaseMotionBlurPipelines();
    if (gaussian_blur_pipeline_ != nullptr) {
      SDL_ReleaseGPUGraphicsPipeline(device_, gaussian_blur_pipeline_);
      gaussian_blur_pipeline_ = nullptr;
    }
    if (gaussian_blur_sampler_ != nullptr) {
      SDL_ReleaseGPUSampler(device_, gaussian_blur_sampler_);
      gaussian_blur_sampler_ = nullptr;
    }
    texture_manager_.clear();
  }

  void CleanupShaders() {
    if (solid_color_instanced_vertex_shader_ != nullptr) {
      SDL_ReleaseGPUShader(device_, solid_color_instanced_vertex_shader_);
      solid_color_instanced_vertex_shader_ = nullptr;
    }
    if (solid_color_instanced_fragment_shader_ != nullptr) {
      SDL_ReleaseGPUShader(device_, solid_color_instanced_fragment_shader_);
      solid_color_instanced_fragment_shader_ = nullptr;
    }
    if (position_and_tex_coord_vertex_shader_ != nullptr) {
      SDL_ReleaseGPUShader(device_, position_and_tex_coord_vertex_shader_);
      position_and_tex_coord_vertex_shader_ = nullptr;
    }
    if (texture_fragment_shader_ != nullptr) {
      SDL_ReleaseGPUShader(device_, texture_fragment_shader_);
      texture_fragment_shader_ = nullptr;
    }
    for (SDL_GPUShader** shader :
         {&motion_blur_accumulate_shader_,
          &motion_blur_composite_shader_,
          &motion_blur_composite_live_shader_,
          &late_warp_shader_,
          &gaussian_blur_shader_}) {
      if (*shader != nullptr) {
        SDL_ReleaseGPUShader(device_, *shader);
        *shader = nullptr;
      }
    }
  }

  bool Initialize(const std::filesystem::path& shader_dir) {
    solid_color_instanced_vertex_shader_ = LoadShader(
        device_, shader_dir, "solid_color_instanced.vert", SDL_GPU_SHADERSTAGE_VERTEX, 1, 0, 1);
    solid_color_instanced_fragment_shader_ =
        LoadShader(device_, shader_dir, "solid_color_instanced.frag", SDL_GPU_SHADERSTAGE_FRAGMENT);
    texture_fragment_shader_ =
        LoadShader(device_, shader_dir, "texture.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    motion_blur_accumulate_shader_ = LoadShader(
        device_, shader_dir, "motion_blur_accumulate.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 2);
    motion_blur_composite_shader_ = LoadShader(device_,
                                               shader_dir,
                                               "motion_blur_composite.frag",
                                               SDL_GPU_SHADERSTAGE_FRAGMENT,
                                               1,
                                               MotionBlurTimeline::kNumSlots);
    motion_blur_composite_live_shader_ = LoadShader(device_,
                                                    shader_dir,
                                                    "motion_blur_composite_live.frag",
                                                    SDL_GPU_SHADERSTAGE_FRAGMENT,
                                                    1,
                                                    MotionBlurTimeline::kNumSlots + 2);
    late_warp_shader_ =
        LoadShader(device_, shader_dir, "late_warp.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    position_and_tex_coord_vertex_shader_ = LoadShader(
        device_, shader_dir, "position_and_texture_coord.vert", SDL_GPU_SHADERSTAGE_VERTEX, 1);
    gaussian_blur_shader_ = LoadShader(
        device_, shader_dir, "gaussian_blur.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);

    if (!CreateTextureQuadPipeline()) {
      return false;
    }
    if (!CreateMotionBlurPipelines()) {
      return false;
    }
    CreateGaussianBlurPipeline();
    if (!CreateSolidColorPipeline()) {
      return false;
    }

    SDL_GPUCommandBuffer* upload_command_buffer = SDL_AcquireGPUCommandBuffer(device_);
    SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(upload_command_buffer);

    std::vector<VertexAndTexCoord> cylinder_wall_vertices = GenerateCylinderWallVertices(400);
    num_cylinder_wall_vertices_ = cylinder_wall_vertices.size();

    std::vector<VertexAndTexCoord> quad_vertices = GenerateQuadVertices();
    assert(quad_vertices.size() == kQuadNumVertices && "kQuadNumVertices is not correct");

    SDL_GPUTransferBuffer* packed_transfer_buffer =
        CreatePackedGeometryVertexBuffer(quad_vertices, cylinder_wall_vertices, copy_pass);
    SDL_GPUTransferBuffer* packed_textured_transfer_buffer =
        CreatePackedTexturedGeometryVertexBuffer(quad_vertices, cylinder_wall_vertices, copy_pass);

    {
      u32 instance_buffer_size = sizeof(SolidColorInstanceData) * kMaxSolidColorInstances;
      SDL_GPUBufferCreateInfo buffer_info{};
      buffer_info.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
      buffer_info.size = instance_buffer_size;
      solid_color_instance_buffer_ = SDL_CreateGPUBuffer(device_, &buffer_info);

      SDL_GPUTransferBufferCreateInfo transfer_info{};
      transfer_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
      transfer_info.size = instance_buffer_size;
      solid_color_instance_transfer_buffer_ = SDL_CreateGPUTransferBuffer(device_, &transfer_info);
    }

    SDL_EndGPUCopyPass(copy_pass);
    SDL_SubmitGPUCommandBuffer(upload_command_buffer);
    SDL_ReleaseGPUTransferBuffer(device_, packed_transfer_buffer);
    SDL_ReleaseGPUTransferBuffer(device_, packed_textured_transfer_buffer);

    CleanupShaders();
    return true;
  }

  void DrawScenario(const glm::mat4& projection,
                    const Room& room,
                    ShotType::TypeCase shot_type,
                    const Theme& theme,
                    const HealthBarSettings& health_bar,
                    const std::vector<Target>& targets,
                    const LookAtInfo& look_at,
                    RenderContext* ctx,
                    bool leave_open_for_ui = false) {
    const Stopwatch& stopwatch = *ctx->stopwatch;
    FrameTimes* times = ctx->times;
    // Into the blur's scene targets: those have the guard band around the screen.
    const bool to_scene_targets = motion_blur_active_ && offscreen_ == nullptr;
    const glm::mat4 view_projection =
        (to_scene_targets ? SceneProjection(projection) : projection) * look_at.transform;

    times->build_draw_data.start = stopwatch.GetElapsedMicros();
    draw_data_.Clear();
    GetDrawDataForScenario(view_projection,
                           room,
                           shot_type == ShotType::kTrackingProximity,
                           theme,
                           health_bar,
                           targets,
                           look_at,
                           texture_manager_,
                           &draw_data_);
    times->build_draw_data.end = stopwatch.GetElapsedMicros();

    SolidColorInstances solid_color_instances;
    UploadSolidColorInstanceData(draw_data_, &solid_color_instances, times, stopwatch, ctx);

    // Setup and start a render pass
    SDL_GPUColorTargetInfo target_info = {};
    target_info.clear_color = SDL_FColor{0, 0, 0, 1.0};
    target_info.load_op = SDL_GPU_LOADOP_CLEAR;
    target_info.texture = msaa_sample_count_ == SDL_GPU_SAMPLECOUNT_1
                              ? (motion_blur_active_ ? scene_texture_ : ctx->swapchain_texture)
                              : msaa_render_texture_;
    target_info.store_op = SDL_GPU_STOREOP_STORE;
    if (motion_blur_active_ && msaa_sample_count_ != SDL_GPU_SAMPLECOUNT_1) {
      target_info.resolve_texture = scene_texture_;
      target_info.store_op = SDL_GPU_STOREOP_RESOLVE;
    }
    SDL_GPUTexture* depth_texture = depth_texture_;
    if (to_scene_targets && scene_guard_ > 0) {
      if (msaa_sample_count_ != SDL_GPU_SAMPLECOUNT_1) {
        target_info.texture = scene_msaa_texture_;
      }
      depth_texture = scene_depth_texture_;
    }
    if (offscreen_ != nullptr) {
      if (offscreen_->msaa != nullptr) {
        target_info.texture = offscreen_->msaa;
        target_info.resolve_texture = offscreen_->color;
        target_info.store_op = SDL_GPU_STOREOP_RESOLVE;
      } else {
        target_info.texture = offscreen_->color;
        target_info.resolve_texture = nullptr;
        target_info.store_op = SDL_GPU_STOREOP_STORE;
      }
      depth_texture = offscreen_->depth;
    }
    // Without blur the UI is drawn in this same pass (FinishRender), so the frame is resolved
    // into the swapchain when it ends and the MSAA samples never go out to memory and back.
    const bool open_for_ui = leave_open_for_ui && !motion_blur_active_ && offscreen_ == nullptr &&
                             ImGuiDepthPipeline() != nullptr;
    if (open_for_ui && msaa_sample_count_ != SDL_GPU_SAMPLECOUNT_1) {
      target_info.resolve_texture = ctx->swapchain_texture;
      target_info.store_op = SDL_GPU_STOREOP_RESOLVE;
    }
    target_info.mip_level = 0;
    target_info.layer_or_depth_plane = 0;
    target_info.cycle = true;

    SDL_GPUDepthStencilTargetInfo depth_stencil_target_info = {};
    depth_stencil_target_info.texture = depth_texture;
    depth_stencil_target_info.cycle = true;
    depth_stencil_target_info.clear_depth = 1;
    depth_stencil_target_info.clear_stencil = 0;
    // Depth is only needed within this pass: never written out to memory.
    depth_stencil_target_info.load_op = SDL_GPU_LOADOP_CLEAR;
    depth_stencil_target_info.store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth_stencil_target_info.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    depth_stencil_target_info.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;

    times->begin_render_pass = stopwatch.GetElapsedMicros();
    ctx->render_pass =
        SDL_BeginGPURenderPass(ctx->command_buffer, &target_info, 1, &depth_stencil_target_info);

    times->render_draw_data.start = stopwatch.GetElapsedMicros();
    RenderDrawData(draw_data_, solid_color_instances, ctx);
    times->render_draw_data.end = stopwatch.GetElapsedMicros();

    times->end_render_pass = stopwatch.GetElapsedMicros();
    if (open_for_ui) {
      ctx->render_pass_has_depth = true;
      return;
    }
    SDL_EndGPURenderPass(ctx->render_pass);
    ctx->render_pass = nullptr;
  }

  // The UI pipeline for the scene's pass (which has the depth target), made on first use.
  SDL_GPUGraphicsPipeline* ImGuiDepthPipeline() {
    if (imgui_depth_pipeline_ == nullptr && !imgui_depth_pipeline_failed_) {
      imgui_depth_pipeline_ =
          ImGui_ImplSDLGPU3_CreatePipelineForDepthTarget(SDL_GPU_TEXTUREFORMAT_D32_FLOAT);
      if (imgui_depth_pipeline_ == nullptr) {
        imgui_depth_pipeline_failed_ = true;
        Logger::get()->warn("No UI pipeline for the scene pass, drawing the UI in its own: {}",
                            SDL_GetError());
      }
    }
    return imgui_depth_pipeline_;
  }

  void RenderImGui(std::optional<ImVec4> explicit_clear_color) override {
    // Any frame without the scene breaks the motion history.
    ResetMotionBlurHistory();
    if (!ShouldPresentFrame()) {
      // Not this frame's turn to be shown: close the UI frame and wait for the refresh.
      ImGui::Render();
      return;
    }
    ImVec4 clear_color;
    if (explicit_clear_color) {
      clear_color = *explicit_clear_color;
    } else {
      ImGuiStyle& style = ImGui::GetStyle();
      clear_color = style.Colors[ImGuiCol_WindowBg];
    }
    ImGui::Render();
    ImDrawData* draw_data = ImGui::GetDrawData();
    ImGui::SnapTextToDevicePixels(draw_data);
    const bool is_minimized =
        (draw_data->DisplaySize.x <= 0.0f || draw_data->DisplaySize.y <= 0.0f);
    if (!pending_ui_capture_.empty() && !is_minimized) {
      CaptureUi(draw_data, clear_color, pending_ui_capture_);
      pending_ui_capture_.clear();
    }
    if (headless_) {
      // No drawable for a hidden window: just keep the UI's GPU work flowing.
      ReleasePendingTextures();
      SDL_Delay(4);
      return;
    }

    SDL_GPUCommandBuffer* command_buffer = SDL_AcquireGPUCommandBuffer(device_);

    SDL_GPUTexture* swapchain_texture = nullptr;
    Uint32 width = 0;
    Uint32 height = 0;
    SDL_WaitAndAcquireGPUSwapchainTexture(
        command_buffer, sdl_window_, &swapchain_texture, &width, &height);

    if (swapchain_texture != nullptr && !is_minimized && EnsureRenderTargets(width, height)) {
      // This is mandatory: call ImGui_ImplSDLGPU3_PrepareDrawData() to upload the vertex/index
      // buffer!
      ImGui_ImplSDLGPU3_PrepareDrawData(draw_data, command_buffer);

      // Setup and start a render pass
      SDL_GPUColorTargetInfo target_info = {};
      target_info.clear_color =
          SDL_FColor{clear_color.x, clear_color.y, clear_color.z, clear_color.w};
      target_info.load_op = SDL_GPU_LOADOP_CLEAR;
      if (msaa_sample_count_ == SDL_GPU_SAMPLECOUNT_1) {
        target_info.texture = swapchain_texture;
        target_info.store_op = SDL_GPU_STOREOP_STORE;
      } else {
        target_info.texture = msaa_render_texture_;
        target_info.resolve_texture = swapchain_texture;
        target_info.store_op = SDL_GPU_STOREOP_RESOLVE;
      }
      target_info.mip_level = 0;
      target_info.layer_or_depth_plane = 0;
      target_info.cycle = false;
      SDL_GPURenderPass* render_pass =
          SDL_BeginGPURenderPass(command_buffer, &target_info, 1, nullptr);

      // Render ImGui
      ImGui_ImplSDLGPU3_RenderDrawData(draw_data, command_buffer, render_pass);

      SDL_EndGPURenderPass(render_pass);
    }

    // Submit the command buffer
    SDL_SubmitGPUCommandBuffer(command_buffer);
    ReleasePendingTextures();
    if (swapchain_texture != nullptr) {
      OnFramePresented();
    }
  }

  SDL_GPUTexture* RenderScenarioOffscreen(OffscreenTarget* target,
                                          u32 width,
                                          u32 height,
                                          const glm::mat4& projection,
                                          const Room& room,
                                          ShotType::TypeCase shot_type,
                                          const Theme& theme,
                                          const HealthBarSettings& health_bar,
                                          const std::vector<Target>& targets,
                                          const LookAtInfo& look_at) override {
    if (!EnsureOffscreenTarget(target, width, height)) {
      return nullptr;
    }
    RenderContext ctx;
    ctx.command_buffer = SDL_AcquireGPUCommandBuffer(device_);
    if (ctx.command_buffer == nullptr) {
      return nullptr;
    }
    // The window's motion blur state is left alone: offscreen scenes are drawn plainly.
    bool motion_blur_active = motion_blur_active_;
    motion_blur_active_ = false;
    offscreen_ = target;
    DrawScenario(projection, room, shot_type, theme, health_bar, targets, look_at, &ctx);
    offscreen_ = nullptr;
    motion_blur_active_ = motion_blur_active;
    SDL_SubmitGPUCommandBuffer(ctx.command_buffer);
    return target->color;
  }

  void ReleaseOffscreenTarget(OffscreenTarget* target) override {
    // The frame being built may still show it: release once that frame is submitted.
    for (SDL_GPUTexture** texture : {&target->color, &target->msaa, &target->depth}) {
      if (*texture != nullptr) {
        pending_texture_releases_.push_back(*texture);
        *texture = nullptr;
      }
    }
    target->width = 0;
    target->height = 0;
    target->sample_count = 0;
  }

  SDL_GPUTexture* BlurTexture(SDL_GPUTexture* source,
                              u32 width,
                              u32 height,
                              float sigma_pixels,
                              BlurTarget* target) override {
    if (gaussian_blur_pipeline_ == nullptr || source == nullptr || width == 0 || height == 0) {
      return nullptr;
    }
    u32 w = std::max<u32>(1, width / 2);
    u32 h = std::max<u32>(1, height / 2);
    if (target->a == nullptr || target->width != w || target->height != h) {
      ReleaseBlurTarget(target);
      SDL_GPUTextureCreateInfo info{};
      info.type = SDL_GPU_TEXTURETYPE_2D;
      info.width = w;
      info.height = h;
      info.layer_count_or_depth = 1;
      info.num_levels = 1;
      info.format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
      info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
      info.sample_count = SDL_GPU_SAMPLECOUNT_1;
      target->a = SDL_CreateGPUTexture(device_, &info);
      target->b = SDL_CreateGPUTexture(device_, &info);
      if (target->a == nullptr || target->b == nullptr) {
        ReleaseBlurTarget(target);
        return nullptr;
      }
      target->width = w;
      target->height = h;
    }
    SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(device_);
    if (cb == nullptr) {
      return nullptr;
    }
    // Half size first: half the work, and the downsample is itself a little blur.
    SDL_GPUBlitInfo blit{};
    blit.source.texture = source;
    blit.source.w = width;
    blit.source.h = height;
    blit.destination.texture = target->a;
    blit.destination.w = w;
    blit.destination.h = h;
    blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
    blit.filter = SDL_GPU_FILTER_LINEAR;
    SDL_BlitGPUTexture(cb, &blit);

    SDL_GPUBufferBinding vertex_binding{};
    vertex_binding.buffer = packed_textured_vertex_buffer_;
    TexScaleAndTransform quad{};
    quad.tex_scale = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    quad.transform = glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 2.0f, 1.0f)) *
                     glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1, 0, 0));
    // Twelve taps each side reach about 2.4 sigma: wider blurs space the taps out.
    float sigma = std::max(0.5f, sigma_pixels * 0.5f);
    float spacing = std::max(1.0f, sigma / 5.0f);
    auto pass = [&](SDL_GPUTexture* from, SDL_GPUTexture* to, glm::vec2 direction) {
      SDL_GPUColorTargetInfo color{};
      color.texture = to;
      color.load_op = SDL_GPU_LOADOP_DONT_CARE;
      color.store_op = SDL_GPU_STOREOP_STORE;
      SDL_GPURenderPass* render_pass = SDL_BeginGPURenderPass(cb, &color, 1, nullptr);
      SDL_BindGPUGraphicsPipeline(render_pass, gaussian_blur_pipeline_);
      SDL_BindGPUVertexBuffers(render_pass, 0, &vertex_binding, 1);
      SDL_PushGPUVertexUniformData(cb, 0, &quad, sizeof(quad));
      struct {
        glm::vec4 direction;
        glm::vec4 size;
      } uniforms;
      uniforms.direction = glm::vec4(direction.x * spacing / w, direction.y * spacing / h,
                                     sigma / spacing, 0.0f);
      uniforms.size = glm::vec4(1.0f / w, 1.0f / h, (float)w, (float)h);
      SDL_PushGPUFragmentUniformData(cb, 0, &uniforms, sizeof(uniforms));
      SDL_GPUTextureSamplerBinding binding{};
      binding.texture = from;
      binding.sampler = gaussian_blur_sampler_;
      SDL_BindGPUFragmentSamplers(render_pass, 0, &binding, 1);
      SDL_DrawGPUPrimitives(render_pass, kQuadNumVertices, 1, textured_quad_vertices_offset_, 0);
      SDL_EndGPURenderPass(render_pass);
    };
    pass(target->a, target->b, glm::vec2(1, 0));
    pass(target->b, target->a, glm::vec2(0, 1));
    SDL_SubmitGPUCommandBuffer(cb);
    return target->a;
  }

  void ReleaseBlurTarget(BlurTarget* target) override {
    for (SDL_GPUTexture** texture : {&target->a, &target->b}) {
      if (*texture != nullptr) {
        pending_texture_releases_.push_back(*texture);
        *texture = nullptr;
      }
    }
    target->width = 0;
    target->height = 0;
  }

  void CreateGaussianBlurPipeline() {
    if (gaussian_blur_shader_ == nullptr || position_and_tex_coord_vertex_shader_ == nullptr) {
      Logger::get()->warn("Blur shader unavailable: menu backgrounds are drawn unblurred.");
      return;
    }
    SDL_GPUVertexBufferDescription vertex_buffer{};
    vertex_buffer.slot = 0;
    vertex_buffer.pitch = sizeof(VertexAndTexCoord);
    vertex_buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    SDL_GPUVertexAttribute attributes[2]{};
    attributes[0].location = 0;
    attributes[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    attributes[1].location = 1;
    attributes[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
    attributes[1].offset = sizeof(float) * 3;
    SDL_GPUColorTargetDescription color_target{};
    color_target.format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.target_info.num_color_targets = 1;
    info.target_info.color_target_descriptions = &color_target;
    info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.vertex_shader = position_and_tex_coord_vertex_shader_;
    info.fragment_shader = gaussian_blur_shader_;
    info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    info.vertex_input_state.num_vertex_buffers = 1;
    info.vertex_input_state.vertex_buffer_descriptions = &vertex_buffer;
    info.vertex_input_state.num_vertex_attributes = 2;
    info.vertex_input_state.vertex_attributes = attributes;
    gaussian_blur_pipeline_ = SDL_CreateGPUGraphicsPipeline(device_, &info);
    SDL_GPUSamplerCreateInfo sampler{};
    sampler.min_filter = SDL_GPU_FILTER_LINEAR;
    sampler.mag_filter = SDL_GPU_FILTER_LINEAR;
    sampler.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sampler.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    gaussian_blur_sampler_ = SDL_CreateGPUSampler(device_, &sampler);
    if (gaussian_blur_pipeline_ == nullptr || gaussian_blur_sampler_ == nullptr) {
      Logger::get()->error("Unable to create the blur pipeline: {}", SDL_GetError());
      if (gaussian_blur_pipeline_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, gaussian_blur_pipeline_);
        gaussian_blur_pipeline_ = nullptr;
      }
    }
  }

  SDL_GPUTexture* CopyOffscreenImage(const OffscreenTarget& target) override {
    if (target.color == nullptr || target.width == 0 || target.height == 0) {
      return nullptr;
    }
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.width = target.width;
    info.height = target.height;
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    info.format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
    // Blitting needs a colour target as the destination.
    info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    SDL_GPUTexture* copy = SDL_CreateGPUTexture(device_, &info);
    if (copy == nullptr) {
      return nullptr;
    }
    SDL_GPUCommandBuffer* command_buffer = SDL_AcquireGPUCommandBuffer(device_);
    if (command_buffer == nullptr) {
      SDL_ReleaseGPUTexture(device_, copy);
      return nullptr;
    }
    SDL_GPUBlitInfo blit{};
    blit.source.texture = target.color;
    blit.source.w = target.width;
    blit.source.h = target.height;
    blit.destination.texture = copy;
    blit.destination.w = target.width;
    blit.destination.h = target.height;
    blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
    blit.filter = SDL_GPU_FILTER_NEAREST;
    SDL_BlitGPUTexture(command_buffer, &blit);
    SDL_SubmitGPUCommandBuffer(command_buffer);
    return copy;
  }

  void SetHeadless(bool headless) override {
    headless_ = headless;
  }

  void RequestUiCapture(const std::string& png_path) override {
    pending_ui_capture_ = png_path;
  }
  bool HasPendingUiCapture() const override {
    return !pending_ui_capture_.empty();
  }

  void CaptureUi(ImDrawData* draw_data,
                 const ImVec4& clear_color,
                 const std::string& path,
                 SDL_GPUTexture* background = nullptr,
                 u32 background_width = 0,
                 u32 background_height = 0) {
    u32 width = (u32)std::round(draw_data->DisplaySize.x * draw_data->FramebufferScale.x);
    u32 height = (u32)std::round(draw_data->DisplaySize.y * draw_data->FramebufferScale.y);
    if (width == 0 || height == 0) {
      return;
    }
    SDL_GPUTextureFormat format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
    auto create = [&](SDL_GPUTextureUsageFlags usage, SDL_GPUSampleCount samples) {
      SDL_GPUTextureCreateInfo info{};
      info.type = SDL_GPU_TEXTURETYPE_2D;
      info.width = width;
      info.height = height;
      info.layer_count_or_depth = 1;
      info.num_levels = 1;
      info.format = format;
      info.usage = usage;
      info.sample_count = samples;
      return SDL_CreateGPUTexture(device_, &info);
    };
    SDL_GPUTexture* color =
        create(SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, SDL_GPU_SAMPLECOUNT_1);
    // A background (the scene) is copied in first, which needs a single sampled target.
    SDL_GPUSampleCount samples = background != nullptr ? SDL_GPU_SAMPLECOUNT_1 : msaa_sample_count_;
    SDL_GPUTexture* msaa = samples == SDL_GPU_SAMPLECOUNT_1
                               ? nullptr
                               : create(SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, samples);
    SDL_GPUTransferBufferCreateInfo tinfo{};
    tinfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    tinfo.size = width * height * 4;
    SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device_, &tinfo);
    SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(device_);
    if (color == nullptr || transfer == nullptr || cb == nullptr ||
        (samples != SDL_GPU_SAMPLECOUNT_1 && msaa == nullptr)) {
      Logger::get()->error("UI capture failed: {}", SDL_GetError());
      return;
    }
    if (background != nullptr) {
      SDL_GPUBlitInfo blit{};
      blit.source.texture = background;
      blit.source.w = background_width;
      blit.source.h = background_height;
      blit.destination.texture = color;
      blit.destination.w = width;
      blit.destination.h = height;
      blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
      blit.filter = SDL_GPU_FILTER_LINEAR;
      SDL_BlitGPUTexture(cb, &blit);
    }
    ImGui_ImplSDLGPU3_PrepareDrawData(draw_data, cb);
    SDL_GPUColorTargetInfo target{};
    target.clear_color = SDL_FColor{clear_color.x, clear_color.y, clear_color.z, 1.0f};
    target.load_op = background != nullptr ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
    if (msaa == nullptr) {
      target.texture = color;
      target.store_op = SDL_GPU_STOREOP_STORE;
    } else {
      target.texture = msaa;
      target.resolve_texture = color;
      target.store_op = SDL_GPU_STOREOP_RESOLVE;
    }
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cb, &target, 1, nullptr);
    ImGui_ImplSDLGPU3_RenderDrawData(draw_data, cb, pass);
    SDL_EndGPURenderPass(pass);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cb);
    SDL_GPUTextureRegion region{};
    region.texture = color;
    region.w = width;
    region.h = height;
    region.d = 1;
    SDL_GPUTextureTransferInfo dst{};
    dst.transfer_buffer = transfer;
    dst.pixels_per_row = width;
    dst.rows_per_layer = height;
    SDL_DownloadFromGPUTexture(copy, &region, &dst);
    SDL_EndGPUCopyPass(copy);
    SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
    if (fence != nullptr) {
      SDL_WaitForGPUFences(device_, true, &fence, 1);
      SDL_ReleaseGPUFence(device_, fence);
    }
    const u8* pixels = static_cast<const u8*>(SDL_MapGPUTransferBuffer(device_, transfer, false));
    if (pixels != nullptr) {
      bool bgra = format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM ||
                  format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
      std::vector<u8> rgb(width * height * 3);
      for (u32 i = 0; i < width * height; ++i) {
        rgb[i * 3 + 0] = pixels[i * 4 + (bgra ? 2 : 0)];
        rgb[i * 3 + 1] = pixels[i * 4 + 1];
        rgb[i * 3 + 2] = pixels[i * 4 + (bgra ? 0 : 2)];
      }
      SDL_UnmapGPUTransferBuffer(device_, transfer);
      size_t png_size = 0;
      void* png = tdefl_write_image_to_png_file_in_memory_ex(
          rgb.data(), (int)width, (int)height, 3, &png_size, 6, false);
      if (png != nullptr) {
        SDL_IOStream* io = SDL_IOFromFile(path.c_str(), "wb");
        if (io != nullptr) {
          SDL_WriteIO(io, png, png_size);
          SDL_CloseIO(io);
        }
        mz_free(png);
      }
    }
    SDL_ReleaseGPUTransferBuffer(device_, transfer);
    SDL_ReleaseGPUTexture(device_, color);
    if (msaa != nullptr) {
      SDL_ReleaseGPUTexture(device_, msaa);
    }
  }

  void ReleaseTexture(SDL_GPUTexture* texture) override {
    if (texture != nullptr) {
      pending_texture_releases_.push_back(texture);
    }
  }

  void SetPacedPresentation(bool paced, bool synced, bool composited) override {
    // With vsync, drawables report when they are shown, so the pacer knows how many are queued.
    // Unsynced, that tells how long frames take to reach the screen (see GetFrameGrid).
    SetPresentTimingEnabled(InstallPresentTimingHook());
    synced_ = synced;
    if (paced) {
      if (!paced_) {
        // Paced again (a scenario starts): the display may have changed since it was measured.
        pacer_.Recalibrate();
      }
    }
    pacer_.set_recording(std::getenv("GYAR_PACER_TRACE") != nullptr);
    pacer_.set_sweep_forever(std::getenv("GYAR_PACER_SWEEP") != nullptr);
    paced_ = paced;
    tearing_ = !synced && !composited;
    scanline_sync_ = false;
    present_granted_ = false;
    drawable_rate_limit_.Reset();
    flip_latency_count_ = 0;
  }

  bool IsPacedPresentation() const override {
    return paced_;
  }

  void SetScanlineSync(bool enabled) override {
    scanline_sync_ = enabled && tearing_;
  }

  bool IsScanlineSync() const override {
    return scanline_sync_;
  }

  void SetFrameCadence(int frames_per_refresh) override {
    frame_cadence_ = frames_per_refresh;
  }

  int MaxFramesPerRefresh() const override {
    return paced_ || synced_ ? 0 : drawable_rate_limit_.limit();
  }

  void SetPacerCalibrationAllowed(bool allowed) override {
    pacer_.set_calibration_allowed(allowed);
    calibration_allowed_ = allowed;
  }

  bool IsCalibratingPacer() const override {
    return paced_ && !headless_ && pacer_.calibrating();
  }

  std::optional<FrameGrid> GetFrameGrid(double now) override {
    if (headless_ && headless_gpu_) {
      // Stands in for the pacer (see ShouldPresentFrame).
      std::optional<DisplayTiming> timing = GetDisplayTiming();
      if (!timing) {
        return std::nullopt;
      }
      return FrameGrid{timing->vsync_seconds, timing->period_seconds,
                       paced_ ? kHeadlessPacedMargin : kUnpacedLead};
    }
    if (paced_) {
      if (!pacer_.has_phase()) {
        return std::nullopt;
      }
      return FrameGrid{pacer_.NextRefresh(now), pacer_.period(), pacer_.lead()};
    }
    std::optional<DisplayTiming> timing = GetDisplayTiming();
    if (!timing) {
      return std::nullopt;
    }
    // Started this long before their slots, frames reach the screen in them: with tearing, the
    // tear lines then sit still with the crosshair halfway between two (RefreshLockedCadence).
    // (Composited, nothing tears, and when the compositor takes a frame says nothing about it.)
    double lead = tearing_ && flip_latency_count_ >= kFlipLatencySamples / 4
                      ? std::min(flip_latency_median_, 0.9 * timing->period_seconds)
                      : kUnpacedLead;
    if (late_warp_active_ && late_warp_scene_seconds_.count() >= 16 &&
        late_warp_flip_seconds_.count() >= 16) {
      // Late warped frames wait for their second camera read (RenderLateWarpedFrame), so their
      // start to screen time is whatever lead they are given: time it from its parts instead.
      lead = std::clamp(late_warp_scene_seconds_.Quantile(0.9) +
                            late_warp_flip_seconds_.Quantile(0.5) -
                            kLateWarpFlipAfterRefresh * timing->period_seconds,
                        0.0,
                        0.9 * timing->period_seconds);
    }
    last_grid_lead_ = lead;
    return FrameGrid{timing->vsync_seconds, timing->period_seconds, lead};
  }

  bool ShouldPresentFrame() override {
    if (headless_) {
      if (!headless_gpu_ || !paced_ || present_granted_) {
        return true;
      }
      // No drawables to time: present like the pacer would, a fixed margin before each refresh
      // of the display clock.
      std::optional<DisplayTiming> timing = GetDisplayTiming();
      if (!timing) {
        return true;
      }
      const double now = HostSeconds();
      const double period = timing->period_seconds;
      const double target =
          timing->vsync_seconds + (std::floor((now - timing->vsync_seconds) / period) + 1) * period;
      if (std::abs(target - headless_last_target_) < 0.5 * period ||
          now < target - kHeadlessPacedMargin) {
        return false;
      }
      headless_last_target_ = target;
      present_granted_ = true;
      return true;
    }
    if (!paced_) {
      return true;
    }
    if (present_granted_) {
      return true;
    }
    TakePresentedTimes();
    double now = HostSeconds();
    pacer_.SetRefreshRate(DisplayRefreshRate(static_cast<double>(SDL_GetTicksNS()) * 1e-9));
    present_granted_ = pacer_.TryBeginFrame(
        now, QueuedDrawables(std::max(kQueuedDrawableMaxAgeSeconds, 6 * pacer_.period())));
    return present_granted_;
  }

  void AccumulateScenario(const glm::mat4& projection,
                          const Room& room,
                          ShotType::TypeCase shot_type,
                          const Theme& theme,
                          const HealthBarSettings& health_bar,
                          const std::vector<Target>& targets,
                          const LookAtInfo& look_at,
                          float motion_blur) override {
    if (motion_blur <= 0.001f || !IsMotionBlurAvailable() || render_target_width_ == 0) {
      return;
    }
    // At most one sub-frame queued on the GPU, so the next present never waits behind a backlog.
    if (accumulate_fence_ != nullptr) {
      if (!SDL_QueryGPUFence(device_, accumulate_fence_)) {
        return;
      }
      SDL_ReleaseGPUFence(device_, accumulate_fence_);
      accumulate_fence_ = nullptr;
    }
    if (!EnsureMotionBlurTargets()) {
      return;
    }
    motion_blur_active_ = true;
    RenderContext ctx;
    ctx.command_buffer = SDL_AcquireGPUCommandBuffer(device_);
    if (ctx.command_buffer == nullptr) {
      return;
    }
    AccumulateDeferredBlurPieces(&ctx);
    DrawScenario(projection, room, shot_type, theme, health_bar, targets, look_at, &ctx);
    RenderMotionBlurPasses(&ctx, motion_blur, projection, look_at, /*composite=*/false);
    accumulate_fence_ = SDL_SubmitGPUCommandBufferAndAcquireFence(ctx.command_buffer);
  }

  // Bookkeeping after a frame went to the display queue.
  void OnFramePresented() {
    if (headless_) {
      present_granted_ = false;
      return;
    }
    if (!paced_) {
      if (synced_) {
        // Plain vsync (the menu): the display times still give the pacer the refresh phase.
        TakePresentedTimes();
      } else {
        // Unsynced, drawables are shown as soon as they are done, off the refresh grid.
        presented_scratch_.clear();
        TakePresentedDrawables(&presented_scratch_);
        NoteFlipLatencies();
      }
      RecordUnpacedPresents();
      return;
    }
    pacer_.OnPresent(HostSeconds(), LastAcquiredDrawableId());
    present_granted_ = false;
  }

  // With GYAR_PACER_TRACE=<csv path>: every paced frame's timing, written at exit. With
  // GYAR_PRESENT_TRACE=<csv path>, every unpaced frame's.
  void DumpTraces() override {
    DumpPacerTrace();
    DumpUnpacedTrace();
  }

  // GYAR_PRESENT_TRACE: when the display showed the unpaced frames (in presented_scratch_).
  void RecordUnpacedPresents() {
    if (!unpaced_trace_) {
      return;
    }
    for (const PresentedDrawable& p : presented_scratch_) {
      // Recent frames are at the back.
      for (size_t i = unpaced_records_.size(); i-- > 0 && i + 64 > unpaced_records_.size();) {
        if (unpaced_records_[i].drawable == p.id) {
          unpaced_records_[i].presented = p.presented_seconds;
          unpaced_records_[i].reported = p.reported_seconds;
          break;
        }
      }
    }
  }

  void DumpUnpacedTrace() {
    const char* path = std::getenv("GYAR_PRESENT_TRACE");
    if (path == nullptr || unpaced_records_.empty()) {
      return;
    }
    FILE* f = std::fopen(path, "w");
    if (f == nullptr) {
      return;
    }
    std::fprintf(f, "begin,acquired,latched,submit,presented,reported,queued,vsync,period\n");
    for (const UnpacedFrame& r : unpaced_records_) {
      std::fprintf(f, "%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%d,%.6f,%.7f\n", r.begin, r.acquired,
                   r.latched, r.submit, r.presented, r.reported, r.queued, r.vsync, r.period);
    }
    std::fclose(f);
    unpaced_records_.clear();
  }

  void DumpPacerTrace() {
    const char* path = std::getenv("GYAR_PACER_TRACE");
    if (path == nullptr || pacer_.records().empty()) {
      return;
    }
    FILE* f = std::fopen(path, "w");
    if (f == nullptr) {
      return;
    }
    std::fprintf(f,
                 "begin,target,submit,gpu_done,shown,drawable_wait,lead,display,cost,"
                 "calibration,off_schedule,reported,queued\n");
    for (const FramePacer::FrameRecord& r : pacer_.records()) {
      std::fprintf(f, "%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%d,%d,%.6f,%d\n", r.begin,
                   r.target, r.submit, r.gpu_done, r.shown, r.drawable_wait, r.lead, r.display,
                   r.cost, r.calibration ? 1 : 0, r.off_schedule ? 1 : 0, r.reported, r.queued);
    }
    std::fclose(f);
    pacer_.set_recording(false);
  }

  // Tells the pacer when the GPU finished each presented frame. Polled every loop pass, so the
  // times are within a pass of the truth.
  void PollFrameFences() {
    while (!frame_fences_.empty() && SDL_QueryGPUFence(device_, frame_fences_.front().fence)) {
      const FrameFence& f = frame_fences_.front();
      const double done = HostSeconds();
      if (f.blur_probe == 1) {
        blur_probe_one_.push_back(done - f.submit);
      } else if (f.blur_probe == kPacedBlurProbeTaps) {
        blur_probe_many_.push_back(done - f.submit);
      }
      pacer_.OnGpuDone(f.drawable, done);
      SDL_ReleaseGPUFence(device_, frame_fences_.front().fence);
      frame_fences_.pop_front();
    }
  }

  // Unsynced: how long the frames just shown (in presented_scratch_) took from their start.
  void NoteFlipLatencies() {
    bool added = false;
    for (const PresentedDrawable& p : presented_scratch_) {
      if (p.presented_seconds <= 0) {
        continue;
      }
      for (const UnpacedStart& start : unpaced_starts_) {
        if (start.drawable == p.id) {
          if (start.late > 0) {
            const double late_latency = p.presented_seconds - start.late;
            if (late_latency > 0 && late_latency < 0.05) {
              late_warp_flip_seconds_.Add(late_latency);
            }
          }
          const double latency = p.presented_seconds - start.begin;
          if (latency > 0 && latency < 0.05) {
            flip_latencies_[flip_latency_count_++ % kFlipLatencySamples] = latency;
            added = true;
          }
          break;
        }
      }
    }
    if (added) {
      const int n = std::min(flip_latency_count_, kFlipLatencySamples);
      std::array<double, kFlipLatencySamples> sorted = flip_latencies_;
      std::nth_element(sorted.begin(), sorted.begin() + n / 2, sorted.begin() + n);
      flip_latency_median_ = sorted[n / 2];
    }
  }

  // Immediate and mailbox: a frame got its drawable after waiting `wait` seconds.
  void OnUnpacedDrawable(double now, double wait, double period) {
    drawable_rate_limit_.OnFrame(now, wait, period);
    UnpacedLog& log = unpaced_log_;
    if (log.frames == 0) {
      log.since = now;
    }
    ++log.frames;
    log.waited += wait > DrawableRateLimit::kWaitedSeconds ? 1 : 0;
    ++log.frames_at_limit[std::clamp(drawable_rate_limit_.limit(), 0, kMaxLoggedLimit)];
    if (now - log.since < 30) {
      return;
    }
    std::string limits;
    for (int k = kMaxLoggedLimit; k >= 0; --k) {
      if (log.frames_at_limit[k] > 0) {
        limits += std::format("{}{} {:.0f}%", limits.empty() ? "" : ", ",
                              k == 0 ? "none" : std::to_string(k),
                              100.0 * log.frames_at_limit[k] / log.frames);
      }
    }
    Logger::get()->info(
        "Unpaced frames: {} started, {:.1f}% waited for a drawable; frames per refresh at most "
        "{} (share of frames: {}); refresh {:.3f}ms",
        log.frames, 100.0 * log.waited / log.frames, drawable_rate_limit_.limit(), limits,
        period * 1000);
    log = UnpacedLog{};
  }

  void TakePresentedTimes() {
    PollFrameFences();
    presented_scratch_.clear();
    TakePresentedDrawables(&presented_scratch_);
    for (const PresentedDrawable& p : presented_scratch_) {
      pacer_.OnPresented(p.id, p.presented_seconds, p.reported_seconds);
    }
    if (pacer_.calibrations() != logged_calibrations_) {
      logged_calibrations_ = pacer_.calibrations();
      const FramePacer::Calibration& c = pacer_.last_calibration();
      Logger::get()->info(
          "Paced vsync: the display shows a frame {:.2f}ms after its GPU work is done at the "
          "soonest (next soonest {:.2f}ms, median {:.2f}ms of {} frames); refresh {:.3f}ms",
          c.shortest * 1000,
          c.used * 1000,
          c.median * 1000,
          c.frames,
          pacer_.period() * 1000);
      MeasureBlurTapCost();
    }
    double now = HostSeconds();
    if (now - last_pacing_log_seconds_ > 30) {
      last_pacing_log_seconds_ = now;
      const int shown = pacer_.presented_frames() - logged_pacing_.shown;
      if (shown > 0) {
        const int latency_frames = pacer_.latency_frames() - logged_pacing_.latency_frames;
        const double latency = pacer_.latency_seconds() - logged_pacing_.latency_seconds;
        Logger::get()->info(
            "Paced vsync: {} frames shown, {} late ({} slow to render), {} refreshes without a "
            "new frame ({} to drain the queue), {} waited for a drawable; frame start to screen "
            "{:.2f}ms; lead {:.2f}ms (display {:.2f}ms + frame {:.2f}ms); refresh {:.3f}ms",
            shown,
            pacer_.missed_frames() - logged_pacing_.missed,
            pacer_.slow_frames() - logged_pacing_.slow,
            pacer_.repeated_refreshes() - logged_pacing_.repeated,
            pacer_.drained_refreshes() - logged_pacing_.drained,
            pacer_.drawable_waits() - logged_pacing_.drawable_waits,
            latency_frames > 0 ? latency / latency_frames * 1000 : 0.0,
            pacer_.lead() * 1000,
            pacer_.display_seconds() * 1000,
            pacer_.cost_seconds() * 1000,
            pacer_.period() * 1000);
      }
      logged_pacing_ = {pacer_.presented_frames(), pacer_.missed_frames(), pacer_.slow_frames(),
                        pacer_.repeated_refreshes(), pacer_.drained_refreshes(),
                        pacer_.drawable_waits(), pacer_.latency_frames(),
                        pacer_.latency_seconds()};
    }
  }

  void RenderScenario(const glm::mat4& projection,
                      const Room& room,
                      ShotType::TypeCase shot_type,
                      const Theme& theme,
                      const HealthBarSettings& health_bar,
                      const std::vector<Target>& targets,
                      const LookAtInfo& look_at,
                      RenderContext* ctx,
                      float motion_blur = 0) override {
    RenderContext ctx_local;
    if (ctx == nullptr) {
      ctx = &ctx_local;
    }

    if (headless_ && (!headless_gpu_ || !pending_ui_capture_.empty())) {
      // No drawable for a hidden window. For a requested capture, draw the scene offscreen and
      // the UI over it.
      ImGui::Render();
      ImDrawData* draw_data = ImGui::GetDrawData();
      ImGui::SnapTextToDevicePixels(draw_data);
      u32 width = (u32)std::round(draw_data->DisplaySize.x * draw_data->FramebufferScale.x);
      u32 height = (u32)std::round(draw_data->DisplaySize.y * draw_data->FramebufferScale.y);
      if (!pending_ui_capture_.empty() && width > 0 && height > 0) {
        SDL_GPUTexture* scene = RenderScenarioOffscreen(&capture_scene_target_, width, height,
                                                        projection, room, shot_type, theme,
                                                        health_bar, targets, look_at);
        CaptureUi(draw_data, ImVec4(0, 0, 0, 1), pending_ui_capture_, scene, width, height);
        pending_ui_capture_.clear();
      }
      ReleasePendingTextures();
      SDL_Delay(4);
      return;
    }

    if (!ShouldPresentFrame()) {
      // Not this frame's turn to be shown: close the UI frame, keep the blur history going.
      ImGui::Render();
      AccumulateScenario(
          projection, room, shot_type, theme, health_bar, targets, look_at, motion_blur);
      return;
    }

    unpaced_begin_ = HostSeconds();
    if (unpaced_trace_ && !paced_) {
      unpaced_frame_ = {};
      unpaced_frame_.begin = unpaced_begin_;
      if (std::optional<DisplayTiming> timing = GetDisplayTiming()) {
        unpaced_frame_.vsync = timing->vsync_seconds;
        unpaced_frame_.period = timing->period_seconds;
      }
      unpaced_frame_.queued = QueuedDrawables(kQueuedDrawableMaxAgeSeconds);
    }
    if (StartRender(ctx)) {
      // The camera as late as it can be read (see RenderContext::late_look_at).
      LookAtInfo late_look_at;
      const LookAtInfo* view = &look_at;
      if (ctx->late_look_at) {
        late_look_at = ctx->late_look_at();
        view = &late_look_at;
        if (unpaced_trace_ && !paced_) {
          unpaced_frame_.latched = HostSeconds();
        }
      }
      const bool want_blur = motion_blur > 0.001f && IsMotionBlurAvailable();
      motion_blur_active_ = want_blur && EnsureMotionBlurTargets();
      const bool late_warp = motion_blur_active_ && scanline_sync_ && !headless_ &&
                             ctx->late_look_at && late_warp_pipeline_ != nullptr &&
                             motion_blur_resolve_pipeline_ != nullptr;
      if (!late_warp) {
        late_warp_active_ = false;
      }
      if (!motion_blur_active_) {
        ResetMotionBlurHistory();
        if (!want_blur && scene_texture_ != nullptr) {
          ReleaseMotionBlurTargets();
        }
      } else if (late_warp) {
        RenderLateWarpedFrame(projection, room, shot_type, theme, health_bar, targets, *view, ctx,
                              motion_blur);
        return;
      } else {
        AccumulateDeferredBlurPieces(ctx);
      }
      DrawScenario(projection, room, shot_type, theme, health_bar, targets, *view, ctx,
                   /*leave_open_for_ui=*/true);
      trace::Mark(trace::kDrawScene);
      if (motion_blur_active_) {
        RenderMotionBlurPasses(ctx, motion_blur, projection, *view);
      }
      trace::Mark(trace::kMotionBlur);
      FinishRender(ctx);
    }
  }

  // Scanline sync with motion blur: the scene and its blur go to the GPU in a command buffer of
  // their own, and only when it is done is the camera read again and the composite (with the UI,
  // in the command buffer that presents) drawn turned onto that newer camera. The mouse movement
  // of the ~1.2 ms the scene took on the GPU then shows in this frame instead of the next one.
  // The turn is pure rotation (exact for a camera turning in place), limited to
  // kLateWarpMaxPixels; targets keep the positions they had when the scene was drawn.
  void RenderLateWarpedFrame(const glm::mat4& projection,
                             const Room& room,
                             ShotType::TypeCase shot_type,
                             const Theme& theme,
                             const HealthBarSettings& health_bar,
                             const std::vector<Target>& targets,
                             const LookAtInfo& view,
                             RenderContext* ctx,
                             float motion_blur) {
    RenderContext scene_ctx = *ctx;
    scene_ctx.command_buffer = SDL_AcquireGPUCommandBuffer(device_);
    scene_ctx.render_pass = nullptr;
    if (scene_ctx.command_buffer == nullptr) {
      AccumulateDeferredBlurPieces(ctx);
      DrawScenario(projection, room, shot_type, theme, health_bar, targets, view, ctx, true);
      RenderMotionBlurPasses(ctx, motion_blur, projection, view);
      FinishRender(ctx);
      return;
    }
    AccumulateDeferredBlurPieces(&scene_ctx);
    DrawScenario(projection, room, shot_type, theme, health_bar, targets, view, &scene_ctx);
    trace::Mark(trace::kDrawScene);
    RenderMotionBlurPasses(&scene_ctx, motion_blur, projection, view, /*composite=*/false);
    // The composite too: nothing reads the scene once its pieces are in their slots, and all
    // that is left after the second camera read is a one tap copy of it, turned.
    EncodeBlurComposite(&scene_ctx, last_blur_weights_, /*live=*/false, scene_texture_);
    SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(scene_ctx.command_buffer);
    if (fence != nullptr) {
      // Spins: waking from a blocking wait would add to the latency this is for.
      SDL_WaitForGPUFences(device_, /*wait_all=*/false, &fence, 1);
      SDL_ReleaseGPUFence(device_, fence);
    }
    late_warp_active_ = true;
    double now = HostSeconds();
    late_warp_scene_seconds_.Add(now - unpaced_begin_);
    // Read the camera again only as long before the flip's aim (kLateWarpFlipAfterRefresh) as
    // the rest takes to reach the screen: later (newer) and, since only this short part's timing
    // varies then, with the flip closer to its aim.
    if (late_warp_flip_seconds_.count() >= 16) {
      if (std::optional<DisplayTiming> timing = GetDisplayTiming()) {
        const double period = timing->period_seconds;
        const double refresh =
            timing->vsync_seconds +
            period * std::round((unpaced_begin_ + last_grid_lead_ - timing->vsync_seconds) / period);
        const double read_at =
            refresh + kLateWarpFlipAfterRefresh * period - late_warp_flip_seconds_.Quantile(0.5);
        if (read_at > now && read_at - now < 0.5 * period) {
          while (now < read_at) {
            now = HostSeconds();
          }
        }
      }
    }

    const LookAtInfo late_view = ctx->late_look_at();
    const double late_seconds = HostSeconds();
    unpaced_starts_[(unpaced_start_next_ + unpaced_starts_.size() - 1) % unpaced_starts_.size()]
        .late = late_seconds;
    if (unpaced_trace_) {
      unpaced_frame_.latched = late_seconds;
    }
    const glm::mat3 warp = ComputeLimitedRotationWarp(
        projection,
        glm::normalize(glm::quat_cast(glm::mat3(view.transform))),
        glm::normalize(glm::quat_cast(glm::mat3(late_view.transform))),
        glm::vec2(static_cast<float>(render_target_width_),
                  static_cast<float>(render_target_height_)),
        kLateWarpMaxPixels);
    // From the screen's texture coordinates to the scene texture's, guard band included.
    glm::mat3 screen_to_scene(1.0f);
    screen_to_scene[0][0] = static_cast<float>(render_target_width_) / SceneWidth();
    screen_to_scene[1][1] = static_cast<float>(render_target_height_) / SceneHeight();
    screen_to_scene[2][0] = static_cast<float>(scene_guard_) / SceneWidth();
    screen_to_scene[2][1] = static_cast<float>(scene_guard_) / SceneHeight();
    EncodeLateWarp(ctx, screen_to_scene * warp);
    trace::Mark(trace::kMotionBlur);
    FinishRender(ctx);
  }

  void PrepareForScenario(float motion_blur) override {
    if (motion_blur > 0.001f && IsMotionBlurAvailable()) {
      EnsureMotionBlurTargets();
    }
  }

  bool StartRender(RenderContext* ctx) {
    ctx->times->start_render.start = ctx->stopwatch->GetElapsedMicros();
    ImGui::Render();
    ImDrawData* draw_data = ImGui::GetDrawData();
    ImGui::SnapTextToDevicePixels(draw_data);
    const bool is_minimized =
        (draw_data->DisplaySize.x <= 0.0f || draw_data->DisplaySize.y <= 0.0f);
    trace::Mark(trace::kImguiRender);
    ctx->command_buffer = SDL_AcquireGPUCommandBuffer(device_);
    trace::Mark(trace::kAcquireCommandBuffer);
    ctx->times->acquire_swapchain = ctx->stopwatch->GetElapsedMicros();
    Uint32 width = 0;
    Uint32 height = 0;
    if (headless_) {
      width = (u32)std::round(draw_data->DisplaySize.x * draw_data->FramebufferScale.x);
      height = (u32)std::round(draw_data->DisplaySize.y * draw_data->FramebufferScale.y);
      ctx->swapchain_texture = EnsureFakeSwapchain(width, height);
    } else {
      const double acquire_start = HostSeconds();
      SDL_AcquireGPUSwapchainTexture(
          ctx->command_buffer, sdl_window_, &ctx->swapchain_texture, &width, &height);
      if (paced_) {
        pacer_.OnDrawableWait(HostSeconds() - acquire_start);
      } else {
        const double acquired = HostSeconds();
#ifdef __APPLE__
        if (!synced_ && ctx->swapchain_texture != nullptr) {
          unpaced_starts_[unpaced_start_next_++ % unpaced_starts_.size()] = {
              LastAcquiredDrawableId(), unpaced_begin_};
          if (std::optional<DisplayTiming> timing = GetDisplayTiming()) {
            OnUnpacedDrawable(acquired, acquired - acquire_start, timing->period_seconds);
          }
        }
#endif
        if (unpaced_trace_) {
          unpaced_frame_.acquired = acquired;
          unpaced_frame_.drawable = LastAcquiredDrawableId();
        }
      }
    }
    trace::Mark(trace::kAcquireSwapchain);

    if (ctx->swapchain_texture == nullptr) {
      ctx->times->submit_swapchain_command_buffer = ctx->stopwatch->GetElapsedMicros();
      SDL_SubmitGPUCommandBuffer(ctx->command_buffer);
      ctx->times->start_render.end = ctx->stopwatch->GetElapsedMicros();
      return false;
    }

    if (!EnsureRenderTargets(width, height)) {
      ctx->times->submit_swapchain_command_buffer = ctx->stopwatch->GetElapsedMicros();
      SDL_SubmitGPUCommandBuffer(ctx->command_buffer);
      ctx->times->start_render.end = ctx->stopwatch->GetElapsedMicros();
      return false;
    }

    ctx->times->imgui_prepare_draw_data = ctx->stopwatch->GetElapsedMicros();
    ImGui_ImplSDLGPU3_PrepareDrawData(draw_data, ctx->command_buffer);
    ctx->times->start_render.end = ctx->stopwatch->GetElapsedMicros();
    trace::Mark(trace::kPrepareDrawData);
    return true;
  }

  SDL_GPUTexture* EnsureFakeSwapchain(u32 width, u32 height) {
    if (width == 0 || height == 0) {
      return nullptr;
    }
    if (fake_swapchain_ != nullptr && fake_swapchain_width_ == width &&
        fake_swapchain_height_ == height) {
      return fake_swapchain_;
    }
    if (fake_swapchain_ != nullptr) {
      SDL_ReleaseGPUTexture(device_, fake_swapchain_);
    }
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.width = width;
    info.height = height;
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    info.format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
    info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    fake_swapchain_ = SDL_CreateGPUTexture(device_, &info);
    fake_swapchain_width_ = width;
    fake_swapchain_height_ = height;
    return fake_swapchain_;
  }

  void FinishRender(RenderContext* ctx) {
    ctx->times->finish_render.start = ctx->stopwatch->GetElapsedMicros();
    ctx->times->imgui_begin_render_pass = ctx->stopwatch->GetElapsedMicros();
    // In the pass the scene (no blur) or the motion blur composite left open, else in its own.
    SDL_GPURenderPass* imgui_render_pass = ctx->render_pass != nullptr
                                               ? ctx->render_pass
                                               : BeginFramePass(ctx, SDL_GPU_LOADOP_LOAD);
    SDL_GPUGraphicsPipeline* imgui_pipeline =
        ctx->render_pass != nullptr && ctx->render_pass_has_depth ? imgui_depth_pipeline_ : nullptr;
    ctx->render_pass = nullptr;
    ctx->render_pass_has_depth = false;
    SDL_PushGPUDebugGroup(ctx->command_buffer, "Render ImGui");

    ctx->times->imgui_render_draw_data = ctx->stopwatch->GetElapsedMicros();
    ImDrawData* draw_data = ImGui::GetDrawData();
    ImGui_ImplSDLGPU3_RenderDrawData(
        draw_data, ctx->command_buffer, imgui_render_pass, imgui_pipeline);

    ctx->times->imgui_end_render_pass = ctx->stopwatch->GetElapsedMicros();
    SDL_PopGPUDebugGroup(ctx->command_buffer);
    SDL_EndGPURenderPass(imgui_render_pass);

    ctx->times->finish_render_submit_command_buffer = ctx->stopwatch->GetElapsedMicros();
    if (headless_) {
      // Like a swapchain, at most two frames in flight.
      headless_frame_fences_.push_back(
          SDL_SubmitGPUCommandBufferAndAcquireFence(ctx->command_buffer));
      trace::Mark(trace::kSubmit);
      while (headless_frame_fences_.size() > 2) {
        SDL_GPUFence* fence = headless_frame_fences_.front();
        headless_frame_fences_.erase(headless_frame_fences_.begin());
        if (fence != nullptr) {
          SDL_WaitForGPUFences(device_, true, &fence, 1);
          SDL_ReleaseGPUFence(device_, fence);
        }
      }
      trace::Mark(trace::kGpuWait);
    } else if (paced_) {
      // The pacer times when the GPU finishes each frame (see PollFrameFences).
      SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(ctx->command_buffer);
      if (fence != nullptr) {
        frame_fences_.push_back({fence, LastAcquiredDrawableId(), HostSeconds(), frame_blur_probe_});
        while (frame_fences_.size() > kMaxFrameFences) {
          SDL_ReleaseGPUFence(device_, frame_fences_.front().fence);
          frame_fences_.pop_front();
        }
      }
      trace::Mark(trace::kSubmit);
    } else {
      SDL_SubmitGPUCommandBuffer(ctx->command_buffer);
      trace::Mark(trace::kSubmit);
      if (unpaced_trace_ && unpaced_frame_.drawable != 0 && unpaced_records_.size() < (1u << 20)) {
        unpaced_frame_.submit = HostSeconds();
        unpaced_records_.push_back(unpaced_frame_);
        unpaced_frame_ = {};
      }
    }
    frame_blur_probe_ = 0;
    ReleasePendingTextures();
    OnFramePresented();

    ctx->times->finish_render.end = ctx->stopwatch->GetElapsedMicros();
  }

  // A pass into the frame: the MSAA target when MSAA is on (resolved into the swapchain when the
  // pass ends, so the MSAA samples never go out to memory), otherwise the swapchain.
  SDL_GPURenderPass* BeginFramePass(RenderContext* ctx, SDL_GPULoadOp load_op) {
    SDL_GPUColorTargetInfo target_info = {};
    target_info.load_op = load_op;
    if (msaa_sample_count_ == SDL_GPU_SAMPLECOUNT_1) {
      target_info.texture = ctx->swapchain_texture;
      target_info.store_op = SDL_GPU_STOREOP_STORE;
    } else {
      target_info.texture = msaa_render_texture_;
      target_info.resolve_texture = ctx->swapchain_texture;
      target_info.store_op = SDL_GPU_STOREOP_RESOLVE;
    }
    target_info.mip_level = 0;
    target_info.layer_or_depth_plane = 0;
    target_info.cycle = false;
    return SDL_BeginGPURenderPass(ctx->command_buffer, &target_info, 1, nullptr);
  }

  // motion_blur_accumulate's uniforms: one piece of a sub-frame. motion_blur_composite_live
  // takes the same, with options.y the slot it goes into and options.z 1 if it clears it.
  struct BlurPieceUniforms {
    glm::vec4 axial_rows[3];
    glm::vec4 tangential_rows[3];
    glm::vec4 params;
    glm::vec4 step;
    glm::vec4 size;
    glm::vec4 options;
  };
  struct DeferredBlurPiece {
    int slot = 0;
    bool clear_slot = false;
    BlurPieceUniforms uniforms{};
  };

  // Shutter accurate motion blur. See motion_blur.h for the model.
  //
  // Per sub-frame:
  //   1. The scene has been rendered into scene_texture_ (DrawScenario).
  //   2. Accumulate: the sub-frame, in linear light and smeared along the camera rotation of its
  //      own exposure interval, is added into the ring slot being filled.
  //   3. Composite: all slots overlapping the shutter window are averaged into the frame (the
  //      MSAA target when MSAA is on), in the pass the UI is then drawn in.
  // The crosshair and UI are drawn afterwards, so they stay perfectly sharp.
  void RenderMotionBlurPasses(RenderContext* ctx,
                              float strength,
                              const glm::mat4& projection,
                              const LookAtInfo& look_at,
                              bool composite = true) {
    const double now_seconds = static_cast<double>(SDL_GetTicksNS()) * 1e-9;
    const double refresh_seconds = BlurRefreshSeconds(now_seconds);
    const double shutter_seconds = strength * refresh_seconds;

    const glm::quat rotation = glm::normalize(glm::quat_cast(glm::mat3(look_at.transform)));
    const float rotation_degrees =
        has_previous_blur_rotation_ ? RotationDegrees(previous_blur_rotation_, rotation) : 0.0f;
    // Torn frames all show at once, each in a band of the screen, so no one of them is "the"
    // displayed frame whose kernel must stay the same every refresh: merge short pieces. (With
    // scanline sync each refresh shows one whole frame, as with vsync.)
    motion_blur_timeline_.SetSliverCells(tearing_ && !scanline_sync_ ? kMotionBlurTearingSliverCells
                                                                      : 0.0);
    // Set for each frame by the scenario deciding to render it; nothing else keeps a cadence.
    const int frame_cadence = frame_cadence_;
    motion_blur_timeline_.SetFrameCadence(frame_cadence);
    frame_cadence_ = 0;
    const MotionBlurTimeline::FramePlan plan = motion_blur_timeline_.AddFrame(
        now_seconds, shutter_seconds, refresh_seconds, rotation_degrees);
    const glm::quat previous_rotation = has_previous_blur_rotation_ ? previous_blur_rotation_ : rotation;
    previous_blur_rotation_ = rotation;
    has_previous_blur_rotation_ = true;

    const glm::vec2 size(static_cast<float>(SceneWidth()), static_cast<float>(SceneHeight()));
    const glm::mat4 scene_projection = SceneProjection(projection);

    const glm::vec4 size_uniform(1.0f / size.x, 1.0f / size.y, size.x, size.y);

    // Paced vsync shows one sub-frame per refresh: it takes the same number of taps every frame.
    const int constant_taps =
        paced_ && !headless_ && plan.num_segments == 1 ? ChoosePacedBlurTaps() : 0;

    // A shown frame that frames only accumulating follow (scanline sync, paced vsync) puts its
    // pieces straight into the composite, and into their slots only with the next frame, off its
    // path to the screen: with the GPU at its low clocks there, the pass took ~1.3 ms of it.
    const bool live = composite && frame_cadence >= 2 && (scanline_sync_ || paced_) &&
                      !headless_ && motion_blur_composite_live_pipeline_ != nullptr &&
                      plan.num_segments <= static_cast<int>(deferred_blur_pieces_.size());
    num_deferred_blur_pieces_ = 0;

    // Accumulate every piece of the sub-frame's interval into the slot of its cell.
    for (int segment_index = 0; segment_index < plan.num_segments; ++segment_index) {
      const MotionBlurTimeline::Segment& segment = plan.segments[segment_index];
      SubFrameSmear smear =
          plan.reset ? SubFrameSmear{}
                     : PlanSubFrameSmear(scene_projection,
                                         previous_rotation,
                                         rotation,
                                         segment.begin,
                                         segment.end,
                                         size,
                                         kMotionBlurTapSpacingPixels,
                                         constant_taps > 0
                                             ? constant_taps
                                             : SmearTapLimit(segment.weight,
                                                             kMotionBlurTapsPerShutter,
                                                             plan.num_segments == 1
                                                                 ? kMotionBlurTapsPerShutter
                                                                 : kMotionBlurMaxTaps));
      if (constant_taps > 0) {
        // Also when the camera is still: the taps then all read the same texel.
        smear.taps = constant_taps;
      }
      blur_frame_index_ = (blur_frame_index_ + 1) % 4096;

      BlurPieceUniforms uniforms;
      for (int row = 0; row < 3; ++row) {
        uniforms.axial_rows[row] = glm::vec4(
            smear.axial[0][row], smear.axial[1][row], smear.axial[2][row], 0.0f);
        uniforms.tangential_rows[row] = glm::vec4(
            smear.tangential[0][row], smear.tangential[1][row], smear.tangential[2][row], 0.0f);
      }
      const float step_angle =
          (smear.start_angle - smear.end_angle) / static_cast<float>(smear.taps);
      uniforms.params = glm::vec4(segment.weight,
                                  static_cast<float>(smear.taps),
                                  static_cast<float>(blur_frame_index_),
                                  step_angle);
      uniforms.step = glm::vec4(std::cos(step_angle),
                                std::sin(step_angle),
                                std::cos(smear.start_angle),
                                std::sin(smear.start_angle));
      uniforms.size = size_uniform;
      uniforms.options = glm::vec4(segment.end >= 1.0f ? 1.0f : 0.0f,
                                   static_cast<float>(segment.slot),
                                   segment.clear_slot ? 1.0f : 0.0f,
                                   0.0f);
      if (live) {
        deferred_blur_pieces_[num_deferred_blur_pieces_++] =
            DeferredBlurPiece{segment.slot, segment.clear_slot, uniforms};
      } else {
        EncodeBlurAccumulate(ctx, segment.slot, segment.clear_slot, uniforms);
      }
    }

    last_blur_weights_ = plan.slot_weights;
    if (composite) {
      EncodeBlurComposite(ctx, plan.slot_weights, live, /*warp=*/nullptr);
    }
  }

  // Composite: it covers the whole frame, and leaves the pass open for the UI (FinishRender).
  // `live`: with the deferred pieces (motion_blur_composite_live). With a `target` (a texture of
  // the swapchain's format, single sampled) it goes there instead, in a pass of its own.
  void EncodeBlurComposite(RenderContext* ctx,
                           const std::array<float, MotionBlurTimeline::kNumSlots>& w,
                           bool live,
                           SDL_GPUTexture* target = nullptr) {
    SDL_GPUBufferBinding vertex_binding{};
    vertex_binding.buffer = packed_textured_vertex_buffer_;
    vertex_binding.offset = 0;
    TexScaleAndTransform quad{};
    quad.tex_scale = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    quad.transform = glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 2.0f, 1.0f)) *
                     glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1, 0, 0));
    const glm::vec2 size(static_cast<float>(SceneWidth()), static_cast<float>(SceneHeight()));
    // Into the frame, the screen: its pixel (0, 0) is the guard band's width into the slots.
    const float offset = target != nullptr ? 0.0f : static_cast<float>(scene_guard_);

    SDL_GPURenderPass* pass = nullptr;
    if (target != nullptr) {
      SDL_GPUColorTargetInfo target_info = {};
      target_info.texture = target;
      target_info.load_op = SDL_GPU_LOADOP_DONT_CARE;
      target_info.store_op = SDL_GPU_STOREOP_STORE;
      pass = SDL_BeginGPURenderPass(ctx->command_buffer, &target_info, 1, nullptr);
    } else {
      pass = BeginFramePass(ctx, SDL_GPU_LOADOP_DONT_CARE);
    }
    SDL_PushGPUDebugGroup(ctx->command_buffer, "Motion blur composite");
    SDL_BindGPUGraphicsPipeline(pass,
                                target != nullptr ? motion_blur_resolve_pipeline_
                                : live            ? motion_blur_composite_live_pipeline_
                                                  : motion_blur_composite_pipeline_);
    SDL_BindGPUVertexBuffers(pass, 0, &vertex_binding, 1);
    SDL_PushGPUVertexUniformData(ctx->command_buffer, 0, &quad, sizeof(quad));

    static_assert(MotionBlurTimeline::kNumSlots == 6, "Composite shader expects 6 slots");
    const glm::vec4 slot_weights0(w[0], w[1], w[2], w[3]);
    const glm::vec4 slot_weights1(w[4], w[5], static_cast<float>(blur_frame_index_), 0.0f);
    const glm::vec4 size_uniform(1.0f / size.x, 1.0f / size.y, offset, offset);
    struct {
      glm::vec4 slot_weights0;
      glm::vec4 slot_weights1;
      glm::vec4 size;
      // Only for the live composite.
      glm::vec4 live;
      std::array<BlurPieceUniforms, 2> pieces;
    } uniforms{slot_weights0, slot_weights1, size_uniform, {}, {}};
    if (live) {
      uniforms.live =
          glm::vec4(static_cast<float>(num_deferred_blur_pieces_), 0.0f, 0.0f, 0.0f);
      for (int i = 0; i < num_deferred_blur_pieces_; ++i) {
        uniforms.pieces[i] = deferred_blur_pieces_[i].uniforms;
      }
    }
    SDL_PushGPUFragmentUniformData(
        ctx->command_buffer, 0, &uniforms, live ? sizeof(uniforms) : 3 * sizeof(glm::vec4));

    SDL_GPUTextureSamplerBinding bindings[MotionBlurTimeline::kNumSlots + 2]{};
    for (int i = 0; i < MotionBlurTimeline::kNumSlots; ++i) {
      bindings[i].texture = blur_slot_textures_[i];
      bindings[i].sampler = blur_nearest_sampler_;
    }
    bindings[MotionBlurTimeline::kNumSlots].texture = scene_texture_;
    bindings[MotionBlurTimeline::kNumSlots].sampler = blur_linear_sampler_;
    bindings[MotionBlurTimeline::kNumSlots + 1].texture = scene_linear_view_;
    bindings[MotionBlurTimeline::kNumSlots + 1].sampler = blur_linear_sampler_;
    SDL_BindGPUFragmentSamplers(
        pass, 0, bindings, MotionBlurTimeline::kNumSlots + (live ? 2 : 0));

    SDL_DrawGPUPrimitives(pass, kQuadNumVertices, 1, textured_quad_vertices_offset_, 0);
    SDL_PopGPUDebugGroup(ctx->command_buffer);
    if (target != nullptr) {
      SDL_EndGPURenderPass(pass);
    } else {
      ctx->render_pass = pass;
    }
  }

  // Scanline sync's late camera warp: the frame resolved into scene_texture_, turned by the
  // homography `warp` from output (screen) texture coordinates to scene_texture_'s, into the
  // frame pass, which it leaves open for the UI.
  void EncodeLateWarp(RenderContext* ctx, const glm::mat3& warp) {
    SDL_GPUBufferBinding vertex_binding{};
    vertex_binding.buffer = packed_textured_vertex_buffer_;
    vertex_binding.offset = 0;
    TexScaleAndTransform quad{};
    quad.tex_scale = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    quad.transform = glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 2.0f, 1.0f)) *
                     glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1, 0, 0));
    const glm::vec2 size(static_cast<float>(render_target_width_),
                         static_cast<float>(render_target_height_));

    SDL_GPURenderPass* pass = BeginFramePass(ctx, SDL_GPU_LOADOP_DONT_CARE);
    SDL_PushGPUDebugGroup(ctx->command_buffer, "Late warp");
    SDL_BindGPUGraphicsPipeline(pass, late_warp_pipeline_);
    SDL_BindGPUVertexBuffers(pass, 0, &vertex_binding, 1);
    SDL_PushGPUVertexUniformData(ctx->command_buffer, 0, &quad, sizeof(quad));
    struct {
      glm::vec4 size;
      glm::vec4 warp_rows[3];
    } uniforms{glm::vec4(1.0f / size.x, 1.0f / size.y, size.x, size.y), {}};
    for (int row = 0; row < 3; ++row) {
      uniforms.warp_rows[row] = glm::vec4(warp[0][row], warp[1][row], warp[2][row], 0.0f);
    }
    SDL_PushGPUFragmentUniformData(ctx->command_buffer, 0, &uniforms, sizeof(uniforms));
    SDL_GPUTextureSamplerBinding binding{scene_texture_, blur_nearest_sampler_};
    SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
    SDL_DrawGPUPrimitives(pass, kQuadNumVertices, 1, textured_quad_vertices_offset_, 0);
    SDL_PopGPUDebugGroup(ctx->command_buffer);
    ctx->render_pass = pass;
  }

  // Adds a piece of a sub-frame (rendered into scene_texture_) into a blur slot.
  void EncodeBlurAccumulate(RenderContext* ctx,
                            int slot,
                            bool clear_slot,
                            const BlurPieceUniforms& uniforms) {
    SDL_GPUBufferBinding vertex_binding{};
    vertex_binding.buffer = packed_textured_vertex_buffer_;
    vertex_binding.offset = 0;
    TexScaleAndTransform quad{};
    quad.tex_scale = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    quad.transform = glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 2.0f, 1.0f)) *
                     glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1, 0, 0));

    SDL_GPUColorTargetInfo target{};
    target.texture = blur_slot_textures_[slot];
    target.load_op = clear_slot ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
    target.clear_color = SDL_FColor{0, 0, 0, 0};
    target.store_op = SDL_GPU_STOREOP_STORE;
    target.cycle = false;

    SDL_PushGPUDebugGroup(ctx->command_buffer, "Motion blur accumulate");
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(ctx->command_buffer, &target, 1, nullptr);
    SDL_BindGPUGraphicsPipeline(pass, motion_blur_accumulate_pipeline_);
    SDL_BindGPUVertexBuffers(pass, 0, &vertex_binding, 1);
    SDL_PushGPUVertexUniformData(ctx->command_buffer, 0, &quad, sizeof(quad));
    SDL_PushGPUFragmentUniformData(ctx->command_buffer, 0, &uniforms, sizeof(uniforms));

    SDL_GPUTextureSamplerBinding scene_bindings[2]{};
    scene_bindings[0].texture = scene_texture_;
    scene_bindings[0].sampler = blur_linear_sampler_;
    scene_bindings[1].texture = scene_linear_view_;
    scene_bindings[1].sampler = blur_linear_sampler_;
    SDL_BindGPUFragmentSamplers(pass, 0, scene_bindings, 2);

    SDL_DrawGPUPrimitives(pass, kQuadNumVertices, 1, textured_quad_vertices_offset_, 0);
    SDL_EndGPURenderPass(pass);
    SDL_PopGPUDebugGroup(ctx->command_buffer);
  }

  // The pieces the last shown frame only composited (RenderMotionBlurPasses), into their slots,
  // before this frame's scene pass replaces the scene they were smeared from.
  void AccumulateDeferredBlurPieces(RenderContext* ctx) {
    for (int i = 0; i < num_deferred_blur_pieces_; ++i) {
      const DeferredBlurPiece& piece = deferred_blur_pieces_[i];
      EncodeBlurAccumulate(ctx, piece.slot, piece.clear_slot, piece.uniforms);
    }
    num_deferred_blur_pieces_ = 0;
  }

  // The blur taps for a paced frame (see kPacedBlurInitialTaps).
  int ChoosePacedBlurTaps() {
    if (pacer_.calibrating() && calibration_allowed_) {
      // A calibration frame: alternate one tap and many, to measure what a tap costs.
      blur_probe_many_next_ = !blur_probe_many_next_;
      frame_blur_probe_ = blur_probe_many_next_ ? kPacedBlurProbeTaps : 1;
      return frame_blur_probe_;
    }
    frame_blur_probe_ = 0;
    if (blur_tap_seconds_ > 0) {
      // The room the lead has left after the display's part and this many taps' frame cost.
      const double room = pacer_.max_lead() - pacer_.display_seconds() - pacer_.cost_seconds() -
                          kPacedBlurLiveMarginSeconds;
      int fit = paced_blur_taps_;
      if (room < 0) {
        fit -= (int)std::ceil(-room / blur_tap_seconds_);
      } else if (calibration_allowed_) {
        // More taps only while the player isn't aiming, where a frame that misses can't be seen.
        fit += (int)std::floor(room / blur_tap_seconds_);
      }
      SetPacedBlurTaps(fit, /*from_current_frame=*/true);
    }
    return paced_blur_taps_;
  }

  void SetPacedBlurTaps(int taps, bool from_current_frame) {
    taps = std::clamp(taps, 1, kPacedBlurMaxTaps);
    if (taps != paced_blur_taps_) {
      pacer_.ExpectCost(pacer_.cost_seconds() + (taps - paced_blur_taps_) * blur_tap_seconds_,
                        from_current_frame);
      paced_blur_taps_ = taps;
    }
  }

  // After a calibration: what a blur tap costs, from the calibration frames' GPU times.
  void MeasureBlurTapCost() {
    auto median = [](std::vector<double>& v) {
      std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
      return v[v.size() / 2];
    };
    for (std::vector<double>* v : {&blur_probe_one_, &blur_probe_many_}) {
      if (v->size() > kPacedBlurProbeSamples) {
        v->erase(v->begin(), v->end() - kPacedBlurProbeSamples);
      }
    }
    if (blur_probe_one_.size() >= 8 && blur_probe_many_.size() >= 8) {
      const double one = median(blur_probe_one_);
      const double many = median(blur_probe_many_);
      blur_tap_seconds_ = std::max((many - one) / (kPacedBlurProbeTaps - 1), 1e-6);
      // The taps that fit, and what a frame with them costs (the probe mixed up the pacer's
      // estimate of it).
      const double room = pacer_.max_lead() - pacer_.display_seconds() -
                          kPacedBlurMarginSeconds - one;
      const int taps =
          std::clamp(1 + (int)std::floor(room / blur_tap_seconds_), 1, kPacedBlurMaxTaps);
      pacer_.ExpectCost(one + kPacedBlurCpuSeconds + (taps - 1) * blur_tap_seconds_,
                        /*from_current_frame=*/false);
      paced_blur_taps_ = taps;
      Logger::get()->info("Paced vsync: motion blur takes {:.3f}ms more per tap (a frame with one "
                          "tap {:.2f}ms on the GPU): {} taps a frame",
                          blur_tap_seconds_ * 1000,
                          one * 1000,
                          taps);
    }
    blur_probe_one_.clear();
    blur_probe_many_.clear();
  }

  // The shutter is expressed in display refreshes, so it needs the refresh rate of the display
  // the window is on. Re-queried periodically because the window can move between displays.
  float DisplayRefreshRate(double now_seconds) {
    if (cached_refresh_rate_ <= 0 || now_seconds - refresh_rate_query_seconds_ > 1.0) {
      refresh_rate_query_seconds_ = now_seconds;
      float rate = 0;
      SDL_DisplayID display = SDL_GetDisplayForWindow(sdl_window_);
      if (display != 0) {
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display);
        if (mode != nullptr) {
          rate = mode->refresh_rate;
        }
      }
      cached_refresh_rate_ = rate >= 20.0f ? rate : 60.0f;
    }
    return cached_refresh_rate_;
  }

  // The refresh period the blur's time grid is built on: the measured one (the pacer's, or the
  // display clock's), so the grid's cells divide the real refresh exactly and frames locked to the
  // refreshes stay at the same place in their cells. Only changes for real differences (over
  // 0.02%), since any change starts a new grid.
  double BlurRefreshSeconds(double now_seconds) {
    double period = 0;
    if (paced_ && pacer_.has_phase()) {
      period = pacer_.period();
    } else if (std::optional<DisplayTiming> timing = GetDisplayTiming()) {
      period = timing->period_seconds;
    } else {
      period = 1.0 / DisplayRefreshRate(now_seconds);
    }
    if (blur_refresh_seconds_ <= 0 ||
        std::abs(period - blur_refresh_seconds_) > 2e-4 * blur_refresh_seconds_) {
      blur_refresh_seconds_ = period;
    }
    return blur_refresh_seconds_;
  }

  void ResetMotionBlurHistory() {
    num_deferred_blur_pieces_ = 0;
    motion_blur_timeline_.Reset();
    has_previous_blur_rotation_ = false;
  }

  bool CreateMotionBlurPipelines() {
    if (motion_blur_accumulate_shader_ == nullptr || motion_blur_composite_shader_ == nullptr) {
      Logger::get()->warn("Motion blur shaders unavailable, motion blur is disabled.");
      return true;
    }

    SDL_GPUVertexBufferDescription vertex_buffer_description{};
    vertex_buffer_description.slot = 0;
    vertex_buffer_description.pitch = sizeof(VertexAndTexCoord);
    vertex_buffer_description.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    vertex_buffer_description.instance_step_rate = 0;

    SDL_GPUVertexAttribute vertex_attributes[2]{};
    vertex_attributes[0].location = 0;
    vertex_attributes[0].buffer_slot = 0;
    vertex_attributes[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    vertex_attributes[0].offset = 0;
    vertex_attributes[1].location = 1;
    vertex_attributes[1].buffer_slot = 0;
    vertex_attributes[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
    vertex_attributes[1].offset = sizeof(float) * 3;

    auto create_pipeline = [&](SDL_GPUShader* fragment_shader,
                               SDL_GPUTextureFormat format,
                               SDL_GPUSampleCount sample_count,
                               bool additive) -> SDL_GPUGraphicsPipeline* {
      SDL_GPUColorTargetDescription color_target{};
      color_target.format = format;
      if (additive) {
        color_target.blend_state.enable_blend = true;
        color_target.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        color_target.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        color_target.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        color_target.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        color_target.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        color_target.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
      }

      SDL_GPUGraphicsPipelineCreateInfo info{};
      info.target_info.num_color_targets = 1;
      info.target_info.color_target_descriptions = &color_target;
      info.target_info.has_depth_stencil_target = false;
      info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
      info.vertex_shader = position_and_tex_coord_vertex_shader_;
      info.fragment_shader = fragment_shader;
      info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
      info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
      info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
      info.multisample_state.sample_count = sample_count;
      info.vertex_input_state.num_vertex_buffers = 1;
      info.vertex_input_state.vertex_buffer_descriptions = &vertex_buffer_description;
      info.vertex_input_state.num_vertex_attributes = 2;
      info.vertex_input_state.vertex_attributes = vertex_attributes;
      return SDL_CreateGPUGraphicsPipeline(device_, &info);
    };

    motion_blur_accumulate_pipeline_ = create_pipeline(
        motion_blur_accumulate_shader_, kMotionBlurSlotFormat, SDL_GPU_SAMPLECOUNT_1, true);
    // The composite is written where the scene would have been drawn (the MSAA target when MSAA is
    // on), so the UI pass after it runs exactly as without motion blur. Drawing the UI straight
    // into the single sample swapchain with ImGui's MSAA pipeline made the crosshair flicker.
    motion_blur_composite_pipeline_ =
        create_pipeline(motion_blur_composite_shader_,
                        SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_),
                        msaa_sample_count_,
                        false);
    if (motion_blur_accumulate_pipeline_ == nullptr || motion_blur_composite_pipeline_ == nullptr) {
      Logger::get()->error("Failed to create motion blur pipelines: {}", SDL_GetError());
      ReleaseMotionBlurPipelines();
      return true;
    }
    // Optional: without it scanline sync shows frames as drawn.
    if (late_warp_shader_ != nullptr) {
      motion_blur_resolve_pipeline_ =
          create_pipeline(motion_blur_composite_shader_,
                          SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_),
                          SDL_GPU_SAMPLECOUNT_1,
                          false);
      late_warp_pipeline_ =
          create_pipeline(late_warp_shader_,
                          SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_),
                          msaa_sample_count_,
                          false);
    }
    // Optional: without it a shown frame accumulates before it composites, as every frame does.
    if (motion_blur_composite_live_shader_ != nullptr) {
      motion_blur_composite_live_pipeline_ =
          create_pipeline(motion_blur_composite_live_shader_,
                          SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_),
                          msaa_sample_count_,
                          false);
    }

    SDL_GPUSamplerCreateInfo sampler_info{};
    sampler_info.min_filter = SDL_GPU_FILTER_LINEAR;
    sampler_info.mag_filter = SDL_GPU_FILTER_LINEAR;
    sampler_info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sampler_info.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler_info.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler_info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    blur_linear_sampler_ = SDL_CreateGPUSampler(device_, &sampler_info);
    sampler_info.min_filter = SDL_GPU_FILTER_NEAREST;
    sampler_info.mag_filter = SDL_GPU_FILTER_NEAREST;
    blur_nearest_sampler_ = SDL_CreateGPUSampler(device_, &sampler_info);
    if (blur_linear_sampler_ == nullptr || blur_nearest_sampler_ == nullptr) {
      Logger::get()->error("Failed to create motion blur samplers: {}", SDL_GetError());
      ReleaseMotionBlurPipelines();
    }
    return true;
  }

  bool IsMotionBlurAvailable() const {
    return motion_blur_accumulate_pipeline_ != nullptr &&
           motion_blur_composite_pipeline_ != nullptr && blur_linear_sampler_ != nullptr &&
           blur_nearest_sampler_ != nullptr;
  }

  void ReleaseMotionBlurPipelines() {
    for (SDL_GPUGraphicsPipeline** pipeline :
         {&motion_blur_accumulate_pipeline_,
          &motion_blur_composite_pipeline_,
          &motion_blur_composite_live_pipeline_,
          &motion_blur_resolve_pipeline_,
          &late_warp_pipeline_}) {
      if (*pipeline != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, *pipeline);
        *pipeline = nullptr;
      }
    }
    for (SDL_GPUSampler** sampler : {&blur_linear_sampler_, &blur_nearest_sampler_}) {
      if (*sampler != nullptr) {
        SDL_ReleaseGPUSampler(device_, *sampler);
        *sampler = nullptr;
      }
    }
  }

  void ReleaseMotionBlurTargets() {
    num_deferred_blur_pieces_ = 0;
    for (SDL_GPUTexture** texture : {&scene_msaa_texture_, &scene_depth_texture_}) {
      if (*texture != nullptr) {
        SDL_ReleaseGPUTexture(device_, *texture);
        *texture = nullptr;
      }
    }
    if (scene_linear_view_ != nullptr) {
      SDL_ReleaseGPUTexture(device_, scene_linear_view_);
      scene_linear_view_ = nullptr;
    }
    if (scene_texture_ != nullptr) {
      SDL_ReleaseGPUTexture(device_, scene_texture_);
      scene_texture_ = nullptr;
    }
    for (SDL_GPUTexture*& slot : blur_slot_textures_) {
      if (slot != nullptr) {
        SDL_ReleaseGPUTexture(device_, slot);
        slot = nullptr;
      }
    }
    blur_target_width_ = 0;
    blur_target_height_ = 0;
  }

  Uint32 SceneWidth() const {
    return render_target_width_ + 2 * scene_guard_;
  }
  Uint32 SceneHeight() const {
    return render_target_height_ + 2 * scene_guard_;
  }

  // The scene targets' projection: the screen's widened by the guard band, so that the screen's
  // pixels are the same pixels, scene_guard_ in from each edge.
  glm::mat4 SceneProjection(const glm::mat4& projection) const {
    if (scene_guard_ == 0) {
      return projection;
    }
    glm::mat4 widen(1.0f);
    widen[0][0] = static_cast<float>(render_target_width_) / SceneWidth();
    widen[1][1] = static_cast<float>(render_target_height_) / SceneHeight();
    return widen * projection;
  }

  // Blur targets are only allocated while blur is in use (about 100mb at 1080p). With scanline
  // sync, which may warp the frame late, they get the guard band.
  bool EnsureMotionBlurTargets() {
    scene_guard_ = scanline_sync_ && !headless_ && late_warp_pipeline_ != nullptr &&
                           motion_blur_resolve_pipeline_ != nullptr
                       ? kLateWarpGuardPixels
                       : 0;
    if (blur_target_width_ == SceneWidth() && blur_target_height_ == SceneHeight() &&
        scene_texture_ != nullptr && (scene_guard_ > 0) == (scene_depth_texture_ != nullptr)) {
      return true;
    }
    ReleaseMotionBlurTargets();
    ResetMotionBlurHistory();
    if (render_target_width_ == 0 || render_target_height_ == 0) {
      return false;
    }

    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.width = SceneWidth();
    info.height = SceneHeight();
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    // Must match the swapchain: an MSAA scene can only resolve into the same format.
    info.format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
    scene_texture_ = SDL_CreateGPUTexture(device_, &info);
    bool ok = scene_texture_ != nullptr;
    if (ok) {
      // The smear taps read the scene through a view in the sRGB variant of its format: the
      // texture unit decodes to linear light, for free, before it filters. Decoding in the shader
      // took a fifth of the accumulate pass's time (measured on an M1).
      SDL_GPUTextureCreateInfo view_info = info;
      view_info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
      view_info.format = SrgbVariant(info.format);
      view_info.props = SDL_CreateProperties();
      SDL_SetPointerProperty(
          view_info.props, SDL_PROP_GPU_TEXTURE_CREATE_GYAR_VIEW_OF_POINTER, scene_texture_);
      scene_linear_view_ = view_info.format != SDL_GPU_TEXTUREFORMAT_INVALID
                               ? SDL_CreateGPUTexture(device_, &view_info)
                               : nullptr;
      SDL_DestroyProperties(view_info.props);
      ok = scene_linear_view_ != nullptr;
    }
    if (ok && scene_guard_ > 0) {
      SDL_GPUTextureCreateInfo scene_info = info;
      scene_info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
      scene_info.format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
      scene_info.sample_count = msaa_sample_count_;
      scene_depth_texture_ = SDL_CreateGPUTexture(device_, &scene_info);
      ok = scene_depth_texture_ != nullptr;
      if (ok && msaa_sample_count_ != SDL_GPU_SAMPLECOUNT_1) {
        scene_info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        scene_info.format = info.format;
        scene_msaa_texture_ = SDL_CreateGPUTexture(device_, &scene_info);
        ok = scene_msaa_texture_ != nullptr;
      }
    }
    info.format = kMotionBlurSlotFormat;
    for (SDL_GPUTexture*& slot : blur_slot_textures_) {
      slot = ok ? SDL_CreateGPUTexture(device_, &info) : nullptr;
      ok = ok && slot != nullptr;
    }
    if (!ok) {
      Logger::get()->error("Failed to create motion blur targets: {}", SDL_GetError());
      ReleaseMotionBlurTargets();
      return false;
    }
    blur_target_width_ = SceneWidth();
    blur_target_height_ = SceneHeight();
    return true;
  }

 private:
  void ReleasePendingTextures() {
    for (SDL_GPUTexture* texture : pending_texture_releases_) {
      SDL_ReleaseGPUTexture(device_, texture);
    }
    pending_texture_releases_.clear();
  }

  bool EnsureOffscreenTarget(OffscreenTarget* target, u32 width, u32 height) {
    if (width == 0 || height == 0) {
      return false;
    }
    if (target->color != nullptr && target->width == width && target->height == height &&
        target->sample_count == (int)msaa_sample_count_) {
      return true;
    }
    ReleaseOffscreenTarget(target);
    // The scene pipelines draw in the swapchain's format and sample count.
    SDL_GPUTextureFormat format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
    auto create = [&](SDL_GPUTextureFormat texture_format,
                      SDL_GPUTextureUsageFlags usage,
                      SDL_GPUSampleCount samples) {
      SDL_GPUTextureCreateInfo info{};
      info.type = SDL_GPU_TEXTURETYPE_2D;
      info.width = width;
      info.height = height;
      info.layer_count_or_depth = 1;
      info.num_levels = 1;
      info.format = texture_format;
      info.usage = usage;
      info.sample_count = samples;
      return SDL_CreateGPUTexture(device_, &info);
    };
    target->color = create(format,
                           SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                           SDL_GPU_SAMPLECOUNT_1);
    if (msaa_sample_count_ != SDL_GPU_SAMPLECOUNT_1) {
      target->msaa = create(format, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, msaa_sample_count_);
    }
    target->depth = create(SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
                           SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET,
                           msaa_sample_count_);
    bool ok = target->color != nullptr && target->depth != nullptr &&
              (msaa_sample_count_ == SDL_GPU_SAMPLECOUNT_1 || target->msaa != nullptr);
    if (!ok) {
      Logger::get()->error("Offscreen target creation failed: {}", SDL_GetError());
      ReleaseOffscreenTarget(target);
      return false;
    }
    target->width = width;
    target->height = height;
    target->sample_count = (int)msaa_sample_count_;
    return true;
  }

  bool EnsureRenderTargets(Uint32 width, Uint32 height) {
    if (width == render_target_width_ && height == render_target_height_ &&
        depth_texture_ != nullptr) {
      return true;
    }

    if (depth_texture_ != nullptr) {
      SDL_ReleaseGPUTexture(device_, depth_texture_);
      depth_texture_ = nullptr;
    }
    if (msaa_render_texture_ != nullptr) {
      SDL_ReleaseGPUTexture(device_, msaa_render_texture_);
      msaa_render_texture_ = nullptr;
    }
    render_target_width_ = 0;
    render_target_height_ = 0;

    SDL_GPUTextureCreateInfo depth_texture_info{};
    depth_texture_info.type = SDL_GPU_TEXTURETYPE_2D;
    depth_texture_info.width = width;
    depth_texture_info.height = height;
    depth_texture_info.layer_count_or_depth = 1;
    depth_texture_info.num_levels = 1;
    depth_texture_info.sample_count = msaa_sample_count_;
    depth_texture_info.format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    depth_texture_info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    depth_texture_ = SDL_CreateGPUTexture(device_, &depth_texture_info);
    if (depth_texture_ == nullptr) {
      Logger::get()->error("ERROR: depth texture SDL_CreateGPUTexture failed: {}", SDL_GetError());
      return false;
    }

    if (msaa_sample_count_ != SDL_GPU_SAMPLECOUNT_1) {
      SDL_GPUTextureCreateInfo render_texture_info{};
      render_texture_info.type = SDL_GPU_TEXTURETYPE_2D;
      render_texture_info.width = width;
      render_texture_info.height = height;
      render_texture_info.layer_count_or_depth = 1;
      render_texture_info.num_levels = 1;
      render_texture_info.format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
      render_texture_info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
      render_texture_info.sample_count = msaa_sample_count_;
      msaa_render_texture_ = SDL_CreateGPUTexture(device_, &render_texture_info);
      if (msaa_render_texture_ == nullptr) {
        Logger::get()->error("ERROR: MSAA texture SDL_CreateGPUTexture failed: {}", SDL_GetError());
        SDL_ReleaseGPUTexture(device_, depth_texture_);
        depth_texture_ = nullptr;
        return false;
      }
    }


    render_target_width_ = width;
    render_target_height_ = height;
    return true;
  }

  void RenderDrawData(const DrawData& draw_data,
                      const SolidColorInstances& solid_color_instances,
                      RenderContext* ctx) {
    SDL_PushGPUDebugGroup(ctx->command_buffer, "Render Scene");
    RenderTextureWallsDrawData(draw_data, ctx);
    RenderSolidColorDrawData(draw_data, solid_color_instances, ctx);
    SDL_PopGPUDebugGroup(ctx->command_buffer);
  }

  void RenderTextureWallsDrawData(const DrawData& draw_data, RenderContext* ctx) {
    if (draw_data.texture_walls.empty()) {
      return;
    }
    SDL_PushGPUDebugGroup(ctx->command_buffer, "Render TextureWalls");
    Texture* last_bound_texture = nullptr;

    SDL_BindGPUGraphicsPipeline(ctx->render_pass, texture_quad_pipeline_);

    SDL_GPUBufferBinding binding{};
    binding.buffer = packed_textured_vertex_buffer_;
    binding.offset = 0;
    SDL_BindGPUVertexBuffers(ctx->render_pass, 0, &binding, 1);

    for (const TextureWallDrawData& data : draw_data.texture_walls) {
      assert(data.texture != nullptr && "Trying to render wall with no texture");
      TexScaleAndTransform tex_scale_and_transform{};
      tex_scale_and_transform.tex_scale.x = data.tex_scale.x;
      tex_scale_and_transform.tex_scale.y = data.tex_scale.y;
      tex_scale_and_transform.transform = data.transform;

      SDL_PushGPUVertexUniformData(ctx->command_buffer,
                                   0,
                                   &tex_scale_and_transform.tex_scale[0],
                                   sizeof(TexScaleAndTransform));

      SDL_PushGPUFragmentUniformData(ctx->command_buffer, 0, &data.color[0], sizeof(glm::vec4));
      if (data.texture != last_bound_texture) {
        last_bound_texture = data.texture;
        SDL_BindGPUFragmentSamplers(
            ctx->render_pass, 0, data.texture->texture_sampler_binding(), 1);
      }

      int num_vertices = kQuadNumVertices;
      int offset = textured_quad_vertices_offset_;
      if (data.is_cylinder) {
        num_vertices = num_cylinder_wall_vertices_;
        offset = textured_cylinder_wall_vertices_offset_;
      }
      SDL_DrawGPUPrimitives(ctx->render_pass, num_vertices, 1, offset, 0);
    }

    SDL_PopGPUDebugGroup(ctx->command_buffer);
  }

  void AddSolidColorInstancesOfType(std::vector<SolidColorInstanceData>& dest,
                                    const std::vector<SolidColorInstanceData>& values,
                                    u32* num_of_type) {
    i64 start_size = dest.size();
    i64 new_potential_max = dest.size() + values.size();
    i64 num_over_max = new_potential_max - kMaxSolidColorInstances;
    if (num_over_max <= 0) {
      dest.insert(dest.end(), values.begin(), values.end());
    } else {
      i64 num_to_include = values.size() - num_over_max;
      if (num_to_include > 0) {
        dest.insert(dest.end(), values.begin(), values.begin() + num_to_include);
      }
    }
    i64 end_size = dest.size();
    *num_of_type = end_size - start_size;
  };

  void UploadSolidColorInstanceData(const DrawData& draw_data,
                                    SolidColorInstances* instances,
                                    FrameTimes* times,
                                    const Stopwatch& stopwatch,
                                    RenderContext* ctx) {
    times->pack_instance_data.start = stopwatch.GetElapsedMicros();
    instances->instances.reserve(draw_data.solid_spheres.size() + draw_data.solid_cylinders.size() +
                                 draw_data.solid_quads.size() +
                                 draw_data.solid_cylinder_walls.size() +
                                 draw_data.solid_circles.size());

    AddSolidColorInstancesOfType(
        instances->instances, draw_data.solid_spheres, &instances->num_spheres);
    AddSolidColorInstancesOfType(
        instances->instances, draw_data.solid_cylinders, &instances->num_cylinders);
    AddSolidColorInstancesOfType(
        instances->instances, draw_data.solid_quads, &instances->num_quads);
    AddSolidColorInstancesOfType(
        instances->instances, draw_data.solid_cylinder_walls, &instances->num_cylinder_walls);
    AddSolidColorInstancesOfType(
        instances->instances, draw_data.solid_circles, &instances->num_circles);

    times->pack_instance_data.end = stopwatch.GetElapsedMicros();

    // Make sure we fit in the preallocated buffer size and draw nothing worst case. The above loops
    // should ensure we don't add too many items to the vector.
    if (instances->instances.size() > kMaxSolidColorInstances) {
      assert(false && "Too many items in solid color instance buffer");
      return;
    }

    if (instances->instances.empty()) {
      return;
    }

    times->upload_instance_data.start = stopwatch.GetElapsedMicros();

    SDL_PushGPUDebugGroup(ctx->command_buffer, "Upload SolidColor");

    times->upload_instance_data_memcpy.start = stopwatch.GetElapsedMicros();
    u32 data_size = sizeof(SolidColorInstanceData) * instances->instances.size();
    void* mapped_ptr =
        SDL_MapGPUTransferBuffer(device_, solid_color_instance_transfer_buffer_, /*cycle=*/true);
    SDL_memcpy(mapped_ptr, instances->instances.data(), data_size);
    SDL_UnmapGPUTransferBuffer(device_, solid_color_instance_transfer_buffer_);
    times->upload_instance_data_memcpy.end = stopwatch.GetElapsedMicros();

    times->upload_instance_data_copy_pass.start = stopwatch.GetElapsedMicros();
    SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(ctx->command_buffer);

    SDL_GPUTransferBufferLocation source = {
        .transfer_buffer = solid_color_instance_transfer_buffer_, .offset = 0};
    SDL_GPUBufferRegion destination = {
        .buffer = solid_color_instance_buffer_,
        .offset = 0,
        .size = data_size,
    };
    SDL_UploadToGPUBuffer(copy_pass, &source, &destination, false);

    SDL_EndGPUCopyPass(copy_pass);
    SDL_PopGPUDebugGroup(ctx->command_buffer);
    times->upload_instance_data.end = stopwatch.GetElapsedMicros();
    times->upload_instance_data_copy_pass.end = times->upload_instance_data.end;
  }

  void RenderSolidColorDrawData(const DrawData& draw_data,
                                const SolidColorInstances& instances,
                                RenderContext* ctx) {
    if (instances.instances.empty()) {
      return;
    }

    SDL_PushGPUDebugGroup(ctx->command_buffer, "Render SolidColor");

    SDL_BindGPUGraphicsPipeline(ctx->render_pass, solid_color_pipeline_);
    // Bind instance data.
    SDL_BindGPUVertexStorageBuffers(ctx->render_pass, 0, &solid_color_instance_buffer_, 1);
    SDL_GPUBufferBinding binding{};
    binding.buffer = packed_vertex_buffer_;
    binding.offset = 0;
    SDL_BindGPUVertexBuffers(ctx->render_pass, 0, &binding, 1);

    auto set_instance_offset_uniform = [ctx](u32 offset) {
      SolidColorInstancedUniform uniform_data;
      uniform_data.instance_offset = offset;
      SDL_PushGPUVertexUniformData(
          ctx->command_buffer, 0, &uniform_data, sizeof(SolidColorInstancedUniform));
    };

    if (instances.num_spheres > 0) {
      set_instance_offset_uniform(instances.GetSpheresOffset());
      SDL_DrawGPUPrimitives(ctx->render_pass,
                            num_sphere_vertices_,
                            instances.num_spheres,
                            sphere_vertices_offset_,
                            0);
    }

    if (instances.num_cylinders > 0) {
      set_instance_offset_uniform(instances.GetCylindersOffset());
      SDL_DrawGPUPrimitives(ctx->render_pass,
                            num_cylinder_vertices_,
                            instances.num_cylinders,
                            cylinder_vertices_offset_,
                            0);
    }

    if (instances.num_quads > 0) {
      set_instance_offset_uniform(instances.GetQuadsOffset());
      SDL_DrawGPUPrimitives(
          ctx->render_pass, kQuadNumVertices, instances.num_quads, quad_vertices_offset_, 0);
    }

    if (instances.num_cylinder_walls > 0) {
      set_instance_offset_uniform(instances.GetCylinderWallsOffset());
      SDL_DrawGPUPrimitives(ctx->render_pass,
                            num_cylinder_wall_vertices_,
                            instances.num_cylinder_walls,
                            cylinder_wall_vertices_offset_,
                            0);
    }
    if (instances.num_circles > 0) {
      set_instance_offset_uniform(instances.GetCirclesOffset());
      SDL_DrawGPUPrimitives(ctx->render_pass,
                            num_circle_vertices_,
                            instances.num_circles,
                            circle_vertices_offset_,
                            0);
    }

    SDL_PopGPUDebugGroup(ctx->command_buffer);
  }

  SDL_GPUColorTargetBlendState DefaultBlendState() {
    SDL_GPUColorTargetBlendState blend_state{};
    blend_state.enable_blend = true;
    blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
    blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    blend_state.color_write_mask = SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G |
                                   SDL_GPU_COLORCOMPONENT_B | SDL_GPU_COLORCOMPONENT_A;
    return blend_state;
  }

  bool CreateSolidColorPipeline() {
    SDL_GPUGraphicsPipelineCreateInfo pipeline_info = CreateDefaultPipelineInfo(
        solid_color_instanced_vertex_shader_, solid_color_instanced_fragment_shader_);

    SDL_GPUColorTargetDescription color_target_desc[1];
    color_target_desc[0].format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
    color_target_desc[0].blend_state = DefaultBlendState();
    pipeline_info.target_info.color_target_descriptions = color_target_desc;

    SDL_GPUVertexBufferDescription vertex_buffer_descriptions[1];
    vertex_buffer_descriptions[0].slot = 0;
    vertex_buffer_descriptions[0].pitch = sizeof(float) * 3;
    vertex_buffer_descriptions[0].input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    vertex_buffer_descriptions[0].instance_step_rate = 0;

    pipeline_info.vertex_input_state.num_vertex_buffers = 1;
    pipeline_info.vertex_input_state.vertex_buffer_descriptions = vertex_buffer_descriptions;

    SDL_GPUVertexAttribute vertex_attributes[1];
    vertex_attributes[0].location = 0;
    vertex_attributes[0].buffer_slot = 0;
    vertex_attributes[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    vertex_attributes[0].offset = 0;

    pipeline_info.vertex_input_state.num_vertex_attributes = 1;
    pipeline_info.vertex_input_state.vertex_attributes = vertex_attributes;

    solid_color_pipeline_ = SDL_CreateGPUGraphicsPipeline(device_, &pipeline_info);
    if (solid_color_pipeline_ == nullptr) {
      Logger::get()->error("ERROR: SolidColorPipeline SDL_CreateGPUGraphicsPipeline failed: {}",
                           SDL_GetError());
      return false;
    }

    return true;
  }

  bool CreateTextureQuadPipeline() {
    SDL_GPUGraphicsPipelineCreateInfo pipeline_info =
        CreateDefaultPipelineInfo(position_and_tex_coord_vertex_shader_, texture_fragment_shader_);

    SDL_GPUColorTargetDescription color_target_desc[1];
    color_target_desc[0].format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
    color_target_desc[0].blend_state = DefaultBlendState();
    pipeline_info.target_info.color_target_descriptions = color_target_desc;

    SDL_GPUVertexBufferDescription vertex_buffer_descriptions[1];
    vertex_buffer_descriptions[0].slot = 0;
    vertex_buffer_descriptions[0].pitch = sizeof(VertexAndTexCoord);
    vertex_buffer_descriptions[0].input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    vertex_buffer_descriptions[0].instance_step_rate = 0;

    pipeline_info.vertex_input_state.num_vertex_buffers = 1;
    pipeline_info.vertex_input_state.vertex_buffer_descriptions = vertex_buffer_descriptions;

    SDL_GPUVertexAttribute vertex_attributes[2];
    vertex_attributes[0].location = 0;
    vertex_attributes[0].buffer_slot = 0;
    vertex_attributes[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    vertex_attributes[0].offset = 0;

    vertex_attributes[1].location = 1;
    vertex_attributes[1].buffer_slot = 0;
    vertex_attributes[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
    vertex_attributes[1].offset = sizeof(float) * 3;

    pipeline_info.vertex_input_state.num_vertex_attributes = 2;
    pipeline_info.vertex_input_state.vertex_attributes = vertex_attributes;

    texture_quad_pipeline_ = SDL_CreateGPUGraphicsPipeline(device_, &pipeline_info);
    if (texture_quad_pipeline_ == nullptr) {
      Logger::get()->error("ERROR: TextureQuadPipeline SDL_CreateGPUGraphicsPipeline failed: {}",
                           SDL_GetError());
      return false;
    }

    return true;
  }

  SDL_GPUGraphicsPipelineCreateInfo CreateDefaultPipelineInfo(SDL_GPUShader* vertex_shader,
                                                              SDL_GPUShader* fragment_shader,
                                                              bool use_depth = true) {
    SDL_GPUGraphicsPipelineTargetInfo target_info = {};
    target_info.num_color_targets = 1;
    target_info.has_depth_stencil_target = true;
    target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;

    SDL_GPUGraphicsPipelineCreateInfo pipeline_info{};
    pipeline_info.target_info = target_info;
    pipeline_info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pipeline_info.vertex_shader = vertex_shader;
    pipeline_info.fragment_shader = fragment_shader;
    pipeline_info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    pipeline_info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_BACK;
    pipeline_info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    pipeline_info.multisample_state.sample_count = msaa_sample_count_;

    SDL_GPUDepthStencilState depth_stencil_state{};
    depth_stencil_state.enable_depth_test = true;
    depth_stencil_state.enable_depth_write = true;
    depth_stencil_state.enable_stencil_test = false;
    depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS;
    depth_stencil_state.write_mask = 0xFF;
    pipeline_info.depth_stencil_state = depth_stencil_state;

    return pipeline_info;
  }

  SDL_GPUTransferBuffer* CreatePackedGeometryVertexBuffer(
      const std::vector<VertexAndTexCoord>& quad_vertices,
      const std::vector<VertexAndTexCoord>& cylinder_wall_vertices,
      SDL_GPUCopyPass* copy_pass) {
    std::vector<float> sphere_vertices = GenerateSphereVertices(3);
    num_sphere_vertices_ = sphere_vertices.size() / 3;

    std::vector<glm::vec3> cylinder_vertices = GenerateCylinderVertices(100);
    num_cylinder_vertices_ = cylinder_vertices.size();

    auto circle_vertices = GenerateCircleVertices(200);
    num_circle_vertices_ = circle_vertices.size();

    std::vector<float> packed_data = sphere_vertices;
    packed_data.reserve(sphere_vertices.size() + (quad_vertices.size() * 3) +
                        (circle_vertices.size() * 3) + (cylinder_vertices.size() * 3) +
                        (cylinder_wall_vertices.size() * 3));

    for (const VertexAndTexCoord& vt : quad_vertices) {
      packed_data.push_back(vt.vertex.x);
      packed_data.push_back(vt.vertex.y);
      packed_data.push_back(vt.vertex.z);
    }
    for (const glm::vec3& v : cylinder_vertices) {
      packed_data.push_back(v.x);
      packed_data.push_back(v.y);
      packed_data.push_back(v.z);
    }

    for (const VertexAndTexCoord& vt : cylinder_wall_vertices) {
      packed_data.push_back(vt.vertex.x);
      packed_data.push_back(vt.vertex.y);
      packed_data.push_back(vt.vertex.z);
    }
    for (const glm::vec3& v : circle_vertices) {
      packed_data.push_back(v.x);
      packed_data.push_back(v.y);
      packed_data.push_back(v.z);
    }

    sphere_vertices_offset_ = 0;
    quad_vertices_offset_ = num_sphere_vertices_;
    cylinder_vertices_offset_ = quad_vertices_offset_ + kQuadNumVertices;
    cylinder_wall_vertices_offset_ = cylinder_vertices_offset_ + num_cylinder_vertices_;
    circle_vertices_offset_ = cylinder_wall_vertices_offset_ + num_cylinder_wall_vertices_;

    int size = sizeof(float) * packed_data.size();
    return UploadBuffer(packed_data.data(), size, copy_pass, &packed_vertex_buffer_);
  }

  SDL_GPUTransferBuffer* CreatePackedTexturedGeometryVertexBuffer(
      const std::vector<VertexAndTexCoord>& quad_vertices,
      const std::vector<VertexAndTexCoord>& cylinder_wall_vertices,
      SDL_GPUCopyPass* copy_pass) {
    std::vector<VertexAndTexCoord> packed_data;
    packed_data.reserve(quad_vertices.size() + cylinder_wall_vertices.size());
    packed_data.insert(packed_data.end(), quad_vertices.begin(), quad_vertices.end());
    packed_data.insert(
        packed_data.end(), cylinder_wall_vertices.begin(), cylinder_wall_vertices.end());

    textured_quad_vertices_offset_ = 0;
    textured_cylinder_wall_vertices_offset_ = quad_vertices.size();

    int size = sizeof(VertexAndTexCoord) * packed_data.size();
    return UploadBuffer(packed_data.data(), size, copy_pass, &packed_textured_vertex_buffer_);
  }

  SDL_GPUTransferBuffer* UploadBuffer(void* data,
                                      int size,
                                      SDL_GPUCopyPass* copy_pass,
                                      SDL_GPUBuffer** vertex_buffer_out) {
    SDL_GPUBufferCreateInfo vertex_buffer_create_info{};
    vertex_buffer_create_info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    vertex_buffer_create_info.size = size;

    SDL_GPUBuffer* vertex_buffer = SDL_CreateGPUBuffer(device_, &vertex_buffer_create_info);

    // Set up buffer data
    SDL_GPUTransferBufferCreateInfo transfer_buffer_create_info{};
    transfer_buffer_create_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transfer_buffer_create_info.size = size;
    SDL_GPUTransferBuffer* transfer_buffer =
        SDL_CreateGPUTransferBuffer(device_, &transfer_buffer_create_info);

    void* transfer_data = (void*)SDL_MapGPUTransferBuffer(device_, transfer_buffer, false);
    SDL_memcpy(transfer_data, data, size);
    SDL_UnmapGPUTransferBuffer(device_, transfer_buffer);

    SDL_GPUTransferBufferLocation location{};
    location.transfer_buffer = transfer_buffer;
    location.offset = 0;
    SDL_GPUBufferRegion region{};
    region.buffer = vertex_buffer;
    region.offset = 0;
    region.size = size;
    SDL_UploadToGPUBuffer(copy_pass, &location, &region, /*cycle=*/false);

    *vertex_buffer_out = vertex_buffer;
    return transfer_buffer;
  }

  SDL_GPUShader* solid_color_instanced_fragment_shader_ = nullptr;
  SDL_GPUShader* solid_color_instanced_vertex_shader_ = nullptr;
  SDL_GPUShader* position_and_tex_coord_vertex_shader_ = nullptr;
  SDL_GPUShader* texture_fragment_shader_ = nullptr;
  SDL_GPUGraphicsPipeline* solid_color_pipeline_;
  SDL_GPUGraphicsPipeline* texture_quad_pipeline_;
  SDL_GPUDevice* device_ = nullptr;
  SDL_Window* sdl_window_ = nullptr;

  SDL_GPUBuffer* packed_vertex_buffer_ = nullptr;
  SDL_GPUBuffer* packed_textured_vertex_buffer_ = nullptr;

  SDL_GPUBuffer* solid_color_instance_buffer_ = nullptr;
  SDL_GPUTransferBuffer* solid_color_instance_transfer_buffer_ = nullptr;

  SDL_GPUTexture* depth_texture_ = nullptr;
  SDL_GPUTexture* msaa_render_texture_ = nullptr;
  SDL_GPUGraphicsPipeline* imgui_depth_pipeline_ = nullptr;
  bool imgui_depth_pipeline_failed_ = false;

  SDL_GPUSampleCount msaa_sample_count_;

  unsigned int num_sphere_vertices_;
  unsigned int num_cylinder_wall_vertices_;
  unsigned int num_cylinder_vertices_;
  unsigned int num_circle_vertices_;

  unsigned int sphere_vertices_offset_;
  unsigned int cylinder_vertices_offset_;
  unsigned int cylinder_wall_vertices_offset_;
  unsigned int quad_vertices_offset_;
  unsigned int circle_vertices_offset_;

  unsigned int textured_cylinder_wall_vertices_offset_;
  unsigned int textured_quad_vertices_offset_;

  Uint32 render_target_width_ = 0;
  Uint32 render_target_height_ = 0;

  TextureManager texture_manager_;
  DrawData draw_data_;

  // Gaussian blur (menu backgrounds).
  SDL_GPUShader* gaussian_blur_shader_ = nullptr;
  SDL_GPUGraphicsPipeline* gaussian_blur_pipeline_ = nullptr;
  SDL_GPUSampler* gaussian_blur_sampler_ = nullptr;

  // Motion blur state.
  SDL_GPUShader* motion_blur_accumulate_shader_ = nullptr;
  SDL_GPUShader* motion_blur_composite_shader_ = nullptr;
  SDL_GPUGraphicsPipeline* motion_blur_accumulate_pipeline_ = nullptr;
  SDL_GPUGraphicsPipeline* motion_blur_composite_pipeline_ = nullptr;
  SDL_GPUShader* motion_blur_composite_live_shader_ = nullptr;
  SDL_GPUGraphicsPipeline* motion_blur_composite_live_pipeline_ = nullptr;
  SDL_GPUShader* late_warp_shader_ = nullptr;
  SDL_GPUGraphicsPipeline* late_warp_pipeline_ = nullptr;
  // The plain composite into a single sampled texture of the swapchain's format.
  SDL_GPUGraphicsPipeline* motion_blur_resolve_pipeline_ = nullptr;
  // The composite weights of the last sub-frame (RenderMotionBlurPasses).
  std::array<float, MotionBlurTimeline::kNumSlots> last_blur_weights_{};
  // The pieces of the last shown frame that are not in their slots yet (RenderMotionBlurPasses).
  std::array<DeferredBlurPiece, 2> deferred_blur_pieces_{};
  int num_deferred_blur_pieces_ = 0;
  SDL_GPUSampler* blur_linear_sampler_ = nullptr;
  SDL_GPUSampler* blur_nearest_sampler_ = nullptr;
  SDL_GPUTexture* scene_texture_ = nullptr;
  // scene_texture_ read as sRGB (see EnsureMotionBlurTargets).
  SDL_GPUTexture* scene_linear_view_ = nullptr;
  // With a guard band the scene targets are larger than the screen, so the scene can't use the
  // frame's MSAA and depth targets: it draws into these (EnsureMotionBlurTargets).
  SDL_GPUTexture* scene_msaa_texture_ = nullptr;
  SDL_GPUTexture* scene_depth_texture_ = nullptr;
  // Pixels of scene drawn past each edge of the screen (see kLateWarpGuardPixels).
  Uint32 scene_guard_ = 0;
  std::array<SDL_GPUTexture*, MotionBlurTimeline::kNumSlots> blur_slot_textures_{};
  Uint32 blur_target_width_ = 0;
  Uint32 blur_target_height_ = 0;
  bool motion_blur_active_ = false;
  MotionBlurTimeline motion_blur_timeline_;
  glm::quat previous_blur_rotation_{1, 0, 0, 0};
  bool has_previous_blur_rotation_ = false;
  u32 blur_frame_index_ = 0;
  // Paced vsync blur taps (see kPacedBlurInitialTaps).
  int paced_blur_taps_ = kPacedBlurInitialTaps;
  int frame_blur_probe_ = 0;
  bool blur_probe_many_next_ = false;
  std::vector<double> blur_probe_one_;
  std::vector<double> blur_probe_many_;
  double blur_tap_seconds_ = 0;
  bool calibration_allowed_ = true;
  float cached_refresh_rate_ = 0;
  double refresh_rate_query_seconds_ = 0;

  // Paced presentation.
  bool paced_ = false;
  // Any vsync: drawables report when they are shown (see SetPacedPresentation).
  bool synced_ = false;
  // Immediate: frames go on screen as soon as they are done, mid-scanout.
  bool tearing_ = false;
  bool scanline_sync_ = false;
  // Frames per refresh the scenario starts (SetFrameCadence), for the next frame only.
  int frame_cadence_ = 0;
  // Immediate and mailbox: how many frames per refresh the display takes without a queue.
  DrawableRateLimit drawable_rate_limit_;
  // Unsynced: when recent frames started (RenderScenario) and with which drawable, and how long
  // the last kFlipLatencySamples shown took from their start to the screen (their median is
  // GetFrameGrid's lead).
  struct UnpacedStart {
    u64 drawable = 0;
    double begin = 0;
    // Late warped frames (RenderLateWarpedFrame): when the camera was read again, else 0.
    double late = 0;
  };
  double unpaced_begin_ = 0;
  std::array<UnpacedStart, 16> unpaced_starts_{};
  size_t unpaced_start_next_ = 0;
  static constexpr int kFlipLatencySamples = 64;
  std::array<double, kFlipLatencySamples> flip_latencies_{};
  int flip_latency_count_ = 0;
  double flip_latency_median_ = 0;
  // Late warped frames: how long their scene took from the frame's start until the GPU was done
  // with it, and from the second camera read until the frame was on screen. Their sum (90th
  // percentile of the first, median of the second) is GetFrameGrid's lead for them, and the
  // second camera read waits for the second's median before the refresh.
  RunningSamples late_warp_scene_seconds_;
  RunningSamples late_warp_flip_seconds_;
  bool late_warp_active_ = false;
  // The lead GetFrameGrid last gave the scenario: frames start this long before their refresh.
  double last_grid_lead_ = 0;
  // What it did, logged every 30 s of frames.
  static constexpr int kMaxLoggedLimit = 32;
  struct UnpacedLog {
    double since = 0;
    int frames = 0;
    int waited = 0;
    std::array<int, kMaxLoggedLimit + 1> frames_at_limit{};
  };
  UnpacedLog unpaced_log_;
  // GYAR_PRESENT_TRACE: unpaced frames' times, from deciding to render one until it was shown.
  struct UnpacedFrame {
    u64 drawable = 0;
    double begin = 0;
    double acquired = 0;
    // When the camera was read for the frame (0 if it was not read late).
    double latched = 0;
    double submit = 0;
    double presented = 0;
    double reported = 0;
    int queued = 0;
    // The display clock's refresh time and period when the frame began (0 if unknown).
    double vsync = 0;
    double period = 0;
  };
  const bool unpaced_trace_ = std::getenv("GYAR_PRESENT_TRACE") != nullptr;
  UnpacedFrame unpaced_frame_;
  std::vector<UnpacedFrame> unpaced_records_;
  bool present_granted_ = false;
  FramePacer pacer_;
  // Unpaced frames start this long before their slot (about the CPU and GPU time of a frame).
  static constexpr double kUnpacedLead = 0.0005;
  static constexpr double kHeadlessPacedMargin = 0.003;
  double headless_last_target_ = 0;
  double blur_refresh_seconds_ = 0;
  std::vector<PresentedDrawable> presented_scratch_;
  double last_pacing_log_seconds_ = 0;
  // Pacer totals at the last log line.
  struct LoggedPacing {
    int shown = 0;
    int missed = 0;
    int slow = 0;
    int repeated = 0;
    int drained = 0;
    int drawable_waits = 0;
    int latency_frames = 0;
    double latency_seconds = 0;
  };
  LoggedPacing logged_pacing_;
  int logged_calibrations_ = 0;
  SDL_GPUFence* accumulate_fence_ = nullptr;
  // Presented frames whose GPU work the pacer is waiting on, oldest first.
  struct FrameFence {
    SDL_GPUFence* fence = nullptr;
    u64 drawable = 0;
    double submit = 0;
    // The blur taps of a calibration frame measuring them, 0 otherwise.
    int blur_probe = 0;
  };
  static constexpr size_t kMaxFrameFences = 8;
  std::deque<FrameFence> frame_fences_;
  // Set while drawing into an offscreen target instead of the window.
  OffscreenTarget* offscreen_ = nullptr;
  std::vector<SDL_GPUTexture*> pending_texture_releases_;
  std::string pending_ui_capture_;
  bool headless_ = false;
  // GYAR_HEADLESS_GPU: a hidden window still does all of a frame's GPU work (into a texture
  // standing in for the swapchain), so performance can be measured without a visible window.
  bool headless_gpu_ = std::getenv("GYAR_HEADLESS_GPU") != nullptr;
  SDL_GPUTexture* fake_swapchain_ = nullptr;
  u32 fake_swapchain_width_ = 0;
  u32 fake_swapchain_height_ = 0;
  std::vector<SDL_GPUFence*> headless_frame_fences_;
  OffscreenTarget capture_scene_target_;
};

}  // namespace

std::unique_ptr<Renderer> CreateRenderer(const std::vector<std::filesystem::path>& texture_dirs,
                                         const std::filesystem::path& shader_dir,
                                         SDL_GPUSampleCount msaa_sample_count,
                                         SDL_GPUDevice* device,
                                         SDL_Window* sdl_window) {
  auto renderer =
      std::make_unique<RendererImpl>(texture_dirs, msaa_sample_count, device, sdl_window);
  if (!renderer->Initialize(shader_dir)) {
    return {};
  }
  return renderer;
}

}  // namespace aim
