#include "ui_style.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_map>

#include "aim/common/mat_icons.h"
#include "aim/common/util.h"
#include "aim/proto/settings.pb.h"
#include "aim/core/application.h"
#include "aim/ui/scenario_preview.h"
#include "aim/ui/test_hooks.h"
#include "aim/ui/ui_app.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "imgui_internal.h"

namespace aim::ui {
namespace {

using namespace color;

FontManager& Fonts() {
  return GetUiApp().font_manager();
}

ImVec2 Add(const ImVec2& a, const ImVec2& b) {
  return ImVec2(a.x + b.x, a.y + b.y);
}

std::string Upper(const std::string& text);

}  // namespace

ImU32 ToU32(const ImVec4& c, float alpha) {
  return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}

ImVec4 WithAlpha(const ImVec4& c, float alpha) {
  return ImVec4(c.x, c.y, c.z, alpha);
}

float SidebarWidth(bool collapsed) {
  float font = ImGui::GetFontSize();
  return collapsed ? font * 3.3f : font * 11.0f;
}

float PageGutter() {
  return std::round(ImGui::GetFontSize() * 1.1f);
}

const char* PrimaryModifierName() {
#ifdef __APPLE__
  return "Cmd";
#else
  return "Ctrl";
#endif
}

namespace {

InterfaceSettings& CurrentInterface() {
  static InterfaceSettings settings;
  return settings;
}

float RoundingScale() {
  const InterfaceSettings& s = CurrentInterface();
  return s.has_rounding() ? std::clamp(s.rounding(), 0.0f, 2.0f) : 1.0f;
}

ImVec4 Hex(unsigned int rgb) {
  return ImVec4(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f,
                1.0f);
}

struct TonePalette {
  unsigned int bg, chrome, surface, surface_high;
};

TonePalette GetTonePalette(InterfaceTone tone) {
  switch (tone) {
    case INTERFACE_TONE_MIDNIGHT:
      return {0x0B0E16, 0x0E121B, 0x131826, 0x1A2032};
    case INTERFACE_TONE_GRAPHITE:
      return {0x141414, 0x181818, 0x1D1D1D, 0x262626};
    case INTERFACE_TONE_OLED:
      return {0x000000, 0x060606, 0x0D0E0F, 0x16181A};
    case INTERFACE_TONE_WARM:
      return {0x13110F, 0x171412, 0x1D1916, 0x26211C};
    case INTERFACE_TONE_FOREST:
      return {0x0C110E, 0x0F1511, 0x141C17, 0x1B251F};
    case INTERFACE_TONE_CHARCOAL:  // Shown as "Ink": the logo's near-black purple.
    default:
      return {0x0A0710, 0x0F0A1A, 0x161025, 0x211838};
  }
}

float Luminance(const ImVec4& c) {
  return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
}

void ApplyStyleInternal();

}  // namespace

ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
  return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
                a.w + (b.w - a.w) * t);
}

ImVec4 Lighten(const ImVec4& c, float amount) {
  return Mix(c, ImVec4(1, 1, 1, c.w), amount);
}

const std::vector<std::pair<const char*, const char*>>& AccentPresets() {
  static const std::vector<std::pair<const char*, const char*>> presets = {
      {"Lime", "#C6FF00"},
      {"Hot pink", "#FF2E93"},
      {"Cyan", "#00F0FF"},
      {"Purple", "#8A5CFF"},
      {"Yellow", "#FFE600"},
      {"Teal", "#3CCFBF"},
      {"Sky", "#4BA3FF"},
      {"Indigo", "#7C8CFF"},
      {"Violet", "#B07CFF"},
      {"Rose", "#FF6F9C"},
      {"Coral", "#FF7A5C"},
      {"Amber", "#F5B545"},
      {"Mint", "#5CE0A0"},
      {"Ice", "#9FD8F0"},
      {"Silver", "#C4CAD2"},
  };
  return presets;
}

const InterfaceSettings& GetInterfaceSettings() {
  return CurrentInterface();
}

// gyar's shapes are near-square with cut corners (see ChamferRect); what rounding there is stays
// small.
float CardRounding() {
  return 4.0f * RoundingScale();
}

float FrameRounding() {
  return 4.0f * RoundingScale();
}

void SelectedBadge(ImDrawList* dl, const ImVec2& tile_min, const ImVec2& tile_max) {
  float font = ImGui::GetFontSize();
  float r = std::round(font * 0.55f);
  ImVec2 c(tile_max.x - r - 6, tile_min.y + r + 6);
  dl->AddCircleFilled(c, r + 1.5f, IM_COL32(0, 0, 0, 70), 24);
  dl->AddCircleFilled(c, r, ToU32(kAccent), 24);
  auto f = Fonts().UseSize(std::round(font * 0.8f));
  ImVec2 cs = ImGui::CalcTextSize(icons::kCheck);
  dl->AddText(ImVec2(std::round(c.x - cs.x * 0.5f), std::round(c.y - cs.y * 0.5f)),
              ToU32(kOnPrimary), icons::kCheck);
}

bool Toggle(const char* label, bool* value) {
  float frame_h = ImGui::GetFrameHeight();
  float font = ImGui::GetFontSize();
  float h = std::round(std::min(frame_h - 4, font * 1.25f));
  float w = std::round(h * 1.85f);
  ImVec2 origin = ImGui::GetCursorScreenPos();
  const char* label_end = ImGui::FindRenderedTextEnd(label);
  float label_w = label_end > label ? ImGui::CalcTextSize(label, label_end).x : 0;
  float gap = label_w > 0 ? ImGui::GetStyle().ItemInnerSpacing.x + 2 : 0;
  bool clicked = ImGui::InvisibleButton(label, ImVec2(w + gap + label_w, frame_h));
  testing::LabelLastItem(std::string("toggle:") + label);
  bool hovered = ImGui::IsItemHovered();
  if (clicked) {
    *value = !*value;
  }
  if (hovered) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }
  float t = Animate(ImGui::GetID(label), *value ? 1.0f : 0.0f, 18.0f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 pos(origin.x, std::round(origin.y + (frame_h - h) * 0.5f));
  ImVec2 max(pos.x + w, pos.y + h);
  ImVec4 off = WithAlpha(kWhite, hovered ? 0.2f : 0.14f);
  dl->AddRectFilled(pos, max, ToU32(Mix(off, kAccent, t)), h * 0.5f);
  float r = h * 0.5f - 3;
  float cx = pos.x + h * 0.5f + (w - h) * t;
  dl->AddCircleFilled(ImVec2(cx, pos.y + h * 0.5f + 1), r, IM_COL32(0, 0, 0, 50), 24);
  dl->AddCircleFilled(ImVec2(cx, pos.y + h * 0.5f), r,
                      ToU32(Mix(ImVec4(0.82f, 0.84f, 0.86f, 1), kWhite, t)), 24);
  if (label_w > 0) {
    dl->AddText(ImVec2(max.x + gap, origin.y + (frame_h - font) * 0.5f), ToU32(kText), label,
                label_end);
  }
  return clicked;
}

namespace {

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
// The format comes from the caller's own literal.
std::string FormatSliderValue(const char* format, float value) {
  char buffer[64];
  ImFormatString(buffer, sizeof(buffer), format, value);
  return buffer;
}
#pragma clang diagnostic pop

}  // namespace

bool Slider(const char* id, float* value, float min, float max, const char* format, float width) {
  float font = ImGui::GetFontSize();
  float frame_h = ImGui::GetFrameHeight();
  // Room for the widest value this slider shows, so the track doesn't move as the value changes.
  float value_w = ImGui::CalcTextSize(FormatSliderValue(format, *value).c_str()).x;
  for (float v : {min, max}) {
    value_w = std::max(value_w, ImGui::CalcTextSize(FormatSliderValue(format, v).c_str()).x);
  }
  value_w = std::ceil(value_w);
  float gap = std::round(font * 0.7f);
  float track_w = std::max(font * 4, width - value_w - gap);
  float knob = std::round(font * 0.95f);

  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::BeginGroup();
  ImGui::SetNextItemWidth(track_w);
  ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, knob);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
  // ImGui handles the dragging (and Ctrl+click to type); the look is drawn below.
  bool typing = ImGui::TempInputIsActive(ImGui::GetID(id));
  int hidden = 0;
  if (!typing) {
    for (ImGuiCol col : {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive,
                         ImGuiCol_SliderGrab, ImGuiCol_SliderGrabActive, ImGuiCol_Text}) {
      ImGui::PushStyleColor(col, ImVec4(0, 0, 0, 0));
      ++hidden;
    }
  }
  bool changed = ImGui::SliderFloat(id, value, min, max, format, ImGuiSliderFlags_AlwaysClamp);
  ImGui::PopStyleColor(hidden);
  ImGui::PopStyleVar(2);
  bool hovered = ImGui::IsItemHovered();
  bool active = ImGui::IsItemActive();
  if (hovered || active) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (!typing) {
    float t = max > min ? std::clamp((*value - min) / (max - min), 0.0f, 1.0f) : 0.0f;
    float cy = std::round(pos.y + frame_h * 0.5f);
    float x0 = pos.x + knob * 0.5f + 2;
    float x1 = pos.x + track_w - knob * 0.5f - 2;
    float kx = std::round(x0 + (x1 - x0) * t);
    float th = std::max(3.0f, std::round(font * 0.24f));
    dl->AddRectFilled(ImVec2(pos.x, cy - th * 0.5f), ImVec2(pos.x + track_w, cy + th * 0.5f),
                      ToU32(kWhite, hovered || active ? 0.17f : 0.12f), th * 0.5f);
    dl->AddRectFilled(ImVec2(pos.x, cy - th * 0.5f), ImVec2(kx, cy + th * 0.5f), ToU32(kAccent),
                      th * 0.5f);
    float r = knob * 0.5f;
    if (hovered || active) {
      dl->AddCircleFilled(ImVec2(kx, cy), r + 4, ToU32(kAccent, active ? 0.28f : 0.16f), 28);
    }
    dl->AddCircleFilled(ImVec2(kx, cy + 1), r, IM_COL32(0, 0, 0, 60), 28);
    dl->AddCircleFilled(ImVec2(kx, cy), r, ToU32(active ? kAccentSoft : kAccent), 28);
    dl->AddText(ImVec2(pos.x + track_w + gap, pos.y + (frame_h - font) * 0.5f), ToU32(kText),
                FormatSliderValue(format, *value).c_str());
  }
  ImGui::SameLine(0, 0);
  ImGui::Dummy(ImVec2(gap + value_w, frame_h));
  ImGui::EndGroup();
  return changed;
}

void SelectionOutline(ImDrawList* dl, const ImVec2& min, const ImVec2& max, float rounding) {
  constexpr float kThickness = 2.0f;
  float inset = kThickness * 0.5f;
  dl->AddRect(ImVec2(min.x + inset, min.y + inset), ImVec2(max.x - inset, max.y - inset),
              ToU32(color::kAccent), std::max(0.0f, rounding - inset), kThickness);
}

void ApplyInterfaceSettings(const InterfaceSettings& settings) {
  static bool applied = false;
  static std::string last;
  std::string serialized;
  settings.SerializeToString(&serialized);
  if (applied && serialized == last) {
    return;
  }
  applied = true;
  last = serialized;
  CurrentInterface() = settings;

  TonePalette tone = GetTonePalette(settings.tone());
  kAppBg = Hex(tone.bg);
  kChrome = Hex(tone.chrome);
  kSidebarBg = kChrome;
  kSurface = Hex(tone.surface);
  kSurfaceHigh = Hex(tone.surface_high);
  if (settings.background() == INTERFACE_BACKGROUND_LIVE) {
    // Surfaces are glass over the live background.
    kChrome = WithAlpha(kChrome, 0.82f);
    kSidebarBg = kChrome;
    kSurface = WithAlpha(Mix(kSurface, Hex(0x0A0710), 0.25f), 0.66f);
    kSurfaceHigh = WithAlpha(kSurfaceHigh, 0.78f);
  }

  ImVec4 accent = Hex(0xC6FF00);
  if (settings.has_accent_color()) {
    glm::vec3 c = ToVec3(settings.accent_color());
    accent = ImVec4(c.x, c.y, c.z, 1.0f);
  }
  kAccent = accent;
  kAccentSoft = Lighten(accent, 0.38f);
  kPrimary = accent;
  kPrimaryHover = Lighten(accent, 0.14f);
  kPrimaryActive = Mix(accent, ImVec4(0, 0, 0, 1), 0.14f);
  kOnPrimary = Luminance(accent) > 0.42f ? Mix(accent, ImVec4(0, 0, 0, 1), 0.86f) : kWhite;

  ImVec4 highlight = Hex(0xFF2E93);
  if (settings.has_highlight_color()) {
    glm::vec3 c = ToVec3(settings.highlight_color());
    highlight = ImVec4(c.x, c.y, c.z, 1.0f);
  }
  kHighlight = highlight;
  kStar = highlight;

  ApplyStyleInternal();
}

void ApplyStyle() {
  ApplyInterfaceSettings(InterfaceSettings());
}

namespace {

void ApplyStyleInternal() {
  ImGuiStyle& style = ImGui::GetStyle();
  float font_scale_main = style.FontScaleMain;
  float font_scale_dpi = style.FontScaleDpi;
  style = ImGuiStyle();
  ImGui::StyleColorsDark();
  style.FontScaleDpi = font_scale_dpi;
  (void)font_scale_main;
  const InterfaceSettings& appearance = CurrentInterface();
  style.FontScaleMain =
      appearance.has_text_scale() ? std::clamp(appearance.text_scale(), 0.8f, 1.4f) : 1.0f;

  style.Alpha = 1.0f;
  style.DisabledAlpha = 0.40f;
  style.WindowPadding = ImVec2(16, 14);
  style.WindowRounding = 6.0f;
  style.WindowBorderSize = 1.0f;
  style.ChildRounding = 4.0f;
  style.ChildBorderSize = 1.0f;
  style.PopupRounding = 5.0f;
  style.PopupBorderSize = 1.0f;
  style.FramePadding = ImVec2(11, 7);
  style.FrameRounding = 4.0f;
  // A hairline round inputs, checkboxes and buttons so they read on the dark background.
  style.FrameBorderSize = 1.0f;
  style.ItemSpacing = ImVec2(10, 8);
  style.ItemInnerSpacing = ImVec2(8, 6);
  style.CellPadding = ImVec2(10, 5);
  style.IndentSpacing = 20.0f;
  style.ScrollbarSize = 12.0f;
  style.ScrollbarRounding = 2.0f;
  style.ScrollbarPadding = 2.0f;
  style.GrabMinSize = 12.0f;
  style.GrabRounding = 3.0f;
  style.ImageRounding = 2.0f;
  style.TabRounding = 3.0f;
  style.TabBorderSize = 0.0f;
  style.TabBarBorderSize = 1.0f;
  style.TabBarOverlineSize = 0.0f;
  style.TreeLinesSize = 1.0f;
  style.TreeLinesRounding = 2.0f;
  style.MenuItemRounding = 3.0f;
  style.SelectableRounding = 3.0f;
  style.SeparatorSize = 1.0f;
  style.SeparatorTextBorderSize = 1.0f;
  style.SeparatorTextPadding = ImVec2(0, 4);
  style.AntiAliasedLines = true;
  style.AntiAliasedFill = true;

  switch (appearance.density()) {
    case INTERFACE_DENSITY_COMPACT:
      style.WindowPadding = ImVec2(12, 10);
      style.FramePadding = ImVec2(9, 5);
      style.ItemSpacing = ImVec2(8, 6);
      style.ItemInnerSpacing = ImVec2(6, 5);
      style.CellPadding = ImVec2(8, 3);
      break;
    case INTERFACE_DENSITY_SPACIOUS:
      style.WindowPadding = ImVec2(20, 18);
      style.FramePadding = ImVec2(13, 9);
      style.ItemSpacing = ImVec2(12, 10);
      style.ItemInnerSpacing = ImVec2(9, 7);
      style.CellPadding = ImVec2(12, 7);
      break;
    default:
      break;
  }
  float r = RoundingScale();
  style.WindowRounding *= r;
  style.ChildRounding *= r;
  style.PopupRounding *= r;
  style.FrameRounding *= r;
  style.ScrollbarRounding *= r;
  style.GrabRounding *= r;
  style.ImageRounding *= r;
  style.TabRounding *= r;
  style.TreeLinesRounding *= r;
  style.MenuItemRounding *= r;
  style.SelectableRounding *= r;

  const ImVec4 white = kWhite;
  ImVec4* c = style.Colors;
  c[ImGuiCol_Text] = kText;
  c[ImGuiCol_TextDisabled] = kTextFaint;
  c[ImGuiCol_WindowBg] = kAppBg;
  c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_PopupBg] = WithAlpha(kSurfaceHigh, 0.985f);
  c[ImGuiCol_Border] = WithAlpha(white, 0.09f);
  c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_FrameBg] = WithAlpha(white, 0.075f);
  c[ImGuiCol_FrameBgHovered] = WithAlpha(white, 0.11f);
  c[ImGuiCol_FrameBgActive] = WithAlpha(white, 0.14f);
  c[ImGuiCol_TitleBg] = kSidebarBg;
  c[ImGuiCol_TitleBgActive] = kSurface;
  c[ImGuiCol_TitleBgCollapsed] = kSidebarBg;
  c[ImGuiCol_MenuBarBg] = kSidebarBg;
  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = WithAlpha(white, 0.12f);
  c[ImGuiCol_ScrollbarGrabHovered] = WithAlpha(white, 0.20f);
  c[ImGuiCol_ScrollbarGrabActive] = WithAlpha(white, 0.28f);
  c[ImGuiCol_CheckMark] = kAccentSoft;
  c[ImGuiCol_CheckboxSelectedBg] = WithAlpha(kPrimary, 0.95f);
  c[ImGuiCol_SliderGrab] = kAccent;
  c[ImGuiCol_SliderGrabActive] = kAccentSoft;
  c[ImGuiCol_Button] = WithAlpha(white, 0.07f);
  c[ImGuiCol_ButtonHovered] = WithAlpha(white, 0.12f);
  c[ImGuiCol_ButtonActive] = WithAlpha(white, 0.17f);
  c[ImGuiCol_Header] = WithAlpha(kAccent, 0.16f);
  c[ImGuiCol_HeaderHovered] = WithAlpha(white, 0.06f);
  c[ImGuiCol_HeaderActive] = WithAlpha(kAccent, 0.24f);
  c[ImGuiCol_Separator] = WithAlpha(white, 0.07f);
  c[ImGuiCol_SeparatorHovered] = WithAlpha(kAccent, 0.60f);
  c[ImGuiCol_SeparatorActive] = kAccent;
  c[ImGuiCol_ResizeGrip] = WithAlpha(white, 0.08f);
  c[ImGuiCol_ResizeGripHovered] = WithAlpha(white, 0.18f);
  c[ImGuiCol_ResizeGripActive] = WithAlpha(white, 0.28f);
  c[ImGuiCol_InputTextCursor] = kAccentSoft;
  c[ImGuiCol_Tab] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_TabHovered] = WithAlpha(white, 0.07f);
  c[ImGuiCol_TabSelected] = WithAlpha(white, 0.09f);
  c[ImGuiCol_TabSelectedOverline] = kAccent;
  c[ImGuiCol_TabDimmed] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_TabDimmedSelected] = WithAlpha(white, 0.06f);
  c[ImGuiCol_TabDimmedSelectedOverline] = WithAlpha(kAccent, 0.5f);
  c[ImGuiCol_PlotLines] = kAccent;
  c[ImGuiCol_PlotLinesHovered] = kAccentSoft;
  c[ImGuiCol_PlotHistogram] = kAccent;
  c[ImGuiCol_PlotHistogramHovered] = kAccentSoft;
  c[ImGuiCol_TableHeaderBg] = WithAlpha(white, 0.04f);
  c[ImGuiCol_TableBorderStrong] = WithAlpha(white, 0.08f);
  c[ImGuiCol_TableBorderLight] = WithAlpha(white, 0.05f);
  c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_TableRowBgAlt] = WithAlpha(white, 0.02f);
  c[ImGuiCol_TextLink] = kAccent;
  c[ImGuiCol_TextSelectedBg] = WithAlpha(kAccent, 0.32f);
  c[ImGuiCol_TreeLines] = WithAlpha(white, 0.14f);
  c[ImGuiCol_DragDropTarget] = kAccent;
  c[ImGuiCol_DragDropTargetBg] = WithAlpha(kAccent, 0.16f);
  c[ImGuiCol_NavCursor] = kAccent;
  c[ImGuiCol_NavWindowingHighlight] = WithAlpha(kAccent, 0.70f);
  c[ImGuiCol_NavWindowingDimBg] = ImVec4(0, 0, 0, 0.45f);
  c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.0f, 0.01f, 0.03f, 0.62f);
  c[ImGuiCol_CheckboxSelectedBg] = kAccent;
  c[ImGuiCol_CheckMark] = kOnPrimary;
  c[ImGuiCol_SliderGrab] = kAccent;
  c[ImGuiCol_SliderGrabActive] = kAccentSoft;
}

}  // namespace

void BrandStrip(ImDrawList* dl, const ImVec2& min, const ImVec2& max, float alpha) {
  const ImVec4 stops[] = {kBrandPink, kBrandPurple, kBrandCyan, kBrandLime};
  float w = (max.x - min.x) / 3.0f;
  for (int i = 0; i < 3; ++i) {
    ImU32 a = ToU32(stops[i], alpha);
    ImU32 b = ToU32(stops[i + 1], alpha);
    dl->AddRectFilledMultiColor(ImVec2(std::round(min.x + w * i), min.y),
                                ImVec2(std::round(min.x + w * (i + 1)), max.y), a, b, b, a);
  }
}

bool PrimaryButton(const std::string& label, const ImVec2& size_in) {
  // Cut corners, with a hard offset edge in the highlight colour like a sticker's shadow.
  const ImGuiStyle& style = ImGui::GetStyle();
  const char* text_end = ImGui::FindRenderedTextEnd(label.c_str());
  ImVec2 label_size = ImGui::CalcTextSize(label.c_str(), text_end);
  ImVec2 size = ImGui::CalcItemSize(size_in, label_size.x + style.FramePadding.x * 2.4f,
                                    label_size.y + style.FramePadding.y * 2);
  size = ImVec2(std::round(size.x), std::round(size.y));
  ImVec2 pos = ImGui::GetCursorScreenPos();
  bool clicked = ImGui::InvisibleButton(label.c_str(), size);
  testing::LabelLastItem(std::string(label.c_str(), text_end));
  bool hovered = ImGui::IsItemHovered();
  bool held = ImGui::IsItemActive();
  if (hovered) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 max(pos.x + size.x, pos.y + size.y);
  float cut = ChamferCut(size.y);
  float edge = held ? 1.0f : std::max(2.0f, std::round(ImGui::GetFontSize() * 0.16f));
  ChamferRectFilled(dl, ImVec2(pos.x + edge, pos.y + edge), ImVec2(max.x + edge, max.y + edge),
                    ToU32(kHighlight), cut, kCutButton);
  ChamferRectFilled(dl, pos, max, ToU32(held ? kPrimaryActive : hovered ? kPrimaryHover : kPrimary),
                    cut, kCutButton);
  dl->AddText(ImVec2(std::round(pos.x + (size.x - label_size.x) * 0.5f),
                     std::round(pos.y + (size.y - label_size.y) * 0.5f)),
              ToU32(kOnPrimary), label.c_str(), text_end);
  return clicked;
}

bool GhostButton(const std::string& label, const ImVec2& size) {
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, WithAlpha(kWhite, 0.07f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, WithAlpha(kWhite, 0.11f));
  bool clicked = ImGui::Button(label.c_str(), size);
  ImGui::PopStyleColor(3);
  return clicked;
}

bool IconButton(const char* icon, const char* tooltip, bool active) {
  const ImGuiStyle& style = ImGui::GetStyle();
  float size = ImGui::GetFrameHeight();
  ImVec2 pos = ImGui::GetCursorScreenPos();
  bool clicked = ImGui::InvisibleButton(icon, ImVec2(size, size));
  testing::LabelLastItem(tooltip != nullptr ? tooltip : icon);
  bool hovered = ImGui::IsItemHovered();
  bool held = ImGui::IsItemActive();

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  ImVec2 max = Add(pos, ImVec2(size, size));
  if (held) {
    draw_list->AddRectFilled(pos, max, ToU32(kWhite, 0.12f), style.FrameRounding);
  } else if (hovered) {
    draw_list->AddRectFilled(pos, max, ToU32(kWhite, 0.07f), style.FrameRounding);
  } else if (active) {
    draw_list->AddRectFilled(pos, max, ToU32(kAccent, 0.14f), style.FrameRounding);
  }
  ImVec2 text_size = ImGui::CalcTextSize(icon);
  ImU32 text_color = active ? ToU32(kAccentSoft) : hovered ? ToU32(kText) : ToU32(kTextMuted);
  draw_list->AddText(
      ImVec2(pos.x + (size - text_size.x) * 0.5f, pos.y + style.FramePadding.y), text_color, icon);
  if (tooltip != nullptr && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    ImGui::SetTooltip("%s", tooltip);
  }
  return clicked;
}

bool NavItem(const char* icon,
             const std::string& label,
             bool selected,
             bool collapsed,
             const std::string& shortcut,
             bool enabled,
             const std::string& disabled_reason) {
  const ImGuiStyle& style = ImGui::GetStyle();
  float height = std::round(ImGui::GetFrameHeight() + ImGui::GetFontSize() * 0.3f);
  float width = ImGui::GetContentRegionAvail().x;
  ImVec2 pos = ImGui::GetCursorScreenPos();

  ImGui::PushID(label.c_str());
  ImGui::BeginDisabled(!enabled);
  bool clicked = ImGui::InvisibleButton("##NavItem", ImVec2(width, height));
  testing::LabelLastItem(label);
  ImGui::EndDisabled();
  bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  bool held = ImGui::IsItemActive();
  ImGui::PopID();

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  ImVec2 max = Add(pos, ImVec2(width, height));
  float rounding = style.FrameRounding + 1;
  if (selected) {
    draw_list->AddRectFilled(pos, max, ToU32(kAccent, 0.13f), rounding);
    float bar_inset = height * 0.27f;
    draw_list->AddRectFilled(ImVec2(pos.x, pos.y + bar_inset),
                             ImVec2(pos.x + 3.0f, max.y - bar_inset),
                             ToU32(kAccent),
                             1.5f);
  } else if (enabled && (hovered || held)) {
    draw_list->AddRectFilled(pos, max, ToU32(kWhite, held ? 0.08f : 0.045f), rounding);
  }

  float alpha = enabled ? 1.0f : 0.45f;
  ImU32 text_color = selected ? ToU32(kText) : hovered ? ToU32(kText, alpha) : ToU32(kTextMuted, alpha);
  ImU32 icon_color = selected ? ToU32(kAccentSoft) : text_color;

  float text_y = pos.y + (height - ImGui::GetFontSize()) * 0.5f;
  ImVec2 icon_size = ImGui::CalcTextSize(icon);
  float pad = std::round(ImGui::GetFontSize() * 0.6f);
  float icon_x = collapsed ? pos.x + (width - icon_size.x) * 0.5f : pos.x + pad;
  draw_list->AddText(ImVec2(icon_x, text_y), icon_color, icon);

  if (!collapsed) {
    float label_x = icon_x + icon_size.x + pad * 0.85f;
    if (selected) {
      auto font = Fonts().UseSemiBold();
      draw_list->AddText(ImVec2(label_x, text_y), text_color, label.c_str());
    } else {
      draw_list->AddText(ImVec2(label_x, text_y), text_color, label.c_str());
    }
  }

  if (hovered && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal |
                                      ImGuiHoveredFlags_AllowWhenDisabled)) {
    std::string tip;
    if (collapsed) {
      tip = label;
    }
    if (!shortcut.empty()) {
      tip += tip.empty() ? shortcut : "   " + shortcut;
    }
    if (!enabled && !disabled_reason.empty()) {
      tip += tip.empty() ? disabled_reason : "\n" + disabled_reason;
    }
    if (!tip.empty()) {
      ImGui::SetTooltip("%s", tip.c_str());
    }
  }
  return clicked && enabled;
}

void SectionLabel(const std::string& text) {
  Caption(text);
}

float DrawPageHeading(ImDrawList* dl,
                      const ImVec2& pos,
                      const std::string& title,
                      const std::string& subtitle,
                      float title_width,
                      float subtitle_width) {
  float font = ImGui::GetFontSize();
  float title_size = std::round(font * 2.0f);
  std::string upper = Upper(title);
  float title_y = pos.y - std::round(title_size * 0.12f);
  if (title_width > 0) {
    dl->PushClipRect(ImVec2(pos.x, pos.y - title_size),
                     ImVec2(pos.x + title_width, pos.y + title_size * 1.5f), true);
  }
  DrawTrackedText(dl, ImVec2(pos.x, title_y), upper, ToU32(kText), title_size, 0.03f);
  if (title_width > 0) {
    dl->PopClipRect();
  }
  float line_y = title_y + std::round(title_size * 1.18f);
  float tick_w = std::round(font * 2.2f);
  BrandTick(dl, ImVec2(pos.x + 1, std::round(line_y + font * 0.5f - 1)), tick_w, 3);
  if (!subtitle.empty()) {
    float sx = pos.x + tick_w + std::round(font * 0.6f);
    std::string shown = subtitle_width > 0
                            ? Ellipsize(subtitle, std::max(10.0f, pos.x + subtitle_width - sx))
                            : subtitle;
    dl->AddText(ImVec2(sx, line_y), ToU32(kTextMuted), shown.c_str());
  }
  return line_y + font - pos.y;
}

void PageTitle(const std::string& title, const std::string& subtitle) {
  ImVec2 pos = ImGui::GetCursorScreenPos();
  float avail = ImGui::GetContentRegionAvail().x;
  float h = DrawPageHeading(ImGui::GetWindowDrawList(), pos, title, subtitle, 0, avail);
  float font = ImGui::GetFontSize();
  float w = std::max(TrackedTextWidth(Upper(title), std::round(font * 2.0f), 0.03f),
                     font * 2.8f + (subtitle.empty() ? 0 : ImGui::CalcTextSize(subtitle.c_str()).x));
  ImGui::Dummy(ImVec2(std::min(w, avail), std::round(h)));
}

void DrawFocusScrim() {
  if (!HasLiveBackground()) {
    return;
  }
  ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::GetBackgroundDrawList()->AddRectFilled(
      viewport->Pos, ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y),
      ToU32(Mix(kBrandInk, kSurface, 0.3f), 0.50f));
}

bool SegmentedControl(const char* id, int* selected_index, const std::vector<std::string>& labels) {
  const ImGuiStyle& style = ImGui::GetStyle();
  ImGui::PushID(id);
  float height = ImGui::GetFrameHeight();
  float inset = 3.0f;
  float segment_pad = style.FramePadding.x + 1.0f;
  std::vector<float> widths;
  float total = inset * 2;
  for (const std::string& label : labels) {
    float w = ImGui::CalcTextSize(label.c_str()).x + segment_pad * 2;
    widths.push_back(w);
    total += w;
  }

  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  draw_list->AddRectFilled(pos, Add(pos, ImVec2(total, height)), ToU32(kWhite, 0.05f),
                           style.FrameRounding + 1);

  bool changed = false;
  float x = pos.x + inset;
  for (int i = 0; i < (int)labels.size(); ++i) {
    ImGui::SetCursorScreenPos(ImVec2(x, pos.y));
    ImGui::PushID(i);
    bool clicked = ImGui::InvisibleButton("##Segment", ImVec2(widths[i], height));
    testing::LabelLastItem(labels[i]);
    bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();

    bool selected = i == *selected_index;
    ImVec2 a(x, pos.y + inset);
    ImVec2 b(x + widths[i], pos.y + height - inset);
    if (selected) {
      draw_list->AddRectFilled(a, b, ToU32(kWhite, 0.11f), style.FrameRounding - 1);
    } else if (hovered) {
      draw_list->AddRectFilled(a, b, ToU32(kWhite, 0.04f), style.FrameRounding - 1);
    }
    ImU32 text_color = selected || hovered ? ToU32(kText) : ToU32(kTextMuted);
    draw_list->AddText(ImVec2(x + segment_pad, pos.y + (height - ImGui::GetFontSize()) * 0.5f),
                       text_color,
                       labels[i].c_str());
    if (clicked && !selected) {
      *selected_index = i;
      changed = true;
    }
    x += widths[i];
  }
  ImGui::SetCursorScreenPos(pos);
  ImGui::Dummy(ImVec2(total, height));
  ImGui::PopID();
  return changed;
}

bool SearchField(const char* id, const std::string& hint, std::string* text, float width) {
  const ImGuiStyle& style = ImGui::GetStyle();
  if (width < 0) {
    width = ImGui::GetContentRegionAvail().x;
  }
  ImGui::PushID(id);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  float icon_width = ImGui::CalcTextSize(icons::kSearch).x;
  float height = ImGui::GetFrameHeight();
  float clear_width = text->empty() ? 0 : height;

  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                      ImVec2(style.FramePadding.x + icon_width + 7.0f, style.FramePadding.y));
  ImGui::SetNextItemWidth(width);
  ImGui::SetNextItemAllowOverlap();
  bool changed = ImGui::InputTextWithHint("##Search", hint.c_str(), text);
  bool focused = ImGui::IsItemActive();
  ImGui::PopStyleVar();
  if (focused && ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !text->empty()) {
    text->clear();
    changed = true;
  }

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  draw_list->AddText(ImVec2(pos.x + style.FramePadding.x, pos.y + style.FramePadding.y),
                     focused ? ToU32(kAccentSoft) : ToU32(kTextFaint),
                     icons::kSearch);

  if (clear_width > 0) {
    ImVec2 after = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(pos.x + width - clear_width, pos.y));
    if (IconButton(icons::kClose, "Clear search")) {
      text->clear();
      changed = true;
    }
    ImGui::SetCursorScreenPos(after);
  }
  ImGui::PopID();
  return changed;
}

bool ListRow(const char* id,
             const std::string& title,
             const std::string& detail,
             bool selected,
             const std::string& trailing) {
  ImGui::PushID(id);
  float font_size = ImGui::GetFontSize();
  float detail_size = (float)Fonts().small_font_size();
  float pad_x = 12.0f;
  float pad_y = 8.0f;
  float height = std::round(pad_y * 2 + font_size + (detail.empty() ? 0 : detail_size + 2));
  float width = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  bool clicked = ImGui::InvisibleButton("##ListRow", ImVec2(width, height));
  testing::LabelLastItem(title);
  bool hovered = ImGui::IsItemHovered();

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  ImVec2 max = Add(pos, ImVec2(width, height));
  if (selected) {
    draw_list->AddRectFilled(pos, max, ToU32(kAccent, hovered ? 0.18f : 0.14f), 8.0f);
  } else if (hovered) {
    draw_list->AddRectFilled(pos, max, ToU32(kWhite, 0.05f), 8.0f);
  }

  float trailing_width = 0;
  if (!trailing.empty()) {
    trailing_width = ImGui::CalcTextSize(trailing.c_str()).x;
    draw_list->AddText(ImVec2(max.x - pad_x - trailing_width, pos.y + (height - font_size) * 0.5f),
                       ToU32(selected ? kTextMuted : kTextFaint),
                       trailing.c_str());
    trailing_width += 8;
  }

  draw_list->PushClipRect(pos, ImVec2(max.x - pad_x - trailing_width, max.y), true);
  ImFont* title_font = selected ? Fonts().semibold_font() : ImGui::GetFont();
  draw_list->AddText(title_font,
                     font_size,
                     ImVec2(pos.x + pad_x, pos.y + pad_y),
                     ToU32(selected ? kText : WithAlpha(kText, 0.92f)),
                     title.c_str());
  if (!detail.empty()) {
    draw_list->AddText(nullptr,
                       detail_size,
                       ImVec2(pos.x + pad_x, pos.y + pad_y + font_size + 2),
                       ToU32(kTextMuted),
                       detail.c_str());
  }
  draw_list->PopClipRect();
  ImGui::PopID();
  return clicked;
}

std::string Ellipsize(const std::string& text, float max_width) {
  if (ImGui::CalcTextSize(text.c_str()).x <= max_width) {
    return text;
  }
  const std::string ellipsis = "…";
  // Byte offset of every code point so cuts never split a UTF-8 sequence.
  std::vector<int> starts;
  for (int i = 0; i < (int)text.size(); ++i) {
    if ((text[i] & 0xC0) != 0x80) {
      starts.push_back(i);
    }
  }
  const int n = (int)starts.size();
  auto offset = [&](int code_point) { return code_point < n ? starts[code_point] : (int)text.size(); };

  // Keeps the start and the end of the text and cuts the middle, since names that differ usually
  // differ at the end ("... Levels 10 cm360"). Cuts snap to nearby word breaks for readability.
  auto build = [&](int keep) {
    int head = (keep * 2 + 4) / 5;
    int tail_start = n - (keep - head);
    // Snap each cut to the nearest word break, either direction. The tail looks further since it
    // holds the distinctive words.
    auto is_break = [&](int i) { return i <= 0 || i >= n || text[offset(i)] == ' '; };
    for (int d = 0; d <= 4; ++d) {
      if (head + d < n && is_break(head + d)) {
        head += d;
        break;
      }
      if (head - d > 0 && is_break(head - d)) {
        head -= d;
        break;
      }
    }
    for (int d = 0; d <= 12; ++d) {
      if (tail_start - d > head && is_break(tail_start - d - 1)) {
        tail_start -= d;
        break;
      }
      if (tail_start + d < n && is_break(tail_start + d - 1)) {
        tail_start += d;
        break;
      }
    }
    int tail = std::max(n - tail_start, 0);
    if (tail_start <= head) {
      tail = 0;
    }
    std::string result = text.substr(0, offset(head));
    while (!result.empty() && result.back() == ' ') {
      result.pop_back();
    }
    result += ellipsis;
    if (tail > 0 && tail_start < n) {
      result += text.substr(offset(tail_start));
    }
    return result;
  };

  int lo = 0;
  int hi = n - 1;
  while (lo < hi) {
    int mid = (lo + hi + 1) / 2;
    if (ImGui::CalcTextSize(build(mid).c_str()).x <= max_width) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  return build(lo);
}

void Tag(const std::string& text, bool plain) {
  const ImGuiStyle& style = ImGui::GetStyle();
  ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
  ImVec2 pad(style.FramePadding.x * 0.9f, 3.0f);
  ImVec2 size(text_size.x + pad.x * 2, text_size.y + pad.y * 2);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  ChamferRectFilled(draw_list, pos, Add(pos, size),
                    plain ? ToU32(kWhite, 0.08f) : ToU32(kAccent, 0.14f), ChamferCut(size.y) * 0.7f,
                    kCutButton);
  draw_list->AddText(Add(pos, pad), plain ? ToU32(kTextMuted) : ToU32(kAccentSoft), text.c_str());
  ImGui::Dummy(size);
}

bool StatTile(const char* id,
              const std::string& caption,
              const std::string& value,
              const std::string& detail,
              bool clickable) {
  ImGui::PushID(id);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  float pad_x = 14.0f;
  float pad_y = 10.0f;
  float caption_size = Fonts().small_font_size() - 2.0f;
  float value_size = std::round(ImGui::GetFontSize() * 1.4f);
  float detail_size = Fonts().small_font_size();

  std::string upper = caption;
  std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) {
    return std::toupper(c);
  });
  float width = CaptionWidth(caption, caption_size);
  {
    auto font = Fonts().UseDisplay(value_size);
    width = std::max(width, ImGui::CalcTextSize(value.c_str()).x);
  }
  if (!detail.empty()) {
    auto font = Fonts().UseSize(detail_size);
    width = std::max(width, ImGui::CalcTextSize(detail.c_str()).x);
  }
  width = std::max(width + pad_x * 2, ImGui::GetFontSize() * 6.0f);
  float height = pad_y * 2 + caption_size + 4 + value_size + (detail.empty() ? 0 : detail_size + 2);

  bool clicked = false;
  bool hovered = false;
  if (clickable) {
    clicked = ImGui::InvisibleButton("##StatTile", ImVec2(width, height));
    testing::LabelLastItem(caption);
    hovered = ImGui::IsItemHovered();
  } else {
    ImGui::Dummy(ImVec2(width, height));
  }

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  ImVec2 max = Add(pos, ImVec2(width, height));
  float cut = ChamferCut(height);
  ChamferRectFilled(draw_list, pos, max, ToU32(kWhite, hovered ? 0.085f : 0.05f), cut);
  ChamferRect(draw_list, pos, max, ToU32(kWhite, hovered ? 0.14f : 0.08f), cut);
  float y = pos.y + pad_y;
  DrawCaption(draw_list, ImVec2(pos.x + pad_x, y), caption, ToU32(kTextFaint), caption_size);
  y += caption_size + 4;
  {
    auto font = Fonts().UseDisplay(value_size);
    draw_list->AddText(
        ImVec2(pos.x + pad_x, y), clickable && hovered ? ToU32(kAccentSoft) : ToU32(kText),
        value.c_str());
  }
  y += value_size + 2;
  if (!detail.empty()) {
    auto font = Fonts().UseSize(detail_size);
    draw_list->AddText(ImVec2(pos.x + pad_x, y), ToU32(kTextMuted), detail.c_str());
  }
  ImGui::PopID();
  return clicked;
}

void KeyCap(const std::string& text) {
  auto font = Fonts().UseSize(Fonts().small_font_size() - 1.0f);
  ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
  ImVec2 pad(6.0f, 2.0f);
  ImVec2 size(text_size.x + pad.x * 2, text_size.y + pad.y * 2);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  draw_list->AddRectFilled(pos, Add(pos, size), ToU32(kWhite, 0.06f), 4.0f);
  draw_list->AddRect(pos, Add(pos, size), ToU32(kWhite, 0.12f), 4.0f);
  draw_list->AddText(Add(pos, pad), ToU32(kTextMuted), text.c_str());
  ImGui::Dummy(size);
}

void MutedText(const std::string& text) {
  ImGui::PushStyleColor(ImGuiCol_Text, kTextMuted);
  ImGui::TextUnformatted(text.c_str());
  ImGui::PopStyleColor();
}

bool BeginCard(const char* id, const ImVec2& size) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, kSurface);
  ImGui::PushStyleColor(ImGuiCol_Border, WithAlpha(kWhite, 0.10f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18, 16));
  bool open = ImGui::BeginChild(id,
                                size,
                                ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                                    ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(2);
  return open;
}

void EndCard() {
  ImGui::EndChild();
}

// ---------------------------------------------------------------------------------------------
// Overhaul components.

namespace {

float CaptionSize(float size) {
  return size > 0 ? size : std::round(Fonts().small_font_size() - 2.0f);
}

std::string Upper(const std::string& text) {
  std::string upper = text;
  std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) {
    return c < 0x80 ? (char)std::toupper(c) : (char)c;
  });
  return upper;
}

// Extra space between letters of captions, as a fraction of the font size.
constexpr float kCaptionTracking = 0.11f;

struct TileFrame {
  ImVec2 min;
  ImVec2 max;
};
std::vector<TileFrame>& TileStack() {
  static std::vector<TileFrame> stack;
  return stack;
}

}  // namespace

float Animate(ImGuiID id, float target, float speed) {
  static std::unordered_map<ImGuiID, std::pair<float, int>> values;
  int frame = ImGui::GetFrameCount();
  auto it = values.find(id);
  if (it == values.end() || CurrentInterface().reduce_motion() || frame - it->second.second > 2) {
    values[id] = {target, frame};
    return target;
  }
  float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
  float t = 1.0f - std::exp(-speed * dt);
  float v = it->second.first + (target - it->second.first) * t;
  if (std::abs(v - target) < 0.002f) {
    v = target;
  }
  it->second = {v, frame};
  // Keep the map from growing without bound when ids churn.
  if (values.size() > 4096) {
    for (auto i = values.begin(); i != values.end();) {
      i = frame - i->second.second > 2 ? values.erase(i) : std::next(i);
    }
  }
  return v;
}

float CaptionWidth(const std::string& text, float size) {
  size = CaptionSize(size);
  auto font = Fonts().UseDisplay(size);
  std::string upper = Upper(text);
  float width = 0;
  int count = 0;
  const char* p = upper.c_str();
  const char* end = p + upper.size();
  while (p < end) {
    unsigned int c = 0;
    int len = ImTextCharFromUtf8(&c, p, end);
    if (len <= 0) {
      break;
    }
    width += ImGui::CalcTextSize(p, p + len).x;
    p += len;
    ++count;
  }
  return std::round(width + std::max(0, count - 1) * size * kCaptionTracking);
}

void DrawCaption(ImDrawList* draw_list,
                 const ImVec2& pos,
                 const std::string& text,
                 ImU32 color,
                 float size) {
  size = CaptionSize(size);
  auto font = Fonts().UseDisplay(size);
  std::string upper = Upper(text);
  float x = pos.x;
  const char* p = upper.c_str();
  const char* end = p + upper.size();
  while (p < end) {
    unsigned int c = 0;
    int len = ImTextCharFromUtf8(&c, p, end);
    if (len <= 0) {
      break;
    }
    draw_list->AddText(ImVec2(std::round(x), pos.y), color, p, p + len);
    x += ImGui::CalcTextSize(p, p + len).x + size * kCaptionTracking;
    p += len;
  }
}

void Caption(const std::string& text, const ImVec4& color, float size) {
  size = CaptionSize(size);
  float width = CaptionWidth(text, size);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  DrawCaption(ImGui::GetWindowDrawList(), pos, text, ToU32(color), size);
  ImGui::Dummy(ImVec2(width, size));
}

bool SectionHeader(const std::string& title, const std::string& action) {
  ImVec2 start = ImGui::GetCursorScreenPos();
  float avail = ImGui::GetContentRegionAvail().x;
  float title_size = std::round(ImGui::GetFontSize() * 1.05f);
  {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float tick_h = std::round(title_size * 0.78f);
    float tick_y = std::round(start.y + (title_size * 1.2f - tick_h) * 0.5f);
    dl->AddRectFilled(ImVec2(start.x, tick_y), ImVec2(start.x + 3, tick_y + tick_h), ToU32(kAccent));
    std::string upper = Upper(title);
    float x = start.x + std::round(title_size * 0.55f);
    DrawTrackedText(dl, ImVec2(x, start.y), upper, ToU32(kText), title_size, 0.06f);
    ImGui::Dummy(ImVec2(x - start.x + TrackedTextWidth(upper, title_size, 0.06f),
                        std::round(title_size * 1.2f)));
  }
  bool clicked = false;
  if (!action.empty()) {
    std::string label = action;
    ImVec2 label_size = ImGui::CalcTextSize(label.c_str());
    float icon_w = ImGui::CalcTextSize(icons::kChevronRight).x;
    float w = label_size.x + icon_w + 4;
    ImVec2 after = ImGui::GetCursorScreenPos();
    ImVec2 pos(start.x + avail - w, start.y + (title_size - label_size.y) * 0.5f);
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushID(title.c_str());
    clicked = ImGui::InvisibleButton("##SectionAction", ImVec2(w, label_size.y));
    testing::LabelLastItem(action);
    bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    ImU32 color = hovered ? ToU32(kAccentSoft) : ToU32(kTextMuted);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(pos, color, label.c_str());
    dl->AddText(ImVec2(pos.x + label_size.x + 2 + (hovered ? 2 : 0), pos.y), color,
                icons::kChevronRight);
    if (hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImGui::SetCursorScreenPos(after);
  }
  ImGui::Dummy(ImVec2(0, 2));
  return clicked;
}

bool TopNavTab(const char* icon, const std::string& label, bool selected, float height) {
  float font_size = ImGui::GetFontSize();
  float pad = std::round(font_size * 0.75f);
  ImVec2 label_size;
  {
    auto font = Fonts().UseSemiBold();
    label_size = ImGui::CalcTextSize(label.c_str());
  }
  float icon_w = icon != nullptr ? ImGui::CalcTextSize(icon).x + 7 : 0;
  float width = std::round(label_size.x + icon_w + pad * 2);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::PushID(label.c_str());
  bool clicked = ImGui::InvisibleButton("##TopNavTab", ImVec2(width, height));
  testing::LabelLastItem(label);
  bool hovered = ImGui::IsItemHovered();
  ImGuiID anim_id = ImGui::GetID("anim");
  ImGui::PopID();
  float t = Animate(anim_id, selected ? 1.0f : 0.0f, 16.0f);
  float h = Animate(anim_id + 1, hovered ? 1.0f : 0.0f, 18.0f);

  ImDrawList* dl = ImGui::GetWindowDrawList();
  float pill_inset = std::round(height * 0.2f);
  ImVec2 pill_min(pos.x + 2, pos.y + pill_inset);
  ImVec2 pill_max(pos.x + width - 2, pos.y + height - pill_inset);
  if (h > 0.01f && !selected) {
    dl->AddRectFilled(pill_min, pill_max, ToU32(kWhite, 0.05f * h), FrameRounding());
  }
  if (t > 0.01f) {
    dl->AddRectFilled(pill_min, pill_max, ToU32(kBrandPurple, 0.30f * t), FrameRounding());
    dl->AddRect(pill_min, pill_max, ToU32(kBrandPurple, 0.55f * t), FrameRounding());
    float line_w = (width - pad * 1.2f) * t;
    float cx = pos.x + width * 0.5f;
    dl->AddRectFilled(ImVec2(std::round(cx - line_w * 0.5f), pos.y + height - 3),
                      ImVec2(std::round(cx + line_w * 0.5f), pos.y + height),
                      ToU32(kAccent),
                      1.5f);
  }
  ImVec4 text = Mix(Mix(kTextMuted, kText, h), kText, t);
  float x = pos.x + pad;
  float y = std::round(pos.y + (height - font_size) * 0.5f);
  if (icon != nullptr) {
    dl->AddText(ImVec2(x, y), ToU32(Mix(text, kAccentSoft, t)), icon);
    x += icon_w;
  }
  {
    auto font = Fonts().UseSemiBold();
    dl->AddText(ImVec2(x, y), ToU32(text), label.c_str());
  }
  return clicked;
}

void DrawIconBadge(ImDrawList* draw_list,
                   const ImVec2& center,
                   const char* icon,
                   float diameter,
                   const ImVec4& tint) {
  float radius = diameter * 0.5f;
  draw_list->AddCircleFilled(center, radius, ToU32(tint, 0.16f), 0);
  draw_list->AddCircle(center, radius - 0.5f, ToU32(tint, 0.30f), 0, 1.0f);
  float icon_size = std::round(diameter * 0.52f);
  auto font = Fonts().UseSize(icon_size);
  ImVec2 size = ImGui::CalcTextSize(icon);
  draw_list->AddText(ImVec2(std::round(center.x - size.x * 0.5f), std::round(center.y - size.y * 0.5f)),
                     ToU32(Lighten(tint, 0.25f)),
                     icon);
}

void IconBadge(const char* icon, float diameter, const ImVec4& tint) {
  ImVec2 pos = ImGui::GetCursorScreenPos();
  DrawIconBadge(ImGui::GetWindowDrawList(),
                ImVec2(pos.x + diameter * 0.5f, pos.y + diameter * 0.5f),
                icon,
                diameter,
                tint);
  ImGui::Dummy(ImVec2(diameter, diameter));
}

TileState BeginTile(const char* id,
                    const ImVec2& size_in,
                    bool selected,
                    float padding,
                    bool interactive) {
  TileState state;
  ImGui::PushID(id);
  ImVec2 size = size_in;
  if (size.x <= 0) {
    size.x = std::max(1.0f, ImGui::GetContentRegionAvail().x + size.x);
  }
  if (size.y <= 0) {
    size.y = std::max(1.0f, ImGui::GetContentRegionAvail().y + size.y);
  }
  size = ImVec2(std::round(size.x), std::round(size.y));
  ImVec2 pos = ImGui::GetCursorScreenPos();
  pos = ImVec2(std::round(pos.x), std::round(pos.y));
  ImGui::SetCursorScreenPos(pos);
  if (interactive) {
    ImGui::SetNextItemAllowOverlap();
    state.clicked = ImGui::InvisibleButton(
        "##Tile", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    testing::LabelLastItem(std::string("tile:") + id);
    if (state.clicked && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
      state.clicked = false;
      state.right_clicked = true;
    }
    state.hovered = ImGui::IsItemHovered();
    state.double_clicked = state.hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    if (state.hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
  } else {
    ImGui::Dummy(size);
  }
  state.min = pos;
  state.max = ImVec2(pos.x + size.x, pos.y + size.y);
  float h = Animate(ImGui::GetID("hover"), state.hovered ? 1.0f : 0.0f, 16.0f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  float cut = ChamferCut(std::min(size.y, 56.0f));
  ChamferRectFilled(dl, state.min, state.max, ToU32(Mix(kSurface, kSurfaceHigh, h * 0.8f)), cut);
  dl->AddLine(ImVec2(state.min.x + 1, state.min.y + 0.5f), ImVec2(state.max.x - 1, state.min.y + 0.5f),
              ToU32(kWhite, 0.10f + 0.06f * h));
  if (selected) {
    ChamferRect(dl, state.min, state.max, ToU32(kAccent), cut, kCutPanel, 2.0f);
  } else {
    ChamferRect(dl, state.min, state.max, ToU32(kWhite, 0.07f + 0.08f * h), cut);
  }
  if (cut > 3 && (h > 0.01f || selected)) {
    dl->AddLine(ImVec2(state.max.x - cut - 0.5f, state.max.y - 1.5f),
                ImVec2(state.max.x - 1.5f, state.max.y - cut - 0.5f),
                ToU32(kAccent, selected ? 1.0f : h), 2.0f);
  }
  if (padding < 0) {
    padding = std::round(ImGui::GetFontSize() * 0.95f);
  }
  TileStack().push_back({state.min, state.max});
  ImGui::PushClipRect(state.min, state.max, true);
  ImGui::SetCursorScreenPos(ImVec2(pos.x + padding, pos.y + padding));
  ImGui::BeginGroup();
  ImGui::PushItemWidth(size.x - padding * 2);
  return state;
}

void EndTile() {
  ImGui::PopItemWidth();
  ImGui::EndGroup();
  ImGui::PopClipRect();
  TileFrame frame = TileStack().back();
  TileStack().pop_back();
  ImGui::SetCursorScreenPos(frame.min);
  ImGui::Dummy(ImVec2(frame.max.x - frame.min.x, frame.max.y - frame.min.y));
  ImGui::PopID();
}

void ProgressBar(float fraction, const ImVec2& size_in, const ImVec4& color) {
  ImVec2 size = size_in;
  if (size.x <= 0) {
    size.x = ImGui::GetContentRegionAvail().x;
  }
  if (size.y <= 0) {
    size.y = 4;
  }
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  float rounding = size.y * 0.5f;
  dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), ToU32(kWhite, 0.07f), rounding);
  float f = std::clamp(fraction, 0.0f, 1.0f);
  if (f > 0) {
    dl->AddRectFilled(pos,
                      ImVec2(pos.x + std::max(size.y, size.x * f), pos.y + size.y),
                      ToU32(color),
                      rounding);
  }
  ImGui::Dummy(size);
}

void Sparkline(const std::vector<float>& values, const ImVec2& size_in, const ImVec4& color) {
  ImVec2 size = size_in;
  if (size.x <= 0) {
    size.x = ImGui::GetContentRegionAvail().x;
  }
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::Dummy(size);
  if (values.size() < 2) {
    return;
  }
  auto [min_it, max_it] = std::minmax_element(values.begin(), values.end());
  float lo = *min_it;
  float hi = *max_it;
  if (hi - lo < 1e-6f) {
    lo -= 1;
    hi += 1;
  }
  float pad = 2;
  std::vector<ImVec2> points;
  points.reserve(values.size());
  for (int i = 0; i < (int)values.size(); ++i) {
    float x = pos.x + size.x * i / (float)(values.size() - 1);
    float y = pos.y + pad + (size.y - pad * 2) * (1.0f - (values[i] - lo) / (hi - lo));
    points.push_back(ImVec2(x, y));
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 uv = dl->_Data->TexUvWhitePixel;
  ImU32 top = ToU32(color, 0.22f);
  ImU32 bottom = ToU32(color, 0.0f);
  float base = pos.y + size.y;
  for (int i = 0; i + 1 < (int)points.size(); ++i) {
    const ImVec2& a = points[i];
    const ImVec2& b = points[i + 1];
    dl->PrimReserve(6, 4);
    ImDrawIdx idx = (ImDrawIdx)dl->_VtxCurrentIdx;
    dl->PrimWriteVtx(a, uv, top);
    dl->PrimWriteVtx(b, uv, top);
    dl->PrimWriteVtx(ImVec2(b.x, base), uv, bottom);
    dl->PrimWriteVtx(ImVec2(a.x, base), uv, bottom);
    dl->PrimWriteIdx(idx);
    dl->PrimWriteIdx((ImDrawIdx)(idx + 1));
    dl->PrimWriteIdx((ImDrawIdx)(idx + 2));
    dl->PrimWriteIdx(idx);
    dl->PrimWriteIdx((ImDrawIdx)(idx + 2));
    dl->PrimWriteIdx((ImDrawIdx)(idx + 3));
  }
  dl->AddPolyline(points.data(), (int)points.size(), ToU32(color), 1.75f);
  dl->AddCircleFilled(points.back(), 3.0f, ToU32(color));
}

bool Chip(const std::string& label, bool selected, const char* icon) {
  const ImGuiStyle& style = ImGui::GetStyle();
  std::string text = icon != nullptr ? std::string(icon) + "  " + label : label;
  ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
  ImVec2 pad(std::round(style.FramePadding.x * 1.05f), std::round(style.FramePadding.y * 0.75f));
  ImVec2 size(std::round(text_size.x + pad.x * 2), std::round(text_size.y + pad.y * 2));
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::PushID(label.c_str());
  bool clicked = ImGui::InvisibleButton("##Chip", size);
  testing::LabelLastItem(label);
  bool hovered = ImGui::IsItemHovered();
  ImGui::PopID();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 max(pos.x + size.x, pos.y + size.y);
  float cut = ChamferCut(size.y);
  if (selected) {
    ChamferRectFilled(dl, pos, max, ToU32(kAccent, hovered ? 0.24f : 0.18f), cut, kCutButton);
    ChamferRect(dl, pos, max, ToU32(kAccent, 0.6f), cut, kCutButton);
  } else {
    ChamferRectFilled(dl, pos, max, ToU32(kWhite, hovered ? 0.10f : 0.06f), cut, kCutButton);
  }
  dl->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y),
              selected ? ToU32(kAccentSoft) : hovered ? ToU32(kText) : ToU32(kTextMuted),
              text.c_str());
  return clicked;
}

void BigStat(const std::string& caption,
             const std::string& value,
             const std::string& detail,
             const ImVec4& value_color) {
  ImGui::BeginGroup();
  Caption(caption);
  {
    auto font = Fonts().UseDisplay(std::round(ImGui::GetFontSize() * 2.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, value_color);
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopStyleColor();
  }
  if (!detail.empty()) {
    auto font = Fonts().UseSmall();
    ImGui::PushStyleColor(ImGuiCol_Text, kTextMuted);
    ImGui::TextUnformatted(detail.c_str());
    ImGui::PopStyleColor();
  }
  ImGui::EndGroup();
}

namespace {
int g_live_background_frame = -1;
}  // namespace

bool HasLiveBackground() {
  return g_live_background_frame == ImGui::GetFrameCount();
}

bool DrawLiveBackground() {
  const InterfaceSettings& settings = CurrentInterface();
  ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImVec2 min = viewport->Pos;
  ImVec2 max(min.x + viewport->Size.x, min.y + viewport->Size.y);
  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  if (settings.background() != INTERFACE_BACKGROUND_LIVE || max.x - min.x < 2 ||
      max.y - min.y < 2 ||
      !GetMenuBackdrop().Draw(dl, min, max, !settings.reduce_motion())) {
    return false;
  }
  g_live_background_frame = ImGui::GetFrameCount();
  float w = max.x - min.x;
  float h = max.y - min.y;
  // The scene stays recognisable through the frost; this keeps text on it readable. An ink wash
  // over everything, deeper behind the navigation rail on the left and toward the bottom, and the
  // logo's colours glowing faintly in from two corners.
  dl->AddRectFilled(min, max, ToU32(kBrandInk, 0.46f));
  ImVec2 rail_max(min.x + w * 0.42f, max.y);
  dl->AddRectFilledMultiColor(min, rail_max, ToU32(kBrandInk, 0.42f), ToU32(kBrandInk, 0.0f),
                              ToU32(kBrandInk, 0.0f), ToU32(kBrandInk, 0.42f));
  ImVec2 low_min(min.x, min.y + h * 0.62f);
  dl->AddRectFilledMultiColor(low_min, max, ToU32(kBrandInk, 0.0f), ToU32(kBrandInk, 0.0f),
                              ToU32(kBrandInk, 0.38f), ToU32(kBrandInk, 0.38f));
  dl->AddRectFilledMultiColor(min, ImVec2(max.x, min.y + h * 0.5f), ToU32(kBrandPink, 0.10f),
                              ToU32(kBrandPurple, 0.06f), ToU32(kBrandPurple, 0.0f),
                              ToU32(kBrandPink, 0.0f));
  dl->AddRectFilledMultiColor(ImVec2(min.x, min.y + h * 0.5f), max, ToU32(kBrandPurple, 0.0f),
                              ToU32(kBrandCyan, 0.0f), ToU32(kBrandCyan, 0.07f),
                              ToU32(kBrandPurple, 0.05f));
  return true;
}

void DrawBackdrop(ImDrawList* dl, const ImVec2& min, const ImVec2& max) {
  InterfacePattern pattern = CurrentInterface().pattern();
  if (HasLiveBackground()) {
    // The live background is already behind everything, and a pattern on it reads as dirt on
    // glass.
    return;
  }
  dl->AddRectFilled(min, max, ToU32(kAppBg));
  if (!HasLiveBackground() && pattern != INTERFACE_PATTERN_NONE) {
    // The logo's acid wash, kept faint: pink from the top left, purple across the top, a little
    // of the accent from the bottom right.
    float w = max.x - min.x;
    float h = max.y - min.y;
    dl->AddRectFilledMultiColor(min, ImVec2(max.x, min.y + h * 0.55f),
                                ToU32(kBrandPink, 0.11f), ToU32(kBrandCyan, 0.07f),
                                ToU32(kBrandCyan, 0.0f), ToU32(kBrandPink, 0.0f));
    dl->AddRectFilledMultiColor(ImVec2(min.x, min.y + h * 0.5f), max,
                                ToU32(kBrandPurple, 0.0f), ToU32(kAccent, 0.0f),
                                ToU32(kAccent, 0.07f), ToU32(kBrandPurple, 0.06f));
    (void)w;
  }
  if (!HasLiveBackground() && pattern == INTERFACE_PATTERN_GLOW) {
    // A soft wash of the accent from the top, fading out by a third of the way down.
    float h = (max.y - min.y) * 0.45f;
    dl->AddRectFilledMultiColor(min,
                                ImVec2(max.x, min.y + h),
                                ToU32(kAccent, 0.075f),
                                ToU32(kHighlight, 0.04f),
                                ToU32(kAccent, 0.0f),
                                ToU32(kAccent, 0.0f));
  }
  const ImVec2 fb = ImGui::GetIO().DisplayFramebufferScale;
  auto snap_x = [&](float v) { return std::round(v * fb.x) / fb.x; };
  auto snap_y = [&](float v) { return std::round(v * fb.y) / fb.y; };
  if (!HasLiveBackground() &&
      (pattern == INTERFACE_PATTERN_DOTS || pattern == INTERFACE_PATTERN_GLOW)) {
    float spacing = std::round(ImGui::GetFontSize() * 1.6f);
    // Halftone: dots grow toward the bottom right, like the logo's.
    float px = 1.0f / std::max(0.5f, fb.x);
    ImU32 color = ToU32(kWhite, 0.05f);
    float span = (max.x - min.x) + (max.y - min.y);
    for (float y = min.y + spacing * 0.5f; y < max.y; y += spacing) {
      for (float x = min.x + spacing * 0.5f; x < max.x; x += spacing) {
        float t = ((x - min.x) + (y - min.y)) / span;
        float dot = px * std::max(1.0f, std::round(fb.x * (1.0f + 2.6f * t * t)));
        float sx = snap_x(x - dot * 0.5f);
        float sy = snap_y(y - dot * 0.5f);
        dl->AddRectFilled(ImVec2(sx, sy), ImVec2(sx + dot, sy + dot), color, dot * 0.5f);
      }
    }
  } else if (pattern == INTERFACE_PATTERN_GRID) {
    float spacing = std::round(ImGui::GetFontSize() * 3.2f);
    ImU32 color = ToU32(kWhite, 0.028f);
    float line = 1.0f / std::max(0.5f, fb.x);
    for (float x = min.x + spacing; x < max.x; x += spacing) {
      float sx = snap_x(x);
      dl->AddRectFilled(ImVec2(sx, min.y), ImVec2(sx + line, max.y), color);
    }
    for (float y = min.y + spacing; y < max.y; y += spacing) {
      float sy = snap_y(y);
      dl->AddRectFilled(ImVec2(min.x, sy), ImVec2(max.x, sy + line), color);
    }
  }
}

bool PlayButton(const char* id, const std::string& label, const ImVec2& size_in) {
  ImVec2 size(std::round(size_in.x), std::round(size_in.y));
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::PushID(id);
  bool clicked = ImGui::InvisibleButton("##PlayButton", size);
  testing::LabelLastItem(label);
  bool hovered = ImGui::IsItemHovered();
  bool held = ImGui::IsItemActive();
  float h = Animate(ImGui::GetID("hover"), hovered ? 1.0f : 0.0f, 16.0f);
  ImGui::PopID();
  if (hovered) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 max(pos.x + size.x, pos.y + size.y);
  float cut = ChamferCut(size.y) * 1.2f;
  // A glow in the accent that brightens on hover.
  for (int i = 1; i <= 3; ++i) {
    float grow = i * 2.5f;
    ChamferRect(dl, ImVec2(pos.x - grow, pos.y - grow), ImVec2(max.x + grow, max.y + grow),
                ToU32(kAccent, (0.06f + 0.08f * h) / i), cut + grow * 0.6f, kCutButton, 2.0f);
  }
  ImVec4 fill = held ? kPrimaryActive : Mix(kPrimary, kPrimaryHover, h);
  float edge = held ? 1.0f : std::round(ImGui::GetFontSize() * (0.2f + 0.08f * h));
  ChamferRectFilled(dl, ImVec2(pos.x + edge, pos.y + edge), ImVec2(max.x + edge, max.y + edge),
                    ToU32(kHighlight), cut, kCutButton);
  ChamferRectFilled(dl, pos, max, ToU32(fill), cut, kCutButton);
  // Diagonal sheen across the face.
  dl->AddRectFilledMultiColor(ImVec2(pos.x + cut, pos.y + 1), ImVec2(max.x - 1, pos.y + size.y * 0.5f),
                              ToU32(kWhite, 0.14f), ToU32(kWhite, 0.04f), ToU32(kWhite, 0.0f),
                              ToU32(kWhite, 0.0f));
  float font_size = std::round(ImGui::GetFontSize() * 1.1f);
  std::string text = Upper(label);
  float icon_w;
  {
    auto font = Fonts().UseSize(font_size);
    icon_w = ImGui::CalcTextSize(icons::kPlayArrow).x;
  }
  float gap = std::round(font_size * 0.3f);
  float text_w = TrackedTextWidth(text, font_size, 0.08f);
  float x = std::round(pos.x + (size.x - icon_w - gap - text_w) * 0.5f);
  float y = std::round(pos.y + (size.y - font_size) * 0.5f);
  {
    auto font = Fonts().UseSize(font_size);
    dl->AddText(ImVec2(x, y + 1), ToU32(kOnPrimary), icons::kPlayArrow);
  }
  DrawTrackedText(dl, ImVec2(x + icon_w + gap, y - std::round(font_size * 0.04f)), text,
                  ToU32(kOnPrimary), font_size, 0.08f);
  return clicked;
}

// ---------------------------------------------------------------------------------------------
// Shapes.

float ChamferCut(float height) {
  return std::round(std::min(height * 0.3f, 16.0f) * std::min(RoundingScale(), 1.6f));
}

namespace {

int ChamferPoints(const ImVec2& a, const ImVec2& b, float cut, int corners, ImVec2* out) {
  cut = std::max(0.0f, std::min(cut, std::min(b.x - a.x, b.y - a.y) * 0.5f));
  int n = 0;
  auto corner = [&](bool on, ImVec2 p, ImVec2 first, ImVec2 second) {
    if (on && cut > 0.5f) {
      out[n++] = first;
      out[n++] = second;
    } else {
      out[n++] = p;
    }
  };
  // Clockwise from the top left (screen space).
  corner(corners & kCutTopLeft, a, ImVec2(a.x, a.y + cut), ImVec2(a.x + cut, a.y));
  corner(corners & kCutTopRight, ImVec2(b.x, a.y), ImVec2(b.x - cut, a.y), ImVec2(b.x, a.y + cut));
  corner(corners & kCutBottomRight, b, ImVec2(b.x, b.y - cut), ImVec2(b.x - cut, b.y));
  corner(corners & kCutBottomLeft, ImVec2(a.x, b.y), ImVec2(a.x + cut, b.y), ImVec2(a.x, b.y - cut));
  return n;
}

}  // namespace

void ChamferRectFilled(ImDrawList* dl,
                       const ImVec2& min,
                       const ImVec2& max,
                       ImU32 color,
                       float cut,
                       int corners) {
  if (cut <= 0.5f || corners == 0) {
    dl->AddRectFilled(min, max, color);
    return;
  }
  ImVec2 points[8];
  int n = ChamferPoints(min, max, cut, corners, points);
  dl->AddConvexPolyFilled(points, n, color);
}

void ChamferRect(ImDrawList* dl,
                 const ImVec2& min,
                 const ImVec2& max,
                 ImU32 color,
                 float cut,
                 int corners,
                 float thickness) {
  float inset = thickness * 0.5f;
  ImVec2 a(min.x + inset, min.y + inset);
  ImVec2 b(max.x - inset, max.y - inset);
  if (cut <= 0.5f || corners == 0) {
    dl->AddRect(a, b, color, 0, 0, thickness);
    return;
  }
  ImVec2 points[8];
  int n = ChamferPoints(a, b, std::max(0.0f, cut - inset * 0.4f), corners, points);
  dl->AddPolyline(points, n, color, ImDrawFlags_Closed, thickness);
}

void GlassPanel(ImDrawList* dl, const ImVec2& min, const ImVec2& max, float strength, int corners) {
  float h = max.y - min.y;
  float cut = ChamferCut(std::min(h, 64.0f));
  bool live = HasLiveBackground();
  // Over the live background the glass is a darker, cooler pane; on a flat background it is the
  // tone's surface colour.
  ImVec4 base = live ? Mix(kBrandInk, kSurface, 0.35f) : kSurface;
  float alpha = live ? std::clamp(0.58f * strength, 0.0f, 0.95f) : 1.0f;
  ChamferRectFilled(dl, min, max, ToU32(base, alpha), cut, corners);
  // Light catching the top of the pane.
  float sheen_h = std::min(h * 0.5f, std::round(ImGui::GetFontSize() * 3.0f));
  dl->AddRectFilledMultiColor(ImVec2(min.x + ((corners & kCutTopLeft) ? cut : 0), min.y),
                              ImVec2(max.x - ((corners & kCutTopRight) ? cut : 0), min.y + sheen_h),
                              ToU32(kWhite, 0.045f * strength), ToU32(kWhite, 0.045f * strength),
                              ToU32(kWhite, 0.0f), ToU32(kWhite, 0.0f));
  ChamferRect(dl, min, max, ToU32(kWhite, 0.085f + 0.03f * strength), cut, corners);
  dl->AddLine(ImVec2(min.x + ((corners & kCutTopLeft) ? cut : 1), min.y + 0.5f),
              ImVec2(max.x - ((corners & kCutTopRight) ? cut : 1), min.y + 0.5f),
              ToU32(kWhite, 0.14f * strength));
  // An accent notch along the cut corner.
  if ((corners & kCutBottomRight) && cut > 3) {
    dl->AddLine(ImVec2(max.x - cut - 0.5f, max.y - 1.5f), ImVec2(max.x - 1.5f, max.y - cut - 0.5f),
                ToU32(kAccent, 0.75f * std::min(strength, 1.0f)), 2.0f);
  }
}

void BrandTick(ImDrawList* dl, const ImVec2& pos, float width, float height) {
  BrandStrip(dl, pos, ImVec2(pos.x + width, pos.y + height), 1.0f);
}

float TrackedTextWidth(const std::string& text, float size, float tracking) {
  ImFont* font = Fonts().display_font();
  float width = 0;
  int count = 0;
  const char* p = text.c_str();
  const char* end = p + text.size();
  while (p < end) {
    unsigned int c = 0;
    int len = ImTextCharFromUtf8(&c, p, end);
    if (len <= 0) {
      break;
    }
    width += font->CalcTextSizeA(size, FLT_MAX, 0, p, p + len).x;
    p += len;
    ++count;
  }
  return std::round(width + std::max(0, count - 1) * size * tracking);
}

void DrawTrackedText(ImDrawList* dl,
                     const ImVec2& pos,
                     const std::string& text,
                     ImU32 color,
                     float size,
                     float tracking,
                     ImFont* font) {
  if (font == nullptr) {
    font = Fonts().display_font();
  }
  float x = pos.x;
  const char* p = text.c_str();
  const char* end = p + text.size();
  while (p < end) {
    unsigned int c = 0;
    int len = ImTextCharFromUtf8(&c, p, end);
    if (len <= 0) {
      break;
    }
    dl->AddText(font, size, ImVec2(std::round(x), pos.y), color, p, p + len);
    x += font->CalcTextSizeA(size, FLT_MAX, 0, p, p + len).x + size * tracking;
    p += len;
  }
}

namespace {
bool RailItem(const char* icon,
              const std::string& label,
              bool selected,
              bool collapsed,
              const std::string& tooltip,
              bool compact,
              const ImVec4* tint);
}  // namespace

bool RailNavItem(const char* icon,
                 const std::string& label,
                 bool selected,
                 bool collapsed,
                 const std::string& tooltip) {
  return RailItem(icon, label, selected, collapsed, tooltip, false, nullptr);
}

bool RailAction(const char* icon,
                const std::string& label,
                bool collapsed,
                const std::string& tooltip,
                const ImVec4* tint) {
  return RailItem(icon, label, false, collapsed, tooltip, true, tint);
}

namespace {
bool RailItem(const char* icon,
              const std::string& label,
              bool selected,
              bool collapsed,
              const std::string& tooltip,
              bool compact,
              const ImVec4* tint) {
  float font = ImGui::GetFontSize();
  float height = std::round(font * (compact ? 1.9f : 2.25f));
  float width = ImGui::GetContentRegionAvail().x;
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::PushID(label.c_str());
  bool clicked = ImGui::InvisibleButton("##Rail", ImVec2(width, height));
  testing::LabelLastItem(label);
  bool hovered = ImGui::IsItemHovered();
  bool held = ImGui::IsItemActive();
  ImGuiID anim = ImGui::GetID("anim");
  ImGui::PopID();
  if (hovered) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }
  float t = Animate(anim, selected ? 1.0f : 0.0f, 16.0f);
  float hv = Animate(anim + 1, hovered ? 1.0f : 0.0f, 20.0f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 max(pos.x + width, pos.y + height);
  if (t > 0.01f) {
    dl->AddRectFilledMultiColor(pos, max, ToU32(kAccent, 0.20f * t), ToU32(kAccent, 0.0f),
                                ToU32(kAccent, 0.0f), ToU32(kAccent, 0.20f * t));
    dl->AddRectFilled(pos, ImVec2(pos.x + 4, max.y), ToU32(kAccent, t));
  }
  if (hv > 0.01f && !selected) {
    dl->AddRectFilledMultiColor(pos, max, ToU32(kWhite, (held ? 0.10f : 0.07f) * hv),
                                ToU32(kWhite, 0.0f), ToU32(kWhite, 0.0f),
                                ToU32(kWhite, (held ? 0.10f : 0.07f) * hv));
  }
  ImVec4 text = Mix(Mix(tint != nullptr ? *tint : kTextMuted, kText, hv), kText, t);
  float pad = std::round(font * 1.0f) + 4 * t + 3 * hv * (1 - t);
  float icon_size = std::round(font * (compact ? 0.98f : 1.05f));
  float label_size = std::round(font * (compact ? 0.9f : 1.02f));
  if (icon != nullptr && icon[0] != 0) {
    auto f = Fonts().UseSize(icon_size);
    ImVec2 is = ImGui::CalcTextSize(icon);
    float ix = collapsed ? pos.x + (width - is.x) * 0.5f + 2 * t : pos.x + pad;
    dl->AddText(ImVec2(std::round(ix), std::round(pos.y + (height - is.y) * 0.5f + 1)),
                ToU32(Mix(text, kAccent, t)), icon);
    pad += is.x + std::round(font * 0.7f);
  }
  if (!collapsed) {
    DrawTrackedText(dl,
                    ImVec2(std::round(pos.x + pad), std::round(pos.y + (height - label_size) * 0.5f)),
                    Upper(label), ToU32(text), label_size, 0.05f);
  }
  if (!tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
    ImGui::SetTooltip("%s", tooltip.c_str());
  }
  return clicked;
}
}  // namespace

void Hairline(float alpha) {
  ImVec2 pos = ImGui::GetCursorScreenPos();
  float w = ImGui::GetContentRegionAvail().x;
  ImGui::GetWindowDrawList()->AddRectFilled(
      pos, ImVec2(pos.x + w, pos.y + 1), ToU32(kWhite, alpha));
  ImGui::Dummy(ImVec2(w, 1));
}

}  // namespace aim::ui
