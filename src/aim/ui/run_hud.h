#pragma once

#include <optional>
#include <string>

#include "aim/proto/settings.pb.h"
#include "imgui.h"

// The in-game HUD and hit feedback, drawn the same way in a run and in the previews on the
// Customize page, so what you set up is exactly what you get.
namespace aim {

struct RunHudValues {
  // Seconds left in the run, and the run's length (0 for runs without a time limit).
  float seconds_left = 0;
  float total_seconds = 0;
  float score = 0;
  std::optional<float> best_score;
  // 0..1, or unset before the first shot.
  std::optional<float> accuracy;
  int kills = 0;
  // Small text for the corner when debug stats are on ("240 fps · 8.0k ups · 34 cm/360").
  std::string debug_line;
};

// Draws the HUD over the view [min, max]. Sizes follow the view height (designed at 1080p).
// number_font is used for the timer and values (null for the current font).
void DrawRunHud(ImDrawList* draw_list,
                const ImVec2& min,
                const ImVec2& max,
                const HudSettings& hud,
                const RunHudValues& values,
                ImFont* number_font = nullptr);

// Hit feedback settings with the defaults filled in.
float HitMarkerSize(const HitFeedbackSettings& s);
float HitMarkerThickness(const HitFeedbackSettings& s);
float HitMarkerDuration(const HitFeedbackSettings& s);
ImU32 HitMarkerColor(const HitFeedbackSettings& s, bool kill);
ImU32 OnTargetColor(const HitFeedbackSettings& s);

// Draws the hit marker (four short diagonal strokes around center) age_seconds after the hit,
// fading and growing slightly. view_scale is 1 in game and smaller in previews.
void DrawHitMarker(ImDrawList* draw_list,
                   const ImVec2& center,
                   const HitFeedbackSettings& s,
                   float age_seconds,
                   bool kill,
                   float view_scale = 1);

}  // namespace aim
