#include "theme_preview.h"

#include <algorithm>
#include <cmath>

#include "aim/common/mat_icons.h"
#include "aim/common/util.h"
#include "aim/core/application.h"
#include "aim/core/camera.h"
#include "aim/core/settings_manager.h"
#include "aim/core/target.h"
#include "aim/ui/ui_app.h"
#include "aim/ui/ui_style.h"

namespace aim {
namespace {

constexpr u32 kThemeThumbnailHeight = 270;
constexpr u32 kThemeThumbnailWidth = 432;
constexpr size_t kMaxThemeThumbnails = 96;
constexpr int kThemeRendersPerFrame = 1;
// How often saved themes are read again (to notice edits).
constexpr int kThemeReloadFrames = 45;

Room ThumbnailRoom() {
  Room r;
  r.mutable_simple_room()->set_height(130);
  r.mutable_simple_room()->set_width(170);
  *r.mutable_camera_position() = ToStoredVec3(0, -170, 0);
  r.set_draw_floor_shadows(true);
  r.set_draw_roof_shadows(true);
  return r;
}

}  // namespace

ThemeThumbnails::ThemeThumbnails(Application& app) : app_(app) {}

void ThemeThumbnails::InvalidateAll() {
  for (auto& [key, entry] : entries_) {
    entry.theme_key.clear();
    entry.failed = false;
  }
  theme_cache_.clear();
}

bool ThemeThumbnails::Render(const Theme& theme, bool with_targets, Entry* entry) {
  Room room = ThumbnailRoom();
  TargetManager targets(room);
  auto add = [&](float x, float y, float radius, bool ghost) {
    Target t;
    t.radius = radius;
    t.wall_position = glm::vec2(x, y);
    t.is_ghost = ghost;
    targets.AddTarget(t);
  };
  if (with_targets) {
    add(0, 2, 9, false);
    add(-44, -18, 6, false);
    add(46, 22, 6.5f, true);
  }

  CameraParams camera_params(room);
  Camera camera(camera_params);
  LookAtInfo look_at = camera.GetLookAt();
  glm::mat4 projection =
      GetPerspectiveTransformation(ScreenInfo(kThemeThumbnailWidth, kThemeThumbnailHeight), 96, 0);
  HealthBarSettings no_health_bar;
  SDL_GPUTexture* image = app_.renderer().RenderScenarioOffscreen(&scratch_,
                                                                   kThemeThumbnailWidth,
                                                                   kThemeThumbnailHeight,
                                                                   projection,
                                                                   room,
                                                                   ShotType::kClickSingle,
                                                                   theme,
                                                                   no_health_bar,
                                                                   targets.GetTargets(),
                                                                   look_at);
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
  entry->width = kThemeThumbnailWidth;
  entry->height = kThemeThumbnailHeight;
  return true;
}

void ThemeThumbnails::Evict() {
  while (entries_.size() > kMaxThemeThumbnails) {
    auto oldest = entries_.end();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
      if (oldest == entries_.end() || it->second.last_used_frame < oldest->second.last_used_frame) {
        oldest = it;
      }
    }
    if (oldest == entries_.end() || oldest->second.last_used_frame >= ImGui::GetFrameCount() - 1) {
      return;
    }
    if (oldest->second.texture != nullptr) {
      app_.renderer().ReleaseTexture(oldest->second.texture);
    }
    entries_.erase(oldest);
  }
}

void ThemeThumbnails::DrawAt(ImDrawList* draw_list,
                             const std::string& theme_name,
                             const ImVec2& min,
                             const ImVec2& max,
                             float rounding,
                             ImDrawFlags flags,
                             bool targets) {
  int frame = ImGui::GetFrameCount();
  auto it = theme_cache_.find(theme_name);
  if (it == theme_cache_.end() || frame - it->second.first > kThemeReloadFrames) {
    Theme theme = app_.settings_manager().GetTheme(theme_name);
    it = theme_cache_.insert_or_assign(theme_name, std::make_pair(frame, std::move(theme))).first;
  }
  DrawEntry(draw_list, (targets ? "name:" : "bare:") + theme_name, it->second.second, min, max,
            rounding, flags, targets);
}

void ThemeThumbnails::DrawThemeAt(ImDrawList* draw_list,
                                  const Theme& theme,
                                  const ImVec2& min,
                                  const ImVec2& max,
                                  float rounding,
                                  ImDrawFlags flags) {
  DrawEntry(draw_list, "live", theme, min, max, rounding, flags, true);
}

void ThemeThumbnails::DrawEntry(ImDrawList* draw_list,
                                const std::string& key,
                                const Theme& theme,
                                const ImVec2& min_in,
                                const ImVec2& max_in,
                                float rounding,
                                ImDrawFlags flags,
                                bool targets) {
  int frame = ImGui::GetFrameCount();
  if (frame != budget_frame_) {
    budget_frame_ = frame;
    renders_this_frame_ = 0;
  }
  const ImVec2 fb = ImGui::GetIO().DisplayFramebufferScale;
  ImVec2 min(std::round(min_in.x * fb.x) / fb.x, std::round(min_in.y * fb.y) / fb.y);
  ImVec2 max(std::round(max_in.x * fb.x) / fb.x, std::round(max_in.y * fb.y) / fb.y);

  std::string theme_key;
  theme.SerializeToString(&theme_key);
  Entry& entry = entries_[key];
  entry.last_used_frame = frame;
  bool visible = ImGui::IsRectVisible(min, max);
  bool needs_render = entry.texture == nullptr || entry.theme_key != theme_key;
  if (visible && needs_render && !entry.failed && renders_this_frame_ < kThemeRendersPerFrame) {
    ++renders_this_frame_;
    if (Render(theme, targets, &entry)) {
      entry.theme_key = theme_key;
    } else if (entry.texture == nullptr) {
      entry.failed = true;
    }
  }
  if (entry.texture == nullptr) {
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
      const char* icon = icons::kPalette;
      ImVec2 size = ImGui::CalcTextSize(icon);
      draw_list->AddText(ImVec2((min.x + max.x - size.x) * 0.5f, (min.y + max.y - size.y) * 0.5f),
                         ui::ToU32(ui::color::kTextFaint),
                         icon);
    }
  } else {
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
  }
  Evict();
}

ThemeThumbnails& GetThemeThumbnails() {
  static ThemeThumbnails* thumbnails = new ThemeThumbnails(GetUiApp());
  return *thumbnails;
}

}  // namespace aim
