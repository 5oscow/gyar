#include "quick_settings_screen.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>

#include "absl/strings/ascii.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/proto_util.h"
#include "aim/common/util.h"
#include "aim/core/sensitivity.h"
#include "aim/core/settings_manager.h"
#include "aim/ui/settings_screen.h"
#include "aim/ui/theme_editor_screen.h"
#include "aim/ui/ui_screen.h"
#include "aim/ui/ui_style.h"

namespace aim {
namespace {

class QuickSettingsScreen : public UiScreen {
 public:
  explicit QuickSettingsScreen(const std::string& scenario_name,
                               QuickSettingsType type,
                               const std::string& release_key)
      : UiScreen(),
        scenario_name_(scenario_name),
        updater_(UpdaterForScenario(app_.settings_manager(), scenario_name)),
        type_(type),
        release_key_(release_key) {
    theme_names_ = app_.settings_manager().ListThemes();
    crosshair_names_ = app_.settings_manager().ListCrosshairs();
  }

  void OnEvent(const SDL_Event& event, bool user_is_typing) override {
    if (event.type == SDL_EVENT_MOUSE_WHEEL) {
      if (event.wheel.y != 0) {
        if (type_ == QuickSettingsType::DEFAULT) {
          updater_.settings.set_cm_per_360(updater_.settings.cm_per_360() + event.wheel.y);
        }
        if (type_ == QuickSettingsType::METRONOME) {
          updater_.settings.set_enable_metronome(true);
          updater_.settings.set_metronome_bpm(updater_.settings.metronome_bpm() + event.wheel.y);
        }
      }
    }
    if (IsMappableKeyUpEvent(event) && KeyNameMatchesEvent(event, release_key_)) {
      updater_.SaveIfChangesMade(scenario_name_);
      PopSelf();
    }
  }

 protected:
  void OnAttachUi() override {
    if (went_to_settings_) {
      // Returned from full settings so just exit quick settings too.
      PopSelf();
    }
  }

  void DrawScreen() override {
    if (app_.BeginFullscreenWindow()) {
      DrawScreenInternal();
    }
    ImGui::End();
  }

  void DrawScreenInternal() {
    using namespace ui::color;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    float font = ImGui::GetFontSize();
    bool metronome = type_ == QuickSettingsType::METRONOME;

    float card_w = std::min(display.x - font * 4, font * 46);
    float x0 = std::round((display.x - card_w) * 0.5f);
    ImGui::SetCursorScreenPos(ImVec2(x0, std::round(display.y * 0.07f)));
    ImGui::BeginGroup();
    ImGui::PushItemWidth(card_w);

    // Header: what this is, how to leave, and the way to the full menus.
    float header_y = ImGui::GetCursorScreenPos().y + font * 0.5f;
    ui::Caption(metronome ? "Quick metronome" : "Quick settings", kAccentSoft);
    {
      auto f = app_.font_manager().UseDisplay(std::round(font * 1.35f));
      ImGui::TextUnformatted(scenario_name_.empty() ? "All scenarios" : scenario_name_.c_str());
    }
    {
      std::string key = release_key_.empty() ? "the key" : absl::AsciiStrToUpper(release_key_);
      ui::MutedText(std::format("Release {} to close. Scroll anywhere to change {}.", key,
                                metronome ? "the BPM" : "cm/360"));
    }
    float header_end_y = ImGui::GetCursorScreenPos().y;
    {
      std::string a = std::format("{}  All settings", icons::kSettings);
      std::string b = std::format("{}  Themes", icons::kPalette);
      const ImGuiStyle& st = ImGui::GetStyle();
      float buttons_w = ImGui::CalcTextSize(a.c_str()).x + ImGui::CalcTextSize(b.c_str()).x +
                        st.FramePadding.x * 4 + st.ItemSpacing.x;
      ImGui::SetCursorScreenPos(ImVec2(x0 + card_w - buttons_w, header_y));
      if (ImGui::Button(a.c_str())) {
        PushNextScreen(CreateSettingsScreen(scenario_name_));
        went_to_settings_ = true;
      }
      ImGui::SameLine();
      if (ImGui::Button(b.c_str())) {
        ThemeEditorOptions opts;
        opts.selected_theme = updater_.settings.theme_name();
        PushNextScreen(CreateThemeEditorScreen(opts));
        went_to_settings_ = true;
      }
    }
    ImGui::SetCursorScreenPos(ImVec2(x0, header_end_y));
    ImGui::Dummy(ImVec2(0, font * 1.2f));

    // The big number with steppers.
    float value = metronome ? updater_.settings.metronome_bpm() : updater_.settings.cm_per_360();
    auto set_value = [&](float v) {
      v = std::max(1.0f, v);
      if (metronome) {
        updater_.settings.set_metronome_bpm(v);
        updater_.settings.set_enable_metronome(true);
      } else {
        updater_.settings.set_cm_per_360(v);
      }
    };
    {
      std::string number = MaybeIntToString(value);
      std::string unit = metronome ? "BPM" : "cm/360";
      float number_size = std::round(font * 3.6f);
      ImVec2 nd;
      {
        auto f = app_.font_manager().UseDisplay(number_size);
        nd = ImGui::CalcTextSize(number.c_str());
      }
      float unit_w = ui::CaptionWidth(unit);
      float step_w = std::round(font * 2.4f);
      float gap = font;
      float row_w = step_w * 2 + gap * 2 + nd.x + unit_w + font * 0.5f;
      float rx = std::round(x0 + (card_w - row_w) * 0.5f);
      float ry = ImGui::GetCursorScreenPos().y;
      float step_y = ry + (nd.y - step_w) * 0.5f;
      ImGui::SetCursorScreenPos(ImVec2(rx, step_y));
      if (ImGui::Button("-##Less", ImVec2(step_w, step_w))) {
        set_value(value - 1);
      }
      ImGui::SetCursorScreenPos(ImVec2(rx + step_w + gap, ry));
      {
        auto f = app_.font_manager().UseDisplay(number_size);
        ImGui::TextUnformatted(number.c_str());
      }
      ImDrawList* dl = ImGui::GetWindowDrawList();
      ui::DrawCaption(dl, ImVec2(rx + step_w + gap + nd.x + font * 0.5f, ry + nd.y * 0.62f), unit,
                      ui::ToU32(kTextMuted));
      ImGui::SetCursorScreenPos(ImVec2(rx + row_w - step_w, step_y));
      if (ImGui::Button("+##More", ImVec2(step_w, step_w))) {
        set_value(value + 1);
      }
      ImGui::SetCursorScreenPos(ImVec2(x0, ry + nd.y + font * 0.8f));
    }

    // The same turn rate in the player's sensitivity scale.
    if (!metronome) {
      const SensScale& scale = GetSensScales().SensScaleFor(updater_.settings.sensitivity());
      if (scale.name != kCmPer360ScaleName && updater_.settings.cm_per_360() > 0) {
        float dpi = app_.settings_manager().GetDpi();
        std::optional<double> sens = scale.SensForDegreesPerCount(
            GetDegreesPerCount(updater_.settings, updater_.settings.cm_per_360(), dpi),
            GetSensContext(updater_.settings, dpi));
        std::string text = sens.has_value()
                               ? std::format("{} {}", FormatSens(*sens, 4), scale.name)
                               : std::format("Out of {}'s range", scale.name);
        float tw = ImGui::CalcTextSize(text.c_str()).x;
        ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(std::round(x0 + (card_w - tw) * 0.5f), pos.y - font * 0.4f));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kTextMuted));
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopStyleColor();
        ImGui::SetCursorScreenPos(ImVec2(x0, ImGui::GetCursorScreenPos().y + font * 0.4f));
      }
    }

    // Common values.
    std::vector<int> presets;
    if (metronome) {
      for (int v = 60; v <= 200; v += 10) {
        presets.push_back(v);
      }
    } else {
      for (int v = 15; v <= 60; v += 5) {
        presets.push_back(v);
      }
      for (int v = 70; v <= 140; v += 10) {
        presets.push_back(v);
      }
    }
    {
      std::vector<std::string> labels;
      int selected = -1;
      for (int i = 0; i < (int)presets.size(); ++i) {
        labels.push_back(std::to_string(presets[i]));
        if (std::abs(value - presets[i]) < 0.01f) {
          selected = i;
        }
      }
      // Centred under the number when it fits on one row.
      float total = 0;
      for (const auto& l : labels) {
        total += ImGui::CalcTextSize(l.c_str()).x + std::round(ImGui::GetStyle().FramePadding.x * 1.05f) * 2 +
                 std::round(ImGui::GetStyle().ItemSpacing.x * 0.6f);
      }
      float px = total < card_w ? std::round(x0 + (card_w - total) * 0.5f) : x0;
      int clicked = ChipRow("Presets", labels, selected, px, card_w - (px - x0));
      if (clicked >= 0) {
        set_value(presets[clicked]);
      }
    }
    Divider(x0, card_w);

    if (!metronome) {
      float col_w = std::floor((card_w - font * 2) * 0.5f);
      float y = ImGui::GetCursorScreenPos().y;
      ImGui::SetCursorScreenPos(ImVec2(x0, y));
      ImGui::BeginGroup();
      ui::Caption("Room theme");
      ImGui::SimpleDropdown("ThemeDropdown", updater_.settings.mutable_theme_name(), theme_names_,
                            col_w);
      {
        std::vector<std::string> recent(theme_names_.begin(),
                                        theme_names_.begin() + std::min<int>(6, theme_names_.size()));
        int sel = (int)(std::find(recent.begin(), recent.end(), updater_.settings.theme_name()) -
                        recent.begin());
        int clicked = ChipRow("Themes", recent, sel, x0, col_w);
        if (clicked >= 0) {
          updater_.settings.set_theme_name(recent[clicked]);
        }
      }
      ImGui::EndGroup();
      float left_bottom = ImGui::GetItemRectMax().y;

      float x1 = x0 + col_w + font * 2;
      ImGui::SetCursorScreenPos(ImVec2(x1, y));
      ImGui::BeginGroup();
      ui::Caption("Crosshair");
      ImGui::SimpleDropdown("CrosshairDropdown",
                            updater_.settings.mutable_current_crosshair_name(), crosshair_names_,
                            col_w);
      {
        std::vector<std::string> recent(
            crosshair_names_.begin(),
            crosshair_names_.begin() + std::min<int>(6, crosshair_names_.size()));
        int sel = (int)(std::find(recent.begin(), recent.end(),
                                  updater_.settings.current_crosshair_name()) -
                        recent.begin());
        int clicked = ChipRow("Crosshairs", recent, sel, x1, col_w);
        if (clicked >= 0) {
          updater_.settings.set_current_crosshair_name(recent[clicked]);
        }
      }
      ImGui::EndGroup();
      float bottom = std::max(left_bottom, ImGui::GetItemRectMax().y);
      ImGui::SetCursorScreenPos(ImVec2(x0, bottom));
      Divider(x0, card_w);

      // Toggles in two columns.
      y = ImGui::GetCursorScreenPos().y;
      ImGui::SetCursorScreenPos(ImVec2(x0, y));
      ImGui::BeginGroup();
      ImGui::InputBool("Auto hold tracking",
                       PROTO_BOOL_FIELD(Settings, &updater_.settings, auto_hold_tracking));
      ImGui::InputBool(
          "Show health bars",
          PROTO_BOOL_FIELD(HealthBarSettings, updater_.settings.mutable_health_bar(), show));
      ImGui::InputBool("Allow per-scenario settings",
                       InvertBoolField(PROTO_BOOL_FIELD(
                           Settings, &updater_.settings, disable_per_scenario_settings)));
      ImGui::SameLine();
      ImGui::HelpMarker(
          "Lets a scenario keep its own value for the settings you marked \"Per scenario\" in "
          "Settings (only the metronome by default). Everything else, like your crosshair and "
          "theme, is shared by every scenario.");
      ImGui::EndGroup();
      ImGui::SetCursorScreenPos(ImVec2(x1, y));
      ImGui::BeginGroup();
      auto* movement = updater_.settings.mutable_movement();
      ImGui::InputBool(ImGui::InputBoolParams("EnableMovement").set_label("Enable movement"),
                       PROTO_BOOL_FIELD(MovementSettings, movement, enable_movement));
      ImGui::SameLine();
      ImGui::HelpMarker("Enables WASD like movement of camera. Movement does not change scoring.");
      ImGui::InputFloat(ImGui::InputFloatParams::WithLabelAsId("Movement speed multiplier")
                            .set_step(0.01, .1)
                            .set_width(font * 6)
                            .set_is_optional()
                            .set_min(0.01)
                            .set_default(1),
                        PROTO_FLOAT_FIELD(MovementSettings, movement, speed_multiplier));
      if (IsDefaultInstance(*movement)) {
        updater_.settings.clear_movement();
      }
      ImGui::EndGroup();
    } else {
      float original_bpm = updater_.settings.metronome_bpm();
      ImGui::InputBool(ImGui::InputBoolParams("EnableMetronome").set_label("Enable metronome"),
                       PROTO_BOOL_FIELD(Settings, &updater_.settings, enable_metronome));
      ImGui::SameLine(0, font * 2);
      if (ImGui::Button("Clear BPM")) {
        updater_.settings.clear_metronome_bpm();
        updater_.settings.set_enable_metronome(false);
      }
      if (updater_.settings.metronome_bpm() > 0 &&
          updater_.settings.metronome_bpm() != original_bpm) {
        updater_.settings.set_enable_metronome(true);
      }
    }
    ImGui::PopItemWidth();
    ImGui::EndGroup();
  }

  // Chips for labels, wrapping within width from x. Returns the clicked index or -1.
  int ChipRow(const char* id, const std::vector<std::string>& labels, int selected, float x,
              float width) {
    ImGui::PushID(id);
    const ImGuiStyle& style = ImGui::GetStyle();
    float pad_x = std::round(style.FramePadding.x * 1.05f);
    float spacing = std::round(style.ItemSpacing.x * 0.6f);
    ImVec2 cur(x, ImGui::GetCursorScreenPos().y + 4);
    float row_h = 0;
    int clicked = -1;
    for (int i = 0; i < (int)labels.size(); ++i) {
      float w = ImGui::CalcTextSize(labels[i].c_str()).x + pad_x * 2;
      if (i > 0 && cur.x + w > x + width) {
        cur = ImVec2(x, cur.y + row_h + spacing);
      }
      ImGui::SetCursorScreenPos(cur);
      ImGui::PushID(i);
      if (ui::Chip(labels[i], i == selected)) {
        clicked = i;
      }
      ImGui::PopID();
      row_h = ImGui::GetItemRectSize().y;
      cur.x = ImGui::GetItemRectMax().x + spacing;
    }
    ImGui::SetCursorScreenPos(ImVec2(x, cur.y + row_h));
    ImGui::Dummy(ImVec2(width, 0));
    ImGui::PopID();
    return clicked;
  }

  void Divider(float x, float width) {
    float font = ImGui::GetFontSize();
    ImGui::Dummy(ImVec2(0, font * 0.7f));
    float y = std::round(ImGui::GetCursorScreenPos().y);
    ImGui::GetWindowDrawList()->AddLine(ImVec2(x, y), ImVec2(x + width, y),
                                        ui::ToU32(ui::color::kWhite, 0.07f));
    ImGui::Dummy(ImVec2(0, font * 0.7f));
  }

 private:
  std::string scenario_name_;
  SettingsUpdater updater_;
  QuickSettingsType type_;
  std::vector<std::string> theme_names_;
  std::vector<std::string> crosshair_names_;
  std::string release_key_;
  bool went_to_settings_ = false;
};

}  // namespace

std::unique_ptr<UiScreen> CreateQuickSettingsScreen(const std::string& scenario_name,
                                                    QuickSettingsType type,
                                                    const std::string& release_key) {
  return std::make_unique<QuickSettingsScreen>(scenario_name, type, release_key);
}

}  // namespace aim
