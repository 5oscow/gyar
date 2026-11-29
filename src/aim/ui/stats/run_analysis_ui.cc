#include "run_analysis_ui.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <vector>

#include "aim/common/imgui_ext.h"
#include "aim/common/util.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"
#include "implot.h"

namespace aim {
namespace {

using namespace ui::color;

constexpr ImPlotFlags kPlotFlags = ImPlotFlags_NoTitle | ImPlotFlags_NoMenus |
                                   ImPlotFlags_NoBoxSelect | ImPlotFlags_NoMouseText |
                                   ImPlotFlags_NoLegend;

void BeginPlotStyle() {
  ImPlot::PushStyleColor(ImPlotCol_PlotBg, ImVec4(0, 0, 0, 0));
  ImPlot::PushStyleColor(ImPlotCol_FrameBg, ImVec4(0, 0, 0, 0));
  ImPlot::PushStyleColor(ImPlotCol_PlotBorder, ImVec4(0, 0, 0, 0));
  ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2(4, 4));
}

void EndPlotStyle() {
  ImPlot::PopStyleColor(3);
  ImPlot::PopStyleVar(1);
}

int FormatSeconds(double value, char* buffer, int size, void*) {
  int seconds = static_cast<int>(std::lround(value));
  return std::snprintf(buffer, size, "%d:%02d", seconds / 60, seconds % 60);
}

std::string FormatMillis(float seconds) {
  return std::format("{} ms", static_cast<int>(std::lround(seconds * 1000)));
}

// The value below which `fraction` of values fall.
float Percentile(std::vector<float> values, float fraction) {
  if (values.empty()) {
    return 0;
  }
  size_t index = std::min(values.size() - 1, static_cast<size_t>(fraction * values.size()));
  std::nth_element(values.begin(), values.begin() + index, values.end());
  return values[index];
}

void Takeaway(const std::string& text) {
  if (text.empty()) {
    return;
  }
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(text.c_str());
  ImGui::PopTextWrapPos();
}

void Footnote(const std::string& text) {
  ImGui::PushStyleColor(ImGuiCol_Text, kTextFaint);
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(text.c_str());
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
}

void DrawHeader(const RunAnalysis& analysis, const RunAnalysisHeader& header) {
  bool first = true;
  auto tile = [&](const char* id, const std::string& caption, const std::string& value) {
    if (!first) {
      ImGui::SameLine(0, 8);
    }
    first = false;
    ui::StatTile(id, caption, value);
  };
  if (header.accuracy && !analysis.tracking) {
    tile("Accuracy", "Accuracy", std::format("{:.1f}%", *header.accuracy * 100));
  }
  if (analysis.tracking) {
    // The scored figure when there is one, so it matches the Summary tab exactly.
    float on_target = header.accuracy ? *header.accuracy : analysis.tracking->on_target_fraction;
    tile("OnTarget", "On target", std::format("{:.1f}%", on_target * 100));
    if (analysis.tracking->reaction_lag_seconds) {
      tile("ReactionLag", "Reaction lag", FormatMillis(*analysis.tracking->reaction_lag_seconds));
    }
  }
  if (!analysis.tracking || !analysis.kills.empty()) {
    tile("Kills", "Kills", std::to_string(analysis.kills.size()));
  }
  if (analysis.mean_time_to_kill) {
    tile("MeanTtk", "Mean time to kill", FormatMillis(*analysis.mean_time_to_kill));
  }
  if (analysis.tracking && header.shots > 0) {
    tile("TimeOnTarget", "Time on target", std::format("{}s of {}s", header.hits, header.shots));
  } else if (header.shots > 0) {
    tile("Hits", "Hits", std::format("{} / {}", header.hits, header.shots));
  }
  if (header.cm_per_360 > 0) {
    tile("Cm360", "cm / 360", MaybeIntToString(header.cm_per_360, 1));
  }
  if (header.fov > 0) {
    tile("Fov", "FOV", MaybeIntToString(header.fov, 1));
  }
}

void DrawTimeToKill(const RunAnalysis& analysis, float height) {
  ui::SectionLabel("Time to kill over the run");
  if (analysis.kills.empty()) {
    ImGui::Dummy(ImVec2(0, height * 0.3f));
    ui::MutedText("No kills to time in this run.");
    return;
  }
  std::vector<float> times;
  std::vector<float> millis;
  std::vector<float> trend;
  for (size_t i = 0; i < analysis.kills.size(); ++i) {
    times.push_back(analysis.kills[i].time);
    millis.push_back(analysis.kills[i].time_to_kill * 1000);
    trend.push_back(analysis.time_to_kill_trend[i] * 1000);
  }
  // Leave the odd very slow kill off the top rather than squashing the rest.
  float y_max = std::max(100.0f, Percentile(millis, 0.95f) * 1.3f);

  BeginPlotStyle();
  if (ImPlot::BeginPlot("##TimeToKill", ImVec2(-1, height), kPlotFlags)) {
    ImPlot::SetupAxis(ImAxis_X1, nullptr, ImPlotAxisFlags_NoGridLines);
    ImPlot::SetupAxis(ImAxis_Y1, nullptr);
    ImPlot::SetupAxisFormat(ImAxis_X1, FormatSeconds);
    ImPlot::SetupAxisFormat(ImAxis_Y1, "%.0f ms");
    ImPlot::SetupAxisLimits(ImAxis_X1, 0, std::max(1.0f, analysis.duration_seconds), ImPlotCond_Always);
    ImPlot::SetupAxisLimits(ImAxis_Y1, 0, y_max, ImPlotCond_Always);

    ImPlotSpec dots;
    dots.Marker = ImPlotMarker_Circle;
    dots.MarkerSize = 2.5f;
    dots.MarkerFillColor = ui::WithAlpha(kTextMuted, 0.6f);
    dots.MarkerLineColor = ui::WithAlpha(kTextMuted, 0.6f);
    ImPlot::PlotScatter("Kill", times.data(), millis.data(), times.size(), dots);
    ImPlotSpec line;
    line.LineColor = kAccent;
    line.LineWeight = 2;
    ImPlot::PlotLine("Trend", times.data(), trend.data(), times.size(), line);

    if (ImPlot::IsPlotHovered()) {
      ImPlotPoint mouse = ImPlot::GetPlotMousePos();
      auto nearest = std::min_element(times.begin(), times.end(), [&](float a, float b) {
        return std::abs(a - mouse.x) < std::abs(b - mouse.x);
      });
      size_t i = nearest - times.begin();
      ImGui::BeginTooltip();
      ImGui::TextFmt("Kill {} at {}:{:02}", i + 1, (int)times[i] / 60, (int)times[i] % 60);
      ImGui::TextFmt("Time to kill {}", FormatMillis(analysis.kills[i].time_to_kill));
      ImGui::EndTooltip();
    }
    ImPlot::EndPlot();
  }
  EndPlotStyle();
  Takeaway(analysis.time_to_kill_summary);
  Footnote("Time from each target appearing to it dying. Line = running median.");
}

// A square area showing positions relative to a target: the inner ring is the target's edge, the
// outer one kMaxShotOffset target sizes. Returns how to map an offset to the screen.
struct RingCanvas {
  ImVec2 center;
  float scale = 1;
  ImVec2 ToScreen(const glm::vec2& offset) const {
    return ImVec2(center.x + offset.x * scale, center.y - offset.y * scale);
  }
};

RingCanvas DrawRingCanvas(float height) {
  float width = ImGui::GetContentRegionAvail().x;
  float size = std::min(width, height);
  ImVec2 top_left = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(width, size));
  RingCanvas canvas;
  canvas.center = ImVec2(top_left.x + width * 0.5f, top_left.y + size * 0.5f);
  float outer = size * 0.47f;
  canvas.scale = outer / kMaxShotOffset;
  ImDrawList* draw = ImGui::GetWindowDrawList();
  ImVec2 c = canvas.center;
  draw->AddCircle(c, outer, ui::ToU32(kTextFaint, 0.5f), 96, 1);
  draw->AddCircle(c, canvas.scale, ui::ToU32(kTextMuted, 0.8f), 64, 1.5f);
  draw->AddLine(ImVec2(c.x - outer, c.y), ImVec2(c.x + outer, c.y), ui::ToU32(kTextFaint, 0.35f));
  draw->AddLine(ImVec2(c.x, c.y - outer), ImVec2(c.x, c.y + outer), ui::ToU32(kTextFaint, 0.35f));
  return canvas;
}

void DrawDot(const RingCanvas& canvas, const glm::vec2& offset, ImU32 color) {
  ImVec2 p = canvas.ToScreen(offset);
  ImGui::GetWindowDrawList()->AddRectFilled(
      ImVec2(p.x - 1.5f, p.y - 1.5f), ImVec2(p.x + 1.5f, p.y + 1.5f), color);
}

void DrawDispersion(const RunAnalysis& analysis, float height) {
  ui::SectionLabel("Shot dispersion");
  if (analysis.shots.empty()) {
    ImGui::Dummy(ImVec2(0, height * 0.3f));
    ui::MutedText("No shots to place in this run (tracking and projectile weapons aren't measured).");
    return;
  }
  RingCanvas canvas = DrawRingCanvas(height);
  const ImU32 hit_color = ui::ToU32(kText, 0.7f);
  const ImU32 miss_color = ui::ToU32(kDanger, 0.9f);
  // Hits first, so misses stay visible on top.
  for (int pass = 0; pass < 2; ++pass) {
    for (const RunShot& shot : analysis.shots) {
      if (shot.is_hit != (pass == 0)) {
        continue;
      }
      DrawDot(canvas, shot.offset, shot.is_hit ? hit_color : miss_color);
    }
  }
  // The average shot.
  ImGui::GetWindowDrawList()->AddCircle(
      canvas.ToScreen(analysis.mean_offset), 5, ui::ToU32(kAccent), 24, 2);

  Takeaway(analysis.dispersion_summary);
  Footnote(std::format("Inner ring = target edge  ·  {}% inside  ·  blue ring = average shot  ·  "
                       "red = miss",
                       static_cast<int>(std::lround(analysis.inside_fraction * 100))));
}

void DrawOnTarget(const RunAnalysis& analysis, float height) {
  ui::SectionLabel("On target over the run");
  const TrackingAnalysis& tracking = *analysis.tracking;
  std::vector<float> percents;
  for (float fraction : tracking.on_target_fractions) {
    percents.push_back(fraction * 100);
  }
  BeginPlotStyle();
  if (ImPlot::BeginPlot("##OnTarget", ImVec2(-1, height), kPlotFlags)) {
    ImPlot::SetupAxis(ImAxis_X1, nullptr, ImPlotAxisFlags_NoGridLines);
    ImPlot::SetupAxis(ImAxis_Y1, nullptr);
    ImPlot::SetupAxisFormat(ImAxis_X1, FormatSeconds);
    ImPlot::SetupAxisFormat(ImAxis_Y1, "%.0f%%");
    ImPlot::SetupAxisLimits(
        ImAxis_X1, 0, std::max(1.0f, analysis.duration_seconds), ImPlotCond_Always);
    ImPlot::SetupAxisLimits(ImAxis_Y1, 0, 105, ImPlotCond_Always);
    ImPlotSpec fill;
    fill.FillColor = kSuccess;
    fill.FillAlpha = 0.2f;
    ImPlot::PlotShaded(
        "On target fill", tracking.on_target_times.data(), percents.data(), percents.size(), 0, fill);
    ImPlotSpec line;
    line.LineColor = kSuccess;
    line.LineWeight = 2;
    line.Marker = ImPlotMarker_Circle;
    line.MarkerSize = 2;
    ImPlot::PlotLine(
        "On target", tracking.on_target_times.data(), percents.data(), percents.size(), line);
    if (ImPlot::IsPlotHovered()) {
      ImPlotPoint mouse = ImPlot::GetPlotMousePos();
      auto nearest = std::min_element(
          tracking.on_target_times.begin(), tracking.on_target_times.end(), [&](float a, float b) {
            return std::abs(a - mouse.x) < std::abs(b - mouse.x);
          });
      size_t i = nearest - tracking.on_target_times.begin();
      ImGui::BeginTooltip();
      ImGui::TextFmt("{:.0f}% on target around {:.0f}s", percents[i], tracking.on_target_times[i]);
      ImGui::EndTooltip();
    }
    ImPlot::EndPlot();
  }
  EndPlotStyle();
  Takeaway(tracking.on_target_summary);
  Footnote(std::format("Share of each second the crosshair was on the target  ·  average "
                       "{:.2f} target sizes from its centre",
                       tracking.mean_distance));
}

void DrawTrackingMotion(const RunAnalysis& analysis, float height) {
  ui::SectionLabel("Aim vs target movement");
  const TrackingAnalysis& tracking = *analysis.tracking;
  if (tracking.motion_offsets.empty()) {
    ImGui::Dummy(ImVec2(0, height * 0.3f));
    ui::MutedText("The target barely moved in this run.");
    Takeaway(tracking.reaction_summary);
    return;
  }
  RingCanvas canvas = DrawRingCanvas(height);
  const ImU32 dot_color = ui::ToU32(kText, 0.35f);
  for (const glm::vec2& offset : tracking.motion_offsets) {
    DrawDot(canvas, offset, dot_color);
  }
  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->AddCircle(canvas.ToScreen(tracking.mean_motion_offset), 5, ui::ToU32(kAccent), 24, 2);
  // Which way the target is moving.
  float outer = canvas.scale * kMaxShotOffset;
  ImVec2 arrow_start(canvas.center.x + outer * 0.45f, canvas.center.y - outer * 0.85f);
  ImVec2 arrow_end(canvas.center.x + outer * 0.85f, arrow_start.y);
  ImU32 arrow_color = ui::ToU32(kTextMuted);
  draw->AddLine(arrow_start, arrow_end, arrow_color, 1.5f);
  draw->AddTriangleFilled(ImVec2(arrow_end.x + 2, arrow_end.y),
                          ImVec2(arrow_end.x - 6, arrow_end.y - 4),
                          ImVec2(arrow_end.x - 6, arrow_end.y + 4),
                          arrow_color);
  const char* label = "target moving";
  ImVec2 label_size = ImGui::CalcTextSize(label);
  draw->AddText(ImVec2(arrow_end.x - label_size.x, arrow_start.y - label_size.y - 4),
                ui::ToU32(kTextFaint),
                label);

  Takeaway(tracking.motion_summary);
  Takeaway(tracking.reaction_summary);
  Footnote("Your crosshair relative to the target, turned so it always moves right. Inner ring = "
           "target edge, blue ring = average.");
}

void DrawAimPath(const RunAnalysis& analysis, float height) {
  ui::SectionLabel("Aim path");
  if (analysis.path_yaw.size() < 2) {
    ImGui::Dummy(ImVec2(0, height * 0.3f));
    ui::MutedText("No view angles recorded for this run.");
    return;
  }
  auto [yaw_min, yaw_max] = std::minmax_element(analysis.path_yaw.begin(), analysis.path_yaw.end());
  auto [pitch_min, pitch_max] =
      std::minmax_element(analysis.path_pitch.begin(), analysis.path_pitch.end());

  BeginPlotStyle();
  if (ImPlot::BeginPlot("##AimPath", ImVec2(-1, height), kPlotFlags | ImPlotFlags_Equal)) {
    ImPlot::SetupAxis(ImAxis_X1, nullptr, ImPlotAxisFlags_AutoFit);
    ImPlot::SetupAxis(ImAxis_Y1, nullptr, ImPlotAxisFlags_AutoFit);
    ImPlot::SetupAxisFormat(ImAxis_X1, "%.0f°");
    ImPlot::SetupAxisFormat(ImAxis_Y1, "%.0f°");

    ImPlotSpec path;
    path.LineColor = ui::WithAlpha(kTextMuted, 0.45f);
    path.LineWeight = 1;
    ImPlot::PlotLine(
        "Path", analysis.path_yaw.data(), analysis.path_pitch.data(), analysis.path_yaw.size(), path);

    auto plot_points = [](const char* label, const std::vector<glm::vec2>& points, ImVec4 color,
                          ImPlotMarker marker) {
      if (points.empty()) {
        return;
      }
      ImPlotSpec spec;
      spec.Marker = marker;
      spec.MarkerSize = 3;
      spec.MarkerFillColor = color;
      spec.MarkerLineColor = color;
      spec.Stride = sizeof(glm::vec2);
      ImPlot::PlotScatter(label, &points[0].x, &points[0].y, points.size(), spec);
    };
    plot_points("Kills", analysis.kill_points, kAccent, ImPlotMarker_Circle);
    plot_points("Misses", analysis.miss_points, kDanger, ImPlotMarker_Cross);
    ImPlot::EndPlot();
  }
  EndPlotStyle();
  Footnote(std::format("{:.0f}° wide × {:.0f}° tall  ·  blue = kill  ·  red = miss",
                       *yaw_max - *yaw_min,
                       *pitch_max - *pitch_min));
}

void DrawViewSpeed(const RunAnalysis& analysis, float height) {
  ui::SectionLabel("View speed");
  if (analysis.speeds.empty()) {
    ImGui::Dummy(ImVec2(0, height * 0.3f));
    ui::MutedText("No view angles recorded for this run.");
    return;
  }
  BeginPlotStyle();
  if (ImPlot::BeginPlot("##ViewSpeed", ImVec2(-1, height), kPlotFlags)) {
    ImPlot::SetupAxis(ImAxis_X1, nullptr, ImPlotAxisFlags_NoGridLines);
    ImPlot::SetupAxis(ImAxis_Y1, nullptr);
    ImPlot::SetupAxisFormat(ImAxis_X1, FormatSeconds);
    ImPlot::SetupAxisFormat(ImAxis_Y1, "%.0f°/s");
    ImPlot::SetupAxisLimits(ImAxis_X1, 0, std::max(1.0f, analysis.duration_seconds), ImPlotCond_Always);
    ImPlot::SetupAxisLimits(ImAxis_Y1, 0, std::max(10.0f, analysis.peak_speed * 1.05f), ImPlotCond_Always);

    ImPlotSpec fill;
    fill.FillColor = kAccent;
    fill.FillAlpha = 0.25f;
    ImPlot::PlotShaded("Speed fill",
                       analysis.speed_times.data(),
                       analysis.speeds.data(),
                       analysis.speeds.size(),
                       0,
                       fill);
    ImPlotSpec line;
    line.LineColor = kAccent;
    line.LineWeight = 1;
    ImPlot::PlotLine(
        "Speed", analysis.speed_times.data(), analysis.speeds.data(), analysis.speeds.size(), line);

    if (ImPlot::IsPlotHovered()) {
      ImPlotPoint mouse = ImPlot::GetPlotMousePos();
      int i = std::clamp<int>(static_cast<int>(mouse.x / kSpeedBucketSeconds),
                              0,
                              static_cast<int>(analysis.speeds.size()) - 1);
      ImGui::BeginTooltip();
      ImGui::TextFmt("{:.0f}°/s at {:.1f}s", analysis.speeds[i], analysis.speed_times[i]);
      ImGui::EndTooltip();
    }
    ImPlot::EndPlot();
  }
  EndPlotStyle();
  Footnote(std::format("Average {:.0f}°/s  ·  peak {:.0f}°/s",
                       analysis.mean_speed,
                       analysis.peak_speed));
}

}  // namespace

void DrawRunAnalysis(const RunAnalysis& analysis, const RunAnalysisHeader& header) {
  ImGui::Dummy(ImVec2(0, 4));
  DrawHeader(analysis, header);
  ImGui::Dummy(ImVec2(0, 8));

  float chart_height = std::round(ImGui::GetFontSize() * 13);
  ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_PadOuterX;
  if (!ImGui::BeginTable("RunAnalysisGrid", 2, flags)) {
    return;
  }
  using DrawCard = void (*)(const RunAnalysis&, float);
  std::vector<std::pair<const char*, DrawCard>> cards;
  if (analysis.tracking) {
    cards.push_back({"OnTargetCard", DrawOnTarget});
    cards.push_back({"TrackingMotionCard", DrawTrackingMotion});
  } else {
    cards.push_back({"TimeToKillCard", DrawTimeToKill});
    cards.push_back({"DispersionCard", DrawDispersion});
  }
  cards.push_back({"AimPathCard", DrawAimPath});
  cards.push_back({"ViewSpeedCard", DrawViewSpeed});
  if (analysis.tracking && !analysis.kills.empty()) {
    cards.push_back({"TimeToKillCard", DrawTimeToKill});
  }
  for (size_t i = 0; i < cards.size(); ++i) {
    if (i % 2 == 0) {
      ImGui::TableNextRow();
    }
    ImGui::TableNextColumn();
    if (ui::BeginCard(cards[i].first, ImVec2(-1, 0))) {
      cards[i].second(analysis, chart_height);
    }
    ui::EndCard();
  }
  ImGui::EndTable();
}

}  // namespace aim
