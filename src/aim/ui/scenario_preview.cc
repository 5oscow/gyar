#include "scenario_preview.h"

#include <algorithm>
#include <cmath>

#include "aim/core/application.h"
#include "aim/core/camera.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/settings_manager.h"
#include "aim/graphics/crosshair_renderer.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/core/font_manager.h"
#include "aim/scenario/scenario.h"
#include "aim/scenario/scenario_details.h"
#include "aim/scenario/scenario_factory.h"
#include "aim/scenario/scenario_overrides.h"
#include "aim/ui/editor/scenario_editor_common.h"
#include "aim/ui/ui_app.h"
#include "aim/ui/ui_style.h"

namespace aim {
namespace {

// The crosshair exactly as in game (same crosshair, size and theme), then shrunk with the view
// as a whole so its outlines and gaps keep their proportions.
void DrawCrosshairScaled(Application& app,
                         ImDrawList* draw_list,
                         const ImVec2& min,
                         const ImVec2& max,
                         float crosshair_size,
                         const Theme& theme) {
  if (crosshair_size <= 0) {
    return;
  }
  float view_scale = (max.y - min.y) / std::max(1.0f, ImGui::GetIO().DisplaySize.y);
  ImVec2 center((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
  draw_list->PushClipRect(min, max, true);
  int first_vertex = draw_list->VtxBuffer.Size;
  app.crosshair_renderer().Draw(
      app.settings_manager().GetCurrentCrosshair(), crosshair_size, theme, center);
  for (int i = first_vertex; i < draw_list->VtxBuffer.Size; ++i) {
    ImVec2& pos = draw_list->VtxBuffer[i].pos;
    pos = ImVec2(center.x + (pos.x - center.x) * view_scale,
                 center.y + (pos.y - center.y) * view_scale);
  }
  draw_list->PopClipRect();
}

// Thumbnails are rendered at this size in pixels and cropped to fit where they are drawn.
constexpr u32 kThumbnailHeight = 288;
// Most thumbnails kept at once (about 0.6 MB each).
constexpr size_t kMaxThumbnails = 160;
// At most this many are rendered per frame, so scrolling a big grid stays smooth.
constexpr int kThumbnailsPerFrame = 1;
// How far into the scenario the picture is taken.
constexpr double kThumbnailSeconds = 1.2;

// Previews start over after this long, so the start of the scenario keeps coming round.
constexpr float kMaxLoopSeconds = 20;
// Names the preview of a def given to DrawDefAt, so it never matches a saved scenario.
constexpr const char* kCustomDefPrefix = "\x01" "def:";
constexpr float kCornerRounding = 8;
// How often a running preview picks up theme and settings changes.
constexpr int kLookRefreshFrames = 10;

}  // namespace

void DrawCrosshairInRect(Application& app,
                         const Crosshair& crosshair,
                         float crosshair_size,
                         const Theme& theme,
                         const ImVec2& min,
                         const ImVec2& max,
                         float zoom) {
  if (crosshair_size <= 0) {
    return;
  }
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const ImVec2 fb = ImGui::GetIO().DisplayFramebufferScale;
  // Centre on a whole pixel so thin lines stay crisp.
  ImVec2 center(std::round((min.x + max.x) * 0.5f * fb.x) / fb.x,
                std::round((min.y + max.y) * 0.5f * fb.y) / fb.y);
  draw_list->PushClipRect(min, max, true);
  int first_vertex = draw_list->VtxBuffer.Size;
  app.crosshair_renderer().Draw(crosshair, crosshair_size, theme, center);
  if (zoom != 1) {
    for (int i = first_vertex; i < draw_list->VtxBuffer.Size; ++i) {
      ImVec2& pos = draw_list->VtxBuffer[i].pos;
      pos = ImVec2(center.x + (pos.x - center.x) * zoom, center.y + (pos.y - center.y) * zoom);
    }
  }
  draw_list->PopClipRect();
}

ScenarioPreview::ScenarioPreview(Application& app) : app_(app) {}

ScenarioPreview::~ScenarioPreview() {
  Clear();
}

void ScenarioPreview::Clear() {
  if (!scenario_ && scenario_name_.empty() && target_.color == nullptr) {
    return;
  }
  scenario_ = {};
  scenario_name_.clear();
  failed_ = false;
  app_.renderer().ReleaseOffscreenTarget(&target_);
}

void ScenarioPreview::Restart() {
  scenario_ = {};
  std::optional<ScenarioDef> def =
      custom_def_.has_value() ? custom_def_
                              : app_.scenario_manager().GetEvaluatedScenarioDef(scenario_name_);
  if (!def) {
    failed_ = true;
    return;
  }
  CreateScenarioParams params;
  params.name = scenario_name_;
  params.def = *def;
  params.force_start_immediately = true;
  params.preview = true;
  scenario_ = CreateScenario(params);
  failed_ = scenario_ == nullptr;
  loop_stopwatch_ = Stopwatch();
  loop_stopwatch_.Start();
}

void ScenarioPreview::DrawDefAt(ImDrawList* draw_list,
                                const ScenarioDef& def,
                                const std::string& fallback_name,
                                const ImVec2& min,
                                const ImVec2& max,
                                float rounding,
                                ImDrawFlags flags) {
  if (ui::GetInterfaceSettings().disable_previews()) {
    GetScenarioThumbnails().DrawAt(draw_list, fallback_name, min, max, rounding, true, flags);
    return;
  }
  std::string key;
  def.SerializeToString(&key);
  std::string name = kCustomDefPrefix + fallback_name;
  if (key != custom_def_key_ || !custom_def_.has_value()) {
    custom_def_ = def;
    custom_def_key_ = key;
    // Start over with the new def.
    scenario_ = {};
    failed_ = false;
    scenario_name_ = name;
  }
  DrawAt(draw_list, name, min, max, rounding, flags);
}

void ScenarioPreview::Draw(const std::string& scenario_name, const ImVec2& size) {
  ImGui::Dummy(size);
  ImVec2 min = ImGui::GetItemRectMin();
  DrawAt(ImGui::GetWindowDrawList(),
         scenario_name,
         min,
         ImVec2(min.x + size.x, min.y + size.y),
         kCornerRounding);
}

void ScenarioPreview::DrawAt(ImDrawList* draw_list,
                             const std::string& scenario_name,
                             const ImVec2& min_in,
                             const ImVec2& max_in,
                             float rounding,
                             ImDrawFlags flags) {
  if (ui::GetInterfaceSettings().disable_previews()) {
    GetScenarioThumbnails().DrawAt(draw_list, scenario_name, min_in, max_in, rounding, true, flags);
    return;
  }
  int frame = ImGui::GetFrameCount();
  if (scenario_name != scenario_name_) {
    scenario_ = {};
    scenario_name_ = scenario_name;
    failed_ = false;
    if (!scenario_name.starts_with(kCustomDefPrefix)) {
      custom_def_.reset();
      custom_def_key_.clear();
    }
  } else if (last_draw_frame_ < frame - 1) {
    // Not shown for a while (another tab, say): start from the beginning again.
    scenario_ = {};
    failed_ = false;
  }
  last_draw_frame_ = frame;
  if (!scenario_ && !failed_) {
    Restart();
  }

  // On whole device pixels, so the image is drawn 1:1 instead of resampled (blurry) when the UI is
  // scaled to a fractional pixel ratio.
  const ImVec2 fb_scale = ImGui::GetIO().DisplayFramebufferScale;
  ImVec2 min(std::round(min_in.x * fb_scale.x) / fb_scale.x,
             std::round(min_in.y * fb_scale.y) / fb_scale.y);
  ImVec2 max(std::round(max_in.x * fb_scale.x) / fb_scale.x,
             std::round(max_in.y * fb_scale.y) / fb_scale.y);
  ImVec2 size(max.x - min.x, max.y - min.y);

  SDL_GPUTexture* texture = nullptr;
  if (scenario_) {
    if (!scenario_->PreviewTick() || loop_stopwatch_.GetElapsedSeconds() > kMaxLoopSeconds) {
      Restart();
      if (scenario_) {
        scenario_->PreviewTick();
      }
    }
  }
  if (scenario_) {
    // The theme and settings in use right now, not those from when the preview started.
    if (frame - last_look_refresh_frame_ >= kLookRefreshFrames) {
      scenario_->RefreshPreviewLook();
      last_look_refresh_frame_ = frame;
    }
    u32 width = static_cast<u32>(std::max(1.0f, std::round(size.x * fb_scale.x)));
    u32 height = static_cast<u32>(std::max(1.0f, std::round(size.y * fb_scale.y)));
    const ScenarioDef& def = scenario_->def();
    glm::mat4 projection = GetPerspectiveTransformation(
        ScreenInfo(width, height), def.room().horizontal_fov(), def.room().view_distance());
    texture = app_.renderer().RenderScenarioOffscreen(&target_,
                                                      width,
                                                      height,
                                                      projection,
                                                      def.room(),
                                                      def.shot_type().type_case(),
                                                      scenario_->theme(),
                                                      scenario_->settings().health_bar(),
                                                      scenario_->targets(),
                                                      scenario_->look_at());
  }

  if (texture == nullptr) {
    // Fall back to the still picture while the live one can't run.
    GetScenarioThumbnails().DrawAt(draw_list, scenario_name, min, max, rounding, true, flags);
    return;
  }
  draw_list->AddImageRounded(
      (ImTextureID)texture, min, max, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rounding, flags);
  DrawCrosshairScaled(app_, draw_list, min, max, scenario_->settings().crosshair_size(),
                      scenario_->theme());
  draw_list->AddRect(min, max, ui::ToU32(ui::color::kWhite, 0.06f), rounding, 1.0f, flags);
}

float ScenarioPreview::ViewAspectRatio() {
  ImVec2 display = ImGui::GetIO().DisplaySize;
  if (display.x <= 0 || display.y <= 0) {
    return 16.0f / 9;
  }
  return std::clamp(display.x / display.y, 1.0f, 3.0f);
}

ScenarioThumbnails::ScenarioThumbnails(Application& app) : app_(app) {}

void ScenarioThumbnails::InvalidateAll() {
  for (auto& [name, entry] : entries_) {
    entry.stale = true;
    entry.failed = false;
  }
}

void ScenarioThumbnails::CheckLook() {
  int frame = ImGui::GetFrameCount();
  if (frame - last_look_check_frame_ < 30) {
    return;
  }
  last_look_check_frame_ = frame;
  Settings settings = app_.settings_manager().GetCurrentSettings();
  Theme theme = app_.settings_manager().GetTheme(settings.theme_name());
  std::string key = settings.theme_name();
  std::string theme_bytes;
  theme.SerializeToString(&theme_bytes);
  key += theme_bytes;
  if (key != look_key_) {
    if (!look_key_.empty()) {
      InvalidateAll();
    }
    look_key_ = key;
  }
}

bool ScenarioThumbnails::Render(const std::string& scenario_name, Entry* entry) {
  std::optional<ScenarioDef> def = app_.scenario_manager().GetEvaluatedScenarioDef(scenario_name);
  if (!def) {
    return false;
  }
  CreateScenarioParams params;
  params.name = scenario_name;
  params.def = *def;
  params.force_start_immediately = true;
  params.preview = true;
  std::unique_ptr<Scenario> scenario = CreateScenario(params);
  if (!scenario) {
    return false;
  }
  scenario->PreviewAdvance(kThumbnailSeconds);
  float aspect = ScenarioPreview::ViewAspectRatio();
  u32 height = kThumbnailHeight;
  u32 width = static_cast<u32>(std::round(height * aspect));
  const ScenarioDef& played = scenario->def();
  glm::mat4 projection = GetPerspectiveTransformation(
      ScreenInfo(width, height), played.room().horizontal_fov(), played.room().view_distance());
  SDL_GPUTexture* image = app_.renderer().RenderScenarioOffscreen(&scratch_,
                                                                   width,
                                                                   height,
                                                                   projection,
                                                                   played.room(),
                                                                   played.shot_type().type_case(),
                                                                   scenario->theme(),
                                                                   scenario->settings().health_bar(),
                                                                   scenario->targets(),
                                                                   scenario->look_at());
  if (image == nullptr) {
    return false;
  }
  SDL_GPUTexture* copy = app_.renderer().CopyOffscreenImage(scratch_);
  if (copy == nullptr) {
    return false;
  }
  if (entry->texture != nullptr) {
    app_.renderer().ReleaseTexture(entry->texture);
  }
  entry->texture = copy;
  entry->width = width;
  entry->height = height;
  entry->stale = false;
  return true;
}

void ScenarioThumbnails::Evict() {
  while (entries_.size() > kMaxThumbnails) {
    auto oldest = entries_.end();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
      if (oldest == entries_.end() || it->second.last_used_frame < oldest->second.last_used_frame) {
        oldest = it;
      }
    }
    if (oldest == entries_.end() || oldest->second.last_used_frame >= ImGui::GetFrameCount() - 1) {
      // Everything is on screen right now.
      return;
    }
    if (oldest->second.texture != nullptr) {
      app_.renderer().ReleaseTexture(oldest->second.texture);
    }
    entries_.erase(oldest);
  }
}

void ScenarioThumbnails::DrawAt(ImDrawList* draw_list,
                                const std::string& scenario_name,
                                const ImVec2& min_in,
                                const ImVec2& max_in,
                                float rounding,
                                bool draw_crosshair,
                                ImDrawFlags flags) {
  CheckLook();
  int frame = ImGui::GetFrameCount();
  if (frame != budget_frame_) {
    budget_frame_ = frame;
    renders_this_frame_ = 0;
  }
  const ImVec2 fb = ImGui::GetIO().DisplayFramebufferScale;
  ImVec2 min(std::round(min_in.x * fb.x) / fb.x, std::round(min_in.y * fb.y) / fb.y);
  ImVec2 max(std::round(max_in.x * fb.x) / fb.x, std::round(max_in.y * fb.y) / fb.y);
  if (rounding < 0) {
    rounding = kCornerRounding;
  }
  bool visible = ImGui::IsRectVisible(min, max);
  Entry& entry = entries_[scenario_name];
  entry.last_used_frame = frame;
  if (visible && (entry.texture == nullptr || entry.stale) && !entry.failed &&
      renders_this_frame_ < kThumbnailsPerFrame) {
    ++renders_this_frame_;
    if (!Render(scenario_name, &entry) && entry.texture == nullptr) {
      entry.failed = true;
    }
  }
  if (entry.texture == nullptr) {
    // Placeholder with a soft sweep while it waits its turn.
    draw_list->AddRectFilled(min, max, ui::ToU32(ui::color::kSurfaceHigh), rounding, flags);
    if (!entry.failed) {
      float t = std::fmod((float)ImGui::GetTime() * 0.8f, 1.0f);
      float w = max.x - min.x;
      float x = min.x + (w * 1.6f) * t - w * 0.3f;
      draw_list->PushClipRect(min, max, true);
      draw_list->AddRectFilledMultiColor(ImVec2(x - w * 0.3f, min.y),
                                         ImVec2(x, max.y),
                                         ui::ToU32(ui::color::kWhite, 0.0f),
                                         ui::ToU32(ui::color::kWhite, 0.035f),
                                         ui::ToU32(ui::color::kWhite, 0.035f),
                                         ui::ToU32(ui::color::kWhite, 0.0f));
      draw_list->PopClipRect();
    } else {
      const char* icon = icons::kCenterFocusWeak;
      ImVec2 size = ImGui::CalcTextSize(icon);
      draw_list->AddText(ImVec2((min.x + max.x - size.x) * 0.5f, (min.y + max.y - size.y) * 0.5f),
                         ui::ToU32(ui::color::kTextFaint),
                         icon);
    }
  } else {
    // Cover: crop the picture to the box's shape, keeping its centre.
    float box_aspect = (max.x - min.x) / std::max(1.0f, max.y - min.y);
    float image_aspect = entry.width / (float)std::max(1u, entry.height);
    ImVec2 uv0(0, 0);
    ImVec2 uv1(1, 1);
    if (box_aspect > image_aspect) {
      float v = image_aspect / box_aspect;
      uv0.y = (1 - v) * 0.5f;
      uv1.y = 1 - uv0.y;
    } else {
      float u = box_aspect / image_aspect;
      uv0.x = (1 - u) * 0.5f;
      uv1.x = 1 - uv0.x;
    }
    draw_list->AddImageRounded(
        (ImTextureID)entry.texture, min, max, uv0, uv1, IM_COL32_WHITE, rounding, flags);
    if (draw_crosshair) {
      Settings settings = app_.settings_manager().GetCurrentSettings();
      DrawCrosshairScaled(app_,
                          draw_list,
                          min,
                          max,
                          settings.crosshair_size(),
                          app_.settings_manager().GetTheme(settings.theme_name()));
    }
  }
  Evict();
}

void ScenarioThumbnails::Draw(const std::string& scenario_name, const ImVec2& size, float rounding) {
  ImGui::Dummy(size);
  DrawAt(ImGui::GetWindowDrawList(),
         scenario_name,
         ImGui::GetItemRectMin(),
         ImGui::GetItemRectMax(),
         rounding);
}

ScenarioThumbnails& GetScenarioThumbnails() {
  // Never destroyed: its textures go with the GPU device at exit.
  static ScenarioThumbnails* thumbnails = new ScenarioThumbnails(GetUiApp());
  return *thumbnails;
}

MenuBackdrop::MenuBackdrop(Application& app) : app_(app) {
  seed_ = SDL_GetTicksNS() ^ 0x9E3779B97F4A7C15ull;
}

bool MenuBackdrop::IsActive() const {
  return scenario_ != nullptr && ImGui::GetFrameCount() - last_draw_frame_ < 3;
}

namespace {

// Whether a room surrounds the camera, so a full turn never looks out into nothing.
bool RoomSurroundsCamera(const Room& room) {
  switch (room.type_case()) {
    case Room::kSimpleRoom:
    case Room::kBarrelRoom:
      return true;
    case Room::kCylinderRoom: {
      const CylinderRoom& c = room.cylinder_room();
      if (c.width_degrees() > 0) {
        return c.width_degrees() >= 359;
      }
      if (c.width_perimeter_percent() > 0) {
        return c.width_perimeter_percent() >= 0.999f;
      }
      return c.width() <= 0 || c.width() >= 2 * 3.14159f * c.radius() * 0.999f;
    }
    default:
      return false;
  }
}

}  // namespace

bool MenuBackdrop::Start(const std::string& name, bool require_enclosed) {
  std::optional<ScenarioDef> def = app_.scenario_manager().GetEvaluatedScenarioDef(name);
  if (!def || (require_enclosed && !RoomSurroundsCamera(def->room()))) {
    return false;
  }
  CreateScenarioParams params;
  params.name = name;
  params.def = *def;
  params.force_start_immediately = true;
  params.preview = true;
  std::unique_ptr<Scenario> scenario = CreateScenario(params);
  if (scenario == nullptr) {
    return false;
  }
  // The outgoing picture fades over the new scenario.
  if (blur_.a != nullptr) {
    app_.renderer().ReleaseBlurTarget(&fading_);
    std::swap(fading_, blur_);
    fade_stopwatch_ = Stopwatch();
    fade_stopwatch_.Start();
  }
  scenario_ = std::move(scenario);
  has_drawn_ = false;
  name_ = name;
  scenario_stopwatch_ = Stopwatch();
  scenario_stopwatch_.Start();
  return true;
}

void MenuBackdrop::Next() {
  auto names = app_.scenario_manager().scenario_names();
  if (names == nullptr || names->empty()) {
    return;
  }
  // A different one each time, never the one showing. Rooms that surround the camera first: the
  // view turns all the way round.
  for (int attempt = 0; attempt < 40; ++attempt) {
    seed_ = seed_ * 6364136223846793005ull + 1442695040888963407ull;
    const std::string& name = (*names)[(seed_ >> 33) % names->size()];
    if (name != name_ && Start(name, attempt < 32)) {
      failures_ = 0;
      return;
    }
  }
  ++failures_;
}

bool MenuBackdrop::Draw(ImDrawList* draw_list, const ImVec2& min, const ImVec2& max, bool animate) {
  int frame = ImGui::GetFrameCount();
  last_draw_frame_ = frame;
  if (scenario_ == nullptr ||
      scenario_stopwatch_.GetElapsedSeconds() >= kSecondsPerScenario) {
    if (failures_ < 3) {
      Next();
    }
  }
  if (scenario_ == nullptr) {
    return false;
  }
  // Time away (a run, another screen) is not caught up: each frame simulates at most a moment.
  if (animate || !has_drawn_) {
    scenario_->BackdropTick(animate ? kTurnDegreesPerSecond : 0);
  }
  has_drawn_ = true;
  if (frame % 30 == 0) {
    scenario_->RefreshPreviewLook();
  }

  const ImVec2 fb_scale = ImGui::GetIO().DisplayFramebufferScale;
  ImVec2 size(max.x - min.x, max.y - min.y);
  // Half resolution is plenty under a blur.
  u32 width = static_cast<u32>(std::max(2.0f, std::round(size.x * fb_scale.x * 0.5f)));
  u32 height = static_cast<u32>(std::max(2.0f, std::round(size.y * fb_scale.y * 0.5f)));
  const ScenarioDef& def = scenario_->def();
  glm::mat4 projection = GetPerspectiveTransformation(
      ScreenInfo(width, height), def.room().horizontal_fov(), def.room().view_distance());
  SDL_GPUTexture* scene = app_.renderer().RenderScenarioOffscreen(&scene_,
                                                                  width,
                                                                  height,
                                                                  projection,
                                                                  def.room(),
                                                                  def.shot_type().type_case(),
                                                                  scenario_->theme(),
                                                                  scenario_->settings().health_bar(),
                                                                  scenario_->targets(),
                                                                  scenario_->look_at());
  if (scene == nullptr) {
    return false;
  }
  // Frosted, but the room and the targets still read as what they are.
  float sigma = std::max(1.5f, height * 0.0065f);
  SDL_GPUTexture* shown = app_.renderer().BlurTexture(scene, width, height, sigma, &blur_);
  if (shown == nullptr) {
    shown = scene;
  }
  draw_list->AddImage((ImTextureID)shown, min, max);
  if (fading_.a != nullptr) {
    float t = static_cast<float>(fade_stopwatch_.GetElapsedSeconds() / 1.6);
    if (t >= 1) {
      app_.renderer().ReleaseBlurTarget(&fading_);
    } else {
      float alpha = 1 - t * t * (3 - 2 * t);
      draw_list->AddImage((ImTextureID)fading_.a, min, max, ImVec2(0, 0), ImVec2(1, 1),
                          IM_COL32(255, 255, 255, (int)(alpha * 255)));
    }
  }
  return true;
}

MenuBackdrop& GetMenuBackdrop() {
  // Never destroyed: its textures go with the GPU device at exit.
  static MenuBackdrop* backdrop = new MenuBackdrop(GetUiApp());
  return *backdrop;
}

void DrawPreviewCrosshair(Application& app, const ImVec2& min, const ImVec2& max) {
  Settings settings = app.settings_manager().GetCurrentSettings();
  DrawCrosshairScaled(app,
                      ImGui::GetWindowDrawList(),
                      min,
                      max,
                      settings.crosshair_size(),
                      app.settings_manager().GetTheme(settings.theme_name()));
}

float ScenarioCardHeight(float width) {
  float font = ImGui::GetFontSize();
  float picture = std::round(width * 9.0f / 16.0f);
  // The picture, two lines for the name (scenario names are long, and differ at the end), and
  // the detail line.
  return picture + std::round(font * 0.7f) * 2 + font * 2 + 2 + 4 +
         (float)GetUiApp().font_manager().small_font_size();
}

namespace {

// Breaks a name over at most two lines of this width, at a space. The second is shortened if it
// still doesn't fit.
void SplitNameOverTwoLines(const std::string& name, float width, std::string* first,
                           std::string* second) {
  second->clear();
  if (ImGui::CalcTextSize(name.c_str()).x <= width) {
    *first = name;
    return;
  }
  size_t best = std::string::npos;
  for (size_t i = 0; i < name.size(); ++i) {
    if (name[i] != ' ') {
      continue;
    }
    if (ImGui::CalcTextSize(name.c_str(), name.c_str() + i).x > width) {
      break;
    }
    best = i;
  }
  if (best == std::string::npos) {
    *first = ui::Ellipsize(name, width);
    return;
  }
  *first = name.substr(0, best);
  *second = ui::Ellipsize(name.substr(best + 1), width);
}

}  // namespace

ScenarioCardState DrawScenarioCard(const std::string& scenario_name,
                                   const ImVec2& size,
                                   bool selected,
                                   const std::string& detail,
                                   ScenarioPreview* live_preview,
                                   const std::string& badge) {
  ScenarioCardState result;
  Application& app = GetUiApp();
  ui::TileState tile = ui::BeginTile(scenario_name.c_str(), size, selected, 0);
  result.hovered = tile.hovered;
  result.clicked = tile.clicked;
  result.double_clicked = tile.double_clicked;
  result.right_clicked = tile.right_clicked;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  float rounding = ui::CardRounding();
  float width = tile.max.x - tile.min.x;
  float picture_h = std::round(width * 9.0f / 16.0f);
  ImVec2 pic_min(tile.min.x + 1, tile.min.y + 1);
  ImVec2 pic_max(tile.max.x - 1, tile.min.y + picture_h);
  if (live_preview != nullptr && tile.hovered) {
    live_preview->DrawAt(dl, scenario_name, pic_min, pic_max, rounding - 1, ImDrawFlags_RoundCornersTop);
  } else {
    GetScenarioThumbnails().DrawAt(dl, scenario_name, pic_min, pic_max, rounding - 1, true,
                                   ImDrawFlags_RoundCornersTop);
  }
  // A soft shade at the bottom of the picture so it sits on the card.
  dl->AddRectFilledMultiColor(ImVec2(pic_min.x, pic_max.y - picture_h * 0.25f),
                              pic_max,
                              ui::ToU32(ui::color::kSurface, 0.0f),
                              ui::ToU32(ui::color::kSurface, 0.0f),
                              ui::ToU32(ui::color::kSurface, 0.55f),
                              ui::ToU32(ui::color::kSurface, 0.55f));
  if (!badge.empty()) {
    auto font = app.font_manager().UseSemiBold(app.font_manager().small_font_size() - 1.0f);
    ImVec2 ts = ImGui::CalcTextSize(badge.c_str());
    ImVec2 bmin(pic_min.x + 8, pic_min.y + 8);
    ImVec2 bmax(bmin.x + ts.x + 12, bmin.y + ts.y + 6);
    dl->AddRectFilled(bmin, bmax, ui::ToU32(ui::color::kAppBg, 0.78f), (bmax.y - bmin.y) * 0.5f);
    dl->AddText(ImVec2(bmin.x + 6, bmin.y + 3), ui::ToU32(ui::color::kText), badge.c_str());
  }
  float pad = std::round(ImGui::GetFontSize() * 0.7f);
  float text_w = width - pad * 2;
  float y = tile.min.y + picture_h + pad;
  bool shortened = false;
  bool two_lines = false;
  {
    auto font = app.font_manager().UseSemiBold();
    std::string first, second;
    SplitNameOverTwoLines(scenario_name, text_w, &first, &second);
    dl->AddText(ImVec2(tile.min.x + pad, y), ui::ToU32(ui::color::kText), first.c_str());
    if (!second.empty()) {
      dl->AddText(ImVec2(tile.min.x + pad, y + ImGui::GetFontSize() + 2),
                  ui::ToU32(ui::color::kText), second.c_str());
    }
    shortened = first.size() + second.size() + (second.empty() ? 0 : 1) != scenario_name.size();
    two_lines = !second.empty();
  }
  // The detail sits right under the name, however many lines that took.
  y += ImGui::GetFontSize() * (two_lines ? 2 : 1) + (two_lines ? 2 : 0) + 4;
  if (!detail.empty()) {
    auto font = app.font_manager().UseSmall();
    std::string d = ui::Ellipsize(detail, text_w);
    dl->AddText(ImVec2(tile.min.x + pad, y), ui::ToU32(ui::color::kTextMuted), d.c_str());
  }
  ui::EndTile();
  if (result.hovered && shortened) {
    ImGui::SetTooltip("%s", scenario_name.c_str());
  }
  return result;
}

ScenarioTags GetScenarioTags(const ScenarioDef& evaluated_def) {
  ScenarioTags tags;
  auto type_it = kScenarioTypeDisplayNameMap.find(evaluated_def.type_case());
  if (type_it != kScenarioTypeDisplayNameMap.end()) {
    tags.kinds.push_back(type_it->second);
  }
  // Overrides can change the shot type, so look at the def as it will be played.
  auto shot_type_it =
      kShotTypeDisplayNameMap.find(GetEffectiveShotType(ApplyScenarioOverrides(evaluated_def)));
  if (shot_type_it != kShotTypeDisplayNameMap.end()) {
    tags.kinds.push_back(shot_type_it->second);
  }
  tags.details = GetScenarioDetails(evaluated_def);
  return tags;
}

std::string GetScenarioSummary(const std::string& scenario_name) {
  static std::unordered_map<std::string, std::pair<std::string, int>> cache;
  int frame = ImGui::GetFrameCount();
  auto it = cache.find(scenario_name);
  if (it != cache.end() && frame - it->second.second < 600) {
    return it->second.first;
  }
  std::string summary;
  if (auto def = GetUiApp().scenario_manager().GetEvaluatedScenarioDef(scenario_name)) {
    ScenarioTags tags = GetScenarioTags(*def);
    std::vector<std::string> parts = tags.kinds;
    for (const std::string& d : tags.details) {
      parts.push_back(d);
    }
    for (int i = 0; i < (int)parts.size() && i < 4; ++i) {
      if (i > 0) {
        summary += "  ·  ";
      }
      summary += parts[i];
    }
  }
  if (cache.size() > 5000) {
    cache.clear();
  }
  cache[scenario_name] = {summary, frame};
  return summary;
}

void DrawScenarioTags(const ScenarioTags& tags) {
  const ImGuiStyle& style = ImGui::GetStyle();
  constexpr float kSpacing = 6;
  float start_x = ImGui::GetCursorPosX();
  float right = start_x + ImGui::GetContentRegionAvail().x;
  float line_end = start_x;
  bool first = true;
  auto draw = [&](const std::string& text, bool plain) {
    float width = ImGui::CalcTextSize(text.c_str()).x + style.FramePadding.x * 0.9f * 2;
    if (!first) {
      // Otherwise it goes on the next line.
      if (line_end + kSpacing + width <= right) {
        ImGui::SameLine(0, kSpacing);
      }
    }
    float x = ImGui::GetCursorPosX();
    ui::Tag(text, plain);
    line_end = x + width;
    first = false;
  };
  for (const std::string& kind : tags.kinds) {
    draw(kind, false);
  }
  for (const std::string& detail : tags.details) {
    draw(detail, true);
  }
}

ScenarioPreviewCard::ScenarioPreviewCard(Application& app) : app_(app), preview_(app) {}

void ScenarioPreviewCard::Draw(const std::string& scenario_name, float max_preview_height) {
  ImGui::IdGuard cid("ScenarioPreviewCard");
  int frame = ImGui::GetFrameCount();
  if (scenario_name != cached_name_ || frame - cached_frame_ > 60) {
    cached_name_ = scenario_name;
    cached_frame_ = frame;
    std::optional<ScenarioDef> def =
        app_.scenario_manager().GetEvaluatedScenarioDef(scenario_name);
    has_def_ = def.has_value();
    tags_ = has_def_ ? GetScenarioTags(*def) : ScenarioTags{};
    description_ = has_def_ ? def->description() : "";
  }

  {
    auto font = app_.font_manager().UseSemiBold(std::round(ImGui::GetFontSize() * 1.1f));
    ImGui::TextWrapped(scenario_name);
  }
  if (!has_def_) {
    ui::MutedText("This scenario isn't available.");
    return;
  }
  ImGui::Dummy(ImVec2(0, 2));
  DrawScenarioTags(tags_);
  ImGui::Dummy(ImVec2(0, 4));

  float aspect = ScenarioPreview::ViewAspectRatio();
  float width = ImGui::GetContentRegionAvail().x;
  float height = std::round(width / aspect);
  if (max_preview_height > 0 && height > max_preview_height) {
    height = std::round(max_preview_height);
    width = std::round(height * aspect);
  }
  preview_.Draw(scenario_name, ImVec2(width, height));

  if (!description_.empty()) {
    ImGui::Dummy(ImVec2(0, 4));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextMuted);
    ImGui::TextWrapped(description_);
    ImGui::PopStyleColor();
  }
}

}  // namespace aim
