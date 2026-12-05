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


std::string FormatSecondsLeft(float seconds) {
  int s = std::max(0, (int)std::ceil(seconds));
  return s >= 60 ? std::format("{}:{:02}", s / 60, s % 60) : std::format("{}s", s);
}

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

    // Floating glass over the live background: the navigation rail down the left, and to its
    // right the page heading, the page, and the play dock along the bottom.
    float font = ImGui::GetFontSize();
    float gap = std::round(font * 0.75f);
    bool rail_collapsed = window_size.x < font * 58;
    float rail_w = std::round(rail_collapsed ? font * 3.5f : font * 11.5f);
    float dock_h = std::round(font * 4.4f);
    auto current_scenario = app_.scenario_manager().GetCurrentScenario();

    ImVec2 rail_min(window_pos.x + gap, window_pos.y + gap);
    ImVec2 rail_max(rail_min.x + rail_w, window_pos.y + window_size.y - gap);
    DrawRail(rail_min, rail_max, rail_collapsed);

    float column_x = rail_max.x + gap;
    float column_right = window_pos.x + window_size.x - gap;
    float header_h = DrawHeader(ImVec2(column_x, rail_min.y), column_right);

    ImVec2 dock_min(column_x, rail_max.y - dock_h);
    ImVec2 dock_max(column_right, rail_max.y);
    float content_top = rail_min.y + header_h;
    float content_bottom = options.show_dock ? dock_min.y - std::round(gap * 0.75f) : rail_max.y;
    float content_h = content_bottom - content_top;
    ImVec2 panel_pad(std::round(font * 0.3f), std::round(font * 0.25f));
    if (options.page_panel) {
      ui::GlassPanel(bg, ImVec2(column_x, content_top), ImVec2(column_right, content_bottom), 0.72f,
                     ui::kCutPanel);
      panel_pad = ImVec2(std::round(font * 0.95f), std::round(font * 0.8f));
    }
    ImGui::SetCursorScreenPos(ImVec2(column_x, content_top));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, panel_pad);
    ImGui::BeginChild("Main",
                      ImVec2(column_right - column_x, std::max(1.0f, content_h)),
                      ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                          ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    draw_content();
    ImGui::EndChild();

    if (options.show_dock) {
      DrawPlayerBar(dock_min, dock_max, current_scenario);
    }
    DrawPauseMenu();

    DrawCommandPalette();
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

  void ResumeRun() {
    app_.state().scenario_run_option = ScenarioRunOption::RESUME_CURRENT;
    app_.ReturnToHomeScreen();
  }

  // ------------------------------------------------------------------------------------------
  // Pause menu: what Esc (or leaving the window) in the middle of a run brings up, over whichever
  // page is open. "Menus" puts it away and leaves the run paused, to resume from the dock.

  bool PauseRow(const char* icon, const std::string& label, const std::string& key, float width) {
    float font = ImGui::GetFontSize();
    float height = std::round(font * 2.3f);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(label.c_str(), ImVec2(width, height));
    bool hovered = ImGui::IsItemHovered();
    bool held = ImGui::IsItemActive();
    if (hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 max(pos.x + width, pos.y + height);
    float cut = ui::ChamferCut(height);
    ui::ChamferRectFilled(dl, pos, max, ui::ToU32(kWhite, held ? 0.16f : hovered ? 0.12f : 0.06f),
                          cut, ui::kCutButton);
    ui::ChamferRect(dl, pos, max, ui::ToU32(kWhite, hovered ? 0.22f : 0.10f), cut, ui::kCutButton);
    float x = pos.x + std::round(font * 1.0f);
    float ty = std::round(pos.y + (height - font) * 0.5f);
    dl->AddText(ImVec2(x, ty + 1), ui::ToU32(hovered ? kAccent : kTextMuted), icon);
    float label_size = std::round(font * 1.0f);
    std::string upper = label;
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) {
      return (char)std::toupper(c);
    });
    ui::DrawTrackedText(dl, ImVec2(x + std::round(font * 1.7f), ty), upper,
                        ui::ToU32(hovered ? kText : ui::Mix(kTextMuted, kText, 0.6f)), label_size,
                        0.06f);
    if (!key.empty()) {
      auto small = app_.font_manager().UseSize(app_.font_manager().small_font_size() - 1.0f);
      ImVec2 ks = ImGui::CalcTextSize(key.c_str());
      ImVec2 kp(max.x - ks.x - std::round(font * 1.1f), std::round(pos.y + (height - ks.y) * 0.5f));
      dl->AddRectFilled(ImVec2(kp.x - 6, kp.y - 2), ImVec2(kp.x + ks.x + 6, kp.y + ks.y + 2),
                        ui::ToU32(kWhite, 0.09f), 3);
      dl->AddText(kp, ui::ToU32(kTextMuted), key.c_str());
    }
    return clicked;
  }

  void DrawPauseMenu() {
    auto* run = dynamic_cast<Scenario*>(app_.scenario_manager().GetCurrentRunningScenario().get());
    int pause_count = app_.state().pause_count;
    bool want = options_.is_home_screen && run != nullptr && run->is_running() &&
                pause_count != pause_menu_closed_at_;
    const char* id = "PauseMenu";
    if (want && !ImGui::IsPopupOpen(id)) {
      ImGui::OpenPopup(id);
    }
    float font = ImGui::GetFontSize();
    float width = std::round(font * 24);
    float pad = std::round(font * 1.6f);
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, std::round(font * 0.45f)));
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.02f, 0.01f, 0.04f, 0.66f));
    if (ImGui::BeginPopupModal(id,
                               nullptr,
                               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBackground)) {
      if (!want) {
        ImGui::CloseCurrentPopup();
      } else {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 wmin = ImGui::GetWindowPos();
        ImVec2 wmax(wmin.x + ImGui::GetWindowSize().x, wmin.y + ImGui::GetWindowSize().y);
        ui::GlassPanel(dl, wmin, wmax, 1.6f, ui::kCutPanel);
        ui::BrandStrip(dl, wmin, ImVec2(wmax.x, wmin.y + 3), 1.0f);
        float inner = width - pad * 2;

        ui::Caption("Paused", kAccent);
        {
          auto f = app_.font_manager().UseDisplay(std::round(font * 1.6f));
          ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
          ImGui::TextUnformatted(run->scenario_name().c_str());
          ImGui::PopTextWrapPos();
        }
        // How far in, and the score so far.
        float duration = run->RunDurationSeconds();
        float elapsed = std::clamp(run->RunElapsedSeconds(), 0.0f, std::max(duration, 0.0f));
        if (duration > 0) {
          ImGui::Dummy(ImVec2(0, 2));
          ui::ProgressBar(elapsed / duration, ImVec2(inner, 4));
          ui::MutedText(std::format("{} left  ·  score {}",
                                    FormatSecondsLeft(duration - elapsed),
                                    FormatScore(run->hud_score())));
        }
        ImGui::Dummy(ImVec2(0, std::round(font * 0.5f)));

        Settings settings = app_.settings_manager().PeekSettingsForScenario(run->scenario_name());
        std::string restart_key = settings.keybinds().restart_scenario().mapping1();
        if (ui::PlayButton("PauseResume", "Resume", ImVec2(inner, std::round(font * 2.9f)))) {
          ImGui::CloseCurrentPopup();
          ResumeRun();
        }
        ImGui::Dummy(ImVec2(0, std::round(font * 0.35f)));
        if (PauseRow(icons::kRefresh, "Restart", restart_key, inner)) {
          ImGui::CloseCurrentPopup();
          app_.scenario_manager().SetCurrentScenario(run->scenario_name());
          StartCurrentScenario();
        }
        if (PauseRow(icons::kSettings, "Settings", "", inner)) {
          ImGui::CloseCurrentPopup();
          app_.PushNextScreen(CreateSettingsScreen(run->scenario_name()));
        }
        if (PauseRow(icons::kMenu, "Menus", "", inner)) {
          pause_menu_closed_at_ = pause_count;
          ImGui::CloseCurrentPopup();
        }
        ImGui::Dummy(ImVec2(0, 2));
        {
          auto f = app_.font_manager().UseSmall();
          ui::MutedText("Esc resumes. From the menus, Resume is in the bar at the bottom.");
        }
      }
      ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
  }

  // ------------------------------------------------------------------------------------------
  // Navigation rail.

  void DrawRail(const ImVec2& min, const ImVec2& max, bool collapsed) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ui::GlassPanel(dl, min, max, 1.15f, ui::kCutPanel);
    float font = ImGui::GetFontSize();
    float width = max.x - min.x;
    float pad = std::round(font * (collapsed ? 0.5f : 0.95f));
    float frame_h = ImGui::GetFrameHeight();

    ImGui::SetCursorScreenPos(min);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4, 2));
    ImGui::BeginChild("Rail",
                      ImVec2(width, max.y - min.y),
                      0,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* rdl = ImGui::GetWindowDrawList();

    // Brand.
    float logo = std::round(font * 1.85f);
    float top = min.y + std::round(font * 1.0f);
    ImVec2 logo_pos(collapsed ? std::round(min.x + (width - logo) * 0.5f) : min.x + pad, top);
    ImGui::SetCursorScreenPos(logo_pos);
    if (app_.logo_texture().is_loaded()) {
      ImGui::Image(app_.logo_texture().GetImTextureId(), ImVec2(logo, logo));
    } else {
      ImGui::Dummy(ImVec2(logo, logo));
    }
    if (ImGui::IsItemClicked()) {
      Navigate(ShellPage::HOME);
    }
    if (!collapsed) {
      float size = std::round(font * 1.4f);
      ui::DrawTrackedText(rdl,
                          ImVec2(logo_pos.x + logo + std::round(font * 0.6f),
                                 std::round(top + (logo - size) * 0.5f - size * 0.04f)),
                          "GYAR",
                          ui::ToU32(kText),
                          size,
                          0.16f);
    }
    float y = top + logo + std::round(font * 0.9f);
    ui::BrandTick(rdl, ImVec2(min.x + pad, y), width - pad * 2, 2);
    y += std::round(font * 1.1f);

    // Pages.
    ImGui::SetCursorScreenPos(ImVec2(min.x, y));
    for (const PageInfo& info : kPages) {
      if (!info.in_top_bar) {
        continue;
      }
      std::string tip = collapsed ? std::format("{}   {}", info.title, ShortcutLabel(info.shortcut_key))
                                  : ShortcutLabel(info.shortcut_key);
      if (ui::RailNavItem(info.icon, info.title, options_.page == info.page, collapsed, tip)) {
        Navigate(info.page);
      }
    }

    // Under the pages, from the bottom up: quit, settings, tools. Always in the same place; a
    // notice (an update, no audio device) sits above them when there is one.
    float row_h = std::round(font * 1.9f) + 2;
    float y_actions = max.y - std::round(font * 0.6f) - row_h * 3;
    rdl->AddRectFilled(ImVec2(min.x + pad, y_actions - std::round(font * 0.45f)),
                       ImVec2(max.x - pad, y_actions - std::round(font * 0.45f) + 1),
                       ui::ToU32(kWhite, 0.08f));
    if (options_.update_available) {
      ImGui::SetCursorScreenPos(ImVec2(min.x, y_actions - std::round(font * 0.9f) - row_h));
      if (ui::RailAction(icons::kDownload, "Update", collapsed, "Bundle pack updates are available",
                         &kAccent)) {
        result_->do_update_clicked = true;
      }
    } else if (!app_.is_audio_available()) {
      ImGui::SetCursorScreenPos(ImVec2(min.x, y_actions - std::round(font * 0.9f) - row_h));
      ui::RailAction(icons::kVolumeOff, "No audio", collapsed,
                     "No audio device available. Plug one in and restart the app to fix.",
                     &kHighlight);
    }
    ImGui::SetCursorScreenPos(ImVec2(min.x, y_actions));
    if (ui::RailAction(icons::kApps, "Tools", collapsed,
                       "Reaction test, play time, editors and bundles")) {
      ImGui::OpenPopup("ToolsMenu");
    }
    // Menus open beside the rail, level with their row.
    ImGui::SetNextWindowPos(ImVec2(max.x + 6, ImGui::GetItemRectMax().y), ImGuiCond_Always,
                            ImVec2(0.0f, 1.0f));
    DrawToolsMenu();
    if (ui::RailAction(icons::kSettings, "Settings", collapsed,
                       std::format("{}+,", ui::PrimaryModifierName()))) {
      OpenSettings();
    }
    if (ui::RailAction(icons::kPowerSettingsNew, "Quit", collapsed, "Quit or restart gyar")) {
      ImGui::OpenPopup("PowerMenu");
    }
    ImGui::SetNextWindowPos(ImVec2(max.x + 6, ImGui::GetItemRectMax().y), ImGuiCond_Always,
                            ImVec2(0.0f, 1.0f));
    DrawPowerMenu();
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
  }

  // ------------------------------------------------------------------------------------------
  // Heading and search. Returns the height used.

  float DrawHeader(const ImVec2& origin, float right) {
    float font = ImGui::GetFontSize();
    float frame_h = ImGui::GetFrameHeight();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    float search_w = std::round(std::min(font * 19.0f, (right - origin.x) * 0.42f));
    float search_h = std::round(frame_h * 1.12f);
    ImVec2 search_pos(right - search_w, origin.y);
    ImGui::SetCursorScreenPos(search_pos);
    {
      bool clicked = ImGui::InvisibleButton("##OpenPalette", ImVec2(search_w, search_h));
      bool hovered = ImGui::IsItemHovered();
      if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      }
      ImVec2 max(search_pos.x + search_w, search_pos.y + search_h);
      ui::GlassPanel(dl, search_pos, max, hovered ? 1.5f : 1.0f, ui::kCutButton);
      float tx = search_pos.x + std::round(font * 0.75f);
      float ty = std::round(search_pos.y + (search_h - font) * 0.5f);
      dl->AddText(ImVec2(tx, ty), ui::ToU32(hovered ? kAccent : kTextMuted), icons::kSearch);
      dl->AddText(ImVec2(tx + font + 8, ty), ui::ToU32(kTextMuted), "Search scenarios, playlists, actions");
      std::string keys = std::format("{} K", ui::PrimaryModifierName());
      auto small = app_.font_manager().UseSize(app_.font_manager().small_font_size() - 1.0f);
      ImVec2 ks = ImGui::CalcTextSize(keys.c_str());
      ImVec2 kp(max.x - ks.x - std::round(font * 0.9f), std::round(search_pos.y + (search_h - ks.y) * 0.5f));
      dl->AddRectFilled(ImVec2(kp.x - 5, kp.y - 2), ImVec2(kp.x + ks.x + 5, kp.y + ks.y + 2),
                        ui::ToU32(kWhite, 0.08f), 3);
      dl->AddText(kp, ui::ToU32(kTextMuted), keys.c_str());
      if (clicked) {
        OpenPalette();
      }
    }

    float height = search_h + std::round(font * 0.55f);
    if (options_.hide_title) {
      return height;
    }
    const PageInfo& info = GetPageInfo(options_.page);
    std::string title = options_.title_override.empty() ? info.title : options_.title_override;
    std::string subtitle =
        options_.subtitle_override.empty() ? info.subtitle : options_.subtitle_override;
    float x = origin.x + std::round(font * 0.3f);
    float h = ui::DrawPageHeading(dl, ImVec2(x, origin.y), title, subtitle, search_pos.x - x - font,
                                  right - x);
    return std::max(height, h + std::round(font * 0.9f));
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
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10, 7));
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
    ImGui::PopStyleVar(2);
  }

  void DrawPowerMenu() {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10, 7));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 8));
    if (ImGui::BeginPopup("PowerMenu")) {
      if (MenuRow(icons::kRefresh, "Restart")) {
        app_.RequestRestart();
      }
      if (MenuRow(icons::kLogout, "Exit gyar")) {
        app_.RequestExit();
      }
      ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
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

  void DrawPlayerBar(const ImVec2& dock_min,
                     const ImVec2& dock_max,
                     const std::optional<ScenarioItem>& current_scenario) {
    ImVec2 origin = dock_min;
    float width = dock_max.x - dock_min.x;
    float height = dock_max.y - dock_min.y;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 max = dock_max;
    ui::GlassPanel(dl, origin, max, 1.3f, ui::kCutPanel);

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
    std::string caption = run_in_progress != nullptr && run_in_progress->is_running() &&
                                  run_in_progress->scenario_name() == name
                              ? "Paused"
                              : "Selected";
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

    // Right side: [stats] [variation] [edit] [resume] [Play]. On the results of a run of this
    // scenario, Play is "again".
    bool again = options_.page == ShellPage::RESULTS && options_.subtitle_override == name;
    float play_w = std::round(font * (again ? 10.5f : 8.5f));
    float play_h = std::round(height - inner_pad * 2.3f);
    float right = origin.x + width - pad;
    float play_x = right - play_w;
    auto settings = app_.settings_manager().PeekSettingsForScenario(name);
    std::string restart_key = settings.keybinds().restart_scenario().mapping1();
    auto* paused_run =
        dynamic_cast<Scenario*>(app_.scenario_manager().GetCurrentRunningScenario().get());
    // A finished run has nothing to resume, and one that never started is just a new run.
    bool can_resume = paused_run != nullptr && paused_run->is_running();
    // While this scenario's run is paused, the main button carries on with it.
    bool resume_is_main = can_resume && paused_run->scenario_name() == name;
    ImGui::SetCursorScreenPos(ImVec2(play_x, origin.y + (height - play_h) * 0.5f));
    if (ui::PlayButton("Play", resume_is_main ? "Resume" : again ? "Play again" : "Play",
                       ImVec2(play_w, play_h))) {
      if (resume_is_main) {
        ResumeRun();
      } else {
        StartCurrentScenario();
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      if (resume_is_main) {
        ImGui::SetTooltip("Carry on with the paused run   Esc");
      } else {
        ImGui::SetTooltip("%s", restart_key.empty()
                                    ? "Start scenario"
                                    : std::format("Start scenario   {}", restart_key).c_str());
      }
    }

    float frame_h = ImGui::GetFrameHeight();
    float cx = play_x - 14;
    float cy = origin.y + (height - frame_h) * 0.5f;
    if (can_resume) {
      // Beside it: start over, or (with another scenario selected) go back to the paused run.
      std::string label = resume_is_main ? std::format("{}  Restart", icons::kRefresh)
                                         : std::format("{}  Resume paused run", icons::kPlayArrow);
      float w = std::round(ImGui::CalcTextSize(label.c_str()).x +
                           ImGui::GetStyle().FramePadding.x * 2);
      cx -= w;
      ImGui::SetCursorScreenPos(ImVec2(cx, cy));
      ImGui::PushStyleColor(ImGuiCol_Button, ui::WithAlpha(kWhite, 0.08f));
      bool clicked = ImGui::Button((label + "##DockSecondary").c_str(), ImVec2(w, 0));
      ImGui::PopStyleColor();
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        if (resume_is_main) {
          ImGui::SetTooltip("%s", restart_key.empty()
                                      ? "Start this scenario over"
                                      : std::format("Start this scenario over   {}", restart_key)
                                            .c_str());
        } else {
          ImGui::SetTooltip("%s   Esc", paused_run->scenario_name().c_str());
        }
      }
      if (clicked) {
        if (resume_is_main) {
          StartCurrentScenario();
        } else {
          ResumeRun();
        }
      }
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
        {icons::kRefresh, "Restart gyar", [this]() { app_.RequestRestart(); }},
        {icons::kLogout, "Exit gyar", [this]() { app_.RequestExit(); }},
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
  // The pause count the pause menu was last put away at (see DrawPauseMenu).
  int pause_menu_closed_at_ = -1;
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
