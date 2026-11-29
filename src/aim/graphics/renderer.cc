#include "renderer.h"

#include "aim/common/imgui_ext.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "SDL3/SDL.h"  // IWYU pragma: keep
#include "SDL3/SDL_gpu.h"
#include "aim/common/log.h"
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
// Smear taps per displayed frame, shared by all sub-frames of the shutter (see SmearTapLimit).
constexpr int kMotionBlurTapsPerShutter = 64;
constexpr int kMotionBlurMaxTaps = 48;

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
    ReleasePendingTextures();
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
    for (SDL_GPUShader** shader : {&motion_blur_accumulate_shader_, &motion_blur_composite_shader_}) {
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
        device_, shader_dir, "motion_blur_accumulate.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    motion_blur_composite_shader_ = LoadShader(device_,
                                               shader_dir,
                                               "motion_blur_composite.frag",
                                               SDL_GPU_SHADERSTAGE_FRAGMENT,
                                               1,
                                               MotionBlurTimeline::kNumSlots);
    position_and_tex_coord_vertex_shader_ = LoadShader(
        device_, shader_dir, "position_and_texture_coord.vert", SDL_GPU_SHADERSTAGE_VERTEX, 1);

    if (!CreateTextureQuadPipeline()) {
      return false;
    }
    if (!CreateMotionBlurPipelines()) {
      return false;
    }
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
                    RenderContext* ctx) {
    const Stopwatch& stopwatch = *ctx->stopwatch;
    FrameTimes* times = ctx->times;
    const glm::mat4 view_projection = projection * look_at.transform;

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
    target_info.mip_level = 0;
    target_info.layer_or_depth_plane = 0;
    target_info.cycle = true;

    SDL_GPUDepthStencilTargetInfo depth_stencil_target_info = {};
    depth_stencil_target_info.texture = depth_texture;
    depth_stencil_target_info.cycle = true;
    depth_stencil_target_info.clear_depth = 1;
    depth_stencil_target_info.clear_stencil = 0;
    depth_stencil_target_info.load_op = SDL_GPU_LOADOP_CLEAR;
    depth_stencil_target_info.store_op = SDL_GPU_STOREOP_STORE;
    depth_stencil_target_info.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
    depth_stencil_target_info.stencil_store_op = SDL_GPU_STOREOP_STORE;

    times->begin_render_pass = stopwatch.GetElapsedMicros();
    ctx->render_pass =
        SDL_BeginGPURenderPass(ctx->command_buffer, &target_info, 1, &depth_stencil_target_info);

    times->render_draw_data.start = stopwatch.GetElapsedMicros();
    RenderDrawData(draw_data_, solid_color_instances, ctx);
    times->render_draw_data.end = stopwatch.GetElapsedMicros();

    times->end_render_pass = stopwatch.GetElapsedMicros();
    SDL_EndGPURenderPass(ctx->render_pass);
    ctx->render_pass = nullptr;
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

  void SetPacedPresentation(bool paced) override {
    if (paced) {
      InstallPresentTimingHook();
    }
    paced_ = paced;
    present_granted_ = false;
  }

  bool IsPacedPresentation() const override {
    return paced_;
  }

  bool ShouldPresentFrame() override {
    if (headless_) {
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
    present_granted_ = pacer_.TryBeginFrame(now);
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
    DrawScenario(projection, room, shot_type, theme, health_bar, targets, look_at, &ctx);
    RenderMotionBlurPasses(&ctx, motion_blur, projection, look_at, /*composite=*/false);
    accumulate_fence_ = SDL_SubmitGPUCommandBufferAndAcquireFence(ctx.command_buffer);
  }

  // Bookkeeping after a frame went to the display queue.
  void OnFramePresented() {
    if (!paced_) {
      return;
    }
    pacer_.OnPresent(HostSeconds(), LastAcquiredDrawableId());
    present_granted_ = false;
  }

  void TakePresentedTimes() {
    presented_scratch_.clear();
    TakePresentedDrawables(&presented_scratch_);
    for (const PresentedDrawable& p : presented_scratch_) {
      pacer_.OnPresented(p.id, p.presented_seconds);
    }
    double now = HostSeconds();
    if (now - last_pacing_log_seconds_ > 30) {
      last_pacing_log_seconds_ = now;
      if (pacer_.presented_frames() > 0) {
        Logger::get()->info(
            "Paced vsync: {} frames shown, {} missed their refresh, margin {:.2f}ms, refresh "
            "{:.3f}ms",
            pacer_.presented_frames(),
            pacer_.missed_frames(),
            pacer_.margin() * 1000,
            pacer_.period() * 1000);
      }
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

    if (headless_) {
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

    if (StartRender(ctx)) {
      const bool want_blur = motion_blur > 0.001f && IsMotionBlurAvailable();
      motion_blur_active_ = want_blur && EnsureMotionBlurTargets();
      if (!motion_blur_active_) {
        ResetMotionBlurHistory();
        if (!want_blur && scene_texture_ != nullptr) {
          ReleaseMotionBlurTargets();
        }
      }
      DrawScenario(projection, room, shot_type, theme, health_bar, targets, look_at, ctx);
      if (motion_blur_active_) {
        RenderMotionBlurPasses(ctx, motion_blur, projection, look_at);
      }
      FinishRender(ctx);
    }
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
    ctx->command_buffer = SDL_AcquireGPUCommandBuffer(device_);
    ctx->times->acquire_swapchain = ctx->stopwatch->GetElapsedMicros();
    Uint32 width = 0;
    Uint32 height = 0;
    SDL_AcquireGPUSwapchainTexture(
        ctx->command_buffer, sdl_window_, &ctx->swapchain_texture, &width, &height);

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
    return true;
  }

  void FinishRender(RenderContext* ctx) {
    ctx->times->finish_render.start = ctx->stopwatch->GetElapsedMicros();
    // Setup and start a render pass
    SDL_GPUColorTargetInfo target_info = {};
    target_info.load_op = SDL_GPU_LOADOP_LOAD;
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

    SDL_PushGPUDebugGroup(ctx->command_buffer, "Render ImGui");

    ctx->times->imgui_begin_render_pass = ctx->stopwatch->GetElapsedMicros();
    auto* imgui_render_pass = SDL_BeginGPURenderPass(ctx->command_buffer, &target_info, 1, nullptr);

    ctx->times->imgui_render_draw_data = ctx->stopwatch->GetElapsedMicros();
    ImDrawData* draw_data = ImGui::GetDrawData();
    ImGui_ImplSDLGPU3_RenderDrawData(draw_data, ctx->command_buffer, imgui_render_pass);

    ctx->times->imgui_end_render_pass = ctx->stopwatch->GetElapsedMicros();
    SDL_EndGPURenderPass(imgui_render_pass);
    SDL_PopGPUDebugGroup(ctx->command_buffer);

    ctx->times->finish_render_submit_command_buffer = ctx->stopwatch->GetElapsedMicros();
    SDL_SubmitGPUCommandBuffer(ctx->command_buffer);
    ReleasePendingTextures();
    OnFramePresented();

    ctx->times->finish_render.end = ctx->stopwatch->GetElapsedMicros();
  }

  // Shutter accurate motion blur. See motion_blur.h for the model.
  //
  // Per sub-frame:
  //   1. The scene has been rendered into scene_texture_ (DrawScenario).
  //   2. Accumulate: the sub-frame, in linear light and smeared along the camera rotation of its
  //      own exposure interval, is added into the ring slot being filled.
  //   3. Composite: all slots overlapping the shutter window are averaged into the frame (the
  //      MSAA target when MSAA is on, resolved into the swapchain with the UI pass).
  // The crosshair and UI are drawn afterwards, so they stay perfectly sharp.
  void RenderMotionBlurPasses(RenderContext* ctx,
                              float strength,
                              const glm::mat4& projection,
                              const LookAtInfo& look_at,
                              bool composite = true) {
    const double now_seconds = static_cast<double>(SDL_GetTicksNS()) * 1e-9;
    const double refresh_seconds = 1.0 / DisplayRefreshRate(now_seconds);
    const double shutter_seconds = strength * refresh_seconds;

    const glm::quat rotation = glm::normalize(glm::quat_cast(glm::mat3(look_at.transform)));
    const float rotation_degrees =
        has_previous_blur_rotation_ ? RotationDegrees(previous_blur_rotation_, rotation) : 0.0f;
    const MotionBlurTimeline::FramePlan plan = motion_blur_timeline_.AddFrame(
        now_seconds, shutter_seconds, refresh_seconds, rotation_degrees);
    const glm::quat previous_rotation = has_previous_blur_rotation_ ? previous_blur_rotation_ : rotation;
    previous_blur_rotation_ = rotation;
    has_previous_blur_rotation_ = true;

    const glm::vec2 size(static_cast<float>(render_target_width_),
                         static_cast<float>(render_target_height_));

    SDL_GPUBufferBinding vertex_binding{};
    vertex_binding.buffer = packed_textured_vertex_buffer_;
    vertex_binding.offset = 0;

    // Full screen quad.
    TexScaleAndTransform quad{};
    quad.tex_scale = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    quad.transform = glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 2.0f, 1.0f)) *
                     glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1, 0, 0));

    const glm::vec4 size_uniform(1.0f / size.x, 1.0f / size.y, size.x, size.y);

    // Accumulate every piece of the sub-frame's interval into the slot of its cell.
    for (int segment_index = 0; segment_index < plan.num_segments; ++segment_index) {
      const MotionBlurTimeline::Segment& segment = plan.segments[segment_index];
      const SubFrameSmear smear =
          plan.reset ? SubFrameSmear{}
                     : PlanSubFrameSmear(projection,
                                         previous_rotation,
                                         rotation,
                                         segment.begin,
                                         segment.end,
                                         size,
                                         kMotionBlurTapSpacingPixels,
                                         SmearTapLimit(segment.weight,
                                                       kMotionBlurTapsPerShutter,
                                                       kMotionBlurMaxTaps));
      blur_frame_index_ = (blur_frame_index_ + 1) % 4096;

      SDL_GPUColorTargetInfo target{};
      target.texture = blur_slot_textures_[segment.slot];
      target.load_op = segment.clear_slot ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
      target.clear_color = SDL_FColor{0, 0, 0, 0};
      target.store_op = SDL_GPU_STOREOP_STORE;
      target.cycle = false;

      SDL_PushGPUDebugGroup(ctx->command_buffer, "Motion blur accumulate");
      SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(ctx->command_buffer, &target, 1, nullptr);
      SDL_BindGPUGraphicsPipeline(pass, motion_blur_accumulate_pipeline_);
      SDL_BindGPUVertexBuffers(pass, 0, &vertex_binding, 1);
      SDL_PushGPUVertexUniformData(ctx->command_buffer, 0, &quad, sizeof(quad));

      struct {
        glm::vec4 axial_rows[3];
        glm::vec4 tangential_rows[3];
        glm::vec4 params;
        glm::vec4 step;
        glm::vec4 size;
        glm::vec4 options;
      } uniforms;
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
      uniforms.options = glm::vec4(segment.end >= 1.0f ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
      SDL_PushGPUFragmentUniformData(ctx->command_buffer, 0, &uniforms, sizeof(uniforms));

      SDL_GPUTextureSamplerBinding scene_binding{};
      scene_binding.texture = scene_texture_;
      scene_binding.sampler = blur_linear_sampler_;
      SDL_BindGPUFragmentSamplers(pass, 0, &scene_binding, 1);

      SDL_DrawGPUPrimitives(pass, kQuadNumVertices, 1, textured_quad_vertices_offset_, 0);
      SDL_EndGPURenderPass(pass);
      SDL_PopGPUDebugGroup(ctx->command_buffer);
    }

    // Composite.
    if (composite) {
      SDL_GPUColorTargetInfo target{};
      target.texture = msaa_sample_count_ == SDL_GPU_SAMPLECOUNT_1 ? ctx->swapchain_texture
                                                                   : msaa_render_texture_;
      target.load_op = SDL_GPU_LOADOP_DONT_CARE;
      target.store_op = SDL_GPU_STOREOP_STORE;
      target.cycle = false;

      SDL_PushGPUDebugGroup(ctx->command_buffer, "Motion blur composite");
      SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(ctx->command_buffer, &target, 1, nullptr);
      SDL_BindGPUGraphicsPipeline(pass, motion_blur_composite_pipeline_);
      SDL_BindGPUVertexBuffers(pass, 0, &vertex_binding, 1);
      SDL_PushGPUVertexUniformData(ctx->command_buffer, 0, &quad, sizeof(quad));

      static_assert(MotionBlurTimeline::kNumSlots == 6, "Composite shader expects 6 slots");
      const auto& w = plan.slot_weights;
      struct {
        glm::vec4 slot_weights0;
        glm::vec4 slot_weights1;
        glm::vec4 size;
      } uniforms;
      uniforms.slot_weights0 = glm::vec4(w[0], w[1], w[2], w[3]);
      uniforms.slot_weights1 =
          glm::vec4(w[4], w[5], static_cast<float>(blur_frame_index_), 0.0f);
      uniforms.size = size_uniform;
      SDL_PushGPUFragmentUniformData(ctx->command_buffer, 0, &uniforms, sizeof(uniforms));

      SDL_GPUTextureSamplerBinding slot_bindings[MotionBlurTimeline::kNumSlots]{};
      for (int i = 0; i < MotionBlurTimeline::kNumSlots; ++i) {
        slot_bindings[i].texture = blur_slot_textures_[i];
        slot_bindings[i].sampler = blur_nearest_sampler_;
      }
      SDL_BindGPUFragmentSamplers(pass, 0, slot_bindings, MotionBlurTimeline::kNumSlots);

      SDL_DrawGPUPrimitives(pass, kQuadNumVertices, 1, textured_quad_vertices_offset_, 0);
      SDL_EndGPURenderPass(pass);
      SDL_PopGPUDebugGroup(ctx->command_buffer);
    }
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

  void ResetMotionBlurHistory() {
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
         {&motion_blur_accumulate_pipeline_, &motion_blur_composite_pipeline_}) {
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

  // Blur targets are only allocated while blur is in use (about 100mb at 1080p).
  bool EnsureMotionBlurTargets() {
    if (blur_target_width_ == render_target_width_ &&
        blur_target_height_ == render_target_height_ && scene_texture_ != nullptr) {
      return true;
    }
    ReleaseMotionBlurTargets();
    ResetMotionBlurHistory();
    if (render_target_width_ == 0 || render_target_height_ == 0) {
      return false;
    }

    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.width = render_target_width_;
    info.height = render_target_height_;
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    // Must match the swapchain: an MSAA scene can only resolve into the same format.
    info.format = SDL_GetGPUSwapchainTextureFormat(device_, sdl_window_);
    scene_texture_ = SDL_CreateGPUTexture(device_, &info);
    bool ok = scene_texture_ != nullptr;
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
    blur_target_width_ = render_target_width_;
    blur_target_height_ = render_target_height_;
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

  // Motion blur state.
  SDL_GPUShader* motion_blur_accumulate_shader_ = nullptr;
  SDL_GPUShader* motion_blur_composite_shader_ = nullptr;
  SDL_GPUGraphicsPipeline* motion_blur_accumulate_pipeline_ = nullptr;
  SDL_GPUGraphicsPipeline* motion_blur_composite_pipeline_ = nullptr;
  SDL_GPUSampler* blur_linear_sampler_ = nullptr;
  SDL_GPUSampler* blur_nearest_sampler_ = nullptr;
  SDL_GPUTexture* scene_texture_ = nullptr;
  std::array<SDL_GPUTexture*, MotionBlurTimeline::kNumSlots> blur_slot_textures_{};
  Uint32 blur_target_width_ = 0;
  Uint32 blur_target_height_ = 0;
  bool motion_blur_active_ = false;
  MotionBlurTimeline motion_blur_timeline_;
  glm::quat previous_blur_rotation_{1, 0, 0, 0};
  bool has_previous_blur_rotation_ = false;
  u32 blur_frame_index_ = 0;
  float cached_refresh_rate_ = 0;
  double refresh_rate_query_seconds_ = 0;

  // Paced presentation.
  bool paced_ = false;
  bool present_granted_ = false;
  FramePacer pacer_;
  std::vector<PresentedDrawable> presented_scratch_;
  double last_pacing_log_seconds_ = 0;
  SDL_GPUFence* accumulate_fence_ = nullptr;
  // Set while drawing into an offscreen target instead of the window.
  OffscreenTarget* offscreen_ = nullptr;
  std::vector<SDL_GPUTexture*> pending_texture_releases_;
  std::string pending_ui_capture_;
  bool headless_ = false;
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
