#include "app_shell.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "aim/common/util.h"
#include "aim/common/fuzzy_match.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/object_type.h"
#include "aim/core/application.h"
#include "aim/core/local_store.h"
#include "aim/core/playlist_manager.h"
#include "aim/core/scenario_manager.h"
#include "aim/scenario/scenario.h"
#include "aim/core/settings_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/graphics/textures.h"
#include "aim/ui/crosshair_editor_screen.h"
#include "aim/ui/editor/scenario_editor_screen.h"
#include "aim/ui/play_time_screen.h"
#include "aim/ui/reaction_time_screen.h"
#include "aim/ui/scenario_preview.h"
#include "aim/ui/select_variation_dialog.h"
#include "aim/ui/settings_screen.h"
#include "aim/ui/stats/benchmarks_screen.h"
#include "aim/ui/stats/insights_screen.h"
#include "aim/ui/stats/stats_screen.h"
#include "aim/ui/theme_editor_screen.h"
#include "aim/ui/ui_app.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"

namespace aim {
namespace {

using namespace ui::color;

bool g_open_palette_requested = false;

struct PageInfo {
  ShellPage page;
  const char* icon;
  const char* title;
  const char* subtitle;
  ImGuiKey shortcut_key;
  // Shown as a tab in the top bar.
  bool in_top_bar;
};

const PageInfo kPages[] = {
    {ShellPage::HOME, icons::kHome, "Home", "", ImGuiKey_1, true},
    {ShellPage::SCENARIOS,
     icons::kCenterFocusWeak,
     "Scenarios",
     "Every drill in your library",
     ImGuiKey_2,
     true},
    {ShellPage::PLAYLISTS,
     icons::kList,
     "Playlists",
     "Sets of scenarios to play in order",
     ImGuiKey_3,
     true},
    {ShellPage::GUIDES,
     icons::kMap,
     "Guides",
     "Structured training plans and benchmarks",
     ImGuiKey_4,
     true},
    {ShellPage::BENCHMARKS,
     icons::kMilitaryTech,
     "Benchmarks",
     "Voltaic benchmark ranks from your best scores",
     ImGuiKey_5,
     true},
    {ShellPage::INSIGHTS,
     icons::kShowChart,
     "Insights",
     "How your training is going across every scenario",
     ImGuiKey_6,
     true},
    {ShellPage::CREATE,
     icons::kDesignServices,
     "Create",
     "Make your own scenarios, from a template or from scratch",
     ImGuiKey_7,
     true},
    {ShellPage::CUSTOMIZE,
     icons::kPalette,
     "Customize",
     "Crosshair, room theme, interface, HUD and hit feedback",
     ImGuiKey_8,
     true},
    {ShellPage::BUNDLES,
     icons::kAutoAwesomeMotion,
     "Bundles",
     "Content packs and where they come from",
     ImGuiKey_9,
     false},
    {ShellPage::RESULTS, icons::kInsights, "Results", "Your most recent run", ImGuiKey_0, false},
};

const PageInfo& GetPageInfo(ShellPage page) {
  for (const PageInfo& info : kPages) {
    if (info.page == page) {
      return info;
    }
  }
  return kPages[0];
}

std::string ShortcutLabel(ImGuiKey key) {
  return std::format("{}+{}", ui::PrimaryModifierName(), ImGui::GetKeyName(key));
}

std::optional<AppScreen> ToAppScreen(ShellPage page) {
  switch (page) {
    case ShellPage::HOME:
      return AppScreen::HOME;
    case ShellPage::CREATE:
      return AppScreen::CREATE;
    case ShellPage::CUSTOMIZE:
      return AppScreen::CUSTOMIZE;
    case ShellPage::GUIDES:
      return AppScreen::GUIDES;
    case ShellPage::PLAYLISTS:
      return AppScreen::PLAYLISTS;
    case ShellPage::SCENARIOS:
      return AppScreen::SCENARIOS;
    case ShellPage::BUNDLES:
      return AppScreen::BUNDLES;
    case ShellPage::RESULTS:
    case ShellPage::INSIGHTS:
    case ShellPage::BENCHMARKS:
      return {};
  }
  return {};
}

// Where the power menu drops from (under its button). Kept between frames.
ImVec2 g_power_menu_anchor(0, 0);

std::string FormatScore(double score) {
  // The same rule as every other score in the app (see MaybeIntToString), so one score never
  // reads as two different numbers on the same screen.
  return MaybeIntToString((float)score, std::abs(score) >= 10000 ? 0 : 1);
}

// One result in the command palette.
struct PaletteItem {
  enum class Kind { PAGE, ACTION, SCENARIO, PLAYLIST };
  Kind kind = Kind::ACTION;
  const char* icon = "";
  std::string label;
  std::string detail;
  int score = 0;
  std::function<void(bool alternate)> run;
};

class AppShellImpl : public AppShell {
 public:
  void Draw(const Options& options,
            Result* result,
            const std::function<void()>& draw_content) override {
    ImGui::IdGuard cid("AppShell");
    options_ = options;
    result_ = result;

    std::string selected_scenario_name;
    if (select_variation_dialog_.Draw(&selected_scenario_name)) {
      app_.scenario_manager().SetCurrentScenario(selected_scenario_name);
    }

    HandleShortcuts();
    if (g_open_palette_requested) {
      g_open_palette_requested = false;
      OpenPalette();
    }

    ImVec2 window_pos = ImGui::GetWindowPos();
    ImVec2 window_size = ImGui::GetWindowSize();
    ImDrawList* bg = ImGui::GetWindowDrawList();
    ui::DrawBackdrop(bg, window_pos, ImVec2(window_pos.x + window_size.x, window_pos.y + window_size.y));

    float font = ImGui::GetFontSize();
    float top_height = std::round(font * 3.2f);
    auto current_scenario = app_.scenario_manager().GetCurrentScenario();
    float player_height = std::round(font * 4.6f);

    ImGui::SetCursorPos(ImVec2(0, 0));
    DrawTopBar(top_height);

    float content_height = window_size.y - top_height - player_height;
    ImGui::SetCursorPos(ImVec2(0, top_height));
    float gutter = std::round(ui::PageGutter() * 1.3f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(gutter, gutter * 0.8f));
    ImGui::BeginChild("Main",
                      ImVec2(window_size.x, std::max(1.0f, content_height)),
                      ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                          ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    if (!options.hide_title) {
      DrawPageHeader();
      ImGui::Dummy(ImVec2(0, std::round(font * 0.35f)));
    }
    draw_content();
    ImGui::EndChild();

    ImGui::SetCursorPos(ImVec2(0, window_size.y - player_height));
    DrawPlayerBar(player_height, current_scenario);

    DrawCommandPalette();
    DrawPowerMenu();
  }

 private:
  void HandleShortcuts() {
    for (const PageInfo& info : kPages) {
      if (info.in_top_bar &&
          ImGui::Shortcut(ImGuiMod_Ctrl | info.shortcut_key, ImGuiInputFlags_RouteGlobal)) {
        Navigate(info.page);
      }
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Comma, ImGuiInputFlags_RouteGlobal)) {
      OpenSettings();
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_K, ImGuiInputFlags_RouteGlobal) ||
        ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_P, ImGuiInputFlags_RouteGlobal)) {
      OpenPalette();
    }
  }

  void Navigate(ShellPage page) {
    if (page == options_.page) {
      return;
    }
    if (page == ShellPage::RESULTS) {
      auto latest_run = app_.stats_manager().GetLatestRun();
      if (latest_run) {
        app_.PushNextScreen(
            CreateStatsScreen(latest_run->scenario_name, latest_run->run_id, false));
      }
      return;
    }
    if (page == ShellPage::INSIGHTS) {
      app_.PushNextScreen(CreateInsightsScreen());
      return;
    }
    if (page == ShellPage::BENCHMARKS) {
      app_.PushNextScreen(CreateBenchmarksScreen());
      return;
    }
    std::optional<AppScreen> screen = ToAppScreen(page);
    if (!screen) {
      return;
    }
    if (options_.is_home_screen) {
      result_->navigate_to = *screen;
    } else {
      app_.state().go_to_app_screen = *screen;
      app_.ReturnToHomeScreen();
    }
  }

  void OpenSettings() {
    auto current_scenario = app_.scenario_manager().GetCurrentScenario();
    app_.PushNextScreen(CreateSettingsScreen(current_scenario ? current_scenario->name : ""));
  }

  void StartCurrentScenario() {
    app_.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
    app_.ReturnToHomeScreen();
  }

  // ------------------------------------------------------------------------------------------
  // Top bar.

  void DrawTopBar(float height) {
    float width = ImGui::GetWindowWidth();
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), ui::ToU32(kChrome, 0.92f));
    dl->AddRectFilled(ImVec2(origin.x, origin.y + height - 1),
                      ImVec2(origin.x + width, origin.y + height),
                      ui::ToU32(kWhite, 0.06f));

    float font = ImGui::GetFontSize();
    float pad = std::round(font * 1.2f);
    float frame_h = ImGui::GetFrameHeight();

    // Brand.
    float logo = std::round(font * 1.55f);
    ImVec2 logo_pos(origin.x + pad, std::round(origin.y + (height - logo) * 0.5f));
    ImGui::SetCursorScreenPos(logo_pos);
    if (app_.logo_texture().is_loaded()) {
      ImGui::Image(app_.logo_texture().GetImTextureId(), ImVec2(logo, logo));
    } else {
      ImGui::Dummy(ImVec2(logo, logo));
    }
    if (ImGui::IsItemClicked()) {
      Navigate(ShellPage::HOME);
    }
    float x = logo_pos.x + logo + 10;
    float brand_width = 0;
    {
      auto f = app_.font_manager().UseSemiBold(std::round(font * 1.05f));
      const char* brand = "FpsAimForge";
      brand_width = ImGui::CalcTextSize(brand).x;
      dl->AddText(ImVec2(x, std::round(origin.y + (height - ImGui::GetFontSize()) * 0.5f)),
                  ui::ToU32(kText),
                  brand);
    }
    x += brand_width + std::round(font * 1.6f);

    // Right side controls, measured first so the tabs know how much room they have.
    float search_width = std::round(font * 12.5f);
    float icon_gap = 4;
    float right_width = search_width + 12 + (frame_h + icon_gap) * 4;
    float right_x = origin.x + width - pad - right_width;

    // Tabs, with labels when they fit and icons alone otherwise.
    float tabs_width = 0;
    float label_pad = std::round(font * 0.75f) * 2;
    {
      auto f = app_.font_manager().UseSemiBold();
      for (const PageInfo& info : kPages) {
        if (info.in_top_bar) {
          tabs_width += ImGui::CalcTextSize(info.title).x + ImGui::CalcTextSize(info.icon).x + 7 +
                        label_pad;
        }
      }
    }
    bool icons_only = x + tabs_width > right_x - 12;
    bool labels_only = !icons_only && x + tabs_width + 0 > right_x - font * 4;
    ImGui::SetCursorScreenPos(ImVec2(x, origin.y));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2, 0));
    bool first = true;
    for (const PageInfo& info : kPages) {
      if (!info.in_top_bar) {
        continue;
      }
      if (!first) {
        ImGui::SameLine();
      }
      first = false;
      bool selected = options_.page == info.page;
      std::string label = icons_only ? "" : info.title;
      const char* icon = labels_only ? nullptr : info.icon;
      if (ui::TopNavTab(icon, label, selected, height)) {
        Navigate(info.page);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        ImGui::SetTooltip("%s   %s", info.title, ShortcutLabel(info.shortcut_key).c_str());
      }
    }
    ImGui::PopStyleVar();

    // Search (opens the palette).
    float y = std::round(origin.y + (height - frame_h) * 0.5f);
    ImGui::SetCursorScreenPos(ImVec2(right_x, y));
    {
      ImVec2 pos = ImGui::GetCursorScreenPos();
      bool clicked = ImGui::InvisibleButton("##OpenPalette", ImVec2(search_width, frame_h));
      bool hovered = ImGui::IsItemHovered();
      ImVec2 max(pos.x + search_width, pos.y + frame_h);
      dl->AddRectFilled(pos, max, ui::ToU32(kWhite, hovered ? 0.08f : 0.05f), ui::FrameRounding());
      dl->AddRect(pos, max, ui::ToU32(kWhite, 0.06f), ui::FrameRounding());
      float tx = pos.x + 10;
      float ty = pos.y + (frame_h - font) * 0.5f;
      dl->AddText(ImVec2(tx, ty), ui::ToU32(kTextFaint), icons::kSearch);
      dl->AddText(ImVec2(tx + font + 8, ty), ui::ToU32(kTextMuted), "Search...");
      std::string keys = std::format("{} K", ui::PrimaryModifierName());
      auto small = app_.font_manager().UseSize(app_.font_manager().small_font_size() - 1.0f);
      ImVec2 ks = ImGui::CalcTextSize(keys.c_str());
      ImVec2 kp(max.x - ks.x - 14, pos.y + (frame_h - ks.y) * 0.5f);
      dl->AddRectFilled(ImVec2(kp.x - 5, kp.y - 2), ImVec2(kp.x + ks.x + 5, kp.y + ks.y + 2),
                        ui::ToU32(kWhite, 0.06f), 4);
      dl->AddText(kp, ui::ToU32(kTextFaint), keys.c_str());
      if (clicked) {
        OpenPalette();
      }
    }

    float ix = right_x + search_width + 12;
    ImGui::SetCursorScreenPos(ImVec2(ix, y));
    if (ui::IconButton(icons::kApps, "Tools")) {
      ImGui::OpenPopup("ToolsMenu");
    }
    // Menus drop down from their button's right edge instead of covering the buttons.
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y + 6),
                            ImGuiCond_Always,
                            ImVec2(1.0f, 0.0f));
    DrawToolsMenu();
    ImGui::SameLine(0, icon_gap);
    bool show_update = options_.update_available;
    if (show_update) {
      if (ui::IconButton(icons::kDownload, "Bundle pack updates are available", true)) {
        result_->do_update_clicked = true;
      }
      ImGui::SameLine(0, icon_gap);
    } else if (!app_.is_audio_available()) {
      ui::IconButton(icons::kVolumeOff,
                     "No audio device available. Plug one in and restart the app to fix.");
      ImGui::SameLine(0, icon_gap);
    }
    if (ui::IconButton(icons::kSettings,
                       std::format("Settings   {}+,", ui::PrimaryModifierName()).c_str())) {
      OpenSettings();
    }
    ImGui::SameLine(0, icon_gap);
    if (ui::IconButton(icons::kPowerSettingsNew, "Quit or restart")) {
      ImGui::OpenPopup("PowerMenu");
    }
    g_power_menu_anchor = ImVec2(ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y + 6);
  }

  bool MenuRow(const char* icon, const std::string& label, const std::string& hint = "") {
    std::string text = std::format("{}   {}", icon, label);
    bool clicked = ImGui::Selectable(text.c_str(), false, 0, ImVec2(ImGui::GetFontSize() * 13, 0));
    if (!hint.empty()) {
      ImVec2 min = ImGui::GetItemRectMin();
      ImVec2 max = ImGui::GetItemRectMax();
      ImVec2 size = ImGui::CalcTextSize(hint.c_str());
      ImGui::GetWindowDrawList()->AddText(
          ImVec2(max.x - size.x - 6, min.y + (max.y - min.y - size.y) * 0.5f),
          ui::ToU32(kTextFaint),
          hint.c_str());
    }
    return clicked;
  }

  void DrawToolsMenu() {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 8));
    if (ImGui::BeginPopup("ToolsMenu")) {
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6);
      ui::Caption("Tools");
      if (MenuRow(icons::kTimer, "Reaction test")) {
        app_.PushNextScreen(CreateReactionTimeScreen());
      }
      if (MenuRow(icons::kHourglassEmpty, "Play time")) {
        app_.PushNextScreen(CreatePlayTimeScreen());
      }
      bool has_results = app_.stats_manager().GetLatestRun().has_value();
      ImGui::BeginDisabled(!has_results);
      if (MenuRow(icons::kInsights, "Last results", ShortcutLabel(ImGuiKey_0))) {
        Navigate(ShellPage::RESULTS);
      }
      ImGui::EndDisabled();
      if (MenuRow(icons::kAutoAwesomeMotion, "Bundles")) {
        Navigate(ShellPage::BUNDLES);
      }
      ImGui::Separator();
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6);
      ui::Caption("Editors");
      if (MenuRow(icons::kMyLocation, "Crosshair editor")) {
        app_.PushNextScreen(CreateCrosshairEditorScreen());
      }
      if (MenuRow(icons::kFormatPaint, "Theme editor")) {
        app_.PushNextScreen(CreateThemeEditorScreen());
      }
      if (MenuRow(icons::kAddCircle, "New scenario")) {
        ScenarioEditorOptions opts;
        app_.PushNextScreen(CreateScenarioEditorScreen(opts));
      }
      ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
  }

  void DrawPowerMenu() {
    ImGui::SetNextWindowPos(g_power_menu_anchor, ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    if (ImGui::BeginPopup("PowerMenu")) {
      if (MenuRow(icons::kRefresh, "Restart")) {
        app_.RequestRestart();
      }
      if (MenuRow(icons::kLogout, "Exit FpsAimForge")) {
        app_.RequestExit();
      }
      ImGui::EndPopup();
    }
  }

  void DrawPageHeader() {
    const PageInfo& info = GetPageInfo(options_.page);
    std::string title = options_.title_override.empty() ? info.title : options_.title_override;
    std::string subtitle =
        options_.subtitle_override.empty() ? info.subtitle : options_.subtitle_override;
    {
      auto f = app_.font_manager().UseSemiBold(std::round(ImGui::GetFontSize() * 1.55f));
      ImGui::TextUnformatted(title.c_str());
    }
    if (!subtitle.empty()) {
      ImGui::PushStyleColor(ImGuiCol_Text, kTextMuted);
      ImGui::TextUnformatted(subtitle.c_str());
      ImGui::PopStyleColor();
    }
  }

  // ------------------------------------------------------------------------------------------
  // Player bar.

  struct CachedScenarioStats {
    std::string name;
    int frame = -1000;
    AggregateScenarioStats stats;
    std::string details;
  };

  const CachedScenarioStats& GetCachedStats(const std::string& name) {
    int frame = ImGui::GetFrameCount();
    if (cached_stats_.name != name || frame - cached_stats_.frame > 90) {
      cached_stats_.name = name;
      cached_stats_.frame = frame;
      cached_stats_.stats = app_.stats_manager().GetAggregateStats(name);
      cached_stats_.details.clear();
      if (auto def = app_.scenario_manager().GetEvaluatedScenarioDef(name)) {
        ScenarioTags tags = GetScenarioTags(*def);
        std::vector<std::string> parts = tags.kinds;
        for (const std::string& d : tags.details) {
          parts.push_back(d);
        }
        for (int i = 0; i < (int)parts.size() && i < 6; ++i) {
          if (i > 0) {
            cached_stats_.details += "  ·  ";
          }
          cached_stats_.details += parts[i];
        }
      }
    }
    return cached_stats_;
  }

  void DrawPlayerBar(float height, const std::optional<ScenarioItem>& current_scenario) {
    float width = ImGui::GetWindowWidth();
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 max(origin.x + width, origin.y + height);
    dl->AddRectFilled(origin, max, ui::ToU32(kChrome, 0.96f));
    dl->AddRectFilled(origin, ImVec2(max.x, origin.y + 1), ui::ToU32(kWhite, 0.06f));

    float font = ImGui::GetFontSize();
    float pad = std::round(font * 1.2f);
    float inner_pad = std::round(font * 0.7f);
    ImGui::PushID("PlayerBar");

    if (!current_scenario) {
      const char* text = "Pick a scenario to play: browse Scenarios, or search with";
      ImVec2 ts = ImGui::CalcTextSize(text);
      dl->AddText(ImVec2(origin.x + pad, origin.y + (height - ts.y) * 0.5f),
                  ui::ToU32(kTextMuted),
                  text);
      ImGui::SetCursorScreenPos(
          ImVec2(origin.x + pad + ts.x + 8, origin.y + (height - ImGui::GetFrameHeight()) * 0.5f + 3));
      ui::KeyCap(std::format("{} K", ui::PrimaryModifierName()));
      ImGui::PopID();
      return;
    }
    const std::string& name = current_scenario->name;

    // Playlist progress along the top edge.
    // Nothing plays while the menus are open: this is the scenario Play starts, or a paused run.
    auto* run_in_progress =
        dynamic_cast<Scenario*>(app_.scenario_manager().GetCurrentRunningScenario().get());
    std::string caption =
        run_in_progress != nullptr && !run_in_progress->is_done() ? "Paused" : "Selected";
    auto playlist_run = app_.playlist_manager().GetCurrentRun();
    bool in_playlist = playlist_run && playlist_run->current_index >= 0 &&
                       playlist_run->current_index < (int)playlist_run->progress_list.size() &&
                       playlist_run->progress_list[playlist_run->current_index].item.scenario() ==
                           name;
    if (in_playlist) {
      int count = (int)playlist_run->progress_list.size();
      caption = std::format("{}  ·  {} of {}",
                            playlist_run->playlist.name,
                            playlist_run->current_index + 1,
                            count);
      float f = (playlist_run->current_index + 1) / (float)std::max(1, count);
      dl->AddRectFilled(origin, ImVec2(origin.x + width * f, origin.y + 2), ui::ToU32(kAccent));
    }

    // Thumbnail.
    float thumb_h = height - inner_pad * 2;
    float thumb_w = std::round(thumb_h * 16.0f / 9.0f);
    ImVec2 thumb_min(origin.x + pad, origin.y + inner_pad);
    ImVec2 thumb_max(thumb_min.x + thumb_w, thumb_min.y + thumb_h);
    ImGui::SetCursorScreenPos(thumb_min);
    ImGui::InvisibleButton("##Thumb", ImVec2(thumb_w, thumb_h));
    bool thumb_hovered = ImGui::IsItemHovered();
    bool thumb_clicked = ImGui::IsItemClicked();
    GetScenarioThumbnails().DrawAt(dl, name, thumb_min, thumb_max, ui::FrameRounding());
    dl->AddRect(thumb_min, thumb_max, ui::ToU32(kWhite, thumb_hovered ? 0.2f : 0.08f),
                ui::FrameRounding());
    if (thumb_clicked) {
      Navigate(ShellPage::SCENARIOS);
    }
    if (thumb_hovered) {
      ImGui::SetTooltip("Show in Scenarios");
    }

    // Right side: [stats] [variation] [edit] [resume] [Play].
    float play_w = std::round(font * 8.5f);
    float play_h = std::round(height - inner_pad * 2.3f);
    float right = origin.x + width - pad;
    float play_x = right - play_w;
    ImGui::SetCursorScreenPos(ImVec2(play_x, origin.y + (height - play_h) * 0.5f));
    if (ui::PlayButton("Play", "Play", ImVec2(play_w, play_h))) {
      StartCurrentScenario();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      auto settings = app_.settings_manager().PeekSettingsForScenario(name);
      std::string key = settings.keybinds().restart_scenario().mapping1();
      ImGui::SetTooltip("%s", key.empty() ? "Start scenario"
                                          : std::format("Start scenario   {}", key).c_str());
    }

    float frame_h = ImGui::GetFrameHeight();
    float cx = play_x - 14;
    float cy = origin.y + (height - frame_h) * 0.5f;
    auto* paused_run =
        dynamic_cast<Scenario*>(app_.scenario_manager().GetCurrentRunningScenario().get());
    // A finished run has nothing to resume.
    if (paused_run != nullptr && !paused_run->is_done()) {
      std::string label = "Resume";
      float label_w = ImGui::CalcTextSize(label.c_str()).x;
      float keycap_w = ImGui::CalcTextSize("Esc").x * 0.85f + 20;
      float resume_w = std::round(label_w + ImGui::GetStyle().FramePadding.x * 2 + keycap_w);
      cx -= resume_w;
      ImGui::SetCursorScreenPos(ImVec2(cx, cy));
      ImVec2 button_pos = ImGui::GetCursorScreenPos();
      ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
      ImGui::PushStyleColor(ImGuiCol_Button, ui::WithAlpha(kWhite, 0.06f));
      bool resume = ImGui::Button("Resume##ResumeScenario", ImVec2(resume_w, 0));
      ImGui::PopStyleColor();
      ImGui::PopStyleVar();
      if (resume) {
        app_.state().scenario_run_option = ScenarioRunOption::RESUME_CURRENT;
        app_.ReturnToHomeScreen();
      }
      ImGui::SetCursorScreenPos(ImVec2(button_pos.x + resume_w - keycap_w + 6,
                                       button_pos.y + (frame_h - font) * 0.5f));
      ui::KeyCap("Esc");
      cx -= 10;
    }
    cx -= frame_h;
    ImGui::SetCursorScreenPos(ImVec2(cx, cy));
    if (ui::IconButton(icons::kEdit, "Edit scenario")) {
      ScenarioEditorOptions opts;
      opts.scenario_name = name;
      app_.PushNextScreen(CreateScenarioEditorScreen(opts));
    }
    cx -= frame_h + 4;
    ImGui::SetCursorScreenPos(ImVec2(cx, cy));
    if (ui::IconButton(icons::kTune, "Choose a variation")) {
      select_variation_dialog_.NotifyOpen(name);
    }

    // Stats.
    const CachedScenarioStats& cached = GetCachedStats(name);
    struct StatCell {
      std::string caption;
      std::string value;
      ImVec4 color;
    };
    std::vector<StatCell> cells;
    if (cached.stats.total_runs > 0) {
      cells.push_back({"Best", FormatScore(cached.stats.high_score_stats.score), kHighlight});
      cells.push_back({"Last", FormatScore(cached.stats.last_run_stats.score), kText});
      cells.push_back({"Runs", std::format("{}", cached.stats.total_runs), kText});
    } else {
      cells.push_back({"Best", "—", kTextFaint});
      cells.push_back({"Runs", "0", kTextFaint});
    }
    float value_size = std::round(font * 1.15f);
    float cell_gap = std::round(font * 1.6f);
    std::vector<float> widths;
    float stats_width = 0;
    for (const StatCell& c : cells) {
      float w = ui::CaptionWidth(c.caption);
      auto f = app_.font_manager().UseSemiBold(value_size);
      w = std::max(w, ImGui::CalcTextSize(c.value.c_str()).x);
      widths.push_back(w);
      stats_width += w + cell_gap;
    }
    float stats_x = cx - 14 - stats_width;
    float text_x = thumb_max.x + std::round(font * 0.9f);
    bool show_stats = stats_x > text_x + font * 12;
    if (show_stats) {
      float sx = stats_x + cell_gap * 0.5f;
      float caption_size = std::round(app_.font_manager().small_font_size() - 2.0f);
      float block_h = caption_size + 3 + value_size;
      float sy = std::round(origin.y + (height - block_h) * 0.5f);
      dl->AddRectFilled(ImVec2(stats_x, origin.y + inner_pad * 1.2f),
                        ImVec2(stats_x + 1, max.y - inner_pad * 1.2f),
                        ui::ToU32(kWhite, 0.06f));
      for (int i = 0; i < (int)cells.size(); ++i) {
        ui::DrawCaption(dl, ImVec2(sx, sy), cells[i].caption, ui::ToU32(kTextFaint));
        auto f = app_.font_manager().UseSemiBold(value_size);
        dl->AddText(ImVec2(sx, sy + caption_size + 3), ui::ToU32(cells[i].color),
                    cells[i].value.c_str());
        sx += widths[i] + cell_gap;
      }
    }

    // Name block.
    float text_right = (show_stats ? stats_x : cx) - 16;
    float name_size = std::round(font * 1.08f);
    float caption_size = std::round(app_.font_manager().small_font_size() - 2.0f);
    float detail_size = (float)app_.font_manager().small_font_size();
    float block_h = caption_size + 4 + name_size + 3 + detail_size;
    float ty = std::round(origin.y + (height - block_h) * 0.5f);
    dl->PushClipRect(ImVec2(text_x, origin.y), ImVec2(std::max(text_x, text_right), max.y), true);
    ui::DrawCaption(dl, ImVec2(text_x, ty), caption,
                    ui::ToU32(in_playlist ? kAccentSoft : kTextFaint));
    std::string shown;
    {
      auto f = app_.font_manager().UseSemiBold(name_size);
      shown = ui::Ellipsize(name, std::max(10.0f, text_right - text_x));
      dl->AddText(ImVec2(text_x, ty + caption_size + 4), ui::ToU32(kText), shown.c_str());
    }
    {
      auto f = app_.font_manager().UseSize(detail_size);
      dl->AddText(ImVec2(text_x, ty + caption_size + 4 + name_size + 3), ui::ToU32(kTextMuted),
                  cached.details.c_str());
    }
    dl->PopClipRect();
    ImGui::PopID();
  }

  // ------------------------------------------------------------------------------------------
  // Command palette.

  void OpenPalette() {
    palette_open_request_ = true;
  }

  std::vector<PaletteItem> BuildPaletteItems(const std::string& query) {
    std::vector<PaletteItem> items;
    auto add = [&](PaletteItem item, const std::string& match_text) {
      std::optional<int> score = FuzzyMatchScore(query, match_text);
      if (!score) {
        return;
      }
      item.score = *score;
      items.push_back(std::move(item));
    };

    for (const PageInfo& info : kPages) {
      PaletteItem item;
      item.kind = PaletteItem::Kind::PAGE;
      item.icon = info.icon;
      item.label = std::format("Go to {}", info.title);
      item.detail = info.in_top_bar ? ShortcutLabel(info.shortcut_key) : "";
      ShellPage page = info.page;
      item.run = [this, page](bool) { Navigate(page); };
      add(std::move(item), info.title);
    }
    struct Action {
      const char* icon;
      const char* label;
      std::function<void()> run;
    };
    std::vector<Action> actions = {
        {icons::kPlayArrow, "Play current scenario", [this]() { StartCurrentScenario(); }},
        {icons::kSettings, "Open settings", [this]() { OpenSettings(); }},
        {icons::kMyLocation,
         "Edit crosshairs",
         [this]() { app_.PushNextScreen(CreateCrosshairEditorScreen()); }},
        {icons::kFormatPaint,
         "Edit themes",
         [this]() { app_.PushNextScreen(CreateThemeEditorScreen()); }},
        {icons::kAddCircle,
         "Create a new scenario",
         [this]() {
           ScenarioEditorOptions opts;
           app_.PushNextScreen(CreateScenarioEditorScreen(opts));
         }},
        {icons::kTimer,
         "Reaction test",
         [this]() { app_.PushNextScreen(CreateReactionTimeScreen()); }},
        {icons::kHourglassEmpty,
         "Play time",
         [this]() { app_.PushNextScreen(CreatePlayTimeScreen()); }},
        {icons::kRefresh, "Restart FpsAimForge", [this]() { app_.RequestRestart(); }},
        {icons::kLogout, "Exit FpsAimForge", [this]() { app_.RequestExit(); }},
    };
    for (Action& action : actions) {
      PaletteItem item;
      item.kind = PaletteItem::Kind::ACTION;
      item.icon = action.icon;
      item.label = action.label;
      auto run = action.run;
      item.run = [run](bool) { run(); };
      add(std::move(item), action.label);
    }

    if (!query.empty()) {
      int scenario_count = 0;
      std::vector<PaletteItem> scenarios;
      auto names = app_.scenario_manager().scenario_names();
      for (const std::string& name : *names) {
        std::optional<int> score = FuzzyMatchScore(query, name);
        if (!score) {
          continue;
        }
        PaletteItem item;
        item.kind = PaletteItem::Kind::SCENARIO;
        item.icon = icons::kCenterFocusWeak;
        item.label = name;
        item.detail = "Scenario";
        item.score = *score - 5;
        item.run = [this, name](bool play) {
          app_.scenario_manager().SetCurrentScenario(name);
          if (play) {
            StartCurrentScenario();
          }
        };
        scenarios.push_back(std::move(item));
        ++scenario_count;
      }
      std::sort(scenarios.begin(), scenarios.end(), [](const auto& a, const auto& b) {
        return a.score > b.score;
      });
      if (scenarios.size() > 40) {
        scenarios.resize(40);
      }
      for (auto& s : scenarios) {
        items.push_back(std::move(s));
      }
      std::vector<PaletteItem> playlists;
      auto playlist_names = app_.playlist_manager().playlist_names();
      for (const std::string& name : *playlist_names) {
        std::optional<int> score = FuzzyMatchScore(query, name);
        if (!score) {
          continue;
        }
        PaletteItem item;
        item.kind = PaletteItem::Kind::PLAYLIST;
        item.icon = icons::kList;
        item.label = name;
        item.detail = "Playlist";
        item.score = *score - 8;
        item.run = [this, name](bool) {
          app_.playlist_manager().SetCurrentPlaylist(name);
          Navigate(ShellPage::PLAYLISTS);
        };
        playlists.push_back(std::move(item));
      }
      std::sort(playlists.begin(), playlists.end(), [](const auto& a, const auto& b) {
        return a.score > b.score;
      });
      if (playlists.size() > 15) {
        playlists.resize(15);
      }
      for (auto& p : playlists) {
        items.push_back(std::move(p));
      }
    }
    std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
      return a.score > b.score;
    });
    return items;
  }

  void DrawCommandPalette() {
    const char* id = "CommandPalette";
    if (palette_open_request_) {
      palette_open_request_ = false;
      palette_query_.clear();
      palette_selected_ = 0;
      palette_focus_ = true;
      palette_items_dirty_ = true;
      ImGui::OpenPopup(id);
    }
    ImVec2 display = ImGui::GetIO().DisplaySize;
    float font = ImGui::GetFontSize();
    float width = std::min(display.x - font * 4, std::round(font * 38));
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.16f), ImGuiCond_Always,
                            ImVec2(0.5f, 0));
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 10));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::CardRounding());
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ui::WithAlpha(kSurfaceHigh, 0.99f));
    bool open = ImGui::BeginPopupModal(
        id, nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (!open) {
      return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
        (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
         !ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))) {
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
      return;
    }
    if (palette_focus_) {
      ImGui::SetKeyboardFocusHere();
      palette_focus_ = false;
    }
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ui::WithAlpha(kWhite, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12, 10));
    {
      auto f = app_.font_manager().UseSize(std::round(font * 1.1f));
      if (ui::SearchField("PaletteQuery", "Scenarios, playlists, pages and actions", &palette_query_)) {
        palette_selected_ = 0;
        palette_items_dirty_ = true;
      }
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ui::Hairline();
    if (palette_items_dirty_) {
      palette_items_ = BuildPaletteItems(palette_query_);
      palette_items_dirty_ = false;
    }
    int count = (int)palette_items_.size();
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
      palette_selected_ = std::min(count - 1, palette_selected_ + 1);
      palette_scroll_to_selected_ = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
      palette_selected_ = std::max(0, palette_selected_ - 1);
      palette_scroll_to_selected_ = true;
    }
    std::optional<int> run_index;
    bool alternate = ImGui::GetIO().KeyShift;
    if ((ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
         ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) &&
        count > 0) {
      run_index = std::clamp(palette_selected_, 0, count - 1);
    }

    float row_h = std::round(font * 2.1f);
    float list_h = std::min(count, 9) * row_h + 4;
    if (count == 0) {
      ImGui::Dummy(ImVec2(0, 6));
      ui::MutedText("   Nothing matches.");
      ImGui::Dummy(ImVec2(0, 6));
    } else {
      ImGui::BeginChild("PaletteResults", ImVec2(0, list_h), 0, ImGuiWindowFlags_NoBackground);
      ImDrawList* dl = ImGui::GetWindowDrawList();
      for (int i = 0; i < count; ++i) {
        const PaletteItem& item = palette_items_[i];
        ImVec2 pos = ImGui::GetCursorScreenPos();
        float w = ImGui::GetContentRegionAvail().x;
        ImGui::PushID(i);
        bool clicked = ImGui::InvisibleButton("##Row", ImVec2(w, row_h));
        bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        if (hovered && ImGui::GetIO().MouseDelta.x * ImGui::GetIO().MouseDelta.x +
                               ImGui::GetIO().MouseDelta.y * ImGui::GetIO().MouseDelta.y > 0) {
          palette_selected_ = i;
        }
        if (clicked) {
          run_index = i;
        }
        bool selected = i == palette_selected_;
        if (selected && palette_scroll_to_selected_) {
          ImGui::SetScrollHereY(0.5f);
          palette_scroll_to_selected_ = false;
        }
        ImVec2 max(pos.x + w, pos.y + row_h);
        if (selected) {
          dl->AddRectFilled(pos, max, ui::ToU32(kAccent, 0.14f), ui::FrameRounding());
        }
        float ty = pos.y + (row_h - font) * 0.5f;
        dl->AddText(ImVec2(pos.x + 12, ty), ui::ToU32(selected ? kAccentSoft : kTextMuted),
                    item.icon);
        float label_x = pos.x + 12 + font + 12;
        float detail_w = item.detail.empty() ? 0 : ImGui::CalcTextSize(item.detail.c_str()).x;
        std::string label = ui::Ellipsize(item.label, w - (label_x - pos.x) - detail_w - 30);
        dl->AddText(ImVec2(label_x, ty), ui::ToU32(selected ? kText : ui::WithAlpha(kText, 0.9f)),
                    label.c_str());
        if (!item.detail.empty()) {
          dl->AddText(ImVec2(max.x - detail_w - 12, ty), ui::ToU32(kTextFaint), item.detail.c_str());
        }
      }
      ImGui::EndChild();
    }
    ui::Hairline();
    ImGui::Dummy(ImVec2(0, 2));
    {
      auto f = app_.font_manager().UseSmall();
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6);
      ui::KeyCap(std::format("{}{}", icons::kArrowUpward, icons::kArrowDownward));
      ImGui::SameLine(0, 6);
      ui::MutedText("move");
      ImGui::SameLine(0, 14);
      ui::KeyCap("Enter");
      ImGui::SameLine(0, 6);
      ui::MutedText("select");
      ImGui::SameLine(0, 14);
      ui::KeyCap("Shift+Enter");
      ImGui::SameLine(0, 6);
      ui::MutedText("play scenario");
      ImGui::SameLine(0, 14);
      ui::KeyCap("Esc");
      ImGui::SameLine(0, 6);
      ui::MutedText("close");
    }

    if (run_index) {
      PaletteItem item = palette_items_[*run_index];
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
      item.run(alternate);
      return;
    }
    ImGui::EndPopup();
  }

  Application& app_ = GetUiApp();
  Options options_;
  Result* result_ = nullptr;
  SelectVariationDialog select_variation_dialog_{"ShellSelectScenarioVariation",
                                                 ObjectType::SCENARIO};
  CachedScenarioStats cached_stats_;

  bool palette_open_request_ = false;
  bool palette_focus_ = false;
  bool palette_items_dirty_ = true;
  bool palette_scroll_to_selected_ = false;
  std::string palette_query_;
  int palette_selected_ = 0;
  std::vector<PaletteItem> palette_items_;
};

}  // namespace

ShellPage ToShellPage(AppScreen screen) {
  switch (screen) {
    case AppScreen::HOME:
      return ShellPage::HOME;
    case AppScreen::CREATE:
      return ShellPage::CREATE;
    case AppScreen::CUSTOMIZE:
      return ShellPage::CUSTOMIZE;
    case AppScreen::GUIDES:
      return ShellPage::GUIDES;
    case AppScreen::PLAYLISTS:
      return ShellPage::PLAYLISTS;
    case AppScreen::SCENARIOS:
      return ShellPage::SCENARIOS;
    case AppScreen::BUNDLES:
      return ShellPage::BUNDLES;
  }
  return ShellPage::HOME;
}

void RequestOpenCommandPalette() {
  g_open_palette_requested = true;
}

std::unique_ptr<AppShell> CreateAppShell() {
  return std::make_unique<AppShellImpl>();
}

}  // namespace aim
