#pragma once

#include <string>
#include <unordered_map>

#include "aim/graphics/renderer.h"
#include "aim/proto/theme.pb.h"
#include "imgui.h"

namespace aim {

class Application;

// Still pictures of room themes: a small room with a few targets, rendered with the real renderer
// (textures, shadows and all) once per theme and kept until the theme changes.
class ThemeThumbnails {
 public:
  explicit ThemeThumbnails(Application& app);

  // Draws the theme's picture filling [min, max] (cropped to fit), rendering it first if the
  // frame's budget allows, and a placeholder otherwise.
  void DrawAt(ImDrawList* draw_list,
              const std::string& theme_name,
              const ImVec2& min,
              const ImVec2& max,
              float rounding,
              ImDrawFlags flags = 0,
              bool targets = true);

  // Same for a theme that isn't saved (e.g. one being edited), keyed by its contents.
  void DrawThemeAt(ImDrawList* draw_list,
                   const Theme& theme,
                   const ImVec2& min,
                   const ImVec2& max,
                   float rounding,
                   ImDrawFlags flags = 0);

  // Renders everything again (lazily).
  void InvalidateAll();

 private:
  struct Entry {
    SDL_GPUTexture* texture = nullptr;
    u32 width = 0;
    u32 height = 0;
    std::string theme_key;
    int last_used_frame = 0;
    bool failed = false;
  };

  void DrawEntry(ImDrawList* draw_list,
                 const std::string& key,
                 const Theme& theme,
                 const ImVec2& min,
                 const ImVec2& max,
                 float rounding,
                 ImDrawFlags flags,
                 bool targets);
  bool Render(const Theme& theme, bool targets, Entry* entry);
  void Evict();

  Application& app_;
  std::unordered_map<std::string, Entry> entries_;
  std::unordered_map<std::string, std::pair<int, Theme>> theme_cache_;
  OffscreenTarget scratch_;
  int budget_frame_ = -1;
  int renders_this_frame_ = 0;
};

// The app wide theme picture cache.
ThemeThumbnails& GetThemeThumbnails();

}  // namespace aim
