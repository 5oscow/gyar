#include "create_page.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "aim/common/util.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/resource_name.h"
#include "aim/core/application.h"
#include "aim/core/bundle_manager.h"
#include "aim/core/font_manager.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/scenario/scenario_details.h"
#include "aim/scenario/scenario_overrides.h"
#include "aim/ui/editor/scenario_editor_common.h"
#include "aim/ui/editor/scenario_editor_screen.h"
#include "aim/ui/scenario_preview.h"
#include "aim/ui/ui_app.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"

namespace aim {
namespace {

using namespace ui::color;

float Font() {
  return ImGui::GetFontSize();
}

FontManager& Fonts() {
  return GetUiApp().font_manager();
}

// How each kind of movement is described to people building a scenario, in the order shown.
struct MotionInfo {
  ScenarioDef::TypeCase type;
  const char* title;
  const char* description;
  const char* icon;
  bool moves;
};

const std::vector<MotionInfo>& Motions() {
  static const std::vector<MotionInfo> motions = {
      {ScenarioDef::kStaticDef, "Static", "Targets appear on the wall and wait to be shot.",
       icons::kGridView, false},
      {ScenarioDef::kLinearDef, "Linear", "Targets glide in straight lines and rebound off the edges.",
       icons::kTimeline, true},
      {ScenarioDef::kStrafeDef, "Strafe",
       "Side to side strafes with sudden changes of direction, like a player.", icons::kSwapHoriz,
       true},
      {ScenarioDef::kAngleStrafeDef, "Angle strafe",
       "Strafes that also change up or down each time they turn.", icons::kCallSplit, true},
      {ScenarioDef::kBounceDef, "Bounce",
       "Targets hop under gravity while strafing, like jumping players.", icons::kSportsVolleyball,
       true},
      {ScenarioDef::kWallWanderDef, "Wander", "Targets drift around the wall on smooth curving paths.",
       icons::kGesture, true},
      {ScenarioDef::kWallArcDef, "Arc", "Targets leap across the wall in arcs.", icons::kNorthEast,
       true},
      {ScenarioDef::kSineDef, "Wave", "Targets ride a wave across the wall.", icons::kWaves, true},
      {ScenarioDef::kCircleDef, "Orbit", "A target circles around a point.", icons::kDonutLarge,
       true},
      {ScenarioDef::kBarrelDef, "Barrel",
       "Targets ricochet around a ring, turning back towards the middle.", icons::kBlurCircular,
       true},
      {ScenarioDef::kCenteringDef, "Centering",
       "A target slides back and forth along a line: keep it centred.", icons::kCenterFocusStrong,
       true},
      {ScenarioDef::kWaypointDef, "Waypoints", "Targets travel from point to point across the wall.",
       icons::kRoute, true},
  };
  return motions;
}

const MotionInfo* FindMotion(ScenarioDef::TypeCase type) {
  for (const MotionInfo& m : Motions()) {
    if (m.type == type) {
      return &m;
    }
  }
  return nullptr;
}

int MotionOrder(ScenarioDef::TypeCase type) {
  const auto& motions = Motions();
  for (int i = 0; i < (int)motions.size(); ++i) {
    if (motions[i].type == type) {
      return i;
    }
  }
  return 1000;
}

struct ShotInfo {
  ShotType::TypeCase type;
  const char* label;
  const char* description;
  // Which filter chip it falls under.
  int family;
};

enum Family { kAll = 0, kClick = 1, kTracking = 2, kSwitching = 3, kMore = 4 };

const std::vector<ShotInfo>& Shots() {
  static const std::vector<ShotInfo> shots = {
      {ShotType::kClickSingle, "Click", "One click kills a target.", kClick},
      {ShotType::kTrackingInvincible, "Tracking",
       "Hold your crosshair on the target. Your score is time on target.", kTracking},
      {ShotType::kTrackingKill, "Switching",
       "Targets have health: track each one down, then switch to the next.", kSwitching},
      {ShotType::kClickMulti, "Multi click", "Each target takes several clicks.", kClick},
      {ShotType::kPoke, "Poke", "Rest your crosshair on a target for a moment to kill it.", kMore},
      {ShotType::kPokeInstant, "Instant poke", "Touching a target with your crosshair kills it.",
       kMore},
      {ShotType::kTrackingProximity, "Proximity",
       "Track one target. The closer to its centre, the more you score.", kMore},
  };
  return shots;
}

const ShotInfo* FindShot(ShotType::TypeCase type) {
  for (const ShotInfo& s : Shots()) {
    if (s.type == type) {
      return &s;
    }
  }
  return nullptr;
}

int ShotOrder(ShotType::TypeCase type) {
  const auto& shots = Shots();
  for (int i = 0; i < (int)shots.size(); ++i) {
    if (shots[i].type == type) {
      return i;
    }
  }
  return 1000;
}

// A kind of scenario to start from: a movement and a way of shooting, with the shortest named
// built in scenario of that kind as its example.
struct Template {
  ScenarioDef::TypeCase type = ScenarioDef::TYPE_NOT_SET;
  ShotType::TypeCase shot = ShotType::TYPE_NOT_SET;
  std::string scenario;
  int score = 1 << 30;
  int count = 0;
};

std::string TemplateTitle(const Template& t) {
  const MotionInfo* m = FindMotion(t.type);
  return m != nullptr ? m->title : "Scenario";
}

std::string ShotLabel(ShotType::TypeCase shot) {
  const ShotInfo* s = FindShot(shot);
  return s != nullptr ? s->label : "";
}

std::string FormatScore(double score) {
  // The same rule as every other score in the app (see MaybeIntToString), so one score never
  // reads as two different numbers on the same screen.
  return MaybeIntToString((float)score, std::abs(score) >= 10000 ? 0 : 1);
}

// Up to max_lines lines of text no wider than width, the last one ellipsized if it doesn't fit.
std::vector<std::string> WrapLines(const std::string& text, float width, int max_lines) {
  std::vector<std::string> lines;
  std::string line;
  size_t i = 0;
  while (i < text.size()) {
    size_t space = text.find(' ', i);
    std::string word = text.substr(i, space == std::string::npos ? std::string::npos : space - i);
    i = space == std::string::npos ? text.size() : space + 1;
    std::string candidate = line.empty() ? word : line + " " + word;
    if (!line.empty() && ImGui::CalcTextSize(candidate.c_str()).x > width) {
      if ((int)lines.size() + 1 == max_lines) {
        lines.push_back(ui::Ellipsize(candidate + (i < text.size() ? " " + text.substr(i) : ""),
                                      width));
        return lines;
      }
      lines.push_back(line);
      line = word;
    } else {
      line = candidate;
    }
  }
  if (!line.empty()) {
    lines.push_back(ui::Ellipsize(line, width));
  }
  return lines;
}

std::string Trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t");
  if (a == std::string::npos) {
    return "";
  }
  size_t b = s.find_last_not_of(" \t");
  return s.substr(a, b - a + 1);
}

// The multiplier an override field holds (unset means 1).
float Mult(float v) {
  return v > 0 ? v : 1.0f;
}

bool Slider(const char* id, float* value, float min, float max, const char* format, float width) {
  return ui::Slider(id, value, min, max, format, width);
}

void FieldLabel(const std::string& label, const std::string& value = "") {
  ImGui::Dummy(ImVec2(0, std::round(Font() * 0.35f)));
  float x = ImGui::GetCursorPosX();
  float avail = ImGui::GetContentRegionAvail().x;
  {
    auto f = Fonts().UseSemiBold();
    ImGui::TextUnformatted(label.c_str());
  }
  if (!value.empty()) {
    ImGui::SameLine();
    float w = ImGui::CalcTextSize(value.c_str()).x;
    ImGui::SetCursorPosX(x + avail - w);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kAccentSoft));
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopStyleColor();
  }
}

// A round button drawn over a picture (no layout); returns true when clicked.
bool OverlayButton(ImDrawList* dl,
                   const ImVec2& center,
                   float radius,
                   const char* icon,
                   bool primary,
                   const char* tooltip) {
  bool hovered = ImGui::IsMouseHoveringRect(ImVec2(center.x - radius, center.y - radius),
                                            ImVec2(center.x + radius, center.y + radius)) &&
                 ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
  ImVec4 fill = primary ? kPrimary : kAppBg;
  float alpha = primary ? (hovered ? 1.0f : 0.92f) : (hovered ? 0.95f : 0.78f);
  dl->AddCircleFilled(ImVec2(center.x, center.y + 1), radius, IM_COL32(0, 0, 0, 70), 32);
  dl->AddCircleFilled(center, radius + (hovered ? 1.0f : 0.0f), ui::ToU32(fill, alpha), 32);
  if (!primary) {
    dl->AddCircle(center, radius, ui::ToU32(kWhite, hovered ? 0.25f : 0.12f), 32);
  }
  ImVec2 ts = ImGui::CalcTextSize(icon);
  dl->AddText(ImVec2(std::round(center.x - ts.x * 0.5f), std::round(center.y - ts.y * 0.5f)),
              ui::ToU32(primary ? kOnPrimary : kText), icon);
  if (hovered) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (tooltip != nullptr) {
      ImGui::SetTooltip("%s", tooltip);
    }
  }
  return hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
}

// ---------------------------------------------------------------------------------------------

class CreatePageImpl : public CreatePage {
 public:
  void Draw() override {
    ImGui::IdGuard cid("CreatePage");
    Scan();
    RefreshUserScenarios();

    float font = Font();
    float avail = ImGui::GetContentRegionAvail().x;
    float gutter = ui::PageGutter();
    float panel_w = std::round(std::clamp(avail * 0.33f, font * 23, font * 30));
    float left_w = avail - panel_w - gutter;

    if (ImGui::BeginChild("Library", ImVec2(left_w, 0), 0, ImGuiWindowFlags_NoBackground)) {
      DrawHeader();
      DrawTemplates();
      DrawUserScenarios();
      ImGui::Dummy(ImVec2(0, font * 2));
    }
    ImGui::EndChild();
    ImGui::SameLine(0, gutter);
    {
      ImVec2 p = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddLine(
          ImVec2(p.x - gutter * 0.5f, p.y),
          ImVec2(p.x - gutter * 0.5f, p.y + ImGui::GetContentRegionAvail().y),
          ui::ToU32(kWhite, 0.05f));
    }
    if (ImGui::BeginChild("Builder", ImVec2(0, 0), 0, ImGuiWindowFlags_NoBackground)) {
      DrawBuilder();
    }
    ImGui::EndChild();
    DrawDeleteDialog();
  }

 private:
  // --- Templates ----------------------------------------------------------------------------

  // Sorts the built in scenarios into templates, a slice per frame so a big library never
  // stalls the page.
  void Scan() {
    auto names = app_.scenario_manager().scenario_names();
    if (names != scan_names_) {
      scan_names_ = names;
      scan_index_ = 0;
      scanning_.clear();
    }
    if (scan_names_ == nullptr || scan_index_ >= scan_names_->size()) {
      return;
    }
    constexpr int kPerFrame = 80;
    std::unordered_map<std::string, bool> readonly;
    for (int n = 0; n < kPerFrame && scan_index_ < scan_names_->size(); ++n, ++scan_index_) {
      const std::string& name = (*scan_names_)[scan_index_];
      ResourceName resource = ResourceName::Parse(name);
      auto ro = readonly.find(resource.bundle_name());
      if (ro == readonly.end()) {
        ro = readonly
                 .emplace(resource.bundle_name(),
                          app_.bundle_manager().IsBundleReadonly(resource.bundle_name()))
                 .first;
      }
      if (!ro->second) {
        continue;
      }
      auto item = app_.scenario_manager().GetScenario(name);
      std::optional<ScenarioDef> def = app_.scenario_manager().GetEvaluatedScenarioDef(name);
      if (!item || !def || FindMotion(def->type_case()) == nullptr) {
        continue;
      }
      ShotType::TypeCase shot = GetEffectiveShotType(ApplyScenarioOverrides(*def));
      if (FindShot(shot) == nullptr) {
        continue;
      }
      // Prefer plain scenarios with short names: they tend to be the basic version of the idea.
      int score = (int)resource.relative_name().size() +
                  (item->unevaluated_def.has_reference_def() ? 40 : 0) +
                  (def->has_overrides() ? 10 : 0);
      int key = (int)def->type_case() * 100 + (int)shot;
      Template& t = scanning_[key];
      t.type = def->type_case();
      t.shot = shot;
      t.count++;
      if (score < t.score || (score == t.score && name < t.scenario)) {
        t.score = score;
        t.scenario = name;
      }
    }
    if (scan_index_ >= scan_names_->size()) {
      std::vector<Template> all;
      for (auto& [key, t] : scanning_) {
        all.push_back(t);
      }
      std::sort(all.begin(), all.end(), [](const Template& a, const Template& b) {
        int ma = MotionOrder(a.type);
        int mb = MotionOrder(b.type);
        if (ma != mb) {
          return ma < mb;
        }
        return ShotOrder(a.shot) < ShotOrder(b.shot);
      });
      groups_.clear();
      for (const Template& t : all) {
        if (groups_.empty() || groups_.back()[0].type != t.type) {
          groups_.push_back({});
        }
        groups_.back().push_back(t);
      }
      if (!selected_.has_value() && !groups_.empty()) {
        Select(groups_[0][0]);
      }
    }
  }

  void DrawHeader() {
    float font = Font();
    ImVec2 start = ImGui::GetCursorScreenPos();
    float avail = ImGui::GetContentRegionAvail().x;
    {
      auto f = Fonts().UseDisplay(std::round(font * 1.75f));
      ImGui::TextUnformatted("Create");
    }
    ui::MutedText("Pick a kind of scenario, tune it on the right and play it. Everything you make "
                  "lands in My scenarios.");
    // Blank scenario, top right.
    {
      std::string label = std::format("{}  Blank scenario", icons::kAdd);
      float w = ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2 + 8;
      ImVec2 after = ImGui::GetCursorScreenPos();
      ImGui::SetCursorScreenPos(ImVec2(start.x + avail - w, start.y + std::round(font * 0.35f)));
      if (ui::GhostButton(label, ImVec2(w, 0))) {
        ScenarioEditorOptions opts;
        opts.scenario_name = "";
        opts.is_new_copy = true;
        app_.PushNextScreen(CreateScenarioEditorScreen(opts));
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Start from nothing in the full editor");
      }
      ImGui::SetCursorScreenPos(after);
    }
    ImGui::Dummy(ImVec2(0, font * 0.6f));
  }

  bool InFamily(const Template& t) {
    if (family_ == kAll) {
      return true;
    }
    const ShotInfo* s = FindShot(t.shot);
    return s != nullptr && s->family == family_;
  }

  bool PassesFilter(const std::vector<Template>& group) {
    bool any = false;
    std::string hay = std::string(FindMotion(group[0].type)->title) + " " +
                      FindMotion(group[0].type)->description;
    for (const Template& t : group) {
      any |= InFamily(t);
      hay += " " + ShotLabel(t.shot);
    }
    if (!any) {
      return false;
    }
    if (!search_.empty()) {
      std::string needle = search_;
      std::transform(hay.begin(), hay.end(), hay.begin(), ::tolower);
      std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);
      if (hay.find(needle) == std::string::npos) {
        return false;
      }
    }
    return true;
  }

  // The way of shooting a card stands for: the one picked for that movement, else the first
  // that fits the filter.
  const Template& PreferredVariant(const std::vector<Template>& group) {
    if (selected_.has_value() && selected_->type == group[0].type && InFamily(*selected_)) {
      for (const Template& t : group) {
        if (t.shot == selected_->shot) {
          return t;
        }
      }
    }
    for (const Template& t : group) {
      if (InFamily(t)) {
        return t;
      }
    }
    return group[0];
  }

  void DrawTemplates() {
    float font = Font();
    ui::SectionHeader("Start from a template");
    ImGui::Dummy(ImVec2(0, 2));

    // Filters and search.
    float row_right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const std::pair<Family, const char*> chips[] = {
        {kAll, "All"}, {kClick, "Click"}, {kTracking, "Tracking"}, {kSwitching, "Switching"},
        {kMore, "Poke & more"}};
    for (int i = 0; i < (int)std::size(chips); ++i) {
      if (i > 0) {
        ImGui::SameLine(0, std::round(font * 0.35f));
      }
      if (ui::Chip(chips[i].second, family_ == chips[i].first)) {
        family_ = chips[i].first;
      }
    }
    ImGui::SameLine();
    float search_w = std::round(font * 13);
    if (ImGui::GetCursorPosX() + search_w < row_right) {
      ImGui::SetCursorPosX(row_right - search_w);
      ui::SearchField("##TemplateSearch", "Search templates", &search_, search_w);
    }
    ImGui::Dummy(ImVec2(0, font * 0.5f));

    if (groups_.empty()) {
      bool scanning = scan_names_ != nullptr && scan_index_ < scan_names_->size();
      ui::MutedText(scanning ? "Gathering templates..."
                             : "No templates found. Built in scenarios are used as templates; "
                               "reinstall or update the default bundle to get them back.");
      ImGui::Dummy(ImVec2(0, font));
      return;
    }

    std::vector<const std::vector<Template>*> shown;
    for (const std::vector<Template>& group : groups_) {
      if (PassesFilter(group)) {
        shown.push_back(&group);
      }
    }
    if (shown.empty()) {
      ui::MutedText("Nothing matches. Try another filter.");
      ImGui::Dummy(ImVec2(0, font));
      return;
    }

    float avail = ImGui::GetContentRegionAvail().x;
    float gap = std::round(font * 0.8f);
    float min_w = font * 12.5f;
    int per_row = std::max(1, (int)((avail + gap) / (min_w + gap)));
    float card_w = std::floor((avail - gap * (per_row - 1)) / per_row);
    float picture_h = std::round(card_w * 9.0f / 16.0f);
    float pad = std::round(font * 0.7f);
    float small = Fonts().small_font_size();
    float card_h = picture_h + pad + font + 4 + (small + 2) * 2 + 6 + small + pad;

    for (int i = 0; i < (int)shown.size(); ++i) {
      if (i % per_row != 0) {
        ImGui::SameLine(0, gap);
      } else if (i > 0) {
        ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y));
      }
      DrawTemplateCard(*shown[i], ImVec2(card_w, card_h), picture_h, i);
    }
    ImGui::Dummy(ImVec2(0, font * 1.2f));
  }

  void DrawTemplateCard(const std::vector<Template>& group,
                        const ImVec2& size,
                        float picture_h,
                        int index) {
    ImGui::PushID(index);
    const Template& t = PreferredVariant(group);
    const MotionInfo* motion = FindMotion(t.type);
    bool selected = selected_.has_value() && selected_->type == t.type;
    ui::TileState tile = ui::BeginTile(motion->title, size, selected, 0);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float rounding = ui::CardRounding();
    float font = Font();
    ImVec2 pic_min(tile.min.x + 1, tile.min.y + 1);
    ImVec2 pic_max(tile.max.x - 1, tile.min.y + picture_h);
    if (tile.hovered) {
      card_preview_.DrawAt(dl, t.scenario, pic_min, pic_max, rounding - 1,
                           ImDrawFlags_RoundCornersTop);
    } else {
      GetScenarioThumbnails().DrawAt(dl, t.scenario, pic_min, pic_max, rounding - 1, true,
                                     ImDrawFlags_RoundCornersTop);
    }
    dl->AddRectFilledMultiColor(ImVec2(pic_min.x, pic_max.y - picture_h * 0.3f), pic_max,
                                ui::ToU32(kSurface, 0.0f), ui::ToU32(kSurface, 0.0f),
                                ui::ToU32(kSurface, 0.6f), ui::ToU32(kSurface, 0.6f));
    if (selected) {
      ui::SelectedBadge(dl, pic_min, pic_max);
    }

    float pad = std::round(font * 0.7f);
    float text_w = size.x - pad * 2;
    float x = tile.min.x + pad;
    float y = tile.min.y + picture_h + pad;
    {
      ImVec2 ts = ImGui::CalcTextSize(motion->icon);
      dl->AddText(ImVec2(x, y), ui::ToU32(kAccentSoft), motion->icon);
      auto f = Fonts().UseSemiBold();
      dl->AddText(ImVec2(x + ts.x + 6, y), ui::ToU32(kText), motion->title);
    }
    y += font + 4;
    {
      auto f = Fonts().UseSmall();
      float small = Fonts().small_font_size();
      for (const std::string& line : WrapLines(motion->description, text_w, 2)) {
        dl->AddText(ImVec2(x, y), ui::ToU32(kTextMuted), line.c_str());
        y += small + 2;
      }
      // The ways to shoot it, the one the card stands for first and brighter.
      y = tile.min.y + picture_h + pad + font + 4 + (small + 2) * 2 + 6;
      float cx = x;
      auto word = [&](const std::string& text, ImU32 color) {
        float w = ImGui::CalcTextSize(text.c_str()).x;
        if (cx + w > x + text_w) {
          return false;
        }
        dl->AddText(ImVec2(cx, y), color, text.c_str());
        cx += w;
        return true;
      };
      std::vector<const Template*> order = {&t};
      for (const Template& v : group) {
        if (&v != &t) {
          order.push_back(&v);
        }
      }
      for (size_t i = 0; i < order.size(); ++i) {
        std::string label = (i > 0 ? "  ·  " : "") + ShotLabel(order[i]->shot);
        float more_w = ImGui::CalcTextSize("  +9").x;
        bool last = i + 1 == order.size();
        if (!last && cx + ImGui::CalcTextSize(label.c_str()).x + more_w > x + text_w) {
          word(std::format("  +{}", order.size() - i), ui::ToU32(kTextFaint));
          break;
        }
        if (!word(label, ui::ToU32(i == 0 ? kAccentSoft : kTextFaint))) {
          break;
        }
      }
    }
    ui::EndTile();
    if (tile.clicked) {
      Select(t);
    }
    if (tile.double_clicked) {
      OpenInEditor(BuildDef(), "");
    }
    if (tile.hovered) {
      ImGui::SetTooltip("%s", std::format("Click to tune it on the right, double click for the full "
                                          "editor\nExample: {} (+{} more in the library)",
                                          ResourceName::Parse(t.scenario).relative_name(),
                                          std::max(0, t.count - 1))
                                  .c_str());
    }
    ImGui::PopID();
  }

  // --- Builder ------------------------------------------------------------------------------

  // Starts building from t; keep_tuning keeps size and speed (when only the way to shoot
  // changes).
  void Select(const Template& t, bool keep_tuning = false) {
    std::optional<ScenarioDef> def = app_.scenario_manager().GetEvaluatedScenarioDef(t.scenario);
    if (!def) {
      return;
    }
    bool same_motion = selected_.has_value() && selected_->type == t.type;
    float size_percent = size_percent_;
    float speed_percent = speed_percent_;
    selected_ = t;
    base_def_ = *def;
    // Show it as it plays, and save it without the original's levels.
    base_def_.clear_level_overrides();
    // A name typed in is kept; the suggested one follows the template.
    std::string suggested = std::format("My {} {}", TemplateTitle(t), ShotLabel(t.shot));
    if (!keep_tuning || build_name_ == suggested_name_ || Trim(build_name_).empty()) {
      build_name_ = suggested;
    }
    suggested_name_ = suggested;
    build_description_.clear();
    duration_ = base_def_.duration_seconds() > 0 ? (float)base_def_.duration_seconds() : 60;
    size_percent_ = keep_tuning && same_motion ? size_percent : 100;
    speed_percent_ = keep_tuning && same_motion ? speed_percent : 100;
    base_targets_ = base_def_.target_def().num_targets();
    targets_ = (float)std::max(1, base_targets_);
    preview_def_ = BuildDef();
  }

  ScenarioDef BuildDef() {
    ScenarioDef def = base_def_;
    def.set_duration_seconds((int)std::round(duration_));
    ScenarioOverrides* o = def.mutable_overrides();
    if (std::abs(size_percent_ - 100) > 0.5f) {
      o->set_target_radius_multiplier(Mult(o->target_radius_multiplier()) * size_percent_ / 100);
    }
    if (std::abs(speed_percent_ - 100) > 0.5f) {
      o->set_speed_multiplier(Mult(o->speed_multiplier()) * speed_percent_ / 100);
    }
    if (o->ByteSizeLong() == 0) {
      def.clear_overrides();
    }
    if (base_targets_ > 0) {
      def.mutable_target_def()->set_num_targets((int)std::round(targets_));
    }
    std::string description = Trim(build_description_);
    if (!description.empty()) {
      def.set_description(description);
    } else if (selected_.has_value()) {
      def.set_description(std::format("Made from {}.",
                                      ResourceName::Parse(selected_->scenario).relative_name()));
    }
    return def;
  }

  std::string WritableBundle() {
    std::string bundle = app_.bundle_manager().GetDefaultWritableBundleName();
    return bundle.empty() ? kUserBundleName : bundle;
  }

  // Saves the scenario being built and returns its name.
  std::string SaveBuild() {
    std::string name = Trim(build_name_);
    if (name.empty()) {
      name = "My scenario";
    }
    std::string saved = app_.scenario_manager().SaveScenarioWithUniqueName(
        ResourceName(WritableBundle(), name).full_name(), BuildDef());
    app_.bundle_manager().SaveDirtyBundles();
    user_refresh_frame_ = -1000;
    return saved;
  }

  void OpenInEditor(const ScenarioDef& def, const std::string& saved_name) {
    if (!saved_name.empty()) {
      ScenarioEditorOptions opts;
      opts.scenario_name = saved_name;
      app_.PushNextScreen(CreateScenarioEditorScreen(opts));
      return;
    }
    if (!selected_.has_value()) {
      return;
    }
    ScenarioEditorOptions opts;
    opts.scenario_name = selected_->scenario;
    opts.is_new_copy = true;
    app_.PushNextScreen(CreateScenarioEditorScreen(opts));
  }

  void DrawBuilder() {
    float font = Font();
    ImGui::Dummy(ImVec2(0, font * 0.2f));
    ui::Caption("Quick build", kTextFaint);
    ImGui::Dummy(ImVec2(0, font * 0.25f));
    float w = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize * 0.5f;
    if (!selected_.has_value()) {
      ui::MutedText(scan_names_ != nullptr && scan_index_ < scan_names_->size()
                        ? "Gathering templates..."
                        : "Pick a template to start.");
      return;
    }
    const MotionInfo* motion = FindMotion(selected_->type);

    // The live preview, restarted with the new settings once a slider is let go.
    if (!ImGui::IsAnyItemActive()) {
      ScenarioDef now = BuildDef();
      // Description changes don't show in the preview.
      now.clear_description();
      ScenarioDef shown = preview_def_;
      shown.clear_description();
      if (now.SerializeAsString() != shown.SerializeAsString()) {
        preview_def_ = BuildDef();
      }
    }
    float preview_h = std::round(w * 9.0f / 16.0f);
    ImGui::Dummy(ImVec2(w, preview_h));
    ImVec2 pmin = ImGui::GetItemRectMin();
    ImVec2 pmax(pmin.x + w, pmin.y + preview_h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    builder_preview_.DrawDefAt(dl, preview_def_, selected_->scenario, pmin, pmax,
                               ui::CardRounding());
    dl->AddRect(pmin, pmax, ui::ToU32(kWhite, 0.07f), ui::CardRounding());
    {
      std::string caption = std::format("{}  ·  {}", motion->title, ShotLabel(selected_->shot));
      float cw = ui::CaptionWidth(caption);
      float ch = Fonts().small_font_size();
      ImVec2 p(pmin.x + 10, pmin.y + 9);
      dl->AddRectFilled(ImVec2(p.x - 6, p.y - 3), ImVec2(p.x + cw + 6, p.y + ch + 1),
                        IM_COL32(0, 0, 0, 120), 6);
      ui::DrawCaption(dl, p, caption, IM_COL32(255, 255, 255, 210));
    }
    ImGui::Dummy(ImVec2(0, font * 0.3f));
    {
      auto f = Fonts().UseSmall();
      ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kTextFaint));
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
      ImGui::TextWrapped("%s Based on %s", icons::kAutoAwesome,
                         ResourceName::Parse(selected_->scenario).relative_name().c_str());
      ImGui::PopTextWrapPos();
      ImGui::PopStyleColor();
    }

    ImGui::PushItemWidth(w);
    for (const std::vector<Template>& group : groups_) {
      if (group[0].type != selected_->type || group.size() < 2) {
        continue;
      }
      FieldLabel("Shooting");
      float right = ImGui::GetCursorScreenPos().x + w;
      for (size_t i = 0; i < group.size(); ++i) {
        std::string label = ShotLabel(group[i].shot);
        if (i > 0) {
          float cw = ImGui::CalcTextSize(label.c_str()).x + font * 1.6f;
          ImGui::SameLine(0, std::round(font * 0.3f));
          if (ImGui::GetCursorScreenPos().x + cw > right) {
            ImGui::NewLine();
          }
        }
        ImGui::PushID((int)i);
        if (ui::Chip(label, group[i].shot == selected_->shot)) {
          Template pick = group[i];
          Select(pick, true);
        }
        ImGui::PopID();
      }
      break;
    }
    if (const ShotInfo* shot = FindShot(selected_->shot)) {
      auto f = Fonts().UseSmall();
      ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kTextMuted));
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
      ImGui::TextWrapped("%s", shot->description);
      ImGui::PopTextWrapPos();
      ImGui::PopStyleColor();
    }

    FieldLabel("Name");
    ImGui::SetNextItemWidth(w);
    ImGui::InputTextWithHint("##Name", "My scenario", &build_name_);

    FieldLabel("Length", std::format("{}s", (int)std::round(duration_)));
    const int lengths[] = {30, 60, 90, 120};
    for (int i = 0; i < 4; ++i) {
      if (i > 0) {
        ImGui::SameLine(0, std::round(font * 0.3f));
      }
      if (ui::Chip(std::format("{}s", lengths[i]), (int)std::round(duration_) == lengths[i])) {
        duration_ = (float)lengths[i];
      }
    }
    Slider("##Length", &duration_, 10, 300, "", w);

    FieldLabel("Target size", std::format("{:.0f}%", size_percent_));
    Slider("##Size", &size_percent_, 40, 250, "", w);

    if (motion->moves) {
      FieldLabel("Speed", std::format("{:.0f}%", speed_percent_));
      Slider("##Speed", &speed_percent_, 40, 250, "", w);
    }

    if (base_targets_ > 0) {
      FieldLabel("Targets at once", std::format("{}", (int)std::round(targets_)));
      Slider("##Targets", &targets_, 1, 12, "", w);
    }

    FieldLabel("Description");
    ImGui::InputTextMultiline("##Description", &build_description_,
                              ImVec2(w, std::round(font * 3.6f)));

    ImGui::Dummy(ImVec2(0, font * 0.6f));
    bool changed = std::abs(size_percent_ - 100) > 0.5f || std::abs(speed_percent_ - 100) > 0.5f ||
                   (int)std::round(duration_) != base_def_.duration_seconds() ||
                   (base_targets_ > 0 && (int)std::round(targets_) != base_targets_);
    if (ui::PrimaryButton(std::format("{}  Create and play", icons::kPlayArrow),
                          ImVec2(w, std::round(font * 2.3f)))) {
      std::string saved = SaveBuild();
      app_.scenario_manager().SetCurrentScenario(saved);
      app_.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
    }
    ImGui::Dummy(ImVec2(0, font * 0.1f));
    float half = std::floor((w - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
    if (ui::GhostButton(std::format("{}  Save", icons::kBookmarkAdd), ImVec2(half, 0))) {
      std::string saved = SaveBuild();
      app_.scenario_manager().SetCurrentScenario(saved);
      Toast(std::format("Saved {}", ResourceName::Parse(saved).relative_name()));
    }
    ImGui::SameLine();
    if (ui::GhostButton(std::format("{}  Full editor", icons::kTune), ImVec2(w - half - ImGui::GetStyle().ItemSpacing.x, 0))) {
      OpenInEditor(BuildDef(), SaveBuild());
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Saves it, then opens every setting: room, targets, scoring and more");
    }
    if (changed) {
      if (ImGui::SmallButton(std::format("{} Reset to the template", icons::kSync).c_str())) {
        Select(*selected_);
      }
    }
    DrawToast();
    ImGui::PopItemWidth();
    ImGui::Dummy(ImVec2(0, font));
  }

  void Toast(const std::string& text) {
    toast_ = text;
    toast_until_ = ImGui::GetTime() + 2.4;
  }

  void DrawToast() {
    if (toast_.empty() || ImGui::GetTime() > toast_until_) {
      return;
    }
    float a = std::clamp((float)(toast_until_ - ImGui::GetTime()) * 3.0f, 0.0f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kSuccess, a));
    ImGui::Text("%s  %s", icons::kCheckCircle, toast_.c_str());
    ImGui::PopStyleColor();
  }

  // --- My scenarios -------------------------------------------------------------------------

  void RefreshUserScenarios() {
    int frame = ImGui::GetFrameCount();
    auto names = app_.scenario_manager().scenario_names();
    if (names == user_names_source_ && frame - user_refresh_frame_ < 120) {
      return;
    }
    user_names_source_ = names;
    user_refresh_frame_ = frame;
    user_scenarios_.clear();
    for (const std::string& bundle : app_.bundle_manager().GetWritableBundleNames()) {
      for (const std::string& relative : app_.scenario_manager().GetAllRelativeNamesInBundle(bundle)) {
        user_scenarios_.push_back(ResourceName(bundle, relative).full_name());
      }
    }
    std::sort(user_scenarios_.begin(), user_scenarios_.end(),
              [](const std::string& a, const std::string& b) {
                std::string la = a;
                std::string lb = b;
                std::transform(la.begin(), la.end(), la.begin(), ::tolower);
                std::transform(lb.begin(), lb.end(), lb.begin(), ::tolower);
                return la < lb;
              });
  }

  std::string CardDetail(const std::string& name) {
    auto it = card_details_.find(name);
    int frame = ImGui::GetFrameCount();
    if (it != card_details_.end() && frame - it->second.second < 300) {
      return it->second.first;
    }
    AggregateScenarioStats stats = app_.stats_manager().GetAggregateStats(name);
    std::string detail = stats.total_runs > 0
                             ? std::format("Best {}  ·  {} runs",
                                           FormatScore(stats.high_score_stats.score),
                                           stats.total_runs)
                             : GetScenarioSummary(name);
    card_details_[name] = {detail, frame};
    return detail;
  }

  void Play(const std::string& name) {
    app_.scenario_manager().SetCurrentScenario(name);
    app_.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
  }

  void Edit(const std::string& name) {
    ScenarioEditorOptions opts;
    opts.scenario_name = name;
    app_.PushNextScreen(CreateScenarioEditorScreen(opts));
  }

  void Duplicate(const std::string& name) {
    auto item = app_.scenario_manager().GetScenario(name);
    if (!item) {
      return;
    }
    ResourceName resource = ResourceName::Parse(name);
    std::string copy = resource.relative_name();
    if (!copy.ends_with(" Copy")) {
      copy += " Copy";
    }
    std::string saved = app_.scenario_manager().SaveScenarioWithUniqueName(
        ResourceName(resource.bundle_name(), copy).full_name(), item->unevaluated_def);
    app_.bundle_manager().SaveDirtyBundles();
    user_refresh_frame_ = -1000;
    Toast(std::format("Made {}", ResourceName::Parse(saved).relative_name()));
  }

  void DrawUserScenarios() {
    float font = Font();
    bool browse = ui::SectionHeader(
        user_scenarios_.empty() ? "My scenarios"
                                : std::format("My scenarios  ·  {}", user_scenarios_.size()),
        user_scenarios_.empty() ? "" : "Open in library");
    if (browse) {
      app_.state().go_to_app_screen = AppScreen::SCENARIOS;
    }
    ImGui::Dummy(ImVec2(0, 2));
    if (user_scenarios_.empty()) {
      ImVec2 size(ImGui::GetContentRegionAvail().x, std::round(font * 5.5f));
      ui::TileState tile = ui::BeginTile("EmptyMine", size, false, -1, false);
      ImDrawList* dl = ImGui::GetWindowDrawList();
      float d = std::round(font * 2.4f);
      ui::DrawIconBadge(dl, ImVec2(tile.min.x + font + d * 0.5f, (tile.min.y + tile.max.y) * 0.5f),
                        icons::kDesignServices, d, kAccent);
      float tx = tile.min.x + font * 2 + d;
      {
        auto f = Fonts().UseSemiBold();
        dl->AddText(ImVec2(tx, tile.min.y + size.y * 0.5f - font - 1), ui::ToU32(kText),
                    "Nothing here yet");
      }
      dl->AddText(ImVec2(tx, tile.min.y + size.y * 0.5f + 3), ui::ToU32(kTextMuted),
                  "Scenarios you create, copy or import show up here.");
      ui::EndTile();
      return;
    }

    if (user_scenarios_.size() > 8) {
      ui::SearchField("##MineSearch", "Search my scenarios", &user_search_, std::round(font * 16));
      ImGui::Dummy(ImVec2(0, font * 0.3f));
    }
    std::string needle = user_search_;
    std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);

    float avail = ImGui::GetContentRegionAvail().x;
    float gap = std::round(font * 0.8f);
    float min_w = font * 12.5f;
    int per_row = std::max(1, (int)((avail + gap) / (min_w + gap)));
    float card_w = std::floor((avail - gap * (per_row - 1)) / per_row);
    float card_h = ScenarioCardHeight(card_w);
    auto current = app_.scenario_manager().GetCurrentScenario();
    int shown = 0;
    for (int i = 0; i < (int)user_scenarios_.size(); ++i) {
      const std::string& name = user_scenarios_[i];
      if (!needle.empty()) {
        std::string hay = name;
        std::transform(hay.begin(), hay.end(), hay.begin(), ::tolower);
        if (hay.find(needle) == std::string::npos) {
          continue;
        }
      }
      if (shown % per_row != 0) {
        ImGui::SameLine(0, gap);
      } else if (shown > 0) {
        ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y));
      }
      ++shown;
      ImGui::PushID(name.c_str());
      ImVec2 card_min = ImGui::GetCursorScreenPos();
      ScenarioCardState card = DrawScenarioCard(name, ImVec2(card_w, card_h),
                                                current && current->name == name,
                                                CardDetail(name), &mine_preview_);
      bool acted = false;
      if (card.hovered || ImGui::IsMouseHoveringRect(card_min, ImVec2(card_min.x + card_w,
                                                                       card_min.y + card_h))) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        float r = std::round(font * 1.05f);
        float picture_h = std::round(card_w * 9.0f / 16.0f);
        ImVec2 c(card_min.x + card_w - r - 8, card_min.y + picture_h - r - 8);
        if (OverlayButton(dl, c, r, icons::kPlayArrow, true, "Play")) {
          Play(name);
          acted = true;
        }
        c.x -= r * 2 + 6;
        if (OverlayButton(dl, c, r * 0.85f, icons::kEdit, false, "Edit")) {
          Edit(name);
          acted = true;
        }
        c.x -= r * 0.85f * 2 + 6;
        if (OverlayButton(dl, c, r * 0.85f, icons::kMoreHoriz, false, "More")) {
          ImGui::OpenPopup("MineMenu");
          acted = true;
        }
      }
      if (!acted && card.clicked) {
        app_.scenario_manager().SetCurrentScenario(name);
      }
      if (!acted && card.double_clicked) {
        Play(name);
      }
      if (card.right_clicked) {
        ImGui::OpenPopup("MineMenu");
      }
      if (ImGui::BeginPopup("MineMenu")) {
        if (ImGui::Selectable(std::format("{}  Play", icons::kPlayArrow).c_str())) {
          Play(name);
        }
        if (ImGui::Selectable(std::format("{}  Edit", icons::kEdit).c_str())) {
          Edit(name);
        }
        if (ImGui::Selectable(std::format("{}  Duplicate", icons::kContentCopy).c_str())) {
          Duplicate(name);
        }
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kDanger));
        if (ImGui::Selectable(std::format("{}  Delete", icons::kDelete).c_str())) {
          pending_delete_ = name;
        }
        ImGui::PopStyleColor();
        ImGui::EndPopup();
      }
      ImGui::PopID();
    }
    if (shown == 0) {
      ui::MutedText("Nothing matches.");
    }
  }

  void DrawDeleteDialog() {
    if (!pending_delete_.empty() && !ImGui::IsPopupOpen("Delete scenario?")) {
      ImGui::OpenPopup("Delete scenario?");
    }
    // Always: an auto-sized popup has no size on its first frame, so centring once lands it off
    // to the side.
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Delete scenario?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
      std::string relative = ResourceName::Parse(pending_delete_).relative_name();
      {
        auto f = Fonts().UseSemiBold();
        ImGui::Text("Delete \"%s\"?", relative.c_str());
      }
      ui::MutedText("The scenario is removed from its bundle. Your past runs stay in your stats.");
      ImGui::Dummy(ImVec2(0, Font() * 0.4f));
      ImGui::PushStyleColor(ImGuiCol_Button, ui::ToU32(kDanger, 0.85f));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::ToU32(kDanger));
      ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(kWhite));
      if (ImGui::Button("Delete", ImVec2(Font() * 6, 0))) {
        app_.scenario_manager().DeleteScenario(pending_delete_);
        app_.bundle_manager().SaveDirtyBundles();
        user_refresh_frame_ = -1000;
        pending_delete_.clear();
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

  // Template scan.
  std::shared_ptr<std::vector<std::string>> scan_names_;
  size_t scan_index_ = 0;
  std::map<int, Template> scanning_;
  // Templates by movement, each with its ways to shoot.
  std::vector<std::vector<Template>> groups_;
  Family family_ = kAll;
  std::string search_;
  ScenarioPreview card_preview_{app_};

  // Builder.
  std::optional<Template> selected_;
  ScenarioDef base_def_;
  ScenarioDef preview_def_;
  std::string build_name_;
  std::string suggested_name_;
  std::string build_description_;
  float duration_ = 60;
  float size_percent_ = 100;
  float speed_percent_ = 100;
  int base_targets_ = 0;
  float targets_ = 1;
  ScenarioPreview builder_preview_{app_};
  std::string toast_;
  double toast_until_ = 0;

  // My scenarios.
  std::shared_ptr<std::vector<std::string>> user_names_source_;
  int user_refresh_frame_ = -1000;
  std::vector<std::string> user_scenarios_;
  std::string user_search_;
  std::unordered_map<std::string, std::pair<std::string, int>> card_details_;
  ScenarioPreview mine_preview_{app_};
  std::string pending_delete_;
};

}  // namespace

std::unique_ptr<CreatePage> CreateCreatePage() {
  return std::make_unique<CreatePageImpl>();
}

}  // namespace aim
