#include "scenario_ui.h"

#include <optional>
#include <string>

#include "absl/algorithm/container.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/name_util.h"
#include "aim/common/resource_name.h"
#include "aim/common/times.h"
#include "aim/common/util.h"
#include "aim/core/application.h"
#include "aim/core/bundle_manager.h"
#include "aim/core/guide_manager.h"
#include "aim/core/history_manager.h"
#include "aim/core/playlist_manager.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/ui/editor/scenario_editor_common.h"
#include "aim/ui/editor/scenario_editor_screen.h"
#include "aim/ui/object_browser.h"
#include "aim/ui/scenario_preview.h"
#include "aim/ui/select_variation_dialog.h"
#include "aim/ui/stats/stats_screen.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"

namespace aim {
namespace {

class CreateLevelsPlaylistDialog {
 public:
  void NotifyOpen(const std::string& scenario_name) {
    open_ = true;
    scenario_name_ = GetNameInfo(scenario_name).base_name;
  }

  bool Draw(Application& app) {
    ImGui::IdGuard cid("CreateLevelsPlaylistDialogContent");
    bool did_add = false;
    if (is_open_) {
      if (ImGui::BeginDefaultPopupModal(id_.c_str(), &is_open_)) {
        ImGui::SimpleDropdown("BundlePicker",
                              name_.mutable_bundle_name(),
                              bundle_names_,
                              ImGui::GetFrameHeight() * 9);
        ImGui::SameLine();
        ImGui::InputText("##RelativeNameInput", name_.mutable_relative_name());

        ImGui::Spacing();
        if (ImGui::Button("Create playlist")) {
          auto taken_names =
              app.playlist_manager().GetAllRelativeNamesInBundle(name_.bundle_name());
          *name_.mutable_relative_name() = MakeUniqueName(name_.relative_name(), taken_names);
          PlaylistDef def;
          auto* levels = def.mutable_levels();
          levels->set_base_scenario(scenario_name_);
          levels->set_max_level(40);
          app.playlist_manager().UpdatePlaylist(name_.full_name(), def);
          bool saved = app.bundle_manager().SaveDirtyBundles();
          if (saved) {
            app.playlist_manager().SetCurrentPlaylist(name_.full_name());
            app.history_manager().UpdateRecentView(ObjectType::PLAYLIST, name_.full_name());
            app.state().go_to_app_screen = AppScreen::PLAYLISTS;
            did_add = true;
          }
          // TODO: Error popup if failed to save.
          ImGui::CloseCurrentPopup();
          is_open_ = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
          is_open_ = false;
          ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
      }
    }
    if (open_) {
      ImGui::OpenPopup(id_.c_str());
      open_ = false;
      is_open_ = true;
      bundle_names_ = app.bundle_manager().GetWritableBundleNames();

      name_ = ResourceName::Parse(scenario_name_);
      if (app.bundle_manager().IsBundleReadonly(name_.bundle_name())) {
        *name_.mutable_bundle_name() = kUserBundleName;
      }
    }
    return did_add;
  }

 private:
  bool open_ = false;
  bool is_open_ = false;
  std::string scenario_name_;

  ResourceName name_;
  std::vector<std::string> bundle_names_;
  std::string id_ = "CreateLevelsPlaylistDialog";
};

struct ScenarioDialogs {
  ImGui::ConfirmationDialog<std::string> delete_confirmation_dialog{"DeleteConfirmationDialog"};
  CreateLevelsPlaylistDialog create_levels_playlist_dialog;
  SelectVariationDialog select_variation_dialog{"SelectScenarioVariation", ObjectType::SCENARIO};
};

// TODO: Share with ObjectBrowser menu somehow.
void DrawScenarioRightClickMenu(const char* popup_id,
                                const std::string& scenario_name,
                                ScenarioDialogs* dialogs,
                                Application& app) {
  if (!ImGui::BeginPopupContextItem(popup_id)) {
    return;
  }

  bool is_readonly = app.bundle_manager().IsBundleReadonly(GetBundleName(scenario_name));
  if (ImGui::Selectable(std::format("{} Play", icons::kPlayArrow))) {
    app.scenario_manager().SetCurrentScenario(scenario_name);
    app.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
    app.ReturnToHomeScreen();
  }
  ImGui::SpacedSeparator();
  if (!is_readonly && ImGui::Selectable(std::format("{} Edit", icons::kEdit))) {
    ScenarioEditorOptions opts;
    opts.scenario_name = scenario_name;
    app.PushNextScreen(CreateScenarioEditorScreen(opts));
  }
  if (ImGui::Selectable(std::format("{} Duplicate", icons::kContentCopy))) {
    ScenarioEditorOptions opts;
    opts.scenario_name = scenario_name;
    opts.is_new_copy = true;
    app.PushNextScreen(CreateScenarioEditorScreen(opts));
  }
  if (ImGui::Selectable(std::format("{} Choose a variation", icons::kTune))) {
    dialogs->select_variation_dialog.NotifyOpen(scenario_name);
  }
  if (ImGui::Selectable(std::format("{} Clear variation", icons::kClear))) {
    NameInfo clear_name = GetNameInfo(scenario_name);
    clear_name.ClearVariations();
    std::string new_name = clear_name.GetFullName();
    app.scenario_manager().SetCurrentScenario(new_name);
    app.history_manager().UpdateRecentView(ObjectType::SCENARIO, new_name);
  }
  if (ImGui::Selectable(std::format("{} Remove from recents", icons::kClear))) {
    app.history_manager().DeleteRecentView(ObjectType::SCENARIO, scenario_name);
  }
  if (ImGui::BeginMenu(std::format("{} Add to playlist", icons::kPlaylistAdd).c_str())) {
    ImGui::LoopId playlist_loop_id;
    std::string selected_playlist;
    auto recent_playlists = app.history_manager().GetCachedRecentNames(ObjectType::PLAYLIST);
    int playlist_count = 0;
    for (int i = 0; i < recent_playlists->size(); ++i) {
      if (playlist_count >= 6) {
        break;
      }
      const std::string& playlist_name = (*recent_playlists)[i];
      auto id = playlist_loop_id.Get("AddToPlaylist");
      auto maybe_playlist = app.playlist_manager().GetPlaylist(playlist_name);
      if (!maybe_playlist.has_value() || maybe_playlist->def().has_levels()) {
        continue;
      }
      playlist_count++;
      if (ImGui::MenuItem(playlist_name.c_str())) {
        selected_playlist = playlist_name;
      }
    }
    if (selected_playlist.size() > 0) {
      app.playlist_manager().AddScenarioToPlaylist(selected_playlist, scenario_name);
      app.bundle_manager().SaveBundle(ResourceName::Parse(selected_playlist).bundle_name());
    }
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu(std::format("{} More", icons::kMoreHoriz).c_str())) {
    if (ImGui::Selectable("View stats")) {
      app.PushNextScreen(CreateStatsScreen(
          scenario_name, app.stats_manager().GetLatestRunId(scenario_name), false));
    }
    if (ImGui::Selectable("Duplicate as a reference")) {
      ScenarioEditorOptions opts;
      opts.scenario_name = scenario_name;
      opts.is_new_copy = true;
      opts.copy_as_reference = true;
      app.PushNextScreen(CreateScenarioEditorScreen(opts));
    }
    if (ImGui::Selectable("Create levels playlist")) {
      dialogs->create_levels_playlist_dialog.NotifyOpen(scenario_name);
    }
    ImGui::EndMenu();
  }
  if (!is_readonly) {
    ImGui::SpacedSeparator();
    if (ImGui::Selectable(std::format("{} Delete", icons::kDelete))) {
      std::string base_name = GetNameInfo(scenario_name).base_name;
      dialogs->delete_confirmation_dialog.NotifyOpen(std::format("Delete \"{}\"?", base_name),
                                                     base_name);
    }
  }
  ImGui::EndPopup();
}

class ScenariosComponentImpl : public ScenariosComponent {
 public:
  void Show() override {
    std::optional<std::string> scenario_to_delete =
        dialogs_.delete_confirmation_dialog.Draw("Delete");
    if (scenario_to_delete) {
      auto maybe_scenario = app_.scenario_manager().GetScenario(*scenario_to_delete);
      if (maybe_scenario.has_value()) {
        app_.scenario_manager().DeleteScenario(maybe_scenario->name);
        app_.bundle_manager().SaveDirtyBundles();
      }
    }
    dialogs_.create_levels_playlist_dialog.Draw(app_);

    std::string updated_scenario_variation_name;
    if (dialogs_.select_variation_dialog.Draw(&updated_scenario_variation_name)) {
      app_.scenario_manager().SetCurrentScenario(updated_scenario_variation_name);
      // TODO: Add to history?
    }

    ImGuiTableFlags flags = ImGuiTableFlags_BordersInnerV;
    bool grid = browser_->IsGridView();
    if (ImGui::BeginTable(grid ? "ScenarioGridColumns" : "ScenarioColumns", 2, flags)) {
      if (grid) {
        // Cards get the room; the selected scenario sits in a panel on the right.
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed,
                                std::round(ImGui::GetFontSize() * 26));
      } else {
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, GetDefaultObjectBrowserWidth());
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
      }

      ImGui::TableNextColumn();
      DrawScenarioBrowserPanel();

      ImGui::TableNextColumn();
      DrawCurrentScenarioPanel();

      ImGui::EndTable();
    }
  }

 private:
  void DrawScenarioBrowserPanel() {
    ImGui::IdGuard cid("ScenarioBrowser");
    ObjectBrowser::Result result;
    browser_->Draw(&result);
    if (result.create_new_clicked) {
      ScenarioEditorOptions opts;
      opts.scenario_name = "";
      opts.is_new_copy = true;
      app_.PushNextScreen(CreateScenarioEditorScreen(opts));
    }
    if (result.selected_object_name) {
      app_.scenario_manager().SetCurrentScenario(*result.selected_object_name);
    }
    if (result.edit_object_name) {
      ScenarioEditorOptions opts;
      opts.scenario_name = *result.edit_object_name;
      app_.PushNextScreen(CreateScenarioEditorScreen(opts));
    }
    if (result.copy_object_name) {
      ScenarioEditorOptions opts;
      opts.scenario_name = *result.copy_object_name;
      opts.is_new_copy = true;
      app_.PushNextScreen(CreateScenarioEditorScreen(opts));
    }
    if (result.create_level_playlist_for_scenario) {
      dialogs_.create_levels_playlist_dialog.NotifyOpen(*result.create_level_playlist_for_scenario);
    }
  }

  void DrawCurrentScenarioPanel() {
    ImGui::IdGuard cid("CurrentScenario");
    auto maybe_current_scenario = app_.scenario_manager().GetCurrentScenario();
    if (!maybe_current_scenario) {
      return;
    }
    const ScenarioItem& item = *maybe_current_scenario;
    std::optional<ScenarioDef> evaluated_def =
        app_.scenario_manager().GetEvaluatedScenarioDef(item.name);
    if (ui::PrimaryButton(std::format("{}", icons::kPlayArrow))) {
      app_.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      ImGui::SetTooltip("Start scenario");
    }
    ImGui::SameLine();
    {
      auto font = app_.font_manager().UseSemiBold(std::round(ImGui::GetFontSize() * 1.18f));
      ImGui::AlignTextToFramePadding();
      ImGui::Text(item.name);
    }
    const NameInfo name_info = GetNameInfo(item.name);

    ImGui::SameLine();
    const char* popup_id = "CurrentScenarioMenu";
    DrawScenarioRightClickMenu(popup_id, item.name, &dialogs_, app_);
    ImGui::OpenPopupOnItemClick(popup_id, ImGuiPopupFlags_MouseButtonRight);
    if (ImGui::MenuButton()) {
      ImGui::OpenPopup(popup_id);
    }

    ImGui::SameLine();
    DrawStarButton(ObjectType::SCENARIO, item.name, app_);

    if (evaluated_def) {
      if (tags_scenario_name_ != item.name || ImGui::GetFrameCount() - tags_frame_ > 60) {
        tags_ = GetScenarioTags(*evaluated_def);
        tags_scenario_name_ = item.name;
        tags_frame_ = ImGui::GetFrameCount();
      }
      ImGui::Dummy(ImVec2(0, 2));
      DrawScenarioTags(tags_);
    }

    std::string description = FirstNonEmpty(item.unevaluated_def.description(),
                                            item.unevaluated_def.reference_def().description());
    if (description.size() > 0) {
      ImGui::Dummy(ImVec2(0, 2));
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextMuted);
      ImGui::TextWrapped(description);
      ImGui::PopStyleColor();
    }

    // The scenario playing itself.
    ImGui::Dummy(ImVec2(0, 6));
    float preview_width =
        std::min(ImGui::GetContentRegionAvail().x, std::round(ImGui::GetFontSize() * 36));
    preview_.Draw(item.name,
                  ImVec2(preview_width, std::round(preview_width / ScenarioPreview::ViewAspectRatio())));

    // Stat tiles: best score, runs, target and level.
    ImGui::Dummy(ImVec2(0, 6));
    bool any_tile = false;
    // Tiles wrap onto another line when the panel is narrow.
    float tiles_right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    auto next_tile = [&]() {
      if (any_tile) {
        float last_right = ImGui::GetItemRectMax().x;
        if (tiles_right - last_right > ImGui::GetFontSize() * 7.5f) {
          ImGui::SameLine(0, 10);
        } else {
          ImGui::Dummy(ImVec2(0, 2));
        }
      }
      any_tile = true;
    };
    auto stats = app_.stats_manager().GetAggregateStats(item.name);
    if (stats.total_runs > 0) {
      std::string high_score_time = GetHowLongAgoStringFromEpochSeconds(
          stats.high_score_stats.epoch_seconds, GetNowEpochSeconds());
      next_tile();
      if (ui::StatTile("HighScore",
                       "Best",
                       MaybeIntToString(stats.high_score_stats.score),
                       high_score_time,
                       true)) {
        app_.GetCurrentScreen()->PushNextScreen(
            CreateStatsScreen(item.name, stats.high_score_stats.stats_id, false));
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("View the stats for this run");
      }
      std::string last_run_str = GetHowLongAgoStringFromEpochSeconds(
          stats.last_run_stats.epoch_seconds, GetNowEpochSeconds());
      next_tile();
      if (ui::StatTile(
              "Runs", "Runs", std::format("{}", stats.total_runs), "last " + last_run_str, true)) {
        app_.GetCurrentScreen()->PushNextScreen(
            CreateStatsScreen(item.name, stats.last_run_stats.stats_id, false));
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("View the stats for your latest run");
      }
    }
    if (evaluated_def) {
      if (evaluated_def->score_targets().target_score() > 0) {
        next_tile();
        ui::StatTile("Target",
                     "Target score",
                     MaybeIntToString(evaluated_def->score_targets().target_score(), 1));
      }
      std::string l_string = MaybeIntToString(evaluated_def->level_overrides().level_offset(), 1);
      // Only for scenarios that are a level of another one.
      bool has_base_level = evaluated_def->level_overrides().level_offset() != 0;
      if (has_base_level) {
        next_tile();
        ui::StatTile("Level", "Base level", l_string);
      }
      if (has_base_level && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s",
                          std::format("Scenario \"{}\" is equivalent to \"{} L{}\"",
                                      name_info.base_name,
                                      name_info.base_name,
                                      l_string)
                              .c_str());
      }
    }
    if (stats.total_runs == 0) {
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextFaint);
      ImGui::Text("No runs yet. Press Play to set your first score.");
      ImGui::PopStyleColor();
    }

    if (cached_scenario_name_ != item.name) {
      // Calculate "expensive" things only the first time the scenario is switched to.
      matching_playlists_ = app_.playlist_manager().FindPlaylistsContainingScenario(item.name);
      absl::c_sort(*matching_playlists_);
      referencing_scenarios_ = app_.scenario_manager().GetReferencingScenarios(item.name);
      absl::c_sort(referencing_scenarios_);
      cached_scenario_name_ = item.name;
    }

    std::string referenced_scenario = item.unevaluated_def.reference_def().scenario_name();
    if (!referenced_scenario.empty()) {
      ImGui::Dummy(ImVec2(0, 8));
      ImGui::IdGuard cid("ReferencedScenario");
      ImGui::AlignTextToFramePadding();
      ImGui::Text("Referenced scenario");
      ImGui::SameLine();
      ImGui::HelpMarker(
          "This scenario references/extends the following scenario. Editing the referenced "
          "scenario will alter the behavior of this scenario.");
      ImGui::SameLine();
      if (ImGui::Selectable(referenced_scenario.c_str(), false, 0,
                            ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
        app_.scenario_manager().SetCurrentScenario(referenced_scenario);
      }
      const char* popup_id = "ReferencedScenarioMenu";
      DrawScenarioRightClickMenu(popup_id, referenced_scenario, &dialogs_, app_);
      ImGui::OpenPopupOnItemClick(popup_id, ImGuiPopupFlags_MouseButtonRight);
    }

    if (!referencing_scenarios_.empty()) {
      ImGui::Dummy(ImVec2(0, 8));
      ui::SectionLabel("Referencing scenarios");
      ImGui::SameLine();
      ImGui::HelpMarker(
          "Scenarios that extend this scenario. Changing this scenario would change the following "
          "ones too.");
      ImGui::Indent();
      ImGui::LoopId loop_id;
      for (const std::string& name : referencing_scenarios_) {
        auto lid = loop_id.Get();
        if (ImGui::Selectable(name.c_str(), false, 0,
                              ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
          app_.scenario_manager().SetCurrentScenario(name);
        }
        const char* popup_id = "ReferencingScenarioMenu";
        DrawScenarioRightClickMenu(popup_id, name, &dialogs_, app_);
        ImGui::OpenPopupOnItemClick(popup_id, ImGuiPopupFlags_MouseButtonRight);
      }
      ImGui::Unindent();
    }

    NameInfo base_name = GetNameInfo(item.name);
    {
      ImGui::IdGuard playlist_id("RelatedPlaylists");
      ImGui::Dummy(ImVec2(0, 8));
      ui::SectionLabel("Related playlists");
      auto related_playlist_button = [](const std::string& name, Application& app) {
        if (ImGui::Selectable(std::format("{}  {}", icons::kList, name).c_str(), false, 0,
                              ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
          app.playlist_manager().SetCurrentPlaylist(name);
          app.state().go_to_app_screen = AppScreen::PLAYLISTS;
        }
      };

      NameInfo levels_name = base_name;
      levels_name.level = {};
      levels_name.is_level_variations = true;
      related_playlist_button(levels_name.GetFullName(), app_);

      NameInfo cm_name = base_name;
      cm_name.cm_per_360 = {};
      cm_name.is_cm360_variations = true;
      related_playlist_button(cm_name.GetFullName(), app_);

      if (!matching_playlists_->empty()) {
        for (const std::string& playlist_name : *matching_playlists_) {
          related_playlist_button(playlist_name, app_);
        }
      }
    }

    {
      ImGui::IdGuard playlist_id("RelatedGuides");
      ImGui::Dummy(ImVec2(0, 8));
      ui::SectionLabel("Related guides");
      auto related_guide_button = [](const std::string& name, Application& app) {
        if (ImGui::Selectable(std::format("{}  {}", icons::kMap, name).c_str(), false, 0,
                              ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
          app.guide_manager().SetCurrentGuide(name);
          app.state().go_to_app_screen = AppScreen::GUIDES;
        }
      };
      NameInfo guide_name = base_name;
      guide_name.level = {};
      guide_name.cm_per_360 = {};
      guide_name.is_level_variations = true;
      guide_name.is_cm360_variations = true;
      related_guide_button(guide_name.GetFullName(), app_);
    }
  }

  Application& app_ = GetUiApp();
  ScenarioPreview preview_{app_};
  std::string tags_scenario_name_;
  ScenarioTags tags_;
  int tags_frame_ = 0;
  std::unique_ptr<ObjectBrowser> browser_ = CreateObjectBrowser(ObjectType::SCENARIO);

  // The scenario which cached information was stored for
  std::string cached_scenario_name_;
  std::optional<std::vector<std::string>> matching_playlists_;
  std::vector<std::string> referencing_scenarios_;

  ScenarioDialogs dialogs_;
};

}  // namespace

std::unique_ptr<ScenariosComponent> CreateScenariosComponent() {
  return std::make_unique<ScenariosComponentImpl>();
}

}  // namespace aim
