#pragma once

#include <string>
#include <utility>
#include <vector>

#include "imgui.h"

namespace aim {
class InterfaceSettings;
}

// The gyar design system: color tokens, the ImGui theme and a small set of widgets that
// every screen shares so the app reads as one product.
namespace aim::ui {

namespace color {

// The tokens are set from the user's interface settings (see ApplyInterfaceSettings), so read
// them at draw time rather than copying them into statics.

// Surfaces, darkest to lightest.
inline ImVec4 kAppBg = ImVec4(0.039f, 0.027f, 0.063f, 1.0f);        // #0A0710
inline ImVec4 kChrome = ImVec4(0.059f, 0.039f, 0.102f, 1.0f);       // #0F0A1A
inline ImVec4 kSidebarBg = kChrome;
inline ImVec4 kSurface = ImVec4(0.086f, 0.063f, 0.145f, 1.0f);      // #161025
inline ImVec4 kSurfaceHigh = ImVec4(0.129f, 0.094f, 0.220f, 1.0f);  // #211838

// Text. Brighter than on a flat background: it sits on frosted glass over a live scene.
inline ImVec4 kText = ImVec4(0.965f, 0.953f, 0.984f, 1.0f);       // #F6F3FB
inline ImVec4 kTextMuted = ImVec4(0.722f, 0.698f, 0.788f, 1.0f);  // #B8B2C9
inline ImVec4 kTextFaint = ImVec4(0.537f, 0.510f, 0.627f, 1.0f);  // #8982A0

// Accent: what you can act on, selection and charts.
inline ImVec4 kAccent = ImVec4(0.776f, 1.0f, 0.0f, 1.0f);            // #C6FF00
inline ImVec4 kAccentSoft = ImVec4(0.494f, 0.882f, 0.839f, 1.0f);    // lighter accent, for text
inline ImVec4 kPrimary = kAccent;                                    // accent filled buttons
inline ImVec4 kPrimaryHover = kAccentSoft;
inline ImVec4 kPrimaryActive = kAccent;
inline ImVec4 kOnPrimary = ImVec4(0.024f, 0.125f, 0.114f, 1.0f);     // text on kPrimary

// Personal bests, stars and other highlights.
inline ImVec4 kHighlight = ImVec4(1.0f, 0.180f, 0.576f, 1.0f);    // #FF2E93
inline ImVec4 kStar = kHighlight;

// Status.
inline ImVec4 kSuccess = ImVec4(0.239f, 1.0f, 0.690f, 1.0f);    // #3DFFB0
inline ImVec4 kWarning = ImVec4(1.0f, 0.902f, 0.0f, 1.0f);      // #FFE600
inline ImVec4 kDanger = ImVec4(1.0f, 0.290f, 0.380f, 1.0f);     // #FF4A61

inline constexpr ImVec4 kWhite = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);

// The gyar logo's colours, for brand touches that do not follow the user's accent.
inline constexpr ImVec4 kBrandPink = ImVec4(1.0f, 0.180f, 0.576f, 1.0f);    // #FF2E93
inline constexpr ImVec4 kBrandPurple = ImVec4(0.420f, 0.169f, 1.0f, 1.0f);  // #6B2BFF
inline constexpr ImVec4 kBrandCyan = ImVec4(0.0f, 0.941f, 1.0f, 1.0f);      // #00F0FF
inline constexpr ImVec4 kBrandLime = ImVec4(0.776f, 1.0f, 0.0f, 1.0f);      // #C6FF00
inline constexpr ImVec4 kBrandYellow = ImVec4(1.0f, 0.902f, 0.0f, 1.0f);    // #FFE600
inline constexpr ImVec4 kBrandInk = ImVec4(0.039f, 0.027f, 0.063f, 1.0f);   // #0A0710

}  // namespace color

// Shared metrics.
float SidebarWidth(bool collapsed);
float PageGutter();

ImU32 ToU32(const ImVec4& color, float alpha = 1.0f);
ImVec4 WithAlpha(const ImVec4& color, float alpha);

// Installs the gyar ImGui theme with the default look.
void ApplyStyle();

// Sets the colour tokens and the ImGui style from the user's interface settings. Cheap to call
// every frame: does nothing unless the settings changed.
void ApplyInterfaceSettings(const InterfaceSettings& settings);
const InterfaceSettings& GetInterfaceSettings();

// Corner rounding for cards and frames, scaled by the user's rounding setting.
float CardRounding();
float FrameRounding();

// The accent ring around the selected tile or card. Drawn just inside min..max, so a tile at the
// edge of a scrolling panel never has it cut off.
void SelectionOutline(ImDrawList* dl, const ImVec2& min, const ImVec2& max, float rounding);

// On/off switch, the one control for every yes/no setting. Takes a frame's height, so it lines
// up with inputs and frame-aligned text. Text after "##" in the label is only an id.
bool Toggle(const char* label, bool* value);

// Slider with a thin track and a round handle; the value is written to its right, so the handle
// never covers it. width is the whole control (track and value). Returns true while the value
// changes.
bool Slider(const char* id, float* value, float min, float max, const char* format, float width);

// The round check in the top right corner of the selected (or in use) tile.
void SelectedBadge(ImDrawList* dl, const ImVec2& tile_min, const ImVec2& tile_max);

// Accent presets offered in the interface settings, as name and hex.
const std::vector<std::pair<const char*, const char*>>& AccentPresets();

// Filled accent button for the one primary action on a surface.
bool PrimaryButton(const std::string& label, const ImVec2& size = ImVec2(0, 0));
// A horizontal strip in the logo's colours (pink, purple, cyan, lime).
void BrandStrip(ImDrawList* dl, const ImVec2& min, const ImVec2& max, float alpha = 1.0f);
// Transparent button that only shows a background on hover.
bool GhostButton(const std::string& label, const ImVec2& size = ImVec2(0, 0));
// Square icon button with a hover background. Uses the current font.
bool IconButton(const char* icon, const char* tooltip = nullptr, bool active = false);

// Sidebar navigation row. Returns true when clicked.
bool NavItem(const char* icon,
             const std::string& label,
             bool selected,
             bool collapsed,
             const std::string& shortcut = "",
             bool enabled = true,
             const std::string& disabled_reason = "");

// Small muted heading above a group of items.
void SectionLabel(const std::string& text);

// Page title with an optional muted subtitle under it.
void PageTitle(const std::string& title, const std::string& subtitle = "");

// Pill shaped segmented control. Returns true if the selection changed.
bool SegmentedControl(const char* id, int* selected_index, const std::vector<std::string>& labels);

template <typename T>
bool SegmentedControl(const char* id,
                      T* value,
                      const std::vector<std::pair<T, std::string>>& options) {
  std::vector<std::string> labels;
  int index = 0;
  for (int i = 0; i < (int)options.size(); ++i) {
    labels.push_back(options[i].second);
    if (options[i].first == *value) {
      index = i;
    }
  }
  if (SegmentedControl(id, &index, labels)) {
    *value = options[index].first;
    return true;
  }
  return false;
}

// Full width two line list row: a title with a muted detail line under it and optional trailing
// icons. Returns true when clicked.
bool ListRow(const char* id,
             const std::string& title,
             const std::string& detail,
             bool selected,
             const std::string& trailing = "");

// Search input with a leading search icon and an inline clear button.
bool SearchField(const char* id, const std::string& hint, std::string* text, float width = -1);

// Shortens text so it fits in max_width using the current font by replacing the middle with an
// ellipsis, keeping the start and the more distinctive end. Cuts on UTF-8 character boundaries.
std::string Ellipsize(const std::string& text, float max_width);

// Small rounded label, e.g. a scenario type. Plain tags are for secondary facts, e.g. "60s".
void Tag(const std::string& text, bool plain = false);

// A number with a small caption above it. Returns true when clicked if clickable.
bool StatTile(const char* id,
              const std::string& caption,
              const std::string& value,
              const std::string& detail = "",
              bool clickable = false);

// Keyboard key hint, e.g. "Esc".
void KeyCap(const std::string& text);

// Text in a muted color.
void MutedText(const std::string& text);

// Platform specific modifier key name ("Cmd" on macOS, "Ctrl" elsewhere).
const char* PrimaryModifierName();

// Begin/End a card: a rounded surface with padding that groups related content.
bool BeginCard(const char* id, const ImVec2& size = ImVec2(0, 0));
void EndCard();

// ---------------------------------------------------------------------------------------------
// Overhaul components.

// Small uppercase text with wide letter spacing, for metadata and section captions.
void Caption(const std::string& text, const ImVec4& color = color::kTextFaint, float size = 0);
// Width Caption would take.
float CaptionWidth(const std::string& text, float size = 0);
// Draws a caption at a position without moving the cursor.
void DrawCaption(ImDrawList* draw_list,
                 const ImVec2& pos,
                 const std::string& text,
                 ImU32 color,
                 float size = 0);

// A heading for a section of a page, with an optional action on the right ("See all").
// Returns true when the action is clicked.
bool SectionHeader(const std::string& title, const std::string& action = "");

// Tab in the top navigation bar: a label with an accent underline when selected.
bool TopNavTab(const char* icon, const std::string& label, bool selected, float height);

// Circular badge with an icon in the middle, drawn at the cursor.
void IconBadge(const char* icon, float diameter, const ImVec4& tint);
void DrawIconBadge(ImDrawList* draw_list,
                   const ImVec2& center,
                   const char* icon,
                   float diameter,
                   const ImVec4& tint);

// A rounded surface with its own hover and click handling, for bento tiles and cards. Content is
// drawn between BeginTile and EndTile with the cursor starting at the padded top left; widgets
// inside still work. EndTile leaves the cursor after the tile.
struct TileState {
  bool hovered = false;
  bool clicked = false;
  bool right_clicked = false;
  bool double_clicked = false;
  ImVec2 min;
  ImVec2 max;
};
TileState BeginTile(const char* id,
                    const ImVec2& size,
                    bool selected = false,
                    float padding = -1,
                    bool interactive = true);
void EndTile();

// Thin rounded progress bar.
void ProgressBar(float fraction, const ImVec2& size, const ImVec4& color = color::kAccent);

// Small line chart with a soft fill under it. Values are scaled to fit.
void Sparkline(const std::vector<float>& values,
               const ImVec2& size,
               const ImVec4& color = color::kAccent);

// Selectable rounded chip, e.g. a filter. Returns true when clicked.
bool Chip(const std::string& label, bool selected, const char* icon = nullptr);

// Large number in the display style with a caption over it.
void BigStat(const std::string& caption,
             const std::string& value,
             const std::string& detail = "",
             const ImVec4& value_color = color::kText);

// Fills a rect with the app backdrop: over the live background (see DrawLiveBackground) only the
// pattern is added; without it, the tone and the pattern.
void DrawBackdrop(ImDrawList* draw_list, const ImVec2& min, const ImVec2& max);

// The live background of every menu: a scenario playing behind frosted glass (MenuBackdrop) and
// the tint that keeps text readable on it. Call once per UI frame, after NewFrame. Returns false
// when there is none (a plain background is drawn instead).
bool DrawLiveBackground();
// Whether this frame's menus are drawn over the live background.
bool HasLiveBackground();

// ---------------------------------------------------------------------------------------------
// Shapes. gyar's surfaces have diagonally cut corners: buttons the top left and bottom right,
// panels and tiles only the bottom right (so a picture along their top edge is never clipped).

enum ChamferCorners : int {
  kCutTopLeft = 1,
  kCutTopRight = 2,
  kCutBottomRight = 4,
  kCutBottomLeft = 8,
  kCutButton = kCutTopLeft | kCutBottomRight,
  kCutPanel = kCutBottomRight,
};
// Size of a corner cut for something this tall (scaled by the rounding setting; 0 = square).
float ChamferCut(float height);
void ChamferRectFilled(ImDrawList* draw_list,
                       const ImVec2& min,
                       const ImVec2& max,
                       ImU32 color,
                       float cut,
                       int corners = kCutPanel);
void ChamferRect(ImDrawList* draw_list,
                 const ImVec2& min,
                 const ImVec2& max,
                 ImU32 color,
                 float cut,
                 int corners = kCutPanel,
                 float thickness = 1.0f);
// A frosted glass panel: a translucent fill, a lit top edge and a hairline border.
void GlassPanel(ImDrawList* draw_list,
                const ImVec2& min,
                const ImVec2& max,
                float strength = 1.0f,
                int corners = kCutPanel);

// Navigation in the left rail: a big uppercase label with an accent bar and a wash when selected.
// Collapsed, only the icon shows, centred.
bool RailNavItem(const char* icon,
                 const std::string& label,
                 bool selected,
                 bool collapsed = false,
                 const std::string& tooltip = "");

// A smaller rail row for actions under the pages (tools, settings, quit). tint colours the label.
bool RailAction(const char* icon,
                const std::string& label,
                bool collapsed = false,
                const std::string& tooltip = "",
                const ImVec4* tint = nullptr);

// The heading of a page, the same on every screen: the title in big uppercase, and under it the
// logo's colours as a short bar with the subtitle beside it. Drawn at pos; returns its height.
// The title is clipped to title_width and the subtitle shortened to subtitle_width (0 = no limit).
float DrawPageHeading(ImDrawList* draw_list,
                      const ImVec2& pos,
                      const std::string& title,
                      const std::string& subtitle,
                      float title_width = 0,
                      float subtitle_width = 0);

// Dims the whole window a little more, behind the content of screens that are a single working
// surface (editors, tools) instead of panels, so their text reads over the live background.
void DrawFocusScrim();

// The short logo gradient bar under page titles.
void BrandTick(ImDrawList* draw_list, const ImVec2& pos, float width, float height = 3);

// Uppercase text with letter spacing, at the cursor (or drawn at pos) in the display weight.
float TrackedTextWidth(const std::string& text, float size, float tracking = 0.04f);
void DrawTrackedText(ImDrawList* draw_list,
                     const ImVec2& pos,
                     const std::string& text,
                     ImU32 color,
                     float size,
                     float tracking = 0.04f,
                     ImFont* font = nullptr);

// The big accent button used for Play. Shows the icon and label centered.
bool PlayButton(const char* id, const std::string& label, const ImVec2& size);

// Thin horizontal hairline across the available width.
void Hairline(float alpha = 0.07f);

// Gentle 0..1 animation toward target, keyed by id (instant when reduce motion is on).
float Animate(ImGuiID id, float target, float speed = 12.0f);

// Colour helpers.
ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t);
ImVec4 Lighten(const ImVec4& c, float amount);

}  // namespace aim::ui
