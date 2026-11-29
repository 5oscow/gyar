#include "run_hud.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <format>
#include <vector>

#include "aim/common/util.h"
#include "aim/ui/ui_style.h"

namespace aim {
namespace {

std::string FormatTimer(float seconds) {
  seconds = std::max(0.0f, seconds);
  if (seconds >= 60) {
    int s = (int)std::ceil(seconds);
    return std::format("{}:{:02}", s / 60, s % 60);
  }
  if (seconds >= 10) {
    return std::format("{}", (int)std::ceil(seconds));
  }
  return std::format("{:.1f}", seconds);
}

std::string FormatValue(float v) {
  if (std::abs(v) >= 10000 || std::abs(v - std::round(v)) < 0.05f) {
    return std::format("{:.0f}", v);
  }
  return std::format("{:.1f}", v);
}

struct HudItem {
  std::string caption;
  std::string value;
  ImU32 color;
};

ImU32 Col(float r, float g, float b, float a) {
  return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, std::clamp(a, 0.0f, 1.0f)));
}

}  // namespace

void DrawRunHud(ImDrawList* dl,
                const ImVec2& min,
                const ImVec2& max,
                const HudSettings& hud,
                const RunHudValues& values,
                ImFont* number_font) {
  if (number_font == nullptr) {
    number_font = ImGui::GetFont();
  }
  float view_h = max.y - min.y;
  float view_w = max.x - min.x;
  float scale = hud.has_scale() ? std::clamp(hud.scale(), 0.5f, 2.0f) : 1.0f;
  float u = view_h / 1080.0f * scale;
  float alpha = hud.has_opacity() ? std::clamp(hud.opacity(), 0.15f, 1.0f) : 1.0f;

  if (hud.show_time_bar() && values.total_seconds > 0) {
    float frac = std::clamp(values.seconds_left / values.total_seconds, 0.0f, 1.0f);
    float h = std::max(2.0f, std::round(4 * view_h / 1080.0f));
    dl->AddRectFilled(min, ImVec2(max.x, min.y + h), Col(0, 0, 0, 0.35f * alpha));
    ImVec4 accent = ui::color::kAccent;
    dl->AddRectFilled(min, ImVec2(min.x + view_w * frac, min.y + h),
                      Col(accent.x, accent.y, accent.z, 0.9f * alpha));
  }

  std::vector<HudItem> items;
  ImU32 value_color = Col(1, 1, 1, 0.95f * alpha);
  if (!hud.hide_score()) {
    items.push_back({"Score", FormatValue(values.score), value_color});
  }
  if (hud.show_best() && values.best_score.has_value()) {
    bool beating = values.score > *values.best_score;
    ImVec4 h = ui::color::kHighlight;
    items.push_back({beating ? "New best" : "Best", FormatValue(*values.best_score),
                     beating ? Col(h.x, h.y, h.z, alpha) : Col(1, 1, 1, 0.6f * alpha)});
  }
  if (!hud.hide_accuracy()) {
    items.push_back({"Accuracy",
                     values.accuracy.has_value()
                         ? std::format("{:.0f}%", std::clamp(*values.accuracy, 0.0f, 1.0f) * 100)
                         : "-",
                     value_color});
  }
  if (hud.show_kills()) {
    items.push_back({"Kills", std::format("{}", values.kills), value_color});
  }

  bool show_timer = !hud.hide_timer();
  float timer_size = std::round(56 * u);
  float value_size = std::round(26 * u);
  float caption_size = std::max(7.0f, std::round(12 * u));
  float item_pad_x = std::round(18 * u);
  float plate_pad_y = std::round(8 * u);
  float margin = std::round(26 * u) + (hud.show_time_bar() ? 4 * view_h / 1080.0f : 0);

  std::string timer_text = FormatTimer(values.seconds_left);
  ImVec2 timer_dim = show_timer ? number_font->CalcTextSizeA(timer_size, FLT_MAX, 0, timer_text.c_str())
                                : ImVec2(0, 0);

  std::vector<float> item_widths;
  float row_w = 0;
  for (const HudItem& item : items) {
    float w = std::max(
        number_font->CalcTextSizeA(value_size, FLT_MAX, 0, item.value.c_str()).x,
        ui::CaptionWidth(item.caption, caption_size));
    w += item_pad_x * 2;
    item_widths.push_back(w);
    row_w += w;
  }
  float row_h = items.empty() ? 0 : plate_pad_y * 2 + caption_size + 3 * u + value_size;
  float gap = std::round(6 * u);
  float block_w = std::max(timer_dim.x, row_w);
  float block_h = timer_dim.y + (show_timer && !items.empty() ? gap : 0) + row_h;
  if (block_w <= 0) {
    return;
  }

  float block_x;
  float block_y;
  switch (hud.position()) {
    case HUD_POSITION_TOP_LEFT:
      block_x = min.x + margin;
      block_y = min.y + margin;
      break;
    case HUD_POSITION_TOP_RIGHT:
      block_x = max.x - margin - block_w;
      block_y = min.y + margin;
      break;
    case HUD_POSITION_BOTTOM_CENTER:
      block_x = (min.x + max.x - block_w) * 0.5f;
      block_y = max.y - margin - block_h;
      break;
    case HUD_POSITION_TOP_CENTER:
    default:
      block_x = (min.x + max.x - block_w) * 0.5f;
      block_y = min.y + margin * 0.6f;
      break;
  }
  bool align_left = hud.position() == HUD_POSITION_TOP_LEFT;
  bool align_right = hud.position() == HUD_POSITION_TOP_RIGHT;
  auto x_for = [&](float w) {
    if (align_left) {
      return block_x;
    }
    if (align_right) {
      return block_x + block_w - w;
    }
    return block_x + (block_w - w) * 0.5f;
  };

  float y = std::round(block_y);
  if (show_timer) {
    float tx = std::round(x_for(timer_dim.x));
    bool urgent = values.total_seconds > 0 && values.seconds_left <= 5;
    ImVec4 warn = ui::color::kWarning;
    ImU32 timer_color = urgent ? Col(warn.x, warn.y, warn.z, alpha) : Col(1, 1, 1, alpha);
    // A soft shadow keeps it readable on bright walls.
    dl->AddText(number_font, timer_size, ImVec2(tx, y + std::max(1.0f, 2 * u)),
                Col(0, 0, 0, 0.45f * alpha), timer_text.c_str());
    dl->AddText(number_font, timer_size, ImVec2(tx, y), timer_color, timer_text.c_str());
    y += timer_dim.y + gap;
  }
  if (!items.empty()) {
    float rx = std::round(x_for(row_w));
    ImVec2 plate_min(rx, y);
    ImVec2 plate_max(rx + row_w, y + row_h);
    dl->AddRectFilled(plate_min, plate_max, Col(0.03f, 0.035f, 0.04f, 0.55f * alpha),
                      std::round(10 * u));
    dl->AddRect(plate_min, plate_max, Col(1, 1, 1, 0.06f * alpha), std::round(10 * u));
    float x = rx;
    for (size_t i = 0; i < items.size(); ++i) {
      const HudItem& item = items[i];
      float w = item_widths[i];
      float cw = ui::CaptionWidth(item.caption, caption_size);
      ui::DrawCaption(dl, ImVec2(std::round(x + (w - cw) * 0.5f), y + plate_pad_y), item.caption,
                      Col(1, 1, 1, 0.5f * alpha), caption_size);
      ImVec2 vd = number_font->CalcTextSizeA(value_size, FLT_MAX, 0, item.value.c_str());
      dl->AddText(number_font, value_size,
                  ImVec2(std::round(x + (w - vd.x) * 0.5f),
                         std::round(y + plate_pad_y + caption_size + 3 * u)),
                  item.color, item.value.c_str());
      if (i + 1 < items.size()) {
        float sx = std::round(x + w);
        dl->AddLine(ImVec2(sx, y + plate_pad_y * 1.4f), ImVec2(sx, y + row_h - plate_pad_y * 1.4f),
                    Col(1, 1, 1, 0.08f * alpha));
      }
      x += w;
    }
  }

  if (hud.show_debug_stats() && !values.debug_line.empty()) {
    float s = std::max(8.0f, std::round(13 * view_h / 1080.0f));
    ImVec2 d = ImGui::GetFont()->CalcTextSizeA(s, FLT_MAX, 0, values.debug_line.c_str());
    ImVec2 p(min.x + std::round(14 * view_h / 1080.0f), max.y - d.y - std::round(12 * view_h / 1080.0f));
    dl->AddText(ImGui::GetFont(), s, ImVec2(p.x + 1, p.y + 1), Col(0, 0, 0, 0.5f),
                values.debug_line.c_str());
    dl->AddText(ImGui::GetFont(), s, p, Col(1, 1, 1, 0.6f), values.debug_line.c_str());
  }
}

float HitMarkerSize(const HitFeedbackSettings& s) {
  return s.has_hit_marker_size() ? std::clamp(s.hit_marker_size(), 3.0f, 60.0f) : 10.0f;
}

float HitMarkerThickness(const HitFeedbackSettings& s) {
  return s.has_hit_marker_thickness() ? std::clamp(s.hit_marker_thickness(), 1.0f, 8.0f) : 2.0f;
}

float HitMarkerDuration(const HitFeedbackSettings& s) {
  return s.has_hit_marker_duration() ? std::clamp(s.hit_marker_duration(), 0.03f, 1.0f) : 0.12f;
}

ImU32 HitMarkerColor(const HitFeedbackSettings& s, bool kill) {
  if (kill) {
    return s.has_kill_marker_color() ? ToImCol32(s.kill_marker_color()) : IM_COL32(255, 77, 77, 255);
  }
  return s.has_hit_marker_color() ? ToImCol32(s.hit_marker_color()) : IM_COL32(255, 255, 255, 255);
}

ImU32 OnTargetColor(const HitFeedbackSettings& s) {
  return s.has_on_target_color() ? ToImCol32(s.on_target_color()) : IM_COL32(255, 90, 90, 255);
}

void DrawHitMarker(ImDrawList* dl,
                   const ImVec2& center,
                   const HitFeedbackSettings& s,
                   float age_seconds,
                   bool kill,
                   float view_scale) {
  float duration = HitMarkerDuration(s) * (kill ? 1.6f : 1.0f);
  if (age_seconds < 0 || age_seconds > duration) {
    return;
  }
  float t = age_seconds / duration;
  float fade = 1 - t * t;
  float size = HitMarkerSize(s) * (kill ? 1.25f : 1.0f) * (1 + 0.18f * t) * view_scale;
  float thickness = std::max(1.0f, HitMarkerThickness(s) * view_scale);
  float inner = size * 0.42f;
  ImVec4 color = ImGui::ColorConvertU32ToFloat4(HitMarkerColor(s, kill));
  color.w *= fade;
  ImU32 shadow = ImGui::ColorConvertFloat4ToU32(ImVec4(0, 0, 0, 0.45f * fade));
  ImU32 col = ImGui::ColorConvertFloat4ToU32(color);
  const float d = 0.70710678f;
  for (int pass = 0; pass < 2; ++pass) {
    for (int i = 0; i < 4; ++i) {
      float sx = (i == 0 || i == 3) ? 1.0f : -1.0f;
      float sy = (i < 2) ? 1.0f : -1.0f;
      ImVec2 a(center.x + sx * d * inner, center.y + sy * d * inner);
      ImVec2 b(center.x + sx * d * size, center.y + sy * d * size);
      if (pass == 0) {
        dl->AddLine(a, b, shadow, thickness + 2);
      } else {
        dl->AddLine(a, b, col, thickness);
      }
    }
  }
}

}  // namespace aim
