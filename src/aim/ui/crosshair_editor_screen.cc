#include "crosshair_editor_screen.h"

#include <algorithm>
#include <format>
#include <optional>
#include <unordered_map>

#include "aim/common/proto_util.h"
#include "aim/common/files.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/name_util.h"
#include "aim/common/util.h"
#include "aim/core/settings_manager.h"
#include "aim/graphics/crosshair_renderer.h"
#include "aim/core/scenario_manager.h"
#include "aim/ui/scenario_preview.h"
#include "aim/ui/ui_style.h"
#include "imgui/misc/cpp/imgui_stdlib.h"

namespace aim {
namespace {

const std::vector<std::pair<CrosshairLayer::TypeCase, std::string>> kCrosshairTypes{
    {CrosshairLayer::kDot, "Dot"},
    {CrosshairLayer::kPlus, "Plus"},
    {CrosshairLayer::kCircle, "Circle"},
    {CrosshairLayer::kDiamond, "Diamond"},
    {CrosshairLayer::kImage, "Image"},
};

class CrosshairEditorScreen : public UiScreen {
 public:
  explicit CrosshairEditorScreen(CrosshairEditorOptions options)
      : UiScreen(), options_(std::move(options)) {
    LoadCrosshairList();
    if (options_.create_new) {
      OpenNewCrosshair();
      opened_directly_ = true;
    } else if (!options_.selected_crosshair.empty() &&
               app_.settings_manager().CrosshairExists(options_.selected_crosshair)) {
      OpenExistingCrosshair(options_.selected_crosshair);
      opened_directly_ = true;
    }
  }

 protected:
  void DrawScreen() override {
    const ScreenInfo& screen = app_.screen_info();
    ImVec2 char_size = ImGui::CalcTextSize("A");
    char_x_ = char_size.x;

    float gutter = ui::PageGutter();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(gutter * 1.3f, gutter * 0.85f));
    app_.BeginFullscreenWindow("CrosshairEditor");
    ImGui::PopStyleVar();
    notification_popup_.Draw();
    auto to_delete = delete_confirmation_dialog_.Draw("Delete");
    if (to_delete) {
      app_.settings_manager().DeleteCrosshair(*to_delete);
      LoadCrosshairList();
    }
    if (discard_dialog_.Draw("Discard")) {
      BackToCrosshairList();
    }
    if (editing_single_crosshair_) {
      DrawCrosshairEditor();
    } else {
      DrawCrosshairListEditor();
    }
    ImGui::End();
  }

 private:
  void OpenExistingCrosshair(const std::string& name) {
    current_crosshair_name_ = name;
    original_crosshair_name_ = name;
    is_new_crosshair_ = false;
    crosshair_ = app_.settings_manager().GetCrosshair(name);
    saved_crosshair_ = crosshair_;
    saved_name_ = current_crosshair_name_;
    editing_single_crosshair_ = true;
  }

  void OpenCrosshairCopy(const std::string& name) {
    current_crosshair_name_ = MakeUniqueName(name + " Copy", crosshair_names_);
    original_crosshair_name_ = current_crosshair_name_;
    is_new_crosshair_ = true;
    crosshair_ = app_.settings_manager().GetCrosshair(name);
    saved_crosshair_ = crosshair_;
    saved_name_ = current_crosshair_name_;
    editing_single_crosshair_ = true;
  }

  void OpenNewCrosshair() {
    current_crosshair_name_ = MakeUniqueName("New crosshair", crosshair_names_);
    original_crosshair_name_ = current_crosshair_name_;
    is_new_crosshair_ = true;
    crosshair_ = GetDefaultCrosshair();
    saved_crosshair_ = crosshair_;
    saved_name_ = current_crosshair_name_;
    editing_single_crosshair_ = true;
  }

  void DrawCrosshairListEditor() {
    ImGui::IdGuard cid("CrosshairListEditor");
    const ImGuiStyle& style = ImGui::GetStyle();
    float font_size = ImGui::GetFontSize();

    // Header: back, title and the page actions.
    if (ui::GhostButton(std::format("{}  Back", icons::kArrowBack))) {
      PopSelf();
    }
    ImGui::Dummy(ImVec2(0, 4));
    float header_top = ImGui::GetCursorPosY();
    float right_edge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::BeginGroup();
    ui::PageTitle("Crosshairs", "Click a crosshair to edit it. Right click for more options.");
    ImGui::EndGroup();
    float header_height = ImGui::GetItemRectSize().y;
    ImVec2 after_header = ImGui::GetCursorPos();

    std::string new_label = std::format("{}  New crosshair", icons::kAdd);
    std::string folder_label = std::format("{}  Folder", icons::kOpenInNew);
    float button_height = std::round(ImGui::GetFrameHeight() + 6);
    float new_width = ImGui::CalcTextSize(new_label.c_str()).x + style.FramePadding.x * 2 + 16;
    float folder_width = ImGui::CalcTextSize(folder_label.c_str()).x + style.FramePadding.x * 2;
    float button_y = header_top + (header_height - button_height) * 0.5f;
    ImGui::SetCursorPos(ImVec2(right_edge - new_width, button_y));
    if (ui::PrimaryButton(new_label, ImVec2(new_width, button_height))) {
      OpenNewCrosshair();
    }
    ImGui::SetCursorPos(ImVec2(right_edge - new_width - 8 - folder_width, button_y));
    auto folder = app_.file_system().GetUserDataPath("resources/crosshairs");
    if (ui::GhostButton(folder_label, ImVec2(folder_width, button_height))) {
      OpenFolderInExplorer(folder);
    }
    ImGui::HelpTooltip(std::format("Open \"{}\"", folder.string()));
    ImGui::SetCursorPos(after_header);
    ImGui::Dummy(ImVec2(0, std::round(font_size * 0.8f)));

    // Gallery of live previews.
    ImGui::BeginChild("CrosshairGallery");
    const float card_width = std::round(font_size * 7.5f);
    const float preview_height = std::round(font_size * 5.5f);
    const float label_height = std::round(font_size * 2.0f);
    const float card_height = preview_height + label_height;
    const float gap = 12;
    int columns = std::max(1, (int)((ImGui::GetContentRegionAvail().x + gap) / (card_width + gap)));
    const std::string current_name = app_.settings_manager().GetCurrentSettings().current_crosshair_name();

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    // Cards are placed explicitly: image crosshairs submit their own ImGui items, which would
    // throw off SameLine based layout.
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::LoopId loop_id;
    for (int i = 0; i < (int)crosshair_names_.size(); ++i) {
      const std::string& crosshair_name = crosshair_names_[i];
      auto lid = loop_id.Get();
      ImVec2 pos(origin.x + (i % columns) * (card_width + gap),
                 origin.y + (i / columns) * (card_height + gap));
      ImGui::SetCursorScreenPos(pos);
      bool clicked = ImGui::InvisibleButton("##Card", ImVec2(card_width, card_height));
      bool hovered = ImGui::IsItemHovered();
      bool in_use = crosshair_name == current_name;
      if (clicked) {
        OpenExistingCrosshair(crosshair_name);
      }
      const char* popup_id = "CrosshairItemMenu";
      if (ImGui::BeginPopupContextItem(popup_id)) {
        if (ImGui::Selectable(std::format("{}  Edit", icons::kEdit).c_str())) {
          OpenExistingCrosshair(crosshair_name);
        }
        if (ImGui::Selectable(std::format("{}  Copy", icons::kContentCopy).c_str())) {
          OpenCrosshairCopy(crosshair_name);
        }
        ImGui::Separator();
        if (ImGui::Selectable(std::format("{}  Delete", icons::kDelete).c_str())) {
          delete_confirmation_dialog_.NotifyOpen(std::format("Delete \"{}\"?", crosshair_name),
                                                 crosshair_name);
        }
        ImGui::EndPopup();
      }

      ImVec2 max(pos.x + card_width, pos.y + card_height);
      ImVec2 preview_max(max.x, pos.y + preview_height);
      draw_list->AddRectFilled(pos, max, ui::ToU32(ui::color::kSurface), 10.0f);
      // The same picture as the Customize gallery: a mid grey backdrop like a wall in game, and
      // every crosshair at one size, enlarged, so shapes compare.
      draw_list->AddRectFilled(pos, preview_max, ui::ToU32(ImVec4(0.30f, 0.31f, 0.33f, 1)), 10.0f,
                               ImDrawFlags_RoundCornersTop);
      auto preview = preview_crosshairs_.find(crosshair_name);
      if (preview != preview_crosshairs_.end()) {
        constexpr float kTileCrosshairSize = 16;
        DrawCrosshairInRect(app_, preview->second, kTileCrosshairSize, preview_theme_, pos,
                            preview_max,
                            std::clamp(preview_height * 0.3f / kTileCrosshairSize, 1.0f, 3.0f));
      }
      if (in_use) {
        ui::SelectionOutline(draw_list, pos, max, 10.0f);
        ui::SelectedBadge(draw_list, pos, max);
      } else {
        draw_list->AddRect(pos, max, ui::ToU32(ui::color::kWhite, hovered ? 0.22f : 0.07f), 10.0f);
      }

      float text_y = preview_max.y + (label_height - font_size) * 0.5f;
      std::string label = ui::Ellipsize(crosshair_name, card_width - 20);
      draw_list->AddText(ImVec2(pos.x + 10, text_y),
                         ui::ToU32(hovered || in_use ? ui::color::kText : ui::color::kTextMuted),
                         label.c_str());
      if (hovered && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        ImGui::SetTooltip("%s%s", crosshair_name.c_str(), in_use ? " (in use)" : "");
      }
    }
    int rows = ((int)crosshair_names_.size() + columns - 1) / columns;
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + rows * (card_height + gap)));
    ImGui::Dummy(ImVec2(0, gap));
    ImGui::EndChild();
  }

  void Line() {
    ImGui::Spacing();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::Spacing();
  }

  bool SaveCurrentCrosshair() {
    if (current_crosshair_name_.empty()) {
      notification_popup_.NotifyOpen("Missing name");
      return false;
    }
    bool crosshair_exists = app_.settings_manager().CrosshairExists(current_crosshair_name_);
    bool is_rename = !is_new_crosshair_ && current_crosshair_name_ != original_crosshair_name_;
    if (is_new_crosshair_ || is_rename) {
      if (crosshair_exists) {
        notification_popup_.NotifyOpen(
            std::format("Crosshair \"{}\" already exists", current_crosshair_name_));
        return false;
      }
    }

    if (is_rename) {
      app_.settings_manager().RenameCrosshair(original_crosshair_name_, current_crosshair_name_);
    }

    if (!app_.settings_manager().SaveCrosshair(current_crosshair_name_, crosshair_)) {
      notification_popup_.NotifyOpen(
          std::format("Unable to save crosshair \"{}\"", current_crosshair_name_));
      return false;
    }
    if (options_.use_after_save) {
      SettingsUpdater updater = app_.settings_manager().CreateUpdater();
      updater.settings.set_current_crosshair_name(current_crosshair_name_);
      updater.SaveIfChangesMade(app_.scenario_manager().GetCurrentScenarioName());
    }
    LoadCrosshairList();
    return true;
  }

  void LoadCrosshairList() {
    crosshair_names_ = app_.settings_manager().ListCrosshairs();
    std::sort(crosshair_names_.begin(),
              crosshair_names_.end(),
              [](const std::string& lhs, const std::string& rhs) { return lhs < rhs; });
    preview_crosshairs_.clear();
    for (const std::string& name : crosshair_names_) {
      preview_crosshairs_[name] = app_.settings_manager().GetCrosshair(name);
    }
    preview_theme_ = app_.settings_manager().GetCurrentTheme();
  }

  void BackToCrosshairList() {
    if (opened_directly_) {
      PopSelf();
      return;
    }
    crosshair_ = GetDefaultCrosshair();
    current_crosshair_name_ = "";
    is_new_crosshair_ = false;
    editing_single_crosshair_ = false;
  }

  bool HasUnsavedChanges() {
    return editing_single_crosshair_ &&
           (is_new_crosshair_ || current_crosshair_name_ != saved_name_ ||
            !IsEquivalentProto(crosshair_, saved_crosshair_));
  }

  // Leaves the crosshair being edited, asking first if there are edits to lose.
  void RequestBack() {
    if (HasUnsavedChanges() && !is_new_crosshair_) {
      discard_dialog_.NotifyOpen("Discard your changes to this crosshair?", true);
    } else if (is_new_crosshair_ && !IsEquivalentProto(crosshair_, saved_crosshair_)) {
      discard_dialog_.NotifyOpen("Discard this new crosshair?", true);
    } else {
      BackToCrosshairList();
    }
  }

  void OnEvent(const SDL_Event& event, bool user_is_typing) override {
    if (!IsEscapeKeyDown(event) || user_is_typing ||
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
      return;
    }
    if (editing_single_crosshair_) {
      RequestBack();
    } else {
      PopSelf();
    }
  }

  void DrawCrosshairEditor() {
    const ImGuiStyle& style = ImGui::GetStyle();
    if (ui::GhostButton(std::format("{}  Back", icons::kArrowBack))) {
      RequestBack();
    }
    ImGui::Dummy(ImVec2(0, 4));
    float header_top = ImGui::GetCursorPosY();
    float right_edge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::BeginGroup();
    ui::PageTitle(is_new_crosshair_ ? "New crosshair" : "Edit crosshair",
                  "Build it from layers. Nothing changes until you save.");
    ImGui::EndGroup();
    float header_height = ImGui::GetItemRectSize().y;
    ImVec2 after_header = ImGui::GetCursorPos();
    std::string save_label = std::format("{}  Save", icons::kCheck);
    float button_height = std::round(ImGui::GetFrameHeight() + 6);
    float save_width = ImGui::CalcTextSize(save_label.c_str()).x + style.FramePadding.x * 2 + 16;
    float cancel_width = ImGui::CalcTextSize("Cancel").x + style.FramePadding.x * 2 + 8;
    float button_y = header_top + (header_height - button_height) * 0.5f;
    ImGui::SetCursorPos(ImVec2(right_edge - save_width, button_y));
    if (ui::PrimaryButton(save_label, ImVec2(save_width, button_height))) {
      if (SaveCurrentCrosshair()) {
        BackToCrosshairList();
        return;
      }
    }
    ImGui::SetCursorPos(ImVec2(right_edge - save_width - 8 - cancel_width, button_y));
    if (ui::GhostButton("Cancel", ImVec2(cancel_width, button_height))) {
      RequestBack();
    }
    ImGui::SetCursorPos(after_header);
    ImGui::Dummy(ImVec2(0, std::round(ImGui::GetFontSize() * 0.5f)));

    Crosshair& c = crosshair_;

    ImGui::AlignTextToFramePadding();
    ImGui::Text("Name");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(char_x_ * 20);
    ImGui::InputText("##NameInput", &current_crosshair_name_);

    if (c.layers_size() == 0) {
      c.add_layers();
    }

    int remove_at_i = -1;
    int move_up_i = -1;
    int move_down_i = -1;
    int copy_i = -1;
    for (int i = 0; i < c.layers_size(); ++i) {
      ImGui::IdGuard lid("Layer", i);
      const char* item_menu_id = "layer_item_menu";
      if (ImGui::BeginPopupContextItem(item_menu_id)) {
        if (ImGui::Selectable("Move up")) {
          move_up_i = i;
        }
        if (ImGui::Selectable("Move down")) {
          move_down_i = i;
        }
        if (ImGui::Selectable("Copy")) {
          copy_i = i;
        }
        if (ImGui::Selectable("Delete")) {
          remove_at_i = i;
        }
        ImGui::EndPopup();
      }

      ImGui::AlignTextToFramePadding();
      ImGui::TextFmt("Layer {}", i + 1);
      ImGui::SameLine();
      if (ImGui::MenuButton()) {
        ImGui::OpenPopup(item_menu_id);
      }
      CrosshairLayer& l = *c.mutable_layers(i);
      ImGui::Indent();
      DrawCrosshairLayerEditor(l);
      ImGui::Unindent();
    }

    if (ImGui::Button(std::format("{} Layer", icons::kAdd))) {
      c.add_layers();
    }

    // Draw the crosshair
    ImVec2 current_pos = ImGui::GetCursorScreenPos();
    ImVec2 available = ImGui::GetContentRegionAvail();

    float height_spacing = ImGui::GetFrameHeight() * 2;
    ImVec2 center = current_pos;
    center.x += (available.x / 2.0f);
    center.y += height_spacing;

    Theme theme;
    *theme.mutable_crosshair()->mutable_color() = ToStoredColor(0.9);
    *theme.mutable_crosshair()->mutable_outline_color() = ToStoredColor(0);

    float w = available.x * 0.9;
    ImVec2 back_min = center;
    ImVec2 back_max = center;

    back_min.x -= w / 2.0;
    back_max.x += w / 2.0;

    back_min.y -= height_spacing;
    back_max.y += height_spacing;

    ImGui::GetWindowDrawList()->AddRectFilled(back_min, back_max, ToImCol32(ToStoredColor(0.3)));
    app_.crosshair_renderer().Draw(c, 30, theme, center);

    auto* list = c.mutable_layers();
    if (remove_at_i >= 0) {
      list->erase(list->begin() + remove_at_i);
    } else if (move_up_i > 0) {
      int i1 = move_up_i;
      int i2 = move_up_i - 1;
      std::swap((*list)[i1], (*list)[i2]);
    } else if (move_down_i >= 0) {
      int i1 = move_down_i;
      int i2 = move_down_i + 1;
      if (i2 < list->size()) {
        std::swap((*list)[i1], (*list)[i2]);
      }
    } else if (copy_i >= 0) {
      *list->Add() = (*list)[copy_i];
    }
  }

  void DrawCrosshairLayerEditor(CrosshairLayer& l) {
    if (ImGui::BeginTable("CrosshairLayerColumns", 2)) {
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, char_x_ * 30);
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableNextRow();

      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::Text("Type");
      ImGui::SameLine();
      CrosshairLayer::TypeCase type = l.type_case();
      if (type == CrosshairLayer::TYPE_NOT_SET) {
        type = CrosshairLayer::kDot;
      }
      ImGui::SimpleTypeDropdown("CrosshairType", &type, kCrosshairTypes, char_x_ * 12);

      ImGui::InputFloat(ImGui::InputFloatParams("ScaleInput")
                            .set_label("Scale")
                            .set_step(0.05, 0.2)
                            .set_width(char_x_ * 12)
                            .set_default(1)
                            .set_min(0.01),
                        PROTO_FLOAT_FIELD(CrosshairLayer, &l, scale));

      ImGui::InputFloat(ImGui::InputFloatParams("OpacityInput")
                            .set_label("Opacity")
                            .set_step(0.02, 0.2)
                            .set_width(char_x_ * 12)
                            .set_default(1)
                            .set_range(0.01, 1),
                        PROTO_FLOAT_FIELD(CrosshairLayer, &l, alpha));

      ImGui::InputFloat(ImGui::InputFloatParams("RotationInput")
                            .set_label("Rotation")
                            .set_step(5, 45)
                            .set_width(char_x_ * 12)
                            .set_zero_is_unset()
                            .set_range(-180, 180),
                        PROTO_FLOAT_FIELD(CrosshairLayer, &l, rotation));
      ImGui::SameLine();
      ImGui::HelpMarker("Degrees clockwise. 45 turns a plus into an X.");

      ImGui::InputFloat(ImGui::InputFloatParams("OffsetXInput")
                            .set_label("Offset x")
                            .set_step(0.05, 0.25)
                            .set_width(char_x_ * 10)
                            .set_zero_is_unset()
                            .set_range(-4, 4),
                        PROTO_FLOAT_FIELD(CrosshairLayer, &l, offset_x));
      ImGui::SameLine();
      ImGui::InputFloat(ImGui::InputFloatParams("OffsetYInput")
                            .set_label("y")
                            .set_step(0.05, 0.25)
                            .set_width(char_x_ * 10)
                            .set_zero_is_unset()
                            .set_range(-4, 4),
                        PROTO_FLOAT_FIELD(CrosshairLayer, &l, offset_y));
      ImGui::SameLine();
      ImGui::HelpMarker("Moves the layer away from the centre, in crosshair sizes (+y is down).");

      bool use_outline_color = l.use_outline_color() || l.circle().use_outline_color();
      ImGui::AlignTextToFramePadding();
      ImGui::Text("Use outline color");
      ImGui::SameLine();
      aim::ui::Toggle("##UseOutline", &use_outline_color);
      l.set_use_outline_color(use_outline_color);
      ImGui::SameLine();
      ImGui::HelpMarker("Replace the layer's color with the outline color from the theme.");

      ImGui::AlignTextToFramePadding();
      ImGui::Text("Color");
      bool has_color = l.has_override_color();
      ImGui::SameLine();
      aim::ui::Toggle("##HasColor", &has_color);
      ImGui::SameLine();
      ImGui::HelpMarker("Override the color defined by the theme.");
      if (has_color) {
        ImGui::SameLine();
        ImGui::InputStoredColor("##Color", l.mutable_override_color(), char_x_);
      } else {
        l.clear_override_color();
      }

      bool supports_outlines = type != CrosshairLayer::kImage;
      if (supports_outlines) {
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Outline color");
        bool has_outline_color = l.has_override_outline_color();
        ImGui::SameLine();
        aim::ui::Toggle("##HasOutlineColor", &has_outline_color);
        if (has_outline_color) {
          ImGui::SameLine();
          ImGui::InputStoredColor("##OutlineColor", l.mutable_override_outline_color(), char_x_);
        } else {
          l.clear_override_outline_color();
        }
      } else {
        l.clear_override_outline_color();
      }

      ImGui::TableNextColumn();
      if (type == CrosshairLayer::kDot) {
        DrawCrosshairDotEditor(l.mutable_dot());
      }
      if (type == CrosshairLayer::kPlus) {
        DrawCrosshairPlusEditor(l.mutable_plus());
      }
      if (type == CrosshairLayer::kDiamond) {
        DrawCrosshairDiamondEditor(l.mutable_diamond());
      }
      if (type == CrosshairLayer::kImage) {
        DrawCrosshairImageEditor(l.mutable_image());
      }
      if (type == CrosshairLayer::kCircle) {
        DrawCrosshairCircleEditor(l.mutable_circle());
      }
      ImGui::EndTable();
    }
  }

  void DrawCrosshairDotEditor(DotCrosshair* c) {
    ImGui::InputFloat(ImGui::InputFloatParams("OutlineThicknessInput")
                          .set_label("Outline thickness")
                          .set_is_optional()
                          .set_default(1)
                          .set_step(0.1, 1)
                          .set_width(char_x_ * 9)
                          .set_zero_is_unset(),
                      PROTO_FLOAT_FIELD(DotCrosshair, c, outline_thickness));
    bool square = c->square();
    ImGui::AlignTextToFramePadding();
    ImGui::Text("Square");
    ImGui::SameLine();
    if (aim::ui::Toggle("##Square", &square)) {
      c->set_square(square);
    }
  }

  void DrawCrosshairCircleEditor(CircleCrosshair* c) {
    ImGui::IdGuard cid("CircleCrosshair");

    ImGui::InputFloat(ImGui::InputFloatParams("Thickness")
                          .set_label("Thickness")
                          .set_step(0.5, 1)
                          .set_width(char_x_ * 9)
                          .set_default(1.5)
                          .set_min(0.1),
                      PROTO_FLOAT_FIELD(CircleCrosshair, c, thickness));

    int segments = c->segments();
    ImGui::AlignTextToFramePadding();
    ImGui::Text("Segments");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::FitInputWidth(char_x_ * 9, "0000", true));
    if (ImGui::InputInt("##Segments", &segments, 1, 2)) {
      segments = std::clamp(segments, 0, 24);
      if (segments <= 1) {
        c->clear_segments();
      } else {
        c->set_segments(segments);
      }
    }
    ImGui::SameLine();
    ImGui::HelpMarker("Splits the ring into arcs. 0 or 1 is a full ring.");
    if (c->segments() > 1) {
      ImGui::InputFloat(ImGui::InputFloatParams("SegmentGap")
                            .set_label("Gap between arcs")
                            .set_step(1, 5)
                            .set_width(char_x_ * 9)
                            .set_default(20)
                            .set_range(0, 170),
                        PROTO_FLOAT_FIELD(CircleCrosshair, c, segment_gap_degrees));
      ImGui::InputFloat(ImGui::InputFloatParams("SegmentOffset")
                            .set_label("Turn arcs by")
                            .set_step(5, 45)
                            .set_width(char_x_ * 9)
                            .set_zero_is_unset()
                            .set_range(-180, 180),
                        PROTO_FLOAT_FIELD(CircleCrosshair, c, segment_offset_degrees));
    }
  }

  void DrawCrosshairImageEditor(ImageCrosshair* c) {
    ImGui::IdGuard cid("ImageCrosshair");
    ImGui::Text("File name");
    ImGui::SameLine();
    ImGui::InputText("##FileNameInput", c->mutable_file_name());
  }

  void DrawCrosshairPlusEditor(PlusCrosshair* c) {
    ImGui::IdGuard cid("PlusCrosshair");

    ImGui::InputFloat(ImGui::InputFloatParams("HorizontalSize")
                          .set_label("Horizontal size")
                          .set_step(0.1, 0.5)
                          .set_width(char_x_ * 9)
                          .set_default(1)
                          .set_min(0),
                      PROTO_FLOAT_FIELD(PlusCrosshair, c, horizontal_size));
    ImGui::SameLine();
    ImGui::InputFloat(ImGui::InputFloatParams("HorizontalGapSize")
                          .set_label("gap")
                          .set_step(0.1, 0.5)
                          .set_width(char_x_ * 9)
                          .set_zero_is_unset()
                          .set_min(0),
                      PROTO_FLOAT_FIELD(PlusCrosshair, c, horizontal_gap_size));

    ImGui::InputFloat(ImGui::InputFloatParams("VerticalSize")
                          .set_label("Vertical size")
                          .set_step(0.1, 0.5)
                          .set_width(char_x_ * 9)
                          .set_default(1)
                          .set_min(0),
                      PROTO_FLOAT_FIELD(PlusCrosshair, c, vertical_size));

    ImGui::SameLine();
    ImGui::InputFloat(ImGui::InputFloatParams("VerticalGapSize")
                          .set_label("gap")
                          .set_step(0.1, 0.5)
                          .set_width(char_x_ * 9)
                          .set_zero_is_unset()
                          .set_min(0),
                      PROTO_FLOAT_FIELD(PlusCrosshair, c, vertical_gap_size));

    ImGui::InputFloat(ImGui::InputFloatParams("Thickness")
                          .set_label("Thickness")
                          .set_step(0.1, 1)
                          .set_width(char_x_ * 10)
                          .set_min(0.1)
                          .set_default(1),
                      PROTO_FLOAT_FIELD(PlusCrosshair, c, thickness));

    ImGui::InputFloat(ImGui::InputFloatParams("OutlineThickness")
                          .set_label("Outline thickness")
                          .set_step(0.1, 1)
                          .set_width(char_x_ * 9)
                          .set_is_optional()
                          .set_default(1),
                      PROTO_FLOAT_FIELD(PlusCrosshair, c, outline_thickness));

    ImGui::InputFloat(ImGui::InputFloatParams("Rounding")
                          .set_label("Rounding")
                          .set_step(0.5, 1)
                          .set_width(char_x_ * 9)
                          .set_min(0),
                      PROTO_FLOAT_FIELD(PlusCrosshair, c, rounding));

    bool t_style = c->t_style();
    ImGui::AlignTextToFramePadding();
    ImGui::Text("T style");
    ImGui::SameLine();
    if (aim::ui::Toggle("##TStyle", &t_style)) {
      c->set_t_style(t_style);
    }
    ImGui::SameLine();
    ImGui::HelpMarker("Leaves out the top arm.");
  }

  void DrawCrosshairDiamondEditor(DiamondCrosshair* c) {
    ImGui::IdGuard cid("DiamondCrosshair");

    ImGui::InputFloat(ImGui::InputFloatParams::WithLabelAsId("Horizontal size")
                          .set_step(0.1, 0.5)
                          .set_width(char_x_ * 9)
                          .set_default(1)
                          .set_min(0),
                      PROTO_FLOAT_FIELD(DiamondCrosshair, c, horizontal_size));
    ImGui::InputFloat(ImGui::InputFloatParams::WithLabelAsId("Vertical size")
                          .set_step(0.1, 0.5)
                          .set_width(char_x_ * 9)
                          .set_default(1)
                          .set_min(0),
                      PROTO_FLOAT_FIELD(DiamondCrosshair, c, vertical_size));
    ImGui::InputFloat(ImGui::InputFloatParams::WithLabelAsId("Outline thickness")
                          .set_step(0.1, 1)
                          .set_width(char_x_ * 9)
                          .set_is_optional()
                          .set_default(1),
                      PROTO_FLOAT_FIELD(DiamondCrosshair, c, outline_thickness));
  }

  // Crosshairs are drawn larger than in game so their shape is easy to see.
  static constexpr float kPreviewCrosshairSize = 26;

  float char_x_ = 0;
  std::vector<std::string> crosshair_names_;
  std::unordered_map<std::string, Crosshair> preview_crosshairs_;
  Theme preview_theme_;

  Crosshair crosshair_;
  std::string original_crosshair_name_;
  std::string current_crosshair_name_;
  bool is_new_crosshair_ = false;
  ImGui::NotificationPopup notification_popup_{"Notification"};
  ImGui::ConfirmationDialog<std::string> delete_confirmation_dialog_{"DeleteConfirmationDialog"};
  bool editing_single_crosshair_ = false;
  CrosshairEditorOptions options_;
  // The crosshair as it was opened or last saved.
  Crosshair saved_crosshair_;
  std::string saved_name_;
  ImGui::ConfirmationDialog<bool> discard_dialog_{"DiscardConfirmationDialog"};
  bool opened_directly_ = false;
};

}  // namespace

std::unique_ptr<UiScreen> CreateCrosshairEditorScreen(CrosshairEditorOptions options) {
  return std::make_unique<CrosshairEditorScreen>(std::move(options));
}

}  // namespace aim
