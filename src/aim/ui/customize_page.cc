#include "customize_page.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/name_util.h"
#include "aim/common/util.h"
#include "aim/core/application.h"
#include "aim/core/font_manager.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/settings_manager.h"
#include "aim/graphics/crosshair_codes.h"
#include "aim/ui/crosshair_editor_screen.h"
#include "aim/ui/run_hud.h"
#include "aim/ui/scenario_preview.h"
#include "aim/ui/theme_editor_screen.h"
#include "aim/ui/theme_preview.h"
#include "aim/ui/test_hooks.h"
#include "aim/ui/ui_app.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"

namespace aim {
namespace {

using namespace ui::color;

enum class Section { CROSSHAIR, THEME, INTERFACE, HUD, HIT_FEEDBACK, SOUNDS };

std::string& RequestedSection() {
  static std::string requested;
  return requested;
}

// Colours offered for crosshairs, targets and hit markers: the classic bright set people pick in
// other games, then softer ones.
const std::vector<const char*>& VividColors() {
  static const std::vector<const char*> colors = {
      "#FFFFFF", "#00FF00", "#7CFC00", "#FFFF00", "#00FFFF", "#FF00FF", "#FF2E2E",
      "#FF8A00", "#3D8BFF", "#B07CFF", "#FF6F9C", "#000000",
  };
  return colors;
}

const std::vector<const char*>& HighlightColors() {
  static const std::vector<const char*> colors = {
      "#FF2E93", "#F2B45A", "#FFE600", "#FF9F45", "#FF7A7A", "#FF7AD9", "#B9A1FF", "#7AD7FF", "#8CEB7A",
  };
  return colors;
}

ImVec4 HexToVec4(const char* hex) {
  glm::vec3 c = ToVec3(ToStoredColor(std::string(hex)));
  return ImVec4(c.x, c.y, c.z, 1);
}

ImVec4 StoredToVec4(const StoredColor& stored) {
  glm::vec3 c = ToVec3(stored);
  return ImVec4(c.x, c.y, c.z, 1);
}

StoredColor Vec4ToStored(const ImVec4& c) {
  return FloatToStoredColor(c.x, c.y, c.z);
}

bool SameColor(const ImVec4& a, const ImVec4& b) {
  return std::abs(a.x - b.x) < 0.006f && std::abs(a.y - b.y) < 0.006f &&
         std::abs(a.z - b.z) < 0.006f;
}

float Font() {
  return ImGui::GetFontSize();
}

FontManager& Fonts() {
  return GetUiApp().font_manager();
}

// ---------------------------------------------------------------------------------------------
// Controls.

bool Toggle(const char* id, bool* value) {
  return ui::Toggle(id, value);
}

bool Slider(const char* id, float* value, float min, float max, const char* format, float width) {
  return ui::Slider(id, value, min, max, format, width);
}

// A slider whose value only applies when let go (for settings that resize the UI under the
// mouse). Shows the pending value while dragging.
bool SliderOnRelease(const char* id,
                     float current,
                     float* out,
                     float min,
                     float max,
                     const char* format,
                     float width) {
  static ImGuiID active_id = 0;
  static float pending = 0;
  ImGuiID my_id = ImGui::GetID(id);
  float shown = active_id == my_id ? pending : current;
  Slider(id, &shown, min, max, format, width);
  if (ImGui::IsItemActive()) {
    active_id = my_id;
    pending = shown;
  }
  if (ImGui::IsItemDeactivatedAfterEdit()) {
    active_id = 0;
    *out = shown;
    return true;
  }
  if (!ImGui::IsItemActive() && active_id == my_id) {
    active_id = 0;
  }
  return false;
}

struct SwatchChange {
  bool changed = false;
  // The "default" swatch was picked: clear the setting.
  bool reset = false;
  ImVec4 color;
};

// A row of round colour swatches with an optional "default" swatch first and a custom colour
// swatch (a hue wheel that opens a picker) last.
SwatchChange ColorSwatches(const char* id,
                           const std::optional<ImVec4>& current,
                           const std::vector<const char*>& presets,
                           const char* default_label = nullptr,
                           const ImVec4& default_color = ImVec4(1, 1, 1, 1)) {
  SwatchChange change;
  ImGui::PushID(id);
  float d = std::round(Font() * 1.55f);
  float spacing = std::round(Font() * 0.42f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  float avail_right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  bool matched = false;

  auto swatch = [&](const char* swatch_id, const ImVec4& color, bool selected, bool is_default,
                    const char* tooltip) {
    ImVec2 pos = ImGui::GetCursorScreenPos();
    if (pos.x + d > avail_right + 1) {
      ImGui::NewLine();
      pos = ImGui::GetCursorScreenPos();
    }
    bool clicked = ImGui::InvisibleButton(swatch_id, ImVec2(d, d));
    testing::LabelLastItem(std::string("swatch:") + (tooltip != nullptr ? tooltip : swatch_id));
    bool hovered = ImGui::IsItemHovered();
    if (hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      if (tooltip != nullptr) {
        ImGui::SetTooltip("%s", tooltip);
      }
    }
    ImVec2 c(pos.x + d * 0.5f, pos.y + d * 0.5f);
    float r = d * 0.5f - 3;
    float grow = ui::Animate(ImGui::GetID("grow"), hovered ? 1.0f : 0.0f, 20.0f);
    r += grow * 1.2f;
    dl->AddCircleFilled(c, r, ui::ToU32(color), 32);
    // Keeps black and near-background colours visible.
    dl->AddCircle(c, r, ui::ToU32(kWhite, 0.14f), 32, 1.0f);
    if (is_default) {
      // A slash that shows on any colour: light on dark swatches, dark on light ones.
      float luma = 0.299f * color.x + 0.587f * color.y + 0.114f * color.z;
      dl->AddLine(ImVec2(c.x - r * 0.62f, c.y + r * 0.62f), ImVec2(c.x + r * 0.62f, c.y - r * 0.62f),
                  luma < 0.5f ? IM_COL32(255, 255, 255, 200) : IM_COL32(0, 0, 0, 170), 2.0f);
    }
    if (selected) {
      dl->AddCircle(c, d * 0.5f, ui::ToU32(kText), 32, 2.0f);
    }
    ImGui::SameLine(0, spacing);
    return clicked;
  };

  if (default_label != nullptr) {
    bool selected = !current.has_value();
    matched |= selected;
    if (swatch("##default", default_color, selected, true, default_label)) {
      change.changed = true;
      change.reset = true;
    }
  }
  for (size_t i = 0; i < presets.size(); ++i) {
    ImVec4 color = HexToVec4(presets[i]);
    bool selected = current.has_value() && SameColor(*current, color);
    matched |= selected;
    ImGui::PushID((int)i);
    if (swatch("##preset", color, selected, false, presets[i])) {
      change.changed = true;
      change.color = color;
    }
    ImGui::PopID();
  }

  // Custom: a hue wheel, ringed when the current colour is none of the presets.
  ImVec2 pos = ImGui::GetCursorScreenPos();
  if (pos.x + d > avail_right + 1) {
    ImGui::NewLine();
    pos = ImGui::GetCursorScreenPos();
  }
  bool open_picker = ImGui::InvisibleButton("##custom", ImVec2(d, d));
  bool hovered = ImGui::IsItemHovered();
  if (hovered) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::SetTooltip("Custom colour");
  }
  ImVec2 c(pos.x + d * 0.5f, pos.y + d * 0.5f);
  float r = d * 0.5f - 3;
  constexpr int kSegments = 24;
  for (int i = 0; i < kSegments; ++i) {
    float a0 = (float)i / kSegments * 2 * 3.14159265f;
    float a1 = (float)(i + 1) / kSegments * 2 * 3.14159265f + 0.02f;
    float rr, gg, bb;
    ImGui::ColorConvertHSVtoRGB((float)i / kSegments, 0.75f, 1.0f, rr, gg, bb);
    ImVec2 pts[3] = {c, ImVec2(c.x + std::cos(a0) * r, c.y + std::sin(a0) * r),
                     ImVec2(c.x + std::cos(a1) * r, c.y + std::sin(a1) * r)};
    dl->AddConvexPolyFilled(pts, 3, ImGui::ColorConvertFloat4ToU32(ImVec4(rr, gg, bb, 1)));
  }
  if (current.has_value() && !matched) {
    dl->AddCircleFilled(c, r * 0.5f, ui::ToU32(*current), 24);
    dl->AddCircle(c, r * 0.5f, ui::ToU32(kWhite, 0.5f), 24, 1.0f);
    dl->AddCircle(c, d * 0.5f, ui::ToU32(kText), 32, 2.0f);
  } else {
    dl->AddText(ImVec2(c.x - ImGui::CalcTextSize(icons::kAdd).x * 0.5f,
                       c.y - ImGui::CalcTextSize(icons::kAdd).y * 0.5f),
                IM_COL32(20, 20, 20, 220), icons::kAdd);
  }
  static ImVec4 picker_color;
  if (open_picker) {
    picker_color = current.value_or(default_color);
    ImGui::OpenPopup("##picker");
  }
  ImGui::SetNextWindowPos(ImVec2(pos.x, pos.y + d + 6), ImGuiCond_Appearing);
  if (ImGui::BeginPopup("##picker")) {
    float col[3] = {picker_color.x, picker_color.y, picker_color.z};
    ImGui::SetNextItemWidth(Font() * 13);
    if (ImGui::ColorPicker3("##wheel", col,
                            ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_PickerHueBar |
                                ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_NoLabel)) {
      picker_color = ImVec4(col[0], col[1], col[2], 1);
      change.changed = true;
      change.color = picker_color;
    }
    ImGui::EndPopup();
  }
  ImGui::NewLine();
  ImGui::PopID();
  return change;
}

// A row of selectable tiles each drawn by draw(i, min, max, hovered, selected). Returns the
// clicked index or -1.
template <typename DrawFn>
int TileChoice(const char* id,
               int count,
               int selected,
               const ImVec2& tile_size,
               const std::vector<std::string>& labels,
               DrawFn draw) {
  int clicked = -1;
  ImGui::PushID(id);
  float spacing = std::round(Font() * 0.6f);
  float avail_right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  float label_h = Font() * 1.6f;
  for (int i = 0; i < count; ++i) {
    ImVec2 pos = ImGui::GetCursorScreenPos();
    if (i > 0 && pos.x + tile_size.x > avail_right + 1) {
      ImGui::NewLine();
      pos = ImGui::GetCursorScreenPos();
    }
    ImGui::PushID(i);
    bool pressed = ImGui::InvisibleButton("##tile", ImVec2(tile_size.x, tile_size.y + label_h));
    testing::LabelLastItem("tile:" + (i < (int)labels.size() ? labels[i] : std::to_string(i)));
    bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    if (hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (pressed) {
      clicked = i;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 max(pos.x + tile_size.x, pos.y + tile_size.y);
    float rounding = ui::FrameRounding();
    draw(i, pos, max, hovered, i == selected);
    if (i == selected) {
      ui::SelectionOutline(dl, pos, max, rounding);
    } else {
      dl->AddRect(pos, max, ui::ToU32(kWhite, hovered ? 0.2f : 0.07f), rounding);
    }
    if (i < (int)labels.size()) {
      std::string label = ui::Ellipsize(labels[i], tile_size.x);
      ImVec2 ls = ImGui::CalcTextSize(label.c_str());
      dl->AddText(ImVec2(std::round(pos.x + (tile_size.x - ls.x) * 0.5f),
                         std::round(max.y + (label_h - ls.y) * 0.5f)),
                  ui::ToU32(i == selected ? kText : hovered ? kText : kTextMuted), label.c_str());
    }
    ImGui::SameLine(0, spacing);
  }
  ImGui::NewLine();
  ImGui::PopID();
  return clicked;
}

// Setting rows: a label (with an optional muted description) on the left and the control on the
// right, in a table so every control lines up.
bool BeginRows(const char* id) {
  float label_w = std::min(ImGui::GetContentRegionAvail().x * 0.36f, Font() * 16);
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, std::round(Font() * 0.55f)));
  ImGui::PushStyleColor(ImGuiCol_TableBorderLight, ui::ToU32(kWhite, 0.05f));
  if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit)) {
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    return false;
  }
  ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed, label_w);
  ImGui::TableSetupColumn("control", ImGuiTableColumnFlags_WidthStretch);
  return true;
}

void Row(const std::string& label, const std::string& description = "") {
  ImGui::TableNextRow();
  ImGui::TableSetColumnIndex(0);
  {
    auto f = Fonts().UseSemiBold();
    ImGui::TextUnformatted(label.c_str());
  }
  if (!description.empty()) {
    auto f = Fonts().UseSmall();
    ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kTextFaint));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetColumnWidth() - Font() * 1.5f);
    ImGui::TextWrapped("%s", description.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
  }
  ImGui::TableSetColumnIndex(1);
}

void EndRows() {
  ImGui::EndTable();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
}

// Big header for a section: title, subtitle and room for actions on the right.
void SectionTitle(const std::string& title, const std::string& subtitle) {
  // Under the page's own heading: a size down, same voice.
  {
    float size = std::round(Font() * 1.3f);
    std::string upper = title;
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) {
      return c < 0x80 ? (char)std::toupper(c) : (char)c;
    });
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ui::DrawTrackedText(ImGui::GetWindowDrawList(), pos, upper, ui::ToU32(kText), size, 0.05f);
    ImGui::Dummy(ImVec2(ui::TrackedTextWidth(upper, size, 0.05f), std::round(size * 1.15f)));
  }
  ui::MutedText(subtitle);
  ImGui::Dummy(ImVec2(0, Font() * 0.4f));
}

void GroupHeader(const std::string& text) {
  ImGui::Dummy(ImVec2(0, Font() * 0.6f));
  ui::Caption(text, kTextFaint);
  ImGui::Dummy(ImVec2(0, Font() * 0.15f));
}

// A rounded frame for previews, with a small caption in its top left corner.
void PreviewCaption(ImDrawList* dl, const ImVec2& min, const std::string& text) {
  float pad = std::round(Font() * 0.6f);
  float cw = ui::CaptionWidth(text);
  float ch = Fonts().small_font_size();
  ImVec2 p(min.x + pad, min.y + pad);
  dl->AddRectFilled(ImVec2(p.x - 6, p.y - 3), ImVec2(p.x + cw + 6, p.y + ch + 1),
                    IM_COL32(0, 0, 0, 120), 6);
  ui::DrawCaption(dl, p, text, IM_COL32(255, 255, 255, 200));
}

// ---------------------------------------------------------------------------------------------

class CustomizePageImpl : public CustomizePage {
 public:
  void Draw() override {
    ImGui::IdGuard cid("CustomizePage");
    if (!RequestedSection().empty()) {
      const std::pair<const char*, Section> names[] = {
          {"crosshair", Section::CROSSHAIR}, {"theme", Section::THEME},
          {"interface", Section::INTERFACE}, {"hud", Section::HUD},
          {"hit", Section::HIT_FEEDBACK},    {"sounds", Section::SOUNDS}};
      std::string requested = RequestedSection();
      if (requested.ends_with("@end")) {
        requested.resize(requested.size() - 4);
        scroll_to_end_frames_ = 20;
      }
      for (const auto& [name, section] : names) {
        if (requested == name) {
          section_ = section;
          scroll_to_top_ = true;
        }
      }
      RequestedSection().clear();
    }
    LoadScenarioSettings();
    Refresh();
    float font = Font();
    float rail_w = std::round(font * 14.5f);
    float gutter = ui::PageGutter();
    if (ImGui::BeginChild("Rail", ImVec2(rail_w, 0), 0, ImGuiWindowFlags_NoBackground)) {
      DrawRail();
    }
    ImGui::EndChild();
    ImGui::SameLine(0, gutter);
    {
      // A hairline between the rail and the content.
      ImVec2 p = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x - gutter * 0.5f, p.y),
                                          ImVec2(p.x - gutter * 0.5f, p.y + ImGui::GetContentRegionAvail().y),
                                          ui::ToU32(kWhite, 0.05f));
    }
    if (ImGui::BeginChild("Content", ImVec2(0, 0), 0, ImGuiWindowFlags_NoBackground)) {
      view_top_ = ImGui::GetWindowPos().y;
      view_height_ = ImGui::GetWindowSize().y;
      if (scroll_to_top_) {
        ImGui::SetScrollY(0);
        scroll_to_top_ = false;
      }
      if (scroll_to_end_frames_ > 0) {
        --scroll_to_end_frames_;
        ImGui::SetScrollY(ImGui::GetScrollMaxY());
      }
      float max_w = font * 62;
      float avail = ImGui::GetContentRegionAvail().x;
      if (avail > max_w) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::round((avail - max_w) * 0.15f));
      }
      ImGui::BeginGroup();
      ImGui::PushItemWidth(std::min(avail, max_w));
      ImGui::BeginChild("Inner", ImVec2(std::min(avail, max_w), 0), ImGuiChildFlags_AutoResizeY,
                        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
      switch (section_) {
        case Section::CROSSHAIR:
          DrawCrosshair();
          break;
        case Section::THEME:
          DrawTheme();
          break;
        case Section::INTERFACE:
          DrawInterface();
          break;
        case Section::HUD:
          DrawHud();
          break;
        case Section::HIT_FEEDBACK:
          DrawHitFeedback();
          break;
        case Section::SOUNDS:
          DrawSounds();
          break;
      }
      ImGui::Dummy(ImVec2(0, font * 2));
      ImGui::EndChild();
      ImGui::PopItemWidth();
      ImGui::EndGroup();
    }
    ImGui::EndChild();
    DrawDeleteDialog();
    MaybeFlush();
  }

 private:
  // --- Previews that stay in view ---------------------------------------------------------------

  // A preview you can keep an eye on while changing what it shows: once the page scrolls past it,
  // it holds at the top and the options slide under it. Reserves w x h at the cursor and returns
  // where to draw. Everything up to EndStickyPreview is drawn into it.
  ImVec2 BeginStickyPreview(const char* id, float w, float h) {
    sticky_origin_ = ImGui::GetCursorScreenPos();
    sticky_size_ = ImVec2(w, h);
    ImVec2 pos(sticky_origin_.x, std::max(sticky_origin_.y, view_top_));
    sticky_pinned_ = pos.y > sticky_origin_.y + 0.5f;
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    // While it floats, solid across the page, so the options passing under it don't show beside
    // or through the picture.
    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          sticky_pinned_ ? ui::Mix(kBrandInk, WithAlphaOne(kSurface), 0.5f)
                                         : ImVec4(0, 0, 0, 0));
    ImGui::BeginChild(id, ImVec2(w, h), 0,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    return pos;
  }

  void EndStickyPreview() {
    if (sticky_pinned_) {
      // A shadow under it while it floats over the options.
      ImVec2 min = ImGui::GetWindowPos();
      ImVec2 max(min.x + ImGui::GetWindowSize().x, min.y + ImGui::GetWindowSize().y);
      ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(min.x, max.y - 2), max, ui::ToU32(kAccent, 0.5f));
    }
    ImGui::EndChild();
    ImGui::SetCursorScreenPos(sticky_origin_);
    ImGui::Dummy(sticky_size_);
  }

  // No taller than leaves room for options under it.
  float StickyHeight(float wanted) {
    return std::round(std::min(wanted, std::max(Font() * 8, view_height_ * 0.46f)));
  }

  static ImVec4 WithAlphaOne(const ImVec4& c) {
    return ImVec4(c.x, c.y, c.z, 1.0f);
  }

  ImVec2 sticky_origin_;
  ImVec2 sticky_size_;
  bool sticky_pinned_ = false;
  float view_top_ = 0;
  float view_height_ = 0;

  // --- State --------------------------------------------------------------------------------

  Settings& S() {
    return *app_.settings_manager().GetMutableCurrentSettings();
  }

  void Changed() {
    app_.settings_manager().MarkDirty();
    pending_flush_ = true;
  }

  // Shows (and edits) the settings the current scenario plays with: they can be kept per
  // scenario, so load them when the page opens or the scenario changes.
  void LoadScenarioSettings() {
    int frame = ImGui::GetFrameCount();
    std::string scenario = app_.scenario_manager().GetCurrentScenarioName();
    if (frame - last_draw_frame_ > 1 || scenario != loaded_scenario_) {
      if (pending_flush_) {
        app_.settings_manager().MaybeFlushToDisk(loaded_scenario_);
        pending_flush_ = false;
      }
      if (!scenario.empty()) {
        app_.settings_manager().GetCurrentSettingsForScenario(scenario);
      }
      loaded_scenario_ = scenario;
    }
    last_draw_frame_ = frame;
  }

  // Says whether the crosshair (or theme) follows the scenario or is the same everywhere, with a
  // switch.
  void PerScenarioRow(const char* id, const std::string& what, bool crosshair) {
    ScenarioSettingsConfig* config = S().mutable_scenario_settings_config();
    ScenarioSettingsStoreType type = crosshair ? config->crosshair_name() : config->theme_name();
    std::string scenario = app_.scenario_manager().GetCurrentScenarioName();
    if (S().disable_per_scenario_settings()) {
      Row("Per scenario", std::format("Off for everything in Settings, so one {} is used "
                                      "everywhere.", what));
      ui::MutedText("Off");
      return;
    }
    bool per = IsStoredPerScenario(type, false);
    Row("Per scenario",
        per ? (scenario.empty()
                   ? std::format("Each scenario remembers its own {}.", what)
                   : std::format("Each scenario remembers its own {}. Changes here are saved for "
                                 "{}.", what, scenario))
            : std::format("Off: the same {} in every scenario.", what));
    if (Toggle(id, &per)) {
      ScenarioSettingsStoreType t = per ? STORE_PER_SCENARIO : STORE_GLOBALLY;
      if (crosshair) {
        config->set_crosshair_name(t);
        config->set_crosshair_size(t);
      } else {
        config->set_theme_name(t);
      }
      Changed();
    }
  }

  // Writes settings once nothing is being dragged, so sliders don't write every frame.
  void MaybeFlush() {
    if (pending_flush_ && !ImGui::IsAnyItemActive()) {
      // Under the current scenario too, so it plays with what's shown here (settings can be kept
      // per scenario).
      app_.settings_manager().MaybeFlushToDisk(app_.scenario_manager().GetCurrentScenarioName());
      pending_flush_ = false;
    }
  }

  void Refresh(bool force = false) {
    int frame = ImGui::GetFrameCount();
    if (!force && frame - last_refresh_frame_ < 90 && last_refresh_frame_ >= 0) {
      return;
    }
    last_refresh_frame_ = frame;
    crosshair_names_ = app_.settings_manager().ListCrosshairs();
    std::sort(crosshair_names_.begin(), crosshair_names_.end());
    theme_names_ = app_.settings_manager().ListThemes();
    std::sort(theme_names_.begin(), theme_names_.end());
    crosshairs_.clear();
    for (const std::string& name : crosshair_names_) {
      crosshairs_.push_back(app_.settings_manager().GetCrosshair(name));
    }
  }

  Theme CurrentTheme() {
    return app_.settings_manager().GetTheme(S().theme_name());
  }

  void Toast(const std::string& text) {
    toast_ = text;
    toast_until_ = ImGui::GetTime() + 2.2;
  }

  void DrawToast() {
    if (toast_.empty() || ImGui::GetTime() > toast_until_) {
      return;
    }
    ImGui::SameLine();
    float a = std::clamp((float)(toast_until_ - ImGui::GetTime()) * 3.0f, 0.0f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kSuccess, a));
    ImGui::Text("%s  %s", icons::kCheckCircle, toast_.c_str());
    ImGui::PopStyleColor();
  }

  // --- Rail ---------------------------------------------------------------------------------

  void DrawRail() {
    const Settings& s = S();
    const InterfaceSettings& ui_settings = s.appearance();
    std::string accent_name = "Custom";
    if (!ui_settings.has_accent_color()) {
      accent_name = "Lime";
    } else {
      for (const auto& [name, hex] : ui::AccentPresets()) {
        if (SameColor(HexToVec4(hex), StoredToVec4(ui_settings.accent_color()))) {
          accent_name = name;
        }
      }
    }
    static const char* kTones[] = {"Ink", "Midnight", "Graphite", "OLED", "Warm", "Forest"};
    int tone = std::clamp((int)ui_settings.tone(), 0, 5);
    static const char* kPositions[] = {"Top", "Top left", "Top right", "Bottom"};
    int position = std::clamp((int)s.hud().position(), 0, 3);
    float hud_scale = s.hud().has_scale() ? s.hud().scale() : 1.0f;

    struct Item {
      Section section;
      const char* icon;
      const char* title;
      std::string detail;
    };
    std::vector<Item> items = {
        {Section::CROSSHAIR, icons::kGpsFixed, "Crosshair",
         std::format("{} · {:.0f}", s.current_crosshair_name(), s.crosshair_size())},
        {Section::THEME, icons::kWallpaper, "Room theme", s.theme_name()},
        {Section::INTERFACE, icons::kPalette, "Interface",
         std::format("{} · {}", accent_name, kTones[tone])},
        {Section::HUD, icons::kDashboard, "HUD",
         std::format("{} · {:.0f}%", kPositions[position], hud_scale * 100)},
        {Section::HIT_FEEDBACK, icons::kFlare, "Hit feedback",
         s.hit_feedback().show_hit_marker() ? "Hit marker on" : "Hit marker off"},
        {Section::SOUNDS, icons::kVolumeUp, "Sounds",
         std::format("{:.0f}% volume", (s.sounds().has_master_volume_level()
                                             ? s.sounds().master_volume_level()
                                             : 1.0f) *
                                            100)},
    };
    for (const Item& item : items) {
      ImGui::IdGuard id(item.title);
      if (RailItem(item.icon, item.title, item.detail, section_ == item.section)) {
        section_ = item.section;
        scroll_to_top_ = true;
      }
    }
    ImGui::Dummy(ImVec2(0, Font() * 0.8f));
    ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
    {
      auto f = Fonts().UseSmall();
      ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kTextFaint));
      ImGui::TextWrapped("Changes save as you go and apply right away.");
      ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
  }

  bool RailItem(const char* icon, const char* title, const std::string& detail, bool selected) {
    float font = Font();
    float h = std::round(font * 3.1f);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    bool clicked = ImGui::InvisibleButton("##rail", ImVec2(w, h));
    testing::LabelLastItem(title);
    bool hovered = ImGui::IsItemHovered();
    if (hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    float t = ui::Animate(ImGui::GetID("hover"), hovered || selected ? 1.0f : 0.0f, 16.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 max(pos.x + w, pos.y + h);
    float rounding = ui::FrameRounding();
    if (selected) {
      dl->AddRectFilled(pos, max, ui::ToU32(kAccent, 0.12f), rounding);
      dl->AddRectFilled(ImVec2(pos.x, pos.y + h * 0.25f), ImVec2(pos.x + 3, max.y - h * 0.25f),
                        ui::ToU32(kAccent), 2);
    } else if (t > 0.01f) {
      dl->AddRectFilled(pos, max, ui::ToU32(kWhite, 0.045f * t), rounding);
    }
    float badge = std::round(font * 2.0f);
    ui::DrawIconBadge(dl, ImVec2(pos.x + font * 0.6f + badge * 0.5f, pos.y + h * 0.5f), icon,
                      badge, selected ? kAccent : kTextMuted);
    float tx = pos.x + font * 0.6f + badge + font * 0.7f;
    float small = (float)Fonts().small_font_size();
    float block = font + 2 + small;
    float ty = std::round(pos.y + (h - block) * 0.5f);
    {
      auto f = Fonts().UseSemiBold();
      dl->AddText(ImVec2(tx, ty), ui::ToU32(selected ? kText : ui::Mix(kTextMuted, kText, t)),
                  title);
    }
    {
      auto f = Fonts().UseSmall();
      std::string d = ui::Ellipsize(detail, max.x - tx - font * 0.6f);
      dl->AddText(ImVec2(tx, ty + font + 2), ui::ToU32(kTextFaint), d.c_str());
    }
    ImGui::Dummy(ImVec2(0, 2));
    return clicked;
  }

  // --- Crosshair ----------------------------------------------------------------------------

  void ApplyCrosshair(const std::string& name) {
    S().set_current_crosshair_name(name);
    Changed();
  }

  void DrawCrosshair() {
    float font = Font();
    float width = ImGui::GetContentRegionAvail().x;
    SectionTitle("Crosshair", "Pick a crosshair, size it, colour it, or bring one over from another game.");
    Theme theme = CurrentTheme();
    Crosshair current = app_.settings_manager().GetCurrentCrosshair();
    float size = S().crosshair_size();

    // Preview: in game on your room, and zoomed in.
    float h = StickyHeight(std::clamp(width * 0.3f, font * 9, font * 15));
    ImVec2 pos = BeginStickyPreview("CrosshairPreview", width, h);
    float zoom_w = std::round(h * 1.0f);
    float gap = std::round(font * 0.6f);
    ImVec2 room_max(pos.x + width - zoom_w - gap, pos.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float rounding = ui::CardRounding();
    GetThemeThumbnails().DrawAt(dl, S().theme_name(), pos, room_max, rounding);
    DrawCrosshairInRect(app_, current, size, theme, pos, room_max, 1);
    PreviewCaption(dl, pos, "In game");
    ImVec2 zoom_min(room_max.x + gap, pos.y);
    ImVec2 zoom_max(pos.x + width, pos.y + h);
    dl->AddRectFilled(zoom_min, zoom_max, ui::ToU32(ui::Mix(kAppBg, ImVec4(0, 0, 0, 1), 0.4f)),
                      rounding);
    // A faint pixel grid makes the zoom readable.
    float zoom = 4;
    float cell = zoom * 2;
    ImVec2 zc((zoom_min.x + zoom_max.x) * 0.5f, (zoom_min.y + zoom_max.y) * 0.5f);
    dl->PushClipRect(zoom_min, zoom_max, true);
    for (float x = zc.x - std::floor((zc.x - zoom_min.x) / cell) * cell; x < zoom_max.x; x += cell) {
      dl->AddLine(ImVec2(x, zoom_min.y), ImVec2(x, zoom_max.y), ui::ToU32(kWhite, 0.025f));
    }
    for (float y = zc.y - std::floor((zc.y - zoom_min.y) / cell) * cell; y < zoom_max.y; y += cell) {
      dl->AddLine(ImVec2(zoom_min.x, y), ImVec2(zoom_max.x, y), ui::ToU32(kWhite, 0.025f));
    }
    dl->PopClipRect();
    DrawCrosshairInRect(app_, current, size, theme, zoom_min, zoom_max, zoom);
    PreviewCaption(dl, zoom_min, "Zoom 4x");
    dl->AddRect(zoom_min, zoom_max, ui::ToU32(kWhite, 0.06f), rounding);
    EndStickyPreview();

    ImGui::Dummy(ImVec2(0, font * 0.4f));
    if (ui::PrimaryButton(std::format("{}  Open editor", icons::kTune))) {
      CrosshairEditorOptions options;
      options.selected_crosshair = S().current_crosshair_name();
      app_.PushNextScreen(CreateCrosshairEditorScreen(options));
    }
    ImGui::SameLine();
    if (ui::GhostButton(std::format("{}  Copy share code", icons::kContentCopy))) {
      ImGui::SetClipboardText(ExportCrosshairCode(current, size).c_str());
      Toast("Share code copied");
    }
    DrawToast();

    GroupHeader("Size and colour");
    if (BeginRows("CrosshairRows")) {
      Row("Size", "How big the crosshair is drawn. Layers scale together.");
      float v = size;
      if (Slider("##size", &v, 2, 80, "%.1f", std::min(ImGui::GetContentRegionAvail().x, font * 20))) {
        S().set_crosshair_size(v);
        Changed();
      }
      Row("Colour", "Sets every layer. The first swatch goes back to the room theme's colour.");
      std::optional<ImVec4> layer_color;
      bool all_same = current.layers_size() > 0;
      for (const auto& layer : current.layers()) {
        if (!layer.has_override_color()) {
          all_same = false;
          break;
        }
        ImVec4 c = StoredToVec4(layer.override_color());
        if (layer_color.has_value() && !SameColor(*layer_color, c)) {
          all_same = false;
          break;
        }
        layer_color = c;
      }
      if (!all_same) {
        layer_color.reset();
      }
      ImVec4 theme_color =
          theme.crosshair().has_color() ? StoredToVec4(theme.crosshair().color()) : ImVec4(1, 1, 1, 1);
      SwatchChange change =
          ColorSwatches("CrosshairColor", layer_color, VividColors(), "Room theme colour", theme_color);
      if (change.changed) {
        Crosshair edited = current;
        for (auto& layer : *edited.mutable_layers()) {
          if (change.reset) {
            layer.clear_override_color();
          } else {
            *layer.mutable_override_color() = Vec4ToStored(change.color);
          }
        }
        app_.settings_manager().SaveCrosshair(S().current_crosshair_name(), edited);
        Refresh(true);
      }
      Row("Outline colour", "For layers with an outline.");
      std::optional<ImVec4> outline_color;
      if (current.layers_size() > 0 && current.layers(0).has_override_outline_color()) {
        outline_color = StoredToVec4(current.layers(0).override_outline_color());
      }
      ImVec4 theme_outline = theme.crosshair().has_outline_color()
                                 ? StoredToVec4(theme.crosshair().outline_color())
                                 : ImVec4(0, 0, 0, 1);
      change = ColorSwatches("OutlineColor", outline_color,
                             {"#000000", "#1A1A1A", "#FFFFFF", "#FF2E2E", "#3D8BFF"},
                             "Room theme outline", theme_outline);
      if (change.changed) {
        Crosshair edited = current;
        for (auto& layer : *edited.mutable_layers()) {
          if (change.reset) {
            layer.clear_override_outline_color();
          } else {
            *layer.mutable_override_outline_color() = Vec4ToStored(change.color);
          }
        }
        app_.settings_manager().SaveCrosshair(S().current_crosshair_name(), edited);
        Refresh(true);
      }
      PerScenarioRow("##CrosshairPerScenario", "crosshair and size", true);
      EndRows();
    }

    GroupHeader("Your crosshairs");
    DrawCrosshairGallery(theme);

    GroupHeader("Import a share code");
    DrawCodeImport(theme);
  }

  void DrawCrosshairGallery(const Theme& theme) {
    float font = Font();
    float tile = std::round(font * 6.4f);
    float spacing = std::round(font * 0.6f);
    float label_h = font * 1.6f;
    float avail = ImGui::GetContentRegionAvail().x;
    int columns = std::max(1, (int)((avail + spacing) / (tile + spacing)));
    tile = std::floor((avail - spacing * (columns - 1)) / columns);
    float size = S().crosshair_size();
    // Mid grey, so dark and light crosshairs both show (like a wall in game).
    ImU32 tile_bg = ui::ToU32(ImVec4(0.30f, 0.31f, 0.33f, 1));
    std::string current = S().current_crosshair_name();
    int count = (int)crosshair_names_.size() + 1;
    for (int i = 0; i < count; ++i) {
      if (i % columns != 0) {
        ImGui::SameLine(0, spacing);
      }
      ImGui::PushID(i);
      ImVec2 pos = ImGui::GetCursorScreenPos();
      ImGui::SetNextItemAllowOverlap();
      bool clicked = ImGui::InvisibleButton("##x", ImVec2(tile, tile + label_h),
                                            ImGuiButtonFlags_MouseButtonLeft |
                                                ImGuiButtonFlags_MouseButtonRight);
      testing::LabelLastItem("crosshair:" +
                             (i == count - 1 ? std::string("New") : crosshair_names_[i]));
      bool right = clicked && ImGui::IsMouseReleased(ImGuiMouseButton_Right);
      bool hovered = ImGui::IsItemHovered();
      if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      }
      ImDrawList* dl = ImGui::GetWindowDrawList();
      ImVec2 max(pos.x + tile, pos.y + tile);
      float rounding = ui::FrameRounding();
      float t = ui::Animate(ImGui::GetID("h"), hovered ? 1.0f : 0.0f, 16.0f);
      if (i == count - 1) {
        // New crosshair.
        dl->AddRectFilled(pos, max, ui::ToU32(kWhite, 0.025f + 0.03f * t), rounding);
        dl->AddRect(pos, max, ui::ToU32(kWhite, 0.1f + 0.1f * t), rounding, 1.0f);
        ImVec2 is = ImGui::CalcTextSize(icons::kAdd);
        dl->AddText(ImVec2(pos.x + (tile - is.x) * 0.5f, pos.y + (tile - is.y) * 0.5f),
                    ui::ToU32(ui::Mix(kTextMuted, kAccentSoft, t)), icons::kAdd);
        std::string label = "New";
        ImVec2 ls = ImGui::CalcTextSize(label.c_str());
        dl->AddText(ImVec2(pos.x + (tile - ls.x) * 0.5f, max.y + (label_h - ls.y) * 0.5f),
                    ui::ToU32(kTextMuted), label.c_str());
        if (clicked && !right) {
          CrosshairEditorOptions options;
          options.create_new = true;
          options.use_after_save = true;
          app_.PushNextScreen(CreateCrosshairEditorScreen(options));
        }
        ImGui::PopID();
        continue;
      }
      const std::string& name = crosshair_names_[i];
      bool selected = name == current;
      dl->AddRectFilled(pos, max, tile_bg, rounding);
      // Every tile at the same size, so shapes compare; the preview above shows your size.
      constexpr float kTileCrosshairSize = 16;
      DrawCrosshairInRect(app_, crosshairs_[i], kTileCrosshairSize, theme, pos, max,
                          std::clamp(tile * 0.3f / kTileCrosshairSize, 1.0f, 3.0f));
      if (selected) {
        ui::SelectionOutline(dl, pos, max, rounding);
        ui::SelectedBadge(dl, pos, max);
      } else {
        dl->AddRect(pos, max, ui::ToU32(kWhite, 0.06f + 0.14f * t), rounding);
      }
      std::string label = ui::Ellipsize(name, tile);
      ImVec2 ls = ImGui::CalcTextSize(label.c_str());
      dl->AddText(ImVec2(std::round(pos.x + (tile - ls.x) * 0.5f),
                         std::round(max.y + (label_h - ls.y) * 0.5f)),
                  ui::ToU32(selected || hovered ? kText : kTextMuted), label.c_str());
      if (hovered && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        ImGui::SetTooltip("%s\nClick to use, right-click for more. Shown at one size for comparing; "
                          "set yours above.",
                          name.c_str());
      }
      if (clicked && !right) {
        ApplyCrosshair(name);
      }
      if (right) {
        ImGui::OpenPopup("##menu");
      }
      if (ImGui::BeginPopup("##menu")) {
        if (ImGui::Selectable(std::format("{}  Use", icons::kCheck).c_str())) {
          ApplyCrosshair(name);
        }
        if (ImGui::Selectable(std::format("{}  Edit", icons::kEdit).c_str())) {
          CrosshairEditorOptions options;
          options.selected_crosshair = name;
          app_.PushNextScreen(CreateCrosshairEditorScreen(options));
        }
        if (ImGui::Selectable(std::format("{}  Duplicate", icons::kContentCopy).c_str())) {
          std::string copy = MakeUniqueName(name + " Copy", crosshair_names_);
          app_.settings_manager().SaveCrosshair(copy, crosshairs_[i]);
          ApplyCrosshair(copy);
          Refresh(true);
        }
        if (ImGui::Selectable(std::format("{}  Copy share code", icons::kShare).c_str())) {
          ImGui::SetClipboardText(ExportCrosshairCode(crosshairs_[i], size).c_str());
          Toast("Share code copied");
        }
        ImGui::Separator();
        bool can_delete = crosshair_names_.size() > 1;
        if (ImGui::Selectable(std::format("{}  Delete", icons::kDelete).c_str(), false,
                              can_delete ? 0 : ImGuiSelectableFlags_Disabled)) {
          pending_delete_ = name;
          pending_delete_is_theme_ = false;
        }
        ImGui::EndPopup();
      }
      ImGui::PopID();
    }
  }

  void DrawCodeImport(const Theme& theme) {
    float font = Font();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
    ui::MutedText(
        "Paste a crosshair code from Valorant (0;P;...), CS2 (CS... or CSGO-...) or another "
        "gyar player (GYAR1-...).");
    ImGui::PopTextWrapPos();
    float button_w = font * 7;
    float field_w = ImGui::GetContentRegionAvail().x - button_w * 2 - ImGui::GetStyle().ItemSpacing.x * 2;
    ImGui::SetNextItemWidth(field_w);
    bool enter = ImGui::InputTextWithHint("##code", "Crosshair code", &import_code_,
                                          ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ui::GhostButton(std::format("{}  Paste", icons::kContentPaste), ImVec2(button_w, 0))) {
      const char* clip = ImGui::GetClipboardText();
      if (clip != nullptr) {
        import_code_ = clip;
        enter = true;
      }
    }
    ImGui::SameLine();
    if (ui::PrimaryButton("Preview", ImVec2(button_w, 0)) || enter) {
      import_error_.clear();
      imported_ = ImportCrosshairCode(import_code_, &import_error_);
      if (imported_) {
        import_name_ = MakeUniqueName(imported_->source + " import", crosshair_names_);
      }
    }
    if (!import_error_.empty()) {
      ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kDanger));
      ImGui::TextWrapped("%s  %s", icons::kError, import_error_.c_str());
      ImGui::PopStyleColor();
    }
    if (!imported_) {
      return;
    }
    ImGui::Dummy(ImVec2(0, font * 0.4f));
    float h = std::round(font * 7.5f);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImVec2 max(pos.x + h * 1.6f, pos.y + h);
    ImGui::Dummy(ImVec2(max.x - pos.x, h));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    GetThemeThumbnails().DrawAt(dl, S().theme_name(), pos, max, ui::CardRounding());
    DrawCrosshairInRect(app_, imported_->crosshair, imported_->crosshair_size, theme, pos, max, 1.5f);
    PreviewCaption(dl, pos, imported_->source);
    ImGui::SameLine(0, font);
    ImGui::BeginGroup();
    {
      auto f = Fonts().UseSemiBold();
      ImGui::Text("From %s", imported_->source.c_str());
    }
    if (!imported_->notes.empty()) {
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
      ui::MutedText(imported_->notes);
      ImGui::PopTextWrapPos();
    }
    ImGui::Dummy(ImVec2(0, font * 0.2f));
    ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x, font * 16));
    ImGui::InputTextWithHint("##name", "Name", &import_name_);
    bool name_ok = !import_name_.empty() &&
                   std::find(crosshair_names_.begin(), crosshair_names_.end(), import_name_) ==
                       crosshair_names_.end();
    ImGui::BeginDisabled(!name_ok);
    if (ui::PrimaryButton(std::format("{}  Save and use", icons::kCheck))) {
      app_.settings_manager().SaveCrosshair(import_name_, imported_->crosshair);
      ApplyCrosshair(import_name_);
      S().set_crosshair_size(imported_->crosshair_size);
      Changed();
      Refresh(true);
      Toast(std::format("Saved \"{}\"", import_name_));
      imported_.reset();
      import_code_.clear();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ui::GhostButton("Discard")) {
      imported_.reset();
    }
    if (!name_ok && !import_name_.empty()) {
      ImGui::SameLine();
      ui::MutedText("That name is taken.");
    }
    ImGui::EndGroup();
  }

  // --- Room theme ---------------------------------------------------------------------------

  void SaveThemeEdit(const std::function<void(Theme*)>& edit) {
    std::string name = S().theme_name();
    Theme theme = app_.settings_manager().GetThemeNoReferenceFollow(name);
    if (theme.has_reference()) {
      // Bake the referenced theme in so the edit has something to change.
      theme = app_.settings_manager().GetTheme(name);
      theme.clear_reference();
    }
    edit(&theme);
    app_.settings_manager().SaveTheme(name, theme);
    app_.settings_manager().MaybeInvalidateThemeCache();
  }

  void DrawTheme() {
    float font = Font();
    float width = ImGui::GetContentRegionAvail().x;
    SectionTitle("Room theme", "The walls, floor, targets and the crosshair colour you play with.");
    Theme theme = CurrentTheme();
    std::string name = S().theme_name();

    float h = StickyHeight(std::clamp(width * 0.34f, font * 9, font * 16));
    ImVec2 pos = BeginStickyPreview("ThemePreview", width, h);
    ImVec2 max(pos.x + width, pos.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float rounding = ui::CardRounding();
    GetThemeThumbnails().DrawAt(dl, name, pos, max, rounding);
    DrawCrosshairInRect(app_, app_.settings_manager().GetCurrentCrosshair(), S().crosshair_size(),
                        theme, pos, max, 1);
    // Name over a soft gradient at the bottom.
    dl->AddRectFilledMultiColor(ImVec2(pos.x, max.y - h * 0.4f), max, IM_COL32(0, 0, 0, 0),
                                IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 150), IM_COL32(0, 0, 0, 150));
    {
      auto f = Fonts().UseDisplay(std::round(font * 1.35f));
      dl->AddText(ImVec2(pos.x + font, max.y - font * 2.4f), IM_COL32(255, 255, 255, 240),
                  name.c_str());
    }
    PreviewCaption(dl, pos, "In use");
    EndStickyPreview();

    ImGui::Dummy(ImVec2(0, font * 0.4f));
    if (ui::PrimaryButton(std::format("{}  Open editor", icons::kTune))) {
      ThemeEditorOptions opts;
      opts.selected_theme = name;
      app_.PushNextScreen(CreateThemeEditorScreen(opts));
    }
    ImGui::SameLine();
    if (ui::GhostButton(std::format("{}  Duplicate", icons::kContentCopy))) {
      std::string copy = MakeUniqueName(name + " Copy", theme_names_);
      Theme t = app_.settings_manager().GetThemeNoReferenceFollow(name);
      app_.settings_manager().SaveTheme(copy, t);
      S().set_theme_name(copy);
      Changed();
      Refresh(true);
      Toast(std::format("Now using \"{}\"", copy));
    }
    DrawToast();

    GroupHeader(std::format("Quick changes to {}", name));
    if (BeginRows("ThemeRows")) {
      Row("Targets", "The colour of every target.");
      std::optional<ImVec4> target;
      if (theme.has_target_color()) {
        target = StoredToVec4(theme.target_color());
      }
      SwatchChange change = ColorSwatches("Target", target, VividColors());
      if (change.changed && !change.reset) {
        SaveThemeEdit([&](Theme* t) { *t->mutable_target_color() = Vec4ToStored(change.color); });
      }
      Row("Target centre", "An inner dot on targets. The first swatch turns it off.");
      std::optional<ImVec4> center;
      if (theme.has_center_target_color()) {
        center = StoredToVec4(theme.center_target_color());
      }
      change = ColorSwatches("Center", center, VividColors(), "No centre dot",
                             target.value_or(ImVec4(0.8f, 0.2f, 0.2f, 1)));
      if (change.changed) {
        SaveThemeEdit([&](Theme* t) {
          if (change.reset) {
            t->clear_center_target_color();
          } else {
            *t->mutable_center_target_color() = Vec4ToStored(change.color);
          }
        });
      }
      Row("Ghost targets", "Targets you shouldn't shoot, in scenarios that have them.");
      std::optional<ImVec4> ghost;
      if (theme.has_ghost_target_color()) {
        ghost = StoredToVec4(theme.ghost_target_color());
      }
      change = ColorSwatches("Ghost", ghost, {"#808080", "#B0B0B0", "#5A5A5A", "#3D8BFF", "#B07CFF"});
      if (change.changed && !change.reset) {
        SaveThemeEdit([&](Theme* t) { *t->mutable_ghost_target_color() = Vec4ToStored(change.color); });
      }
      {
        // Same defaults as the renderer (draw_data.cc).
        glm::vec3 target_rgb =
            theme.has_target_color() ? ToVec3(theme.target_color()) : glm::vec3(0);
        glm::vec3 ghost_rgb =
            theme.has_ghost_target_color() ? ToVec3(theme.ghost_target_color()) : glm::vec3(0.3f);
        if (ColorDifference(target_rgb, ghost_rgb) < kMinGhostColorDifference) {
          glm::vec3 drawn = DistinctGhostColor(target_rgb, ghost_rgb);
          bool lighter = drawn.r + drawn.g + drawn.b > ghost_rgb.r + ghost_rgb.g + ghost_rgb.b;
          auto f = Fonts().UseSmall();
          ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kTextFaint));
          ImGui::TextWrapped("Too close to the target colour, so ghosts are drawn %s to tell them apart.",
                             lighter ? "lighter" : "darker");
          ImGui::PopStyleColor();
        }
      }
      Row("Crosshair", "The crosshair colour this theme gives, unless the crosshair sets its own.");
      std::optional<ImVec4> cross;
      if (theme.crosshair().has_color()) {
        cross = StoredToVec4(theme.crosshair().color());
      }
      change = ColorSwatches("Cross", cross, VividColors());
      if (change.changed && !change.reset) {
        SaveThemeEdit([&](Theme* t) {
          *t->mutable_crosshair()->mutable_color() = Vec4ToStored(change.color);
        });
      }
      Row("Wall tint", "Mixes a colour into all walls, floor and roof.");
      std::optional<ImVec4> tint;
      float tint_amount = theme.front_appearance().mix_percent();
      if (theme.front_appearance().has_mix_color() && tint_amount > 0) {
        tint = StoredToVec4(theme.front_appearance().mix_color());
      }
      change = ColorSwatches("Tint", tint,
                             {"#000000", "#1B2430", "#2E3B2E", "#3A2A2A", "#FFFFFF", "#3D8BFF",
                              "#B07CFF", "#FF8A00"},
                             "No tint", ImVec4(0.5f, 0.5f, 0.5f, 1));
      auto set_tint = [&](Theme* t, const std::optional<ImVec4>& color, float amount) {
        for (WallAppearance* wall : {t->mutable_front_appearance(), t->mutable_side_appearance(),
                                     t->mutable_roof_appearance(), t->mutable_floor_appearance()}) {
          if (color.has_value() && amount > 0) {
            *wall->mutable_mix_color() = Vec4ToStored(*color);
            wall->set_mix_percent(amount);
          } else {
            wall->clear_mix_color();
            wall->clear_mix_percent();
          }
        }
      };
      if (change.changed) {
        std::optional<ImVec4> color;
        if (!change.reset) {
          color = change.color;
        }
        float amount = tint_amount > 0 ? tint_amount : 0.3f;
        SaveThemeEdit([&](Theme* t) { set_tint(t, color, amount); });
      }
      if (tint.has_value()) {
        ImGui::Dummy(ImVec2(0, 2));
        float amount = tint_amount;
        if (SliderOnRelease("##tintamount", tint_amount, &amount, 0.02f, 0.9f, "Strength %.2f",
                            std::min(ImGui::GetContentRegionAvail().x, font * 20))) {
          SaveThemeEdit([&](Theme* t) { set_tint(t, tint, amount); });
        }
      }
      Row("Shadows", "How dark target shadows are on the walls.");
      float shadow = theme.has_shadow_alpha() ? theme.shadow_alpha() : 0.5f;
      float new_shadow = shadow;
      if (SliderOnRelease("##shadow", shadow, &new_shadow, 0, 1, "%.2f",
                          std::min(ImGui::GetContentRegionAvail().x, font * 20))) {
        SaveThemeEdit([&](Theme* t) { t->set_shadow_alpha(new_shadow); });
      }
      PerScenarioRow("##ThemePerScenario", "room theme", false);
      EndRows();
    }

    GroupHeader("All themes");
    DrawThemeGallery();
  }

  void DrawThemeGallery() {
    float font = Font();
    float spacing = std::round(font * 0.7f);
    float label_h = font * 1.7f;
    float avail = ImGui::GetContentRegionAvail().x;
    float min_w = font * 11;
    int columns = std::max(1, (int)((avail + spacing) / (min_w + spacing)));
    float tile_w = std::floor((avail - spacing * (columns - 1)) / columns);
    float tile_h = std::round(tile_w * 0.62f);
    std::string current = S().theme_name();
    int count = (int)theme_names_.size() + 1;
    for (int i = 0; i < count; ++i) {
      if (i % columns != 0) {
        ImGui::SameLine(0, spacing);
      }
      ImGui::PushID(i);
      ImVec2 pos = ImGui::GetCursorScreenPos();
      bool clicked = ImGui::InvisibleButton("##t", ImVec2(tile_w, tile_h + label_h),
                                            ImGuiButtonFlags_MouseButtonLeft |
                                                ImGuiButtonFlags_MouseButtonRight);
      testing::LabelLastItem("theme:" +
                             (i == count - 1 ? std::string("New") : theme_names_[i]));
      bool right = clicked && ImGui::IsMouseReleased(ImGuiMouseButton_Right);
      bool hovered = ImGui::IsItemHovered();
      if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      }
      float t = ui::Animate(ImGui::GetID("h"), hovered ? 1.0f : 0.0f, 16.0f);
      ImDrawList* dl = ImGui::GetWindowDrawList();
      ImVec2 max(pos.x + tile_w, pos.y + tile_h);
      float rounding = ui::FrameRounding();
      if (i == count - 1) {
        dl->AddRectFilled(pos, max, ui::ToU32(kWhite, 0.025f + 0.03f * t), rounding);
        dl->AddRect(pos, max, ui::ToU32(kWhite, 0.1f + 0.1f * t), rounding);
        ImVec2 is = ImGui::CalcTextSize(icons::kAdd);
        dl->AddText(ImVec2(pos.x + (tile_w - is.x) * 0.5f, pos.y + (tile_h - is.y) * 0.5f),
                    ui::ToU32(ui::Mix(kTextMuted, kAccentSoft, t)), icons::kAdd);
        ImVec2 ls = ImGui::CalcTextSize("New theme");
        dl->AddText(ImVec2(pos.x, max.y + (label_h - ls.y) * 0.5f), ui::ToU32(kTextMuted),
                    "New theme");
        if (clicked && !right) {
          app_.PushNextScreen(CreateThemeEditorScreen());
        }
        ImGui::PopID();
        continue;
      }
      const std::string& name = theme_names_[i];
      bool selected = name == current;
      GetThemeThumbnails().DrawAt(dl, name, pos, max, rounding);
      if (t > 0.01f) {
        dl->AddRectFilled(pos, max, ui::ToU32(kWhite, 0.05f * t), rounding);
      }
      if (selected) {
        ui::SelectionOutline(dl, pos, max, rounding);
        ui::SelectedBadge(dl, pos, max);
      } else {
        dl->AddRect(pos, max, ui::ToU32(kWhite, 0.06f + 0.14f * t), rounding);
      }
      // Centred under the tile, like the crosshair tiles.
      std::string label = ui::Ellipsize(name, tile_w);
      ImVec2 ls = ImGui::CalcTextSize(label.c_str());
      float ly = std::round(max.y + (label_h - ls.y) * 0.5f);
      dl->AddText(ImVec2(std::round(pos.x + (tile_w - ls.x) * 0.5f), ly),
                  ui::ToU32(selected || hovered ? kText : kTextMuted), label.c_str());
      if (clicked && !right) {
        S().set_theme_name(name);
        Changed();
      }
      if (right) {
        ImGui::OpenPopup("##menu");
      }
      if (ImGui::BeginPopup("##menu")) {
        if (ImGui::Selectable(std::format("{}  Use", icons::kCheck).c_str())) {
          S().set_theme_name(name);
          Changed();
        }
        if (ImGui::Selectable(std::format("{}  Edit", icons::kEdit).c_str())) {
          ThemeEditorOptions opts;
          opts.selected_theme = name;
          app_.PushNextScreen(CreateThemeEditorScreen(opts));
        }
        if (ImGui::Selectable(std::format("{}  Duplicate", icons::kContentCopy).c_str())) {
          std::string copy = MakeUniqueName(name + " Copy", theme_names_);
          app_.settings_manager().SaveTheme(copy,
                                            app_.settings_manager().GetThemeNoReferenceFollow(name));
          Refresh(true);
        }
        ImGui::Separator();
        bool can_delete = theme_names_.size() > 1 && !selected;
        if (ImGui::Selectable(std::format("{}  Delete", icons::kDelete).c_str(), false,
                              can_delete ? 0 : ImGuiSelectableFlags_Disabled)) {
          pending_delete_ = name;
          pending_delete_is_theme_ = true;
        }
        ImGui::EndPopup();
      }
      ImGui::PopID();
    }
  }

  // --- Interface ----------------------------------------------------------------------------

  InterfaceSettings& UiSettings() {
    return *S().mutable_appearance();
  }

  // A small picture of the app in the given tone, accent and corner size: the rail on the left,
  // tiles, and the play dock.
  void DrawInterfaceMock(ImDrawList* dl,
                         const ImVec2& min,
                         const ImVec2& max,
                         const ImVec4& bg,
                         const ImVec4& chrome,
                         const ImVec4& surface,
                         const ImVec4& accent,
                         float rounding_scale,
                         bool detailed) {
    float w = max.x - min.x;
    float h = max.y - min.y;
    float u = h / 100.0f;
    float cut = std::round(5 * u * std::min(rounding_scale, 1.6f));
    auto opaque = [](const ImVec4& c) { return ImVec4(c.x, c.y, c.z, 1.0f); };
    dl->AddRectFilled(min, max, ui::ToU32(opaque(bg)));
    float pad = 5 * u;
    // Rail.
    ImVec2 rail_min(min.x + pad, min.y + pad);
    ImVec2 rail_max(rail_min.x + 30 * u, max.y - pad);
    ui::ChamferRectFilled(dl, rail_min, rail_max, ui::ToU32(opaque(chrome)), cut);
    dl->AddCircleFilled(ImVec2(rail_min.x + 6 * u, rail_min.y + 7 * u), 2.6f * u, ui::ToU32(accent), 12);
    for (int i = 0; i < 5; ++i) {
      float y = rail_min.y + 16 * u + i * 8 * u;
      if (i == 0) {
        dl->AddRectFilled(ImVec2(rail_min.x, y - 2.5f * u), ImVec2(rail_min.x + 1.5f * u, y + 4.5f * u),
                          ui::ToU32(accent));
      }
      dl->AddRectFilled(ImVec2(rail_min.x + 5 * u, y), ImVec2(rail_min.x + (i == 0 ? 22 : 19) * u, y + 2 * u),
                        ui::ToU32(i == 0 ? kText : kTextFaint, i == 0 ? 0.85f : 0.6f));
    }
    // Heading.
    float x0 = rail_max.x + pad;
    float top = min.y + pad;
    dl->AddRectFilled(ImVec2(x0, top + 1 * u), ImVec2(x0 + 26 * u, top + 5 * u), ui::ToU32(kText, 0.85f));
    dl->AddRectFilled(ImVec2(x0, top + 7.5f * u), ImVec2(x0 + 9 * u, top + 8.5f * u), ui::ToU32(accent));
    // Tiles.
    float tiles_top = top + 13 * u;
    float dock_top = max.y - pad - 13 * u;
    float tiles_bottom = dock_top - pad * 0.8f;
    float hero_w = (max.x - pad - x0) * 0.6f;
    ImVec2 hero_min(x0, tiles_top);
    ImVec2 hero_max(x0 + hero_w, tiles_bottom);
    ui::ChamferRectFilled(dl, hero_min, hero_max, ui::ToU32(opaque(surface)), cut);
    if (detailed) {
      dl->AddRectFilled(ImVec2(hero_min.x + 4 * u, hero_min.y + 5 * u),
                        ImVec2(hero_min.x + 34 * u, hero_min.y + 8 * u), ui::ToU32(kText, 0.75f));
      dl->AddRectFilled(ImVec2(hero_min.x + 4 * u, hero_min.y + 11 * u),
                        ImVec2(hero_min.x + 22 * u, hero_min.y + 13 * u), ui::ToU32(kTextFaint, 0.7f));
      ImVec2 play_min(hero_min.x + 4 * u, hero_max.y - 13 * u);
      ui::ChamferRectFilled(dl, play_min, ImVec2(play_min.x + 20 * u, play_min.y + 8 * u),
                            ui::ToU32(accent), cut * 0.6f, ui::kCutButton);
    }
    float side_x = hero_max.x + pad * 0.8f;
    float side_h = (tiles_bottom - tiles_top - pad * 0.8f) * 0.5f;
    ui::ChamferRectFilled(dl, ImVec2(side_x, tiles_top), ImVec2(max.x - pad, tiles_top + side_h),
                          ui::ToU32(opaque(surface)), cut);
    ui::ChamferRectFilled(dl, ImVec2(side_x, tiles_top + side_h + pad * 0.8f),
                          ImVec2(max.x - pad, tiles_bottom), ui::ToU32(opaque(surface)), cut);
    if (detailed) {
      // A sparkline in the accent.
      ImVec2 a(side_x + 4 * u, tiles_bottom - 5 * u);
      float sw = max.x - pad - 4 * u - a.x;
      const float pts[] = {0.3f, 0.5f, 0.4f, 0.7f, 0.55f, 0.85f, 0.75f};
      for (int i = 0; i + 1 < 7; ++i) {
        dl->AddLine(ImVec2(a.x + sw * i / 6, a.y - pts[i] * side_h * 0.5f),
                    ImVec2(a.x + sw * (i + 1) / 6, a.y - pts[i + 1] * side_h * 0.5f),
                    ui::ToU32(accent), std::max(1.0f, 1.2f * u));
      }
    }
    // Play dock.
    ui::ChamferRectFilled(dl, ImVec2(x0, dock_top), ImVec2(max.x - pad, max.y - pad),
                          ui::ToU32(opaque(chrome)), cut);
    ui::ChamferRectFilled(dl, ImVec2(max.x - pad - 24 * u, dock_top + 3 * u),
                          ImVec2(max.x - pad - 4 * u, max.y - pad - 3 * u), ui::ToU32(accent),
                          cut * 0.6f, ui::kCutButton);
    (void)w;
  }

  void DrawInterface() {
    float font = Font();
    float width = ImGui::GetContentRegionAvail().x;
    SectionTitle("Interface", "Colours, background, density and text size of the app itself.");
    InterfaceSettings& s = UiSettings();

    // Live mock.
    float h = std::round(std::clamp(width * 0.28f, font * 8, font * 13));
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImVec2 max(pos.x + h * 1.75f, pos.y + h);
    ImGui::Dummy(ImVec2(max.x - pos.x, h));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float rounding_scale = s.has_rounding() ? s.rounding() : 1.0f;
    DrawInterfaceMock(dl, pos, max, kAppBg, kChrome, kSurface, kAccent, rounding_scale, true);
    dl->AddRect(pos, max, ui::ToU32(kWhite, 0.10f));
    ImGui::SameLine(0, font * 1.2f);
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0, font * 0.2f));
    ui::Caption("Looks", kTextFaint);
    ImGui::Dummy(ImVec2(0, font * 0.2f));
    struct Look {
      const char* name;
      const char* accent;
      InterfaceTone tone;
      InterfacePattern pattern;
      float rounding;
    };
    static const Look kLooks[] = {
        {"Default", nullptr, INTERFACE_TONE_CHARCOAL, INTERFACE_PATTERN_DOTS, 1.0f},
        {"Night ops", "#4BA3FF", INTERFACE_TONE_MIDNIGHT, INTERFACE_PATTERN_GLOW, 1.2f},
        {"Pure black", "#C4CAD2", INTERFACE_TONE_OLED, INTERFACE_PATTERN_NONE, 0.6f},
        {"Ember", "#FF7A5C", INTERFACE_TONE_WARM, INTERFACE_PATTERN_DOTS, 1.0f},
        {"Grove", "#5CE0A0", INTERFACE_TONE_FOREST, INTERFACE_PATTERN_GRID, 1.0f},
        {"Synth", "#B07CFF", INTERFACE_TONE_MIDNIGHT, INTERFACE_PATTERN_GRID, 1.4f},
        {"Brutal", "#F5B545", INTERFACE_TONE_GRAPHITE, INTERFACE_PATTERN_NONE, 0.0f},
    };
    float chip_avail = ImGui::GetContentRegionAvail().x;
    float line_x = 0;
    for (const Look& look : kLooks) {
      float w = ImGui::CalcTextSize(look.name).x + ImGui::GetStyle().FramePadding.x * 2.1f;
      if (line_x > 0 && line_x + w > chip_avail) {
        line_x = 0;
      } else if (line_x > 0) {
        ImGui::SameLine();
      }
      line_x += w + ImGui::GetStyle().ItemSpacing.x;
      bool active = s.tone() == look.tone && s.pattern() == look.pattern &&
                    std::abs(rounding_scale - look.rounding) < 0.01f &&
                    (look.accent == nullptr ? !s.has_accent_color()
                                            : s.has_accent_color() &&
                                                  SameColor(StoredToVec4(s.accent_color()),
                                                            HexToVec4(look.accent)));
      if (ui::Chip(look.name, active)) {
        if (look.accent == nullptr) {
          s.clear_accent_color();
        } else {
          *s.mutable_accent_color() = ToStoredColor(std::string(look.accent));
        }
        s.set_tone(look.tone);
        s.set_pattern(look.pattern);
        if (look.rounding == 1.0f) {
          s.clear_rounding();
        } else {
          s.set_rounding(look.rounding);
        }
        Changed();
      }
    }
    ImGui::Dummy(ImVec2(0, font * 0.5f));
    if (ui::GhostButton(std::format("{}  Reset interface", icons::kRestartAlt))) {
      S().clear_appearance();
      Changed();
    }
    ImGui::EndGroup();

    GroupHeader("Colour");
    if (BeginRows("InterfaceColor")) {
      Row("Accent", "Buttons, selection, charts and highlights of what you can click.");
      std::optional<ImVec4> accent;
      if (s.has_accent_color()) {
        accent = StoredToVec4(s.accent_color());
      }
      std::vector<const char*> presets;
      for (const auto& [name, hex] : ui::AccentPresets()) {
        if (std::string(name) != "Lime") {
          presets.push_back(hex);
        }
      }
      SwatchChange change = ColorSwatches("Accent", accent, presets, "Lime (default)",
                                          HexToVec4("#C6FF00"));
      if (change.changed) {
        if (change.reset) {
          s.clear_accent_color();
        } else {
          *s.mutable_accent_color() = Vec4ToStored(change.color);
        }
        Changed();
      }
      Row("Highlight", "Personal bests and stars.");
      std::optional<ImVec4> highlight;
      if (s.has_highlight_color()) {
        highlight = StoredToVec4(s.highlight_color());
      }
      std::vector<const char*> hl(HighlightColors().begin() + 1, HighlightColors().end());
      change = ColorSwatches("Highlight", highlight, hl, "Hot pink (default)", HexToVec4("#FF2E93"));
      if (change.changed) {
        if (change.reset) {
          s.clear_highlight_color();
        } else {
          *s.mutable_highlight_color() = Vec4ToStored(change.color);
        }
        Changed();
      }
      EndRows();
    }

    GroupHeader("Background");
    {
      // What is behind the menus: a scenario playing behind glass, or a flat colour.
      bool live = s.background() == INTERFACE_BACKGROUND_LIVE;
      std::vector<std::string> labels = {"Live scenario", "Flat"};
      float tw = std::round(font * 9.5f);
      int picked = TileChoice(
          "BackgroundKind", 2, live ? 0 : 1, ImVec2(tw, std::round(tw * 0.5f)), labels,
          [&](int i, const ImVec2& mn, const ImVec2& mx, bool, bool) {
            ImDrawList* d = ImGui::GetWindowDrawList();
            d->AddRectFilled(mn, mx, ui::ToU32(ImVec4(kAppBg.x, kAppBg.y, kAppBg.z, 1.0f)));
            if (i == 0) {
              // A room in perspective with a few targets, seen through a tint.
              float w = mx.x - mn.x;
              float hgt = mx.y - mn.y;
              ImU32 line = ui::ToU32(kWhite, 0.16f);
              ImVec2 a(mn.x + w * 0.28f, mn.y + hgt * 0.26f);
              ImVec2 b(mn.x + w * 0.72f, mn.y + hgt * 0.74f);
              d->AddRectFilled(mn, mx, ui::ToU32(kWhite, 0.07f));
              d->AddRect(a, b, line);
              d->AddLine(mn, a, line);
              d->AddLine(ImVec2(mx.x, mn.y), ImVec2(b.x, a.y), line);
              d->AddLine(ImVec2(mn.x, mx.y), ImVec2(a.x, b.y), line);
              d->AddLine(mx, b, line);
              d->AddCircleFilled(ImVec2(mn.x + w * 0.42f, mn.y + hgt * 0.45f), hgt * 0.06f,
                                 ui::ToU32(kAccent, 0.9f), 16);
              d->AddCircleFilled(ImVec2(mn.x + w * 0.58f, mn.y + hgt * 0.58f), hgt * 0.045f,
                                 ui::ToU32(kAccent, 0.7f), 16);
              d->AddCircleFilled(ImVec2(mn.x + w * 0.62f, mn.y + hgt * 0.38f), hgt * 0.035f,
                                 ui::ToU32(kAccent, 0.5f), 16);
            }
          });
      if (picked >= 0) {
        s.set_background(picked == 0 ? INTERFACE_BACKGROUND_LIVE : INTERFACE_BACKGROUND_FLAT);
        Changed();
      }
      if (live) {
        // Which scenario that is behind the menus, and a way to play it or move on.
        MenuBackdrop& backdrop = GetMenuBackdrop();
        if (!backdrop.scenario_name().empty()) {
          ImGui::Dummy(ImVec2(0, font * 0.1f));
          ImGui::AlignTextToFramePadding();
          ui::MutedText("Showing");
          ImGui::SameLine();
          ImGui::AlignTextToFramePadding();
          ImGui::TextUnformatted(
              ui::Ellipsize(backdrop.scenario_name(), std::max(font * 8, width - font * 22)).c_str());
          ImGui::SameLine(0, font * 0.8f);
          if (ui::GhostButton(std::format("{}  Select it", icons::kCenterFocusWeak))) {
            // The dock under the page shows it, with Play.
            app_.scenario_manager().SetCurrentScenario(backdrop.scenario_name());
          }
          ImGui::SameLine();
          if (ui::GhostButton(std::format("{}  Another", icons::kRefresh))) {
            backdrop.Next();
          }
          {
            auto f = Fonts().UseSmall();
            ui::MutedText("A scenario from your library plays behind the menus and changes every "
                          "ten minutes. Reduce motion holds it still.");
          }
        }
      }
    }
    GroupHeader("Tone");
    {
      static const char* kToneNames[] = {"Ink", "Midnight", "Graphite", "OLED", "Warm", "Forest"};
      static const unsigned int kTonePalettes[][4] = {
          {0x0F1113, 0x121417, 0x171A1D, 0x1E2226}, {0x0B0E16, 0x0E121B, 0x131826, 0x1A2032},
          {0x141414, 0x181818, 0x1D1D1D, 0x262626}, {0x000000, 0x060606, 0x0D0E0F, 0x16181A},
          {0x13110F, 0x171412, 0x1D1916, 0x26211C}, {0x0C110E, 0x0F1511, 0x141C17, 0x1B251F},
      };
      auto hex = [](unsigned int rgb) {
        return ImVec4(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f,
                      (rgb & 0xFF) / 255.0f, 1.0f);
      };
      std::vector<std::string> labels(std::begin(kToneNames), std::end(kToneNames));
      float tw = std::round(font * 7.2f);
      int picked = TileChoice("Tones", 6, (int)s.tone(), ImVec2(tw, std::round(tw * 0.6f)), labels,
                              [&](int i, const ImVec2& mn, const ImVec2& mx, bool, bool) {
                                DrawInterfaceMock(ImGui::GetWindowDrawList(), mn, mx,
                                                  hex(kTonePalettes[i][0]), hex(kTonePalettes[i][1]),
                                                  hex(kTonePalettes[i][2]), kAccent, rounding_scale,
                                                  false);
                              });
      if (picked >= 0) {
        s.set_tone((InterfaceTone)picked);
        Changed();
      }
    }
    ImGui::Dummy(ImVec2(0, font * 0.3f));
    // Patterns go on a flat background; over a live one they would only be dirt on the glass.
    if (s.background() == INTERFACE_BACKGROUND_FLAT) {
      std::vector<std::string> labels = {"Dots", "Grid", "Plain", "Glow"};
      float tw = std::round(font * 5.4f);
      int picked = TileChoice(
          "Patterns", 4, (int)s.pattern(), ImVec2(tw, std::round(tw * 0.62f)), labels,
          [&](int i, const ImVec2& mn, const ImVec2& mx, bool, bool) {
            ImDrawList* d = ImGui::GetWindowDrawList();
            float r = ui::FrameRounding();
            d->AddRectFilled(mn, mx, ui::ToU32(kAppBg), r);
            d->PushClipRect(mn, mx, true);
            float step = std::round(font * 0.75f);
            if (i == INTERFACE_PATTERN_DOTS) {
              for (float y = mn.y + step * 0.5f; y < mx.y; y += step) {
                for (float x = mn.x + step * 0.5f; x < mx.x; x += step) {
                  d->AddCircleFilled(ImVec2(x, y), 1.0f, ui::ToU32(kWhite, 0.16f), 6);
                }
              }
            } else if (i == INTERFACE_PATTERN_GRID) {
              for (float x = mn.x + step; x < mx.x; x += step) {
                d->AddLine(ImVec2(x, mn.y), ImVec2(x, mx.y), ui::ToU32(kWhite, 0.07f));
              }
              for (float y = mn.y + step; y < mx.y; y += step) {
                d->AddLine(ImVec2(mn.x, y), ImVec2(mx.x, y), ui::ToU32(kWhite, 0.07f));
              }
            } else if (i == INTERFACE_PATTERN_GLOW) {
              ImVec2 c(mn.x + (mx.x - mn.x) * 0.3f, mn.y);
              for (int k = 10; k >= 1; --k) {
                d->AddCircleFilled(c, (mx.x - mn.x) * 0.09f * k, ui::ToU32(kAccent, 0.022f), 40);
              }
            }
            d->PopClipRect();
          });
      if (picked >= 0) {
        s.set_pattern((InterfacePattern)picked);
        Changed();
      }
    }

    GroupHeader("Layout and text");
    if (BeginRows("InterfaceLayout")) {
      Row("Density", "How much space there is around things.");
      InterfaceDensity density = s.density();
      if (ui::SegmentedControl<InterfaceDensity>(
              "##density", &density,
              {{INTERFACE_DENSITY_COMPACT, "Compact"},
               {INTERFACE_DENSITY_COMFORTABLE, "Comfortable"},
               {INTERFACE_DENSITY_SPACIOUS, "Spacious"}})) {
        s.set_density(density);
        Changed();
      }
      Row("Corners", "How deep the cut corners are, from square to deep.");
      float rounding = rounding_scale;
      for (auto [label, value] : std::vector<std::pair<const char*, float>>{
               {"Square", 0.0f}, {"Slight", 0.6f}, {"Default", 1.0f}, {"Deep", 1.6f}}) {
        if (ui::Chip(label, std::abs(rounding - value) < 0.01f)) {
          if (value == 1.0f) {
            s.clear_rounding();
          } else {
            s.set_rounding(value);
          }
          Changed();
        }
        ImGui::SameLine();
      }
      ImGui::NewLine();
      if (Slider("##rounding", &rounding, 0, 2, "%.2fx", std::min(ImGui::GetContentRegionAvail().x, font * 20))) {
        s.set_rounding(rounding);
        Changed();
      }
      Row("Text size", "Scales text and most of the interface. Applies when you let go.");
      float scale = s.has_text_scale() ? s.text_scale() : 1.0f;
      for (auto [label, value] : std::vector<std::pair<const char*, float>>{
               {"Small", 0.9f}, {"Default", 1.0f}, {"Large", 1.15f}, {"Huge", 1.3f}}) {
        if (ui::Chip(label, std::abs(scale - value) < 0.01f)) {
          if (value == 1.0f) {
            s.clear_text_scale();
          } else {
            s.set_text_scale(value);
          }
          Changed();
        }
        ImGui::SameLine();
      }
      ImGui::NewLine();
      float new_percent = scale * 100;
      if (SliderOnRelease("##textscale", scale * 100, &new_percent, 80, 140, "%.0f%%",
                          std::min(ImGui::GetContentRegionAvail().x, font * 20))) {
        s.set_text_scale(std::round(new_percent) / 100);
        Changed();
      }
      Row("Reduce motion", "Turns off hover animations and holds the live background still.");
      bool reduce = s.reduce_motion();
      if (Toggle("##reduce", &reduce)) {
        s.set_reduce_motion(reduce);
        Changed();
      }
      Row("Live previews", "Scenarios play themselves in cards and panels. Off shows still pictures.");
      bool previews = !s.disable_previews();
      if (Toggle("##previews", &previews)) {
        s.set_disable_previews(!previews);
        Changed();
      }
      EndRows();
    }
  }

  // --- HUD ----------------------------------------------------------------------------------

  void DrawHud() {
    float font = Font();
    float width = ImGui::GetContentRegionAvail().x;
    SectionTitle("HUD", "What you see during a run, where it sits and how loud it is.");
    HudSettings& hud = *S().mutable_hud();

    // As wide as the page: the HUD keeps its in-game proportions, so a bigger preview is a
    // more readable one.
    float h = StickyHeight(std::clamp(width / 16 * 9, font * 10, font * 32));
    float w = std::min(width, std::round(h * 16 / 9));
    ImVec2 pos = BeginStickyPreview("HudPreview", width, h);
    ImVec2 max(pos.x + w, pos.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float rounding = ui::CardRounding();
    GetThemeThumbnails().DrawAt(dl, S().theme_name(), pos, max, rounding);
    DrawPreviewCrosshair(app_, pos, max);
    // A sample run that loops: 60 seconds in 20, score climbing.
    float t = std::fmod((float)ImGui::GetTime(), 20.0f) / 20.0f;
    RunHudValues values;
    values.total_seconds = 60;
    values.seconds_left = 60 * (1 - t);
    values.kills = (int)(t * 84);
    values.score = values.kills * 11.5f;
    values.best_score = 820;
    values.accuracy = 0.86f + 0.04f * std::sin(t * 9);
    values.debug_line = "240 fps · 8.0k ups · 34 cm/360";
    dl->PushClipRect(pos, max, true);
    DrawRunHud(dl, pos, max, hud, values, Fonts().display_font());
    dl->PopClipRect();
    dl->AddRect(pos, max, ui::ToU32(kWhite, 0.06f), rounding);
    EndStickyPreview();

    GroupHeader("Show");
    if (BeginRows("HudShow")) {
      auto toggle_row = [&](const char* label, const char* desc, bool value, auto set) {
        Row(label, desc);
        bool v = value;
        if (Toggle(std::format("##{}", label).c_str(), &v)) {
          set(v);
          Changed();
        }
      };
      toggle_row("Timer", "Time left, large at the top.", !hud.hide_timer(),
                 [&](bool v) { hud.set_hide_timer(!v); });
      toggle_row("Score", "", !hud.hide_score(), [&](bool v) { hud.set_hide_score(!v); });
      toggle_row("Your best", "The score to beat, which lights up when you pass it.", hud.show_best(),
                 [&](bool v) { hud.set_show_best(v); });
      toggle_row("Accuracy", "Hits over shots.", !hud.hide_accuracy(),
                 [&](bool v) { hud.set_hide_accuracy(!v); });
      toggle_row("Kills", "", hud.show_kills(), [&](bool v) { hud.set_show_kills(v); });
      toggle_row("Time bar", "A thin bar along the top that empties as time runs out.",
                 hud.show_time_bar(), [&](bool v) { hud.set_show_time_bar(v); });
      toggle_row("Debug stats", "Frame rate, update rate and sensitivity in the corner.",
                 hud.show_debug_stats(), [&](bool v) { hud.set_show_debug_stats(v); });
      EndRows();
    }
    GroupHeader("Layout");
    if (BeginRows("HudLayout")) {
      Row("Position");
      HudPosition position = hud.position();
      if (ui::SegmentedControl<HudPosition>("##position", &position,
                                            {{HUD_POSITION_TOP_LEFT, "Top left"},
                                             {HUD_POSITION_TOP_CENTER, "Top"},
                                             {HUD_POSITION_TOP_RIGHT, "Top right"},
                                             {HUD_POSITION_BOTTOM_CENTER, "Bottom"}})) {
        hud.set_position(position);
        Changed();
      }
      Row("Size");
      float scale = hud.has_scale() ? hud.scale() * 100 : 100.0f;
      if (Slider("##hudscale", &scale, 50, 200, "%.0f%%", std::min(ImGui::GetContentRegionAvail().x, font * 20))) {
        hud.set_scale(scale / 100);
        Changed();
      }
      Row("Opacity", "Lower it to keep the HUD out of the way.");
      float opacity = hud.has_opacity() ? hud.opacity() * 100 : 100.0f;
      if (Slider("##hudopacity", &opacity, 15, 100, "%.0f%%", std::min(ImGui::GetContentRegionAvail().x, font * 20))) {
        hud.set_opacity(opacity / 100);
        Changed();
      }
      Row("Health bars", "Bars over targets that take more than one hit.");
      bool bars = S().health_bar().show();
      if (Toggle("##healthbars", &bars)) {
        S().mutable_health_bar()->set_show(bars);
        Changed();
      }
      EndRows();
    }
    if (ui::GhostButton(std::format("{}  Reset HUD", icons::kRestartAlt))) {
      S().clear_hud();
      Changed();
    }
  }

  // --- Hit feedback -------------------------------------------------------------------------

  void DrawHitFeedback() {
    float font = Font();
    float width = ImGui::GetContentRegionAvail().x;
    SectionTitle("Hit feedback", "How a hit, a kill and being on target look.");
    HitFeedbackSettings& hf = *S().mutable_hit_feedback();

    // Preview: a target sweeping across the crosshair, hit as it crosses.
    float h = StickyHeight(std::clamp(width * 0.32f, font * 9, font * 15));
    float w = std::min(width, std::round(h * 1.9f));
    ImVec2 pos = BeginStickyPreview("HitPreview", width, h);
    ImVec2 max(pos.x + w, pos.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float rounding = ui::CardRounding();
    Theme theme = CurrentTheme();
    GetThemeThumbnails().DrawAt(dl, S().theme_name(), pos, max, rounding, 0, /*targets=*/false);
    ImVec2 c((pos.x + max.x) * 0.5f, (pos.y + max.y) * 0.5f);
    constexpr float kCycle = 1.1f;
    float time = (float)ImGui::GetTime();
    int cycle = (int)std::floor(time / kCycle);
    float phase = std::fmod(time, kCycle) / kCycle;
    float dir = (cycle % 2 == 0) ? 1.0f : -1.0f;
    float radius = std::round(h * 0.075f);
    float x = c.x + dir * (phase - 0.5f) * w * 0.8f;
    bool kill = cycle % 3 == 2;
    ImU32 target_color = theme.has_target_color() ? ToImCol32(theme.target_color())
                                                  : IM_COL32(220, 60, 60, 255);
    bool on_target = std::abs(x - c.x) < radius;
    float hit_age = (phase - 0.5f) * kCycle;
    if (!(kill && hit_age > 0)) {
      dl->AddCircleFilled(ImVec2(x, c.y), radius + 1, IM_COL32(0, 0, 0, 60), 32);
      dl->AddCircleFilled(ImVec2(x, c.y), radius, target_color, 32);
    }
    Theme crosshair_theme = theme;
    if (hf.color_on_target() && on_target) {
      ImVec4 col = ImGui::ColorConvertU32ToFloat4(OnTargetColor(hf));
      *crosshair_theme.mutable_crosshair()->mutable_color() = Vec4ToStored(col);
    }
    Crosshair crosshair = app_.settings_manager().GetCurrentCrosshair();
    if (hf.color_on_target() && on_target) {
      for (auto& layer : *crosshair.mutable_layers()) {
        layer.clear_override_color();
      }
    }
    DrawCrosshairInRect(app_, crosshair, S().crosshair_size(), crosshair_theme, pos, max, 1);
    if (hf.show_hit_marker() && hit_age >= 0) {
      dl->PushClipRect(pos, max, true);
      DrawHitMarker(dl, c, hf, hit_age, kill, 1);
      dl->PopClipRect();
    }
    PreviewCaption(dl, pos, kill ? "Kill" : "Hit");
    dl->AddRect(pos, max, ui::ToU32(kWhite, 0.06f), rounding);
    EndStickyPreview();

    GroupHeader("Hit marker");
    if (BeginRows("HitRows")) {
      Row("Hit marker", "A small X around the crosshair when a shot lands.");
      bool show = hf.show_hit_marker();
      if (Toggle("##show", &show)) {
        hf.set_show_hit_marker(show);
        Changed();
      }
      ImGui::BeginDisabled(!hf.show_hit_marker());
      Row("Hit colour");
      std::optional<ImVec4> hit;
      if (hf.has_hit_marker_color()) {
        hit = StoredToVec4(hf.hit_marker_color());
      }
      SwatchChange change = ColorSwatches("Hit", hit, VividColors(), "White (default)", ImVec4(1, 1, 1, 1));
      if (change.changed) {
        if (change.reset) {
          hf.clear_hit_marker_color();
        } else {
          *hf.mutable_hit_marker_color() = Vec4ToStored(change.color);
        }
        Changed();
      }
      Row("Kill colour", "Kills get a bigger marker that stays a little longer.");
      std::optional<ImVec4> killc;
      if (hf.has_kill_marker_color()) {
        killc = StoredToVec4(hf.kill_marker_color());
      }
      change = ColorSwatches("Kill", killc, VividColors(), "Red (default)", HexToVec4("#FF4D4D"));
      if (change.changed) {
        if (change.reset) {
          hf.clear_kill_marker_color();
        } else {
          *hf.mutable_kill_marker_color() = Vec4ToStored(change.color);
        }
        Changed();
      }
      float slider_w = std::min(ImGui::GetContentRegionAvail().x, font * 20);
      Row("Size", "Pixels from the centre.");
      float size = HitMarkerSize(hf);
      if (Slider("##size", &size, 4, 40, "%.0f px", slider_w)) {
        hf.set_hit_marker_size(size);
        Changed();
      }
      Row("Thickness");
      float thickness = HitMarkerThickness(hf);
      if (Slider("##thickness", &thickness, 1, 6, "%.1f px", slider_w)) {
        hf.set_hit_marker_thickness(thickness);
        Changed();
      }
      Row("Duration");
      float duration = HitMarkerDuration(hf) * 1000;
      if (Slider("##duration", &duration, 40, 500, "%.0f ms", slider_w)) {
        hf.set_hit_marker_duration(duration / 1000);
        Changed();
      }
      ImGui::EndDisabled();
      EndRows();
    }
    GroupHeader("On target");
    if (BeginRows("OnTargetRows")) {
      Row("Colour the crosshair", "Changes the crosshair colour while it's over a target.");
      bool on = hf.color_on_target();
      if (Toggle("##ontarget", &on)) {
        hf.set_color_on_target(on);
        Changed();
      }
      ImGui::BeginDisabled(!hf.color_on_target());
      Row("On target colour");
      std::optional<ImVec4> ot;
      if (hf.has_on_target_color()) {
        ot = StoredToVec4(hf.on_target_color());
      }
      SwatchChange change = ColorSwatches("OnTarget", ot, VividColors(), "Red (default)",
                                          HexToVec4("#FF5A5A"));
      if (change.changed) {
        if (change.reset) {
          hf.clear_on_target_color();
        } else {
          *hf.mutable_on_target_color() = Vec4ToStored(change.color);
        }
        Changed();
      }
      ImGui::EndDisabled();
      EndRows();
    }
    if (ui::GhostButton(std::format("{}  Reset hit feedback", icons::kRestartAlt))) {
      S().clear_hit_feedback();
      Changed();
    }
  }

  // --- Sounds -------------------------------------------------------------------------------

  void DrawSounds() {
    float font = Font();
    SectionTitle("Sounds", "What hits, kills and misses sound like. Click play to hear one.");
    if (ImGui::GetFrameCount() - sounds_frame_ > 300 || sound_names_.empty()) {
      sound_names_ = app_.sound_manager().ListSounds();
      std::sort(sound_names_.begin(), sound_names_.end());
      sounds_frame_ = ImGui::GetFrameCount();
      // Also picks up files that were added or fixed since.
      app_.sound_manager().LoadSounds(S());
    }
    SoundSettings& sounds = *S().mutable_sounds();
    // What plays here is what plays in a run: the volume applies as it is changed.
    app_.sound_manager().SetMasterVolume(sounds);
    if (BeginRows("SoundRows")) {
      Row("Volume", "Every sound in a run.");
      float volume = (sounds.has_master_volume_level() ? sounds.master_volume_level() : 1.0f) * 100;
      // Up to 200% can be set in Settings. Keep that in range here.
      float volume_max = std::max(100.0f, std::ceil(volume));
      if (Slider("##volume", &volume, 0, volume_max, "%.0f%%",
                 std::min(ImGui::GetContentRegionAvail().x, font * 20))) {
        sounds.set_master_volume_level(volume / 100);
        Changed();
      }
      struct SoundRow {
        const char* label;
        const char* desc;
        SoundItem* item;
      };
      std::vector<SoundRow> rows = {
          {"Click hit", "A click that hits a target.", sounds.mutable_click_hit()},
          {"Click kill", "A click that kills a target.", sounds.mutable_click_kill()},
          {"Click miss", "A click that misses.", sounds.mutable_click_miss()},
          {"Tracking hit", "While tracking a target.", sounds.mutable_tracking_hit()},
          {"Tracking kill", "A tracked target that dies.", sounds.mutable_tracking_kill()},
          {"Tracking miss", "While firing off the target.", sounds.mutable_tracking_miss()},
          {"Target expired", "A target that ran out of time.", sounds.mutable_target_expired()},
          {"Reload", "A click on an empty magazine.", sounds.mutable_reload()},
          {"Metronome", "The beat of the metronome.", sounds.mutable_metronome()},
      };
      for (SoundRow& row : rows) {
        ImGui::IdGuard id(row.label);
        Row(row.label, row.desc);
        float avail = ImGui::GetContentRegionAvail().x;
        float slider_width = font * 7;
        float button_width = font * 2.6f;
        ImGui::SetNextItemWidth(
            std::clamp(avail - slider_width - button_width - font * 1.2f, font * 8, font * 14));
        bool in_folder = std::find(sound_names_.begin(), sound_names_.end(), row.item->name()) !=
                         sound_names_.end();
        bool unplayable =
            !row.item->name().empty() && !app_.sound_manager().IsLoaded(*row.item);
        std::string current = row.item->name().empty() ? "None" : row.item->name();
        if (unplayable) {
          current += in_folder ? " (can't be played)" : " (missing)";
        }
        if (ImGui::BeginCombo("##sound", current.c_str(), ImGuiComboFlags_HeightLarge)) {
          if (ImGui::Selectable("None", row.item->name().empty())) {
            row.item->clear_name();
            Changed();
          }
          for (const std::string& name : sound_names_) {
            if (ImGui::Selectable(name.c_str(), name == row.item->name())) {
              row.item->set_name(name);
              Changed();
              app_.sound_manager().LoadAndPlaySound(*row.item);
            }
          }
          ImGui::EndCombo();
        }
        if (unplayable) {
          ImGui::HelpTooltip(
              in_folder ? std::format("\"{}\" is not a sound file the app can read, so this is "
                                      "silent. Use .ogg or .wav.",
                                      row.item->name())
                        : std::format("\"{}\" is not in the sounds folder, so this is silent.",
                                      row.item->name()));
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(row.item->name().empty());
        // Each sound's own volume, on top of the volume above.
        float level = (row.item->has_volume_level() ? row.item->volume_level() : 1.0f) * 100;
        if (Slider("##level", &level, 0, 200, level <= 0 ? "Muted" : "%.0f%%", slider_width)) {
          if (std::abs(level - 100) < 0.5f) {
            row.item->clear_volume_level();
          } else {
            row.item->set_volume_level(level / 100);
          }
          Changed();
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
          app_.sound_manager().LoadAndPlaySound(*row.item);
        }
        ImGui::SameLine();
        if (ui::IconButton(icons::kPlayArrow, "Play")) {
          app_.sound_manager().LoadAndPlaySound(*row.item);
        }
        ImGui::EndDisabled();
      }
      EndRows();
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
    ui::MutedText("Add your own .ogg or .wav files to the sounds folder (Settings > Sounds) and they show up here.");
    ImGui::PopTextWrapPos();
  }

  // --- Shared -------------------------------------------------------------------------------

  void DrawDeleteDialog() {
    if (!pending_delete_.empty() && !ImGui::IsPopupOpen("Delete?")) {
      ImGui::OpenPopup("Delete?");
    }
    // Always: an auto-sized popup has no size on its first frame, so centring once lands it off
    // to the side.
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Delete?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
      {
        auto f = Fonts().UseSemiBold();
        ImGui::Text("Delete \"%s\"?", pending_delete_.c_str());
      }
      ui::MutedText(std::format("The {} file is removed. This can't be undone.",
                                pending_delete_is_theme_ ? "theme" : "crosshair"));
      ImGui::Dummy(ImVec2(0, Font() * 0.4f));
      ImGui::PushStyleColor(ImGuiCol_Button, ui::ToU32(kDanger, 0.85f));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::ToU32(kDanger));
      ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kWhite));
      if (ImGui::Button("Delete", ImVec2(Font() * 6, 0))) {
        if (pending_delete_is_theme_) {
          app_.settings_manager().DeleteTheme(pending_delete_);
        } else {
          bool was_current = S().current_crosshair_name() == pending_delete_;
          app_.settings_manager().DeleteCrosshair(pending_delete_);
          if (was_current) {
            Refresh(true);
            if (!crosshair_names_.empty()) {
              ApplyCrosshair(crosshair_names_[0]);
            }
          }
        }
        pending_delete_.clear();
        Refresh(true);
        ImGui::CloseCurrentPopup();
      }
      ImGui::PopStyleColor(3);
      ImGui::SameLine();
      if (ui::GhostButton("Cancel", ImVec2(Font() * 6, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        pending_delete_.clear();
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
  }

  Application& app_ = GetUiApp();
  int last_draw_frame_ = -10;
  std::string loaded_scenario_;
  Section section_ = Section::CROSSHAIR;
  bool scroll_to_top_ = false;
  int scroll_to_end_frames_ = 0;
  int last_refresh_frame_ = -1;
  bool pending_flush_ = false;
  std::vector<std::string> crosshair_names_;
  std::vector<Crosshair> crosshairs_;
  std::vector<std::string> theme_names_;
  std::string import_code_;
  std::string import_error_;
  std::string import_name_;
  std::optional<ImportedCrosshair> imported_;
  std::string toast_;
  double toast_until_ = 0;
  std::string pending_delete_;
  bool pending_delete_is_theme_ = false;
  std::vector<std::string> sound_names_;
  int sounds_frame_ = -1000;
};

}  // namespace

void RequestCustomizeSection(const std::string& section) {
  RequestedSection() = section;
}

std::unique_ptr<CustomizePage> CreateCustomizePage() {
  return std::make_unique<CustomizePageImpl>();
}

}  // namespace aim
