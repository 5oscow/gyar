#include "home_screen.h"

#include <optional>

#include "SDL3/SDL.h"  // IWYU pragma: keep
#include "aim/common/files.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/log.h"
#include "aim/common/mat_icons.h"
#include "aim/common/simple_types.h"
#include "aim/core/bundle_manager.h"
#include "aim/core/bundle_pack_update_manager.h"
#include "aim/core/guide_manager.h"
#include "aim/core/history_manager.h"
#include "aim/core/local_store.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/settings_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/proto/scenario.pb.h"
#include "aim/scenario/scenario.h"
#include "aim/scenario/scenario_factory.h"
#include "aim/ui/app_shell.h"
#include "aim/ui/bundle_pack_update_dialog.h"
#include "aim/ui/bundle_ui.h"
#include "aim/ui/create_page.h"
#include "aim/ui/customize_page.h"
#include "aim/ui/guide_ui.h"
#include "aim/ui/home_dashboard.h"
#include "aim/ui/object_browser.h"
#include "aim/ui/playlist_ui.h"
#include "aim/ui/scenario_ui.h"
#include "aim/ui/stats/stats_screen.h"
#include "aim/ui/ui_screen.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"
#include "imgui/backends/imgui_impl_sdl3.h"

namespace aim {
namespace {

const char* kSelectedAppScreenKey = "SelectedAppScreen";

class SetInitialDpiDialog {
 public:
  void NotifyOpen() {
    popup_.Open();
  }

  std::optional<int> Draw() {
    ImGui::IdGuard cid("SetInitialDpiDialog");
    std::optional<int> set_dpi;
    if (popup_.Begin()) {
      ImGui::AlignTextToFramePadding();
      ImGui::Text("What is your mouse DPI?");
      ImGui::SameLine();
      ImGui::HelpMarker("DPI is used to calculate sensitivity given a cm/360 value.");

      if (ImGui::Button("400")) {
        set_dpi = 400;
      }
      ImGui::SameLine();
      if (ImGui::Button("800")) {
        set_dpi = 800;
      }
      ImGui::SameLine();
      if (ImGui::Button("1600")) {
        set_dpi = 1600;
      }
      ImGui::SameLine();
      if (ImGui::Button("3200")) {
        set_dpi = 3200;
      }

      ImGui::Spacing();

      float char_x = ImGui::GetDefaultCharSizeX();
      ImGui::SetNextItemWidth(ImGui::FitInputWidth(char_x * 12, "0000", true));
      ImGui::InputInt("##DpiInput", &dpi_input_value_, 100, 200);

      ImGui::SameLine();
      bool is_valid = dpi_input_value_ > 0;
      if (!is_valid) {
        ImGui::BeginDisabled();
      }
      if (ImGui::Button("Set")) {
        set_dpi = dpi_input_value_;
      }
      if (!is_valid) {
        ImGui::EndDisabled();
      }

      if (set_dpi) {
        popup_.Close();
      }
      popup_.End();
    }
    return set_dpi;
  }

 private:
  int dpi_input_value_ = 800;
  ImGui::Popup popup_{"SetDpiDialog"};
};

class HomeScreen : public UiScreen {
 public:
  HomeScreen() : UiScreen() {
    playlist_component_ = CreatePlaylistComponent();
    playlist_list_component_ = CreatePlaylistListComponent(this);
    bundle_ui_component_ = CreateBundleUiComponent(this);
    scenarios_component_ = CreateScenariosComponent();
    guides_component_ = CreateGuidesComponent();

    auto selected_app_screen = app_.local_store().GetInt(kSelectedAppScreenKey);
    if (selected_app_screen) {
      app_screen_ = static_cast<AppScreen>(*selected_app_screen);
    }

    auto last_playlist = app_.history_manager().GetRecentViews(ObjectType::PLAYLIST, 1);
    if (last_playlist.size() > 0) {
      std::string name = last_playlist[0].name;
      if (name.size() > 0) {
        app_.playlist_manager().SetCurrentPlaylist(name);
      }
    }

    auto last_scenario = app_.history_manager().GetRecentViews(ObjectType::SCENARIO, 1);
    if (last_scenario.size() > 0) {
      app_.scenario_manager().SetCurrentScenario(last_scenario[0].name);
    }

    auto last_guide = app_.history_manager().GetRecentViews(ObjectType::GUIDE, 1);
    if (last_guide.size() > 0) {
      app_.guide_manager().SetCurrentGuide(last_guide[0].name);
    }
  }

  void OnTickStart() override {
    if (state_.go_to_app_screen) {
      app_screen_ = *state_.go_to_app_screen;
      app_.local_store().PutInt(kSelectedAppScreenKey, (int)app_screen_);
      state_.go_to_app_screen = {};
    }
    auto run_option = state_.scenario_run_option;
    if (run_option) {
      if (*run_option == ScenarioRunOption::START_CURRENT) {
        RunCurrentScenario();
      }
      if (*run_option == ScenarioRunOption::RESUME_CURRENT) {
        ResumeCurrentScenario();
      }
      if (*run_option == ScenarioRunOption::PLAYLIST_NEXT) {
        HandlePlaylistNext(/*only_if_selected_is_in_playlist=*/false);
      }
      if (*run_option == ScenarioRunOption::NEXT_KEY) {
        HandlePlaylistNext(/*only_if_selected_is_in_playlist=*/true);
      }
    }
    state_.scenario_run_option = {};

    HandleCheckForBundleUpdate();
  }

  void HandleCheckForBundleUpdate() {
    if (bundle_packs_updated_) {
      return;
    }
    if (bundle_pack_updates_available_.has_value()) {
      return;
    }

    std::vector<std::string> bundle_packs_to_check;
    for (const std::string& pack_name : app_.bundle_manager().GetBundlePackNames()) {
      auto maybe_pack = app_.bundle_manager().GetBundlePackInfo(pack_name);
      if (maybe_pack && maybe_pack->automatically_check_for_updates()) {
        bundle_packs_to_check.push_back(pack_name);
      }
    }

    bundle_pack_updates_available_ =
        app_.bundle_pack_update_manager().GetBundlePacksNeedingUpdate(bundle_packs_to_check);
  }

  void RunCurrentScenario() {
    if (!GetCurrentScenario().has_value()) {
      return;
    }
    ScenarioItem current_scenario = *GetCurrentScenario();
    app_.history_manager().UpdateRecentView(ObjectType::SCENARIO, current_scenario.name);

    auto run = app_.playlist_manager().GetCurrentRun();
    if (run) {
      app_.history_manager().UpdateRecentView(ObjectType::PLAYLIST, run->playlist.name);
    }
    CreateScenarioParams params;
    params.name = current_scenario.name;
    std::optional<ScenarioDef> evaluated_def =
        app_.scenario_manager().GetEvaluatedScenarioDef(current_scenario.name);
    if (!evaluated_def) {
      std::string msg = std::format("Unable to evaluate scenario \"{}\".\n{}",
                                    current_scenario.name,
                                    MessageToJson(current_scenario.unevaluated_def));
      Logger::get()->warn("{}", msg);
      notification_popup_.NotifyOpen(msg);
      return;
    }
    params.def = *evaluated_def;
    std::shared_ptr<Screen> running_scenario = CreateScenario(params);
    if (!running_scenario) {
      std::string msg = std::format(
          "Invalid scenario \"{}\".\n{}", current_scenario.name, MessageToJson(params.def));
      Logger::get()->warn("{}", msg);
      notification_popup_.NotifyOpen(msg);
      return;
    }
    app_.scenario_manager().SetCurrentRunningScenario(running_scenario);
    PushNextScreen(running_scenario);
  }

  void ResumeCurrentScenario() {
    if (app_.scenario_manager().has_running_scenario()) {
      PushNextScreen(app_.scenario_manager().GetCurrentRunningScenario());
    }
  }

  void DrawScreen() override {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    bool visible = app_.BeginFullscreenWindow();
    ImGui::PopStyleVar();
    if (visible) {
      DrawScreenInternal();
    }
    ImGui::End();
  }

  void OnAttachUi() override {}
  bool WantsFocusScrim() override {
    return false;
  }

  void DrawScreenInternal() {
    ImGui::IdGuard cid("HomePage");

    notification_popup_.Draw();

    std::optional<int> set_dpi = set_dpi_dialog_.Draw();
    if (set_dpi) {
      auto updater = app_.settings_manager().CreateUpdater();
      updater.settings.set_dpi(*set_dpi);
      updater.SaveIfChangesMade("");
    }

    Settings settings = app_.settings_manager().GetCurrentSettings();
    if (settings.dpi() <= 0) {
      set_dpi_dialog_.NotifyOpen();
    }

    bool needs_update = !bundle_packs_updated_ && bundle_pack_updates_available_.has_value() &&
                        !bundle_pack_updates_available_->empty();

    AppShell::Options shell_options;
    shell_options.page = ToShellPage(app_screen_);
    shell_options.is_home_screen = true;
    shell_options.update_available = needs_update;
    // Home greets you itself and is all tiles, with its own Play.
    shell_options.hide_title = app_screen_ == AppScreen::HOME;
    shell_options.page_panel = app_screen_ != AppScreen::HOME;
    // The create page plays what it builds, not the selected scenario.
    shell_options.show_dock = app_screen_ != AppScreen::HOME && app_screen_ != AppScreen::CREATE;
    AppShell::Result shell_result;
    app_shell_->Draw(shell_options, &shell_result, [&]() { DrawPageContent(); });

    if (shell_result.navigate_to && *shell_result.navigate_to != app_screen_) {
      app_screen_ = *shell_result.navigate_to;
      app_.local_store().PutInt(kSelectedAppScreenKey, (int)app_screen_);
    }

    if (shell_result.do_update_clicked && bundle_pack_updates_available_.has_value()) {
      std::vector<BundlePackUpdateDialog::Item> items;
      for (auto& entry : *bundle_pack_updates_available_) {
        const std::string& pack_name = entry.first;
        auto maybe_pack = app_.bundle_manager().GetBundlePackInfo(pack_name);
        if (maybe_pack) {
          items.push_back({});
          auto& item = items.back();
          item.bundle_pack_name = pack_name;
          item.url = maybe_pack->source_url();
        }
      }
      if (items.size() > 0) {
        bundle_pack_update_dialog_->NotifyOpen(items);
      }
    }

    std::vector<std::string> updated_bundle_packs;
    bundle_pack_update_dialog_->Draw(&updated_bundle_packs);
    if (!updated_bundle_packs.empty()) {
      bundle_packs_updated_ = true;
      if (bundle_pack_updates_available_.has_value()) {
        app_.bundle_pack_update_manager().MarkBundlePacksUpdated(updated_bundle_packs,
                                                                 *bundle_pack_updates_available_);
      }
    }
  }

  void DrawPageContent() {
    if (ImGui::BeginChild("PrimaryContent")) {
      if (app_screen_ == AppScreen::SCENARIOS) {
        scenarios_component_->Show();
      }
      if (app_screen_ == AppScreen::PLAYLISTS) {
        DrawPlaylistsScreen();
      }
      if (app_screen_ == AppScreen::BUNDLES) {
        bundle_ui_component_->Show();
      }
      if (app_screen_ == AppScreen::GUIDES) {
        guides_component_->Show();
      }
      if (app_screen_ == AppScreen::HOME) {
        home_dashboard_->Draw();
      }
      if (app_screen_ == AppScreen::CREATE) {
        create_page_->Draw();
      }
      if (app_screen_ == AppScreen::CUSTOMIZE) {
        customize_page_->Draw();
      }
      last_app_screen_ = app_screen_;
    }
    ImGui::EndChild();
  }

  void OnEvent(const SDL_Event& event, bool user_is_typing) override {
    Settings settings = app_.settings_manager().GetCurrentSettings();
    if (user_is_typing) {
      return;
    }
    if (IsMappableKeyDownEvent(event)) {
      auto current_scenario = GetCurrentScenario();
      std::string scenario_name = current_scenario ? current_scenario->name : "";
      HandleDefaultScenarioEvents(event, user_is_typing, scenario_name);

      if (event.key.key == SDLK_ESCAPE) {
        state_.scenario_run_option = ScenarioRunOption::RESUME_CURRENT;
      }
    }
  }

 private:
  std::optional<ScenarioItem> GetCurrentScenario() {
    return app_.scenario_manager().GetCurrentScenario();
  }

  std::string GetCurrentScenarioId() {
    auto scenario = app_.scenario_manager().GetCurrentScenario();
    if (scenario.has_value()) {
      return scenario->name;
    }
    return "";
  }

  void HandlePlaylistNext(bool only_if_selected_is_in_playlist) {
    std::shared_ptr<PlaylistRun> run = app_.playlist_manager().GetCurrentRun();
    if (run == nullptr) {
      RunCurrentScenario();
      return;
    }
    // "Next" moves on through the playlist, but only while the selected scenario is part of it:
    // after picking something else to play, it starts that instead of jumping back.
    auto current = app_.scenario_manager().GetCurrentScenario();
    if (only_if_selected_is_in_playlist && current) {
      bool in_playlist = false;
      for (const PlaylistItemProgress& progress : run->progress_list) {
        in_playlist = in_playlist || progress.item.scenario() == current->name;
      }
      if (!in_playlist) {
        RunCurrentScenario();
        return;
      }
    }
    std::optional<std::string> next_scenario = run->Next();
    if (next_scenario) {
      app_.scenario_manager().SetCurrentScenario(*next_scenario);
    }
    RunCurrentScenario();
  }

  void DrawPlaylistsScreen() {
    ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV;
    if (ImGui::BeginTable("PlaylistColumns", 2, flags)) {
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, GetDefaultObjectBrowserWidth());
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);

      ImGui::TableNextColumn();

      if (ImGui::BeginChild("Playlists")) {
        playlist_list_component_->Show();
      }
      ImGui::EndChild();

      ImGui::TableNextColumn();
      DrawCurrentPlaylistScreen();

      ImGui::EndTable();
    }
  }

  void DrawCurrentPlaylistScreen() {
    ImVec2 sz = ImVec2(0.0f, 0.0f);
    std::shared_ptr<PlaylistRun> run = app_.playlist_manager().GetCurrentRun();
    if (run) {
      PlaylistComponent::Options options;
      options.is_playlist_screen = true;
      playlist_component_->Show(run, options);
    }
  }

  AppScreen app_screen_ = AppScreen::HOME;
  std::optional<AppScreen> last_app_screen_;

  std::unique_ptr<PlaylistComponent> playlist_component_;
  std::unique_ptr<PlaylistListComponent> playlist_list_component_;
  std::unique_ptr<BundleUiComponent> bundle_ui_component_;
  std::unique_ptr<ScenariosComponent> scenarios_component_;
  std::unique_ptr<GuidesComponent> guides_component_;
  SetInitialDpiDialog set_dpi_dialog_;
  std::unique_ptr<BundlePackUpdateDialog> bundle_pack_update_dialog_ =
      CreateBundlePackUpdateDialog();
  std::unique_ptr<AppShell> app_shell_ = CreateAppShell();
  std::unique_ptr<HomeDashboard> home_dashboard_ = CreateHomeDashboard();
  std::unique_ptr<CreatePage> create_page_ = CreateCreatePage();
  std::unique_ptr<CustomizePage> customize_page_ = CreateCustomizePage();
  ImGui::NotificationPopup notification_popup_{"Notification"};

  // The bundle packs that have updates available.
  std::optional<std::unordered_map<std::string, std::string>> bundle_pack_updates_available_;
  bool bundle_packs_updated_ = false;
};

}  // namespace

std::shared_ptr<Screen> CreateHomeScreen() {
  return std::make_shared<HomeScreen>();
}

}  // namespace aim
