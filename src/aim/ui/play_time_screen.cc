#include "play_time_screen.h"

#include <algorithm>
#include <format>

#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/core/play_time_manager.h"
#include "aim/core/settings_manager.h"
#include "aim/ui/editor/scenario_editor_common.h"
#include "aim/ui/ui_style.h"

namespace aim {
namespace {

class PlayTimeScreen : public UiScreen {
 public:
  explicit PlayTimeScreen() : UiScreen() {}

 protected:
  void DrawScreen() override {
    float gutter = ui::PageGutter();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(gutter * 1.3f, gutter * 0.85f));
    app_.BeginFullscreenWindow("PlayTimeView");
    ImGui::PopStyleVar();
    DrawPlayTimeScreen();
    ImGui::End();
  }

 private:
  static std::string Hours(float seconds) {
    float hours = seconds / 3600.0f;
    if (hours < 1) {
      return std::format("{:.0f} min", seconds / 60.0f);
    }
    return std::format("{:.1f} h", hours);
  }

  // One list of times as rows: name, a bar relative to the biggest, and the time.
  void DrawBars(const char* id,
                const std::string& title,
                std::vector<std::pair<float, std::string>> values,
                float width) {
    using namespace ui::color;
    ImGui::BeginChild(id, ImVec2(width, 0), 0, ImGuiWindowFlags_NoBackground);
    ui::SectionHeader(title);
    ImGui::Dummy(ImVec2(0, 4));
    std::sort(values.begin(), values.end(), [](const auto& a, const auto& b) {
      return a.first > b.first;
    });
    std::erase_if(values, [](const auto& v) { return v.first < 30; });
    if (values.empty()) {
      ui::MutedText("Nothing played yet.");
    }
    float font = ImGui::GetFontSize();
    float biggest = values.empty() ? 1 : std::max(values[0].first, 1.0f);
    float label_w = 0;
    for (const auto& [seconds, name] : values) {
      label_w = std::max(label_w, ImGui::CalcTextSize(name.c_str()).x);
    }
    label_w = std::min(label_w, width * 0.4f) + font;
    float value_w = ImGui::CalcTextSize("000.0 h").x;
    float row_h = std::round(font * 1.7f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (const auto& [seconds, name] : values) {
      ImVec2 pos = ImGui::GetCursorScreenPos();
      float avail = ImGui::GetContentRegionAvail().x;
      ImGui::Dummy(ImVec2(avail, row_h));
      float ty = std::round(pos.y + (row_h - font) * 0.5f);
      dl->AddText(ImVec2(pos.x, ty), ui::ToU32(kText), ui::Ellipsize(name, label_w - 8).c_str());
      float bar_x = pos.x + label_w;
      float bar_w = std::max(8.0f, avail - label_w - value_w - font);
      float bar_h = std::round(font * 0.5f);
      float by = std::round(pos.y + (row_h - bar_h) * 0.5f);
      dl->AddRectFilled(ImVec2(bar_x, by), ImVec2(bar_x + bar_w, by + bar_h), ui::ToU32(kWhite, 0.07f));
      dl->AddRectFilled(ImVec2(bar_x, by),
                        ImVec2(bar_x + std::max(2.0f, bar_w * seconds / biggest), by + bar_h),
                        ui::ToU32(kAccent));
      std::string value = Hours(seconds);
      dl->AddText(ImVec2(pos.x + avail - ImGui::CalcTextSize(value.c_str()).x, ty),
                  ui::ToU32(kTextMuted), value.c_str());
    }
    ImGui::EndChild();
  }

  void DrawPlayTimeScreen() {
    ImGui::IdGuard cid("PlayTime");
    if (ui::GhostButton(std::format("{}  Back", icons::kArrowBack))) {
      PopSelf();
    }
    ImGui::Dummy(ImVec2(0, 4));
    ui::PageTitle("Play time", "Time spent in runs, by how you shoot and by sensitivity");
    float font = ImGui::GetFontSize();
    ImGui::Dummy(ImVec2(0, font * 0.6f));

    auto play_times = app_.play_time_manager().GetPlayTime();
    float complete = play_times.total.complete_run_time_seconds;
    float partial = play_times.total.partial_run_time_seconds;
    float total = complete + partial;

    ui::StatTile("Total", "Total", Hours(total), "in runs", false);
    ImGui::SameLine();
    ui::StatTile("Complete", "Finished runs", Hours(complete),
                 total > 0 ? std::format("{:.0f}% of the time", complete / total * 100) : "", false);
    ImGui::SameLine();
    ui::StatTile("Partial", "Restarted runs", Hours(partial),
                 total > 0 ? std::format("{:.0f}% of the time", partial / total * 100) : "", false);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Time in runs that were restarted or left before the end");
    }
    ImGui::Dummy(ImVec2(0, font * 0.9f));

    std::vector<std::pair<float, std::string>> by_shot;
    for (const auto& entry : kShotTypes) {
      auto it = play_times.play_times_by_shot_type.find(entry.first);
      if (it != play_times.play_times_by_shot_type.end()) {
        by_shot.emplace_back(
            it->second.complete_run_time_seconds + it->second.partial_run_time_seconds,
            entry.second);
      }
    }
    std::vector<std::pair<float, std::string>> by_cm;
    for (const auto& entry : play_times.play_times_by_cm_per_360) {
      by_cm.emplace_back(
          entry.second.complete_run_time_seconds + entry.second.partial_run_time_seconds,
          std::format("{} cm/360", entry.first));
    }
    float avail = std::min(ImGui::GetContentRegionAvail().x, font * 70);
    float gap = std::round(font * 2.5f);
    float col = std::round((avail - gap) * 0.5f);
    DrawBars("ByShot", "By shot type", by_shot, col);
    ImGui::SameLine(0, gap);
    DrawBars("ByCm", "By sensitivity", by_cm, col);
  }

  void OnEvent(const SDL_Event& event, bool user_is_typing) override {
    if (IsEscapeKeyDown(event)) {
      PopSelf();
    }
  }
};

}  // namespace

std::unique_ptr<UiScreen> CreatePlayTimeScreen() {
  return std::make_unique<PlayTimeScreen>();
}

}  // namespace aim
