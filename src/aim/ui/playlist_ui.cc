#include "playlist_ui.h"

#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/name_util.h"
#include "aim/common/resource_name.h"
#include "aim/common/times.h"
#include "aim/common/util.h"
#include "aim/core/application.h"
#include "aim/core/bundle_manager.h"
#include "aim/core/history_manager.h"
#include "aim/core/local_store.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/ui/copy_playlist_dialog.h"
#include "aim/ui/editor/scenario_editor_screen.h"
#include "aim/ui/object_browser.h"
#include "aim/ui/playlist_editor_screen.h"
#include "aim/ui/scenario_preview.h"
#include "aim/ui/select_variation_dialog.h"
#include "aim/ui/ui_app.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"
#include "imgui_internal.h"

namespace aim {
namespace {

constexpr const char* kHideDescriptionsKey = "HidePlaylistDescriptions";

class PlaylistComponentImpl : public PlaylistComponent {
 public:
  explicit PlaylistComponentImpl() : app_(GetUiApp()) {}

  void Show(std::shared_ptr<PlaylistRun> run, Options options) override {
    ImGui::IdGuard cid("PlaylistComponent");

    const std::string& playlist_name = run->playlist.name;

    auto playlist_to_delete = delete_confirmation_dialog_.Draw("Delete");
    if (playlist_to_delete) {
      app_.playlist_manager().DeletePlaylist(playlist_to_delete->name);
      app_.bundle_manager().SaveDirtyBundles();
    }

    if (copy_dialog_.Draw(app_)) {
      if (!options.is_playlist_screen) {
        app_.state().go_to_app_screen = AppScreen::PLAYLISTS;
      }
    }

    std::string updated_playlist_variation_name;
    if (select_variation_dialog_.Draw(&updated_playlist_variation_name)) {
      if (updated_playlist_variation_name != playlist_name) {
        app_.playlist_manager().SetCurrentPlaylist(updated_playlist_variation_name);
        app_.history_manager().UpdateRecentView(ObjectType::PLAYLIST,
                                                updated_playlist_variation_name);
        if (!options.is_playlist_screen) {
          app_.state().go_to_app_screen = AppScreen::PLAYLISTS;
        }
      }
    }

    {
      auto font = app_.font_manager().UseSemiBold(std::round(ImGui::GetFontSize() * 1.18f));
      ImGui::AlignTextToFramePadding();
      ImGui::Text(playlist_name);
    }

    const char* menu_id = "CurrentPlaylistMenu";
    if (ImGui::BeginPopupContextItem(menu_id)) {
      NameInfo name_info = GetNameInfo(run->playlist.name);
      bool is_readonly = name_info.IsUnderlyingItemReadonly() ||
                         app_.bundle_manager().IsBundleReadonly(GetBundleName(run->playlist.name));
      if (!is_readonly) {
        if (ImGui::Selectable(std::format("{} Edit", icons::kEdit))) {
          PlaylistEditorOptions opts;
          opts.name = run->playlist.name;
          app_.PushNextScreen(CreatePlaylistEditorScreen(opts));
        }
      }

      if (ImGui::Selectable(std::format("{} Copy", icons::kContentCopy))) {
        copy_dialog_.NotifyOpen(run->playlist);
      }
      if (ImGui::Selectable(std::format("{} Shuffle", icons::kShuffle))) {
        run->Shuffle(app_.rand());
      }
      if (ImGui::Selectable(std::format("{} Reset run", icons::kRestartAlt))) {
        app_.playlist_manager().ClearRun(run->playlist.name);
        run = app_.playlist_manager().GetCurrentRun();
      }
      if (ImGui::Selectable(std::format("{} Choose a variation", icons::kTune))) {
        select_variation_dialog_.NotifyOpen(run->playlist.name);
      }
      if (ImGui::Selectable(std::format("{} Clear variation", icons::kClear))) {
        NameInfo clear_name = name_info;
        clear_name.ClearVariations();
        std::string new_name = clear_name.GetFullName();
        app_.playlist_manager().SetCurrentPlaylist(new_name);
        app_.history_manager().UpdateRecentView(ObjectType::PLAYLIST, new_name);
      }

      bool hide_description = app_.local_store().GetBool(kHideDescriptionsKey);
      std::string description_text =
          hide_description ? std::format("{} Show descriptions", icons::kVisibility)
                           : std::format("{} Hide descriptions", icons::kVisibilityOff);
      if (ImGui::Selectable(description_text)) {
        app_.local_store().PutBool(kHideDescriptionsKey, !hide_description);
      }

      ImGui::SpacedSeparator();
      if (is_readonly) {
        ImGui::AlignTextToFramePadding();
        ImGui::BeginDisabled();
        ImGui::Text("%s Readonly", icons::kEditOff);
        ImGui::EndDisabled();
        ImGui::HelpTooltip(
            std::format("Bundle \"{}\" is readonly.", GetBundleName(run->playlist.name)));
      } else {
        if (ImGui::Selectable(std::format("{} Delete", icons::kDelete))) {
          delete_confirmation_dialog_.NotifyOpen(std::format("Delete \"{}\"?", playlist_name),
                                                 run->playlist);
        }
      }
      ImGui::EndPopup();
    }

    ImGui::SameLine();
    if (ImGui::MenuButton()) {
      ImGui::OpenPopup(menu_id);
    }

    ImGui::SameLine();
    DrawStarButton(ObjectType::PLAYLIST, playlist_name, app_);

    const PlaylistDef& def = run->playlist.def();

    bool hide_description = app_.local_store().GetBool(kHideDescriptionsKey);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextMuted);
    if (!hide_description) {
      if (def.levels().base_scenario().size() > 0) {
        auto maybe_base =
            app_.scenario_manager().GetEvaluatedScenarioDef(def.levels().base_scenario());
        if (maybe_base) {
          std::string description = maybe_base->description();
          if (description.size() > 0) {
            ImGui::TextWrapped(description);
          }
        }
      }

      std::string description = def.description();
      if (description.size() > 0) {
        ImGui::TextWrapped(description);
      }
    }
    ImGui::PopStyleColor();

    ImGui::Dummy(ImVec2(0, 4));
    DrawProgressSummary(*run);
    ImGui::Dummy(ImVec2(0, 4));
    DrawRunWithPreview(run);
  }

 private:
  // The scenario list with a preview of the scenario last pointed at (the current one until then):
  // beside the list when there's room, otherwise above it.
  void DrawRunWithPreview(const std::shared_ptr<PlaylistRun>& run) {
    if (run.get() != preview_run_ || preview_scenario_.empty()) {
      preview_run_ = run.get();
      preview_scenario_.clear();
      const auto& items = run->progress_list;
      if (!items.empty()) {
        int index = std::clamp(run->current_index, 0, (int)items.size() - 1);
        preview_scenario_ = items[index].item.scenario();
      }
    }

    float font = ImGui::GetFontSize();
    float spacing = std::round(font * 1.2f);
    ImVec2 avail = ImGui::GetContentRegionAvail();
    float list_width = std::min(ImGui::GetDefaultCharSizeX() * 60, avail.x);
    float side_width = std::min(font * 30, avail.x - list_width - spacing);
    std::string hovered;
    if (preview_scenario_.empty()) {
      PlaylistRunComponent("PlaylistRun", run, &hovered);
    } else if (side_width >= font * 16) {
      ImGui::BeginChild("PlaylistList", ImVec2(list_width, 0));
      PlaylistRunComponent("PlaylistRun", run, &hovered);
      ImGui::EndChild();
      ImGui::SameLine(0, spacing);
      ImGui::BeginChild("PlaylistPreview", ImVec2(side_width, 0));
      preview_card_.Draw(preview_scenario_);
      ImGui::EndChild();
    } else {
      float max_height = std::max(font * 6, std::round(avail.y * 0.3f));
      preview_card_.Draw(preview_scenario_, max_height);
      ImGui::Dummy(ImVec2(0, 4));
      PlaylistRunComponent("PlaylistRun", run, &hovered);
    }
    if (!hovered.empty()) {
      preview_scenario_ = hovered;
    }
  }

  // "3 of 12 complete" with a progress bar and a button to continue with the next scenario.
  void DrawProgressSummary(PlaylistRun& run) {
    int total = (int)run.progress_list.size();
    if (total == 0) {
      return;
    }
    int done = 0;
    for (const PlaylistItemProgress& progress : run.progress_list) {
      if (progress.IsDone()) {
        ++done;
      }
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    std::string continue_label =
        std::format("{}  {}", icons::kPlayArrow, done == 0 ? "Start playlist" : "Continue");
    // The page's main action, so it looks like one.
    float button_width =
        std::round(ImGui::CalcTextSize(continue_label.c_str()).x + style.FramePadding.x * 3.4f);
    float available = std::min(ImGui::GetContentRegionAvail().x, ImGui::GetDefaultCharSizeX() * 60);

    float line_start_x = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    if (done == total) {
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kSuccess);
      ImGui::Text("%s", std::format("{}  Complete", icons::kCheck).c_str());
      ImGui::PopStyleColor();
    } else {
      ImGui::Text("%s", std::format("{} of {} complete", done, total).c_str());
    }
    ImGui::SameLine();

    // Progress bar between the label and the button.
    float bar_start = ImGui::GetCursorPosX() + 6;
    float bar_end = line_start_x + available - button_width - style.ItemSpacing.x - 6;
    if (bar_end > bar_start + 20) {
      ImVec2 pos = ImGui::GetCursorScreenPos();
      float bar_h = 6;
      float y = pos.y + (ImGui::GetFrameHeight() - bar_h) * 0.5f;
      float x0 = pos.x + 6;
      float x1 = x0 + (bar_end - bar_start);
      ImDrawList* draw_list = ImGui::GetWindowDrawList();
      draw_list->AddRectFilled(
          ImVec2(x0, y), ImVec2(x1, y + bar_h), ui::ToU32(ui::color::kWhite, 0.07f), bar_h);
      float fraction = (float)done / (float)total;
      if (fraction > 0) {
        draw_list->AddRectFilled(ImVec2(x0, y),
                                 ImVec2(x0 + std::max(bar_h, (x1 - x0) * fraction), y + bar_h),
                                 ui::ToU32(done == total ? ui::color::kSuccess : ui::color::kAccent),
                                 bar_h);
      }
    }
    ImGui::SetCursorPosX(line_start_x + available - button_width);
    if (done < total && ui::PrimaryButton(continue_label, ImVec2(button_width, 0))) {
      app_.state().scenario_run_option = ScenarioRunOption::PLAYLIST_NEXT;
      app_.ReturnToHomeScreen();
    }
    if (done == total) {
      ImGui::Dummy(ImVec2(button_width, ImGui::GetFrameHeight()));
    }
  }

  SelectVariationDialog select_variation_dialog_{"PlaylistVariation", ObjectType::PLAYLIST};
  Application& app_;
  ScenarioPreviewCard preview_card_{app_};
  const PlaylistRun* preview_run_ = nullptr;
  std::string preview_scenario_;

  ImGui::ConfirmationDialog<Playlist> delete_confirmation_dialog_{"DeleteConfirmationDialog1"};
  CopyPlaylistDialog copy_dialog_{"CopyPlaylistDialog"};
};

class PlaylistListComponentImpl : public PlaylistListComponent {
 public:
  explicit PlaylistListComponentImpl() {}

  void Show() override {
    if (copy_dialog_.Draw(app_)) {
      app_.bundle_manager().SaveDirtyBundles();
    }

    ImVec2 char_size = ImGui::CalcTextSize("A");

    ObjectBrowser::Result browser_result;
    browser_->Draw(&browser_result);
    if (browser_result.create_new_clicked) {
      PlaylistEditorOptions opts;
      opts.name = "";
      opts.is_new_playlist = true;
      app_.PushNextScreen(CreatePlaylistEditorScreen(opts));
    }

    if (browser_result.copy_object_name) {
      auto playlist = app_.playlist_manager().GetPlaylist(*browser_result.copy_object_name);
      if (playlist) {
        copy_dialog_.NotifyOpen(*playlist);
      }
    }

    if (browser_result.selected_object_name) {
      app_.playlist_manager().SetCurrentPlaylist(*browser_result.selected_object_name);
    }
    if (browser_result.edit_object_name) {
      PlaylistEditorOptions opts;
      opts.name = *browser_result.edit_object_name;
      app_.PushNextScreen(CreatePlaylistEditorScreen(opts));
    }
  }

 private:
  Application& app_ = GetUiApp();
  CopyPlaylistDialog copy_dialog_{"CopyPlaylistDialog"};
  std::unique_ptr<ObjectBrowser> browser_ = CreateObjectBrowser(ObjectType::PLAYLIST);
};

}  // namespace

void PlaylistRunRightClickMenu(const std::string& scenario_name, PlaylistRun& run) {
  const char* popup_id = "ScenarioItemMenu";
  bool is_levels_playlist = run.playlist.def().has_levels();
  auto& app = GetUiApp();
  if (ImGui::BeginPopupContextItem(popup_id)) {
    if (ImGui::Selectable(std::format("{} Edit scenario", icons::kEdit))) {
      ScenarioEditorOptions opts;
      opts.scenario_name = scenario_name;
      app.PushNextScreen(CreateScenarioEditorScreen(opts));
    }
    if (ImGui::Selectable(std::format("{} Copy scenario", icons::kContentCopy))) {
      ScenarioEditorOptions opts;
      opts.scenario_name = scenario_name;
      opts.is_new_copy = true;
      app.PushNextScreen(CreateScenarioEditorScreen(opts));
    }
    if (ImGui::Selectable(std::format("{} View scenario", icons::kSearch))) {
      app.scenario_manager().SetCurrentScenario(scenario_name);
      app.state().go_to_app_screen = AppScreen::SCENARIOS;
    }
    if (ImGui::Selectable(std::format("{} Edit playlist", icons::kEdit))) {
      PlaylistEditorOptions opts;
      opts.name = run.playlist.name;
      app.PushNextScreen(CreatePlaylistEditorScreen(opts));
    }
    ImGui::Separator();
    if (!is_levels_playlist) {
      if (ImGui::Selectable("Add new scenario")) {
        ScenarioEditorOptions opts;
        opts.scenario_name = scenario_name;
        opts.is_new_copy = true;
        opts.add_to_playlist = run.playlist.name;
        opts.force_bundle_name = ResourceName::Parse(opts.add_to_playlist).bundle_name();
        app.PushNextScreen(CreateScenarioEditorScreen(opts));
      }
    }
    if (ImGui::BeginMenu("Add to playlist")) {
      std::string selected_playlist;
      int playlist_count = 0;
      auto recent_playlists = app.history_manager().GetCachedRecentNames(ObjectType::PLAYLIST);
      for (int i = 0; i < recent_playlists->size(); ++i) {
        const std::string& playlist_name = (*recent_playlists)[i];
        auto maybe_playlist = app.playlist_manager().GetPlaylist(playlist_name);
        if (!maybe_playlist.has_value() || maybe_playlist->def().has_levels()) {
          continue;
        }
        if (playlist_count >= 6) {
          break;
        }
        ImGui::IdGuard playlist_id(playlist_name, i);
        playlist_count++;
        if (run.playlist.name != playlist_name && ImGui::MenuItem(playlist_name.c_str())) {
          selected_playlist = playlist_name;
        }
      }
      if (selected_playlist.size() > 0) {
        app.playlist_manager().AddScenarioToPlaylist(selected_playlist, scenario_name);
        app.bundle_manager().SaveDirtyBundles();
      }
      ImGui::EndMenu();
    }
    ImGui::EndPopup();
  }
  ImGui::OpenPopupOnItemClick(popup_id, ImGuiPopupFlags_MouseButtonRight);
}

void PlaylistRunComponent(const std::string& id,
                          std::shared_ptr<PlaylistRun> run,
                          std::string* hovered_scenario) {
  ImGui::IdGuard cid(id);
  if (!ImGui::BeginChild("PlaylistRunComponent")) {
    ImGui::EndChild();
    return;
  }
  auto& app = GetUiApp();
  i64 now_micros = GetNowEpochMicros();
  std::string sample_progress_text = "00/00";
  float progress_width = ImGui::CalcTextSize(sample_progress_text.c_str()).x;

  auto& progress_items = run->progress_list;

  std::vector<float> score_levels;
  std::vector<float> scores;
  std::vector<std::string> scores_help;
  bool has_score_level = false;

  auto load_high_score = [&](const std::string& scenario_name) {
    auto stats = app.stats_manager().GetAggregateStats(scenario_name);
    float level = 0;
    if (stats.total_runs > 0) {
      PlaylistRun::ItemHighScore high_score;
      high_score.high_score = stats.high_score_stats.score;
      high_score.epoch_seconds = stats.high_score_stats.epoch_seconds;
      high_score.mm_per_360 = stats.high_score_stats.mm_per_360;
      high_score.hit_percentage_string = GetHitPercentageString(stats.high_score_stats);
      return std::optional<PlaylistRun::ItemHighScore>(high_score);
    }
    return std::optional<PlaylistRun::ItemHighScore>();
  };

  LazyCacheOptions cache_opts;
  cache_opts.num_to_load = 5;
  run->high_score_cache.LoadSomeItems(cache_opts, load_high_score);

  for (const auto& item : progress_items) {
    float level = 0;
    float high_score = 0;
    std::string help_text;
    auto maybe_high_score = run->high_score_cache.Get(item.item.scenario());
    if (maybe_high_score) {
      high_score = maybe_high_score->high_score;
      std::string high_score_time = GetHowLongAgoStringFromEpochMicros(
          maybe_high_score->epoch_seconds * 1000 * 1000, now_micros);

      help_text = std::format("{}\n{}\n{}cm",
                              high_score_time,
                              maybe_high_score->hit_percentage_string,
                              MaybeIntToString(maybe_high_score->mm_per_360 / 10.0f, 1));

      auto scenario_def = app.scenario_manager().GetEvaluatedScenarioDef(item.item.scenario());
      if (scenario_def) {
        float target_score = GetTargetScore(item.item.scenario(), *scenario_def, run);
        level = GetScenarioScoreLevel(high_score, target_score);
        if (level > 0) {
          has_score_level = true;
        }
      }
    }
    score_levels.push_back(level);
    scores.push_back(high_score);
    scores_help.push_back(help_text);
  }

  float available_width = ImGui::GetContentRegionAvail().x;
  float max_total_width = ImGui::GetDefaultCharSizeX() * 60;

  ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_PadOuterX;
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(10, 6));
  bool table_open = ImGui::BeginTable("PlaylistRuns",
                                      has_score_level ? 4 : 3,
                                      flags,
                                      ImVec2(std::min(available_width, max_total_width), 0));
  ImGui::PopStyleVar();
  if (!table_open) {
    ImGui::EndChild();
    return;
  }
  float best_width = ImGui::CalcTextSize("Best 0000").x;
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("Scenario", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn("Best", ImGuiTableColumnFlags_WidthFixed, best_width);
  if (has_score_level) {
    ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthFixed, best_width);
  }
  ImGui::TableSetupColumn("Plays", ImGuiTableColumnFlags_WidthFixed, progress_width * 1.4f);
  {
    ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextFaint);
    ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, ImVec4(0, 0, 0, 0));
    ImGui::TableHeadersRow();
    ImGui::PopStyleColor(2);
  }

  for (int i = 0; i < progress_items.size(); ++i) {
    ImGui::TableNextRow();
    ImGui::IdGuard id(i);
    PlaylistItemProgress& progress = run->progress_list[i];
    PlaylistItem& item = progress_items[i].item;
    bool is_selected = i == run->current_index;

    ImGui::TableNextColumn();
    std::string label = item.scenario();
    std::string shown = ui::Ellipsize(label, ImGui::GetContentRegionAvail().x);
    if (ImGui::Selectable(std::format("{}###{}", shown, label).c_str(), is_selected)) {
      run->current_index = i;
      app.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
      app.scenario_manager().SetCurrentScenario(item.scenario());
      app.ReturnToHomeScreen();
    }
    if (hovered_scenario != nullptr &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_NoSharedDelay)) {
      *hovered_scenario = item.scenario();
    }
    PlaylistRunRightClickMenu(item.scenario(), *run);
    if (shown != label) {
      ImGui::HelpTooltip(label, 0.4);
    }

    ImGui::TableNextColumn();
    if (scores[i] > 0) {
      ImGui::Text(MaybeIntToString(scores[i], 1));
      ImGui::HelpTooltip(scores_help[i]);
    }

    if (has_score_level) {
      ImGui::TableNextColumn();
      if (score_levels[i] > 0) {
        if (score_levels[i] < 5) {
          ImGui::TextAligned(
              1.0f,
              -FLT_MIN,
              "%s",
              std::format("{}{}", MaybeIntToString(score_levels[i], 1), icons::kBolt).c_str());
        } else {
          ImGui::TextAligned(1.0f, -FLT_MIN, "%s", std::format("5 {}", icons::kVerified).c_str());
        }
      }
    }

    ImGui::TableNextColumn();
    std::string progress_text = std::format("{}/{}", progress.runs_done, item.num_plays());
    if (progress.IsDone()) {
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kSuccess);
      ImGui::Text("%s", std::format("{} {}", icons::kCheck, progress_text).c_str());
      ImGui::PopStyleColor();
    } else {
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextMuted);
      ImGui::Text(progress_text);
      ImGui::PopStyleColor();
    }
  }

  ImGui::EndTable();
  ImGui::EndChild();
}

std::unique_ptr<PlaylistComponent> CreatePlaylistComponent() {
  return std::make_unique<PlaylistComponentImpl>();
}

std::unique_ptr<PlaylistListComponent> CreatePlaylistListComponent(UiScreen* screen) {
  return std::make_unique<PlaylistListComponentImpl>();
}

}  // namespace aim
