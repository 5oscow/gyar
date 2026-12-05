#pragma once

#include <list>
#include <memory>
#include <optional>
#include <unordered_map>
#include <string>
#include <vector>

#include "aim/common/times.h"
#include "aim/graphics/renderer.h"
#include "aim/proto/crosshair.pb.h"
#include "aim/proto/scenario.pb.h"
#include "aim/proto/theme.pb.h"
#include "imgui.h"

namespace aim {

class Application;
class Scenario;

// A small live view of a scenario playing itself (see Scenario::PreviewTick), looping, like an
// animated thumbnail. Runs the real scenario, so it always matches what playing it looks like.
class ScenarioPreview {
 public:
  explicit ScenarioPreview(Application& app);
  ~ScenarioPreview();
  ScenarioPreview(const ScenarioPreview&) = delete;
  ScenarioPreview& operator=(const ScenarioPreview&) = delete;

  // Advances and draws the preview of scenario_name at the cursor (starting it over when the
  // scenario changes).
  void Draw(const std::string& scenario_name, const ImVec2& size);
  // Same, filling [min, max] without moving the cursor.
  void DrawAt(ImDrawList* draw_list,
              const std::string& scenario_name,
              const ImVec2& min,
              const ImVec2& max,
              float rounding,
              ImDrawFlags flags = 0);

  // Same for a scenario that isn't saved (e.g. one being built), restarting whenever def changes.
  // fallback_name's thumbnail is shown when previews are turned off.
  void DrawDefAt(ImDrawList* draw_list,
                 const ScenarioDef& def,
                 const std::string& fallback_name,
                 const ImVec2& min,
                 const ImVec2& max,
                 float rounding,
                 ImDrawFlags flags = 0);

  // Stops the preview and frees what it holds.
  void Clear();

  // Width over height of the game window, so a preview frames the scene like playing it does.
  static float ViewAspectRatio();

 private:
  void Restart();

  Application& app_;
  std::string scenario_name_;
  std::unique_ptr<Scenario> scenario_;
  // Played instead of the saved scenario when set (see DrawDefAt).
  std::optional<ScenarioDef> custom_def_;
  std::string custom_def_key_;
  OffscreenTarget target_;
  Stopwatch loop_stopwatch_;
  bool failed_ = false;
  int last_draw_frame_ = -10;
  int last_look_refresh_frame_ = -100;
};

// Still pictures of scenarios for grids and cards, rendered once (after a moment of the scenario
// playing itself) and kept, so a page full of scenarios costs nothing to draw. The live crosshair
// is drawn over them, so they always match the current crosshair.
class ScenarioThumbnails {
 public:
  explicit ScenarioThumbnails(Application& app);

  // Draws the thumbnail filling [min, max] (cropped to fit), rendering it first if the frame's
  // budget allows, and a placeholder otherwise.
  void DrawAt(ImDrawList* draw_list,
              const std::string& scenario_name,
              const ImVec2& min,
              const ImVec2& max,
              float rounding,
              bool draw_crosshair = true,
              ImDrawFlags flags = 0);
  // Same, at the cursor.
  void Draw(const std::string& scenario_name, const ImVec2& size, float rounding = -1);

  // Renders everything again (lazily), e.g. after the theme changed.
  void InvalidateAll();

 private:
  struct Entry {
    SDL_GPUTexture* texture = nullptr;
    u32 width = 0;
    u32 height = 0;
    int last_used_frame = 0;
    bool stale = false;
    bool failed = false;
  };
  bool Render(const std::string& scenario_name, Entry* entry);
  void Evict();
  void CheckLook();

  Application& app_;
  std::unordered_map<std::string, Entry> entries_;
  OffscreenTarget scratch_;
  int budget_frame_ = -1;
  int renders_this_frame_ = 0;
  int last_look_check_frame_ = -100;
  std::string look_key_;
};

// The app wide thumbnail cache.
ScenarioThumbnails& GetScenarioThumbnails();

// The menus' live background: a scenario from the library playing in the background (targets
// moving as they do, static ones staying put) while the view turns slowly to the right, frosted by
// a blur so the interface on top stays readable. Another scenario takes over every few minutes,
// crossfading in.
class MenuBackdrop {
 public:
  explicit MenuBackdrop(Application& app);
  MenuBackdrop(const MenuBackdrop&) = delete;
  MenuBackdrop& operator=(const MenuBackdrop&) = delete;

  // Advances the background and draws it filling [min, max]. Returns false if there is nothing to
  // show yet (draw a plain background then). Without animate the picture holds still.
  bool Draw(ImDrawList* draw_list, const ImVec2& min, const ImVec2& max, bool animate = true);

  // The scenario in the background, or empty.
  const std::string& scenario_name() const {
    return name_;
  }
  // Moves on to another scenario now.
  void Next();
  // Whether the background was drawn recently (so the menus keep animating it when idle).
  bool IsActive() const;

  // How long each scenario stays, and how fast the view turns.
  static constexpr double kSecondsPerScenario = 600;
  static constexpr double kTurnDegreesPerSecond = 5;

 private:
  bool Start(const std::string& name, bool require_enclosed);

  Application& app_;
  std::string name_;
  std::unique_ptr<Scenario> scenario_;
  OffscreenTarget scene_;
  BlurTarget blur_;
  // The last picture of the previous scenario, fading out over the new one.
  BlurTarget fading_;
  Stopwatch fade_stopwatch_;
  Stopwatch scenario_stopwatch_;
  u64 seed_ = 0;
  int last_draw_frame_ = -100;
  int failures_ = 0;
  bool has_drawn_ = false;
};

MenuBackdrop& GetMenuBackdrop();

// Draws the current crosshair, shrunk with a view of the given height.
void DrawPreviewCrosshair(Application& app, const ImVec2& min, const ImVec2& max);

// Draws a crosshair centred in [min, max] (clipped to it), zoom times its size in game. Draws
// into the current window's draw list.
void DrawCrosshairInRect(Application& app,
                         const Crosshair& crosshair,
                         float crosshair_size,
                         const Theme& theme,
                         const ImVec2& min,
                         const ImVec2& max,
                         float zoom = 1);

// A scenario as a card: picture on top (live while hovered when live_preview is given), name and a
// detail line under it.
struct ScenarioCardState {
  bool hovered = false;
  bool clicked = false;
  bool double_clicked = false;
  bool right_clicked = false;
};
ScenarioCardState DrawScenarioCard(const std::string& scenario_name,
                                   const ImVec2& size,
                                   bool selected,
                                   const std::string& detail,
                                   ScenarioPreview* live_preview = nullptr,
                                   const std::string& badge = "");
// Height of a card of the given width (picture plus two lines of text).
float ScenarioCardHeight(float width);

// What kind of scenario it is ("Static", "Click") and its details ("60s", "3 targets", ...).
struct ScenarioTags {
  std::vector<std::string> kinds;
  std::vector<std::string> details;
};
ScenarioTags GetScenarioTags(const ScenarioDef& evaluated_def);

// The tags as one short line ("Static · Click · 60s · 3 targets"), cached.
std::string GetScenarioSummary(const std::string& scenario_name);

// Draws the tags at the cursor, wrapping to the available width.
void DrawScenarioTags(const ScenarioTags& tags);

// A scenario's name, tags, live preview and description, for screens that list scenarios
// without a panel for the selected one (playlists, guides, benchmarks).
class ScenarioPreviewCard {
 public:
  explicit ScenarioPreviewCard(Application& app);

  // Draws at the cursor across the available width, with the preview at most max_preview_height
  // tall (0 for no limit).
  void Draw(const std::string& scenario_name, float max_preview_height = 0);

 private:
  Application& app_;
  ScenarioPreview preview_;
  std::string cached_name_;
  int cached_frame_ = 0;
  bool has_def_ = false;
  ScenarioTags tags_;
  std::string description_;
};

}  // namespace aim
