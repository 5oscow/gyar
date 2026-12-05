#include "object_browser.h"

#include "absl/cleanup/cleanup.h"
#include "absl/strings/ascii.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/name_util.h"
#include "aim/common/object_type.h"
#include "aim/common/resource_name.h"
#include "aim/common/search.h"
#include "aim/core/application.h"
#include "aim/core/bundle_manager.h"
#include "aim/core/guide_manager.h"
#include "aim/core/history_manager.h"
#include "aim/core/labels_manager.h"
#include "aim/core/local_store.h"
#include "aim/core/playlist_manager.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/ui/editor/scenario_editor_screen.h"
#include "aim/ui/scenario_preview.h"
#include "aim/ui/search_selector.h"
#include "aim/ui/select_variation_dialog.h"
#include "aim/ui/stats/stats_screen.h"
#include "aim/ui/ui_app.h"
#include "aim/ui/ui_style.h"
#include "editor/scenario_editor_common.h"
#include "imgui.h"

namespace aim {
namespace {

enum TargetScoreFilter { NO_FILTER, HAS_TARGET_SCORE, MISSING_TARGET_SCORE };

inline const std::vector<std::pair<TargetScoreFilter, std::string>> kTargetScoreFilters{
    {TargetScoreFilter::NO_FILTER, "Any"},
    {TargetScoreFilter::HAS_TARGET_SCORE, "Has target score"},
    {TargetScoreFilter::MISSING_TARGET_SCORE, "No target score"},
};

struct AllNames {
  std::shared_ptr<std::vector<std::string>> names1 = std::make_shared<std::vector<std::string>>();
  std::shared_ptr<std::vector<std::string>> names2 = std::make_shared<std::vector<std::string>>();
  std::shared_ptr<std::vector<std::string>> names3 = std::make_shared<std::vector<std::string>>();

  size_t size() {
    return names1->size() + names2->size() + names3->size();
  }

  // names2/3 are always dynamic readonly items
  bool IsReadonly(int i) {
    return i >= names1->size();
  }

  const std::string& get(int i) const {
    if (i < names1->size()) {
      return (*names1)[i];
    }
    i -= names1->size();
    if (i < names2->size()) {
      return (*names2)[i];
    }
    i -= names2->size();
    return (*names3)[i];
  }

  bool operator==(const AllNames& other) const {
    return names1.get() == other.names1.get() && names2.get() == other.names2.get() &&
           names3.get() == other.names3.get();
  }
};

enum class ViewType : int {
  RECENT = 1,
  ALL = 2,
  STARRED = 3,
  // Excludes dynamic items like Levels/cm360.
  BASE = 4,
};

static std::string GetViewTypeKey(ObjectType type, bool is_selector) {
  std::string prefix = is_selector ? "Selector" : "";
  switch (type) {
    case ObjectType::SCENARIO:
      return prefix + "ScenarioViewType";
    case ObjectType::PLAYLIST:
      return prefix + "PlaylistViewType";
    case ObjectType::GUIDE:
      return prefix + "GuideViewType";
    case ObjectType::THEME:
    case ObjectType::CROSSHAIR:
      break;
  }
  assert(false && "Unsupported object for ViewType");
  return prefix + "UnknownViewType";
}

class ObjectBrowserImpl : public ObjectBrowser {
 public:
  explicit ObjectBrowserImpl(ObjectType type, bool is_selector)
      : is_selector_(is_selector), type_(type), bundle_names_(SecondsToMicros(0.6)) {
    bundle_names_.SetLoader([&]() { return app_.bundle_manager().GetBundleNames(); });
    grid_view_ = !is_selector_ && type_ == ObjectType::SCENARIO &&
                 !app_.local_store().GetBool("ScenarioBrowserListView");
    auto maybe_initial_view_type = app_.local_store().GetInt(GetViewTypeKey(type, is_selector_));
    if (maybe_initial_view_type) {
      view_type_ = static_cast<ViewType>(*maybe_initial_view_type);
    }

    shot_types_.insert(shot_types_.end(), kShotTypes.begin(), kShotTypes.end());
  }

  // std::function<void(const std::string& name, ObjectBrowserResult*)> draw_item,
  void Draw(Result* result) override {
    ImGui::IdGuard cid(type_name_ + "SearchList");

    std::string selected_variation_name;
    if (select_variation_dialog_.Draw(&selected_variation_name)) {
      result->selected_object_name = selected_variation_name;
    }

    auto to_delete = delete_confirmation_dialog_.Draw("Delete");
    if (to_delete) {
      if (type_ == ObjectType::GUIDE) {
        app_.guide_manager().DeleteGuide(*to_delete);
      } else if (type_ == ObjectType::PLAYLIST) {
        app_.playlist_manager().DeletePlaylist(*to_delete);
      } else if (type_ == ObjectType::SCENARIO) {
        app_.scenario_manager().DeleteScenario(*to_delete);
      }
      app_.bundle_manager().SaveDirtyBundles();
    }

    ImVec2 char_size = ImGui::CalcTextSize("A");

    // auto recents = app_.history_manager().GetCachedRecentNames(type_);
    // if (recents->size() > 0) {
    //   ImGui::IdGuard cid("QuickAccess");
    //
    //   // Draw the 10 most recent items.
    //   ImGui::LoopId loop_id;
    //   int i = 0;
    //   for (const std::string& name : *recents) {
    //     if (!ItemExists(name)) {
    //       continue;
    //     }
    //     i++;
    //     if (i >= 10) {
    //       break;
    //     }
    //     auto id_guard = loop_id.Get(name);
    //     DrawItem(name, result);
    //   }
    //
    //   ImGui::SpacedSeparator();
    // }

    DrawToolbar(result);

    ImGui::Dummy(ImVec2(0, 2));
    ImGui::BeginChild("SearchContent");
    auto child_cleanup = absl::MakeCleanup([] { ImGui::EndChild(); });

    auto new_names = GetNames();
    if (new_names != all_names_) {
      all_names_ = new_names;
      UpdateFilteredNames();
    } else if (search_text_ != handled_search_text_ || !AdvancedFiltersHandled()) {
      UpdateFilteredNames();
    }

    if (num_matches_ == 0) {
      DrawEmptyState();
      return;
    }

    if (grid_view_) {
      DrawGrid(result);
      return;
    }

    ImGuiListClipper clipper;
    if (filtered_names_indices_) {
      clipper.Begin(filtered_names_indices_->size());
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          int names_i = (*filtered_names_indices_)[i];
          const std::string& name = all_names_.get(names_i);
          ImGui::IdGuard cid(name, names_i);
          DrawItem(name, all_names_.IsReadonly(names_i), result);
        }
      }
    } else {
      clipper.Begin(all_names_.size());
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          const std::string& name = all_names_.get(i);
          ImGui::IdGuard cid(name, i);
          DrawItem(name, all_names_.IsReadonly(i), result);
        }
      }
    }
  }

  bool IsGridView() const override {
    return grid_view_;
  }

 private:
  // What an empty list says, so it never looks broken.
  void DrawEmptyState() {
    std::string plural = TypeNamePlural();
    std::string text;
    if (!search_text_.empty() || HasAdvancedFilters()) {
      text = search_text_.empty() ? std::format("No {} match these filters.", plural)
                                  : std::format("No {} match \"{}\".", plural, search_text_);
    } else if (view_type_ == ViewType::STARRED) {
      text = std::format("Nothing starred yet. Star {} with {} to keep them here.", plural,
                         icons::kStar);
    } else if (view_type_ == ViewType::RECENT) {
      text = std::format("No recent {} yet.", plural);
    } else {
      text = std::format("No {} yet.", plural);
    }
    ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 1.5f));
    float w = ImGui::GetContentRegionAvail().x;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(ui::color::kTextMuted));
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
  }

  void DrawGrid(Result* result) {
    int count = filtered_names_indices_ ? (int)filtered_names_indices_->size() : all_names_.size();
    float font = ImGui::GetFontSize();
    float avail = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize;
    float gap = std::round(font * 0.75f);
    float min_w = font * 12.5f;
    int per_row = std::max(1, (int)((avail + gap) / (min_w + gap)));
    float card_w = std::floor((avail - gap * (per_row - 1)) / per_row);
    float card_h = ScenarioCardHeight(card_w);
    int rows = (count + per_row - 1) / per_row;
    auto current = app_.scenario_manager().GetCurrentScenario();
    ImGuiListClipper clipper;
    clipper.Begin(rows, card_h + gap);
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        for (int col = 0; col < per_row; ++col) {
          int i = row * per_row + col;
          if (i >= count) {
            break;
          }
          int names_i = filtered_names_indices_ ? (*filtered_names_indices_)[i] : i;
          const std::string& name = all_names_.get(names_i);
          if (col > 0) {
            ImGui::SameLine(0, gap);
          }
          ImGui::IdGuard cid(name, names_i);
          bool starred = app_.labels_manager().IsStarred(type_, name);
          ScenarioCardState card =
              DrawScenarioCard(name,
                               ImVec2(card_w, card_h),
                               current && current->name == name,
                               GetScenarioSummary(name),
                               &grid_preview_,
                               starred ? std::string(icons::kStar) : "");
          if (card.clicked) {
            result->selected_object_name = name;
          }
          if (card.double_clicked) {
            result->selected_object_name = name;
            app_.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
          }
          DrawItemMenu(name, all_names_.IsReadonly(names_i), result);
        }
        ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y));
      }
    }
  }

  std::string TypeNamePlural() {
    std::string lower = absl::AsciiStrToLower(ObjectTypeToString(type_));
    return num_matches_ == 1 ? lower : lower + "s";
  }

  void DrawToolbar(Result* result) {
    const ImGuiStyle& style = ImGui::GetStyle();
    float right_edge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;

    // "Curated" leaves out the playlists and guides gyar generates for each scenario (levels,
    // cm/360 sets). Scenarios have nothing generated, so they don't get the choice.
    std::vector<std::pair<ViewType, std::string>> views = {
        {ViewType::ALL, "All"},
        {ViewType::RECENT, "Recent"},
        {ViewType::STARRED, "Starred"},
    };
    if (type_ != ObjectType::SCENARIO) {
      views.push_back({ViewType::BASE, "Curated"});
    } else if (view_type_ == ViewType::BASE) {
      view_type_ = ViewType::ALL;
    }
    if (ui::SegmentedControl("##ViewType", &view_type_, views)) {
      app_.local_store().PutInt(GetViewTypeKey(type_, is_selector_), (int)view_type_);
    }

    if (!is_selector_) {
      std::string new_label = std::format("{}  New", icons::kAdd);
      float new_width = ImGui::CalcTextSize(new_label.c_str()).x + style.FramePadding.x * 2;
      if (type_ == ObjectType::SCENARIO) {
        // Right after the view chips, so the toggle stays put when the layout changes.
        ImGui::SameLine(0, std::round(ImGui::GetFontSize() * 0.6f));
        if (ui::IconButton(icons::kViewList, "List", !grid_view_)) {
          grid_view_ = false;
          app_.local_store().PutBool("ScenarioBrowserListView", true);
        }
        ImGui::SameLine(0, 2);
        if (ui::IconButton(icons::kGridView, "Cards with pictures", grid_view_)) {
          grid_view_ = true;
          app_.local_store().PutBool("ScenarioBrowserListView", false);
        }
      }
      ImGui::SameLine();
      ImGui::SetCursorPosX(right_edge - new_width);
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kAccentSoft);
      if (ui::GhostButton(new_label)) {
        result->create_new_clicked = true;
      }
      ImGui::PopStyleColor();
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Create a new %s", absl::AsciiStrToLower(ObjectTypeToString(type_)).c_str());
      }
    }

    // Search row: [search field] [filters toggle]
    float filter_button_width = ImGui::GetFrameHeight();
    float search_width = ImGui::GetContentRegionAvail().x - filter_button_width - style.ItemSpacing.x;
    std::string hint = num_matches_ > 0 && search_text_.empty() && !HasAdvancedFilters()
                           ? std::format("Search {} {}", num_matches_, TypeNamePlural())
                           : std::format("Search {}", TypeNamePlural());
    ui::SearchField("##SearchInput", hint, &search_text_, search_width);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && search_text_.empty()) {
      ImGui::SetTooltip(
          "Matches the start of words, ignoring case. \"cli\" matches \"AF Clicking\" and \"AF "
          "MyClick\".\nSeparate terms with spaces to require all of them, and use \"-cli\" to "
          "exclude matches.");
    }
    ImGui::SameLine();
    bool filters_active = HasAdvancedFilters();
    if (ui::IconButton(icons::kFilterList,
                       show_advanced_filters_ ? "Hide filters" : "Filter by bundle, shot type and "
                                                                 "target score",
                       show_advanced_filters_ || filters_active)) {
      show_advanced_filters_ = !show_advanced_filters_;
    }

    if (show_advanced_filters_) {
      DrawAdvancedFilters();
    } else {
      ClearAdvancedFilters();
    }

    if (!search_text_.empty() || filters_active) {
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextFaint);
      if (num_matches_ > 0) {
        ImGui::Text("%s", std::format("{} {}", num_matches_, TypeNamePlural()).c_str());
      } else {
        ImGui::Text("%s", std::format("No {} match", absl::AsciiStrToLower(ObjectTypeToString(type_)) + "s").c_str());
      }
      ImGui::PopStyleColor();
    }
  }

  void DrawAdvancedFilters() {
    ImGui::Dummy(ImVec2(0, 2));
    ImGui::Indent(4);
    float label_width = ImGui::CalcTextSize("Target score").x + 16;
    float start_x = ImGui::GetCursorPosX();
    auto label = [&](const char* text) {
      ImGui::AlignTextToFramePadding();
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextMuted);
      ImGui::Text("%s", text);
      ImGui::PopStyleColor();
      ImGui::SameLine();
      ImGui::SetCursorPosX(start_x + label_width);
    };

    float dropdown_w = std::round(ImGui::GetFontSize() * 11);
    label("Bundle");
    {
      std::string shown = bundle_name_filter_.empty() ? "Any" : bundle_name_filter_;
      std::vector<std::string> options = {"Any"};
      const auto names = bundle_names_.value();
      options.insert(options.end(), names.begin(), names.end());
      if (ImGui::SimpleDropdown("BundlePicker", &shown, options, dropdown_w)) {
        bundle_name_filter_ = shown == "Any" ? "" : shown;
      }
    }
    if (!bundle_name_filter_.empty()) {
      ImGui::SameLine();
      if (ImGui::ClearButton("ClearBundle")) {
        bundle_name_filter_ = "";
      }
    }

    label("Shot type");
    ImGui::SimpleTypeDropdown("ShotTypeFilterDropdown", &shot_type_filter_, shot_types_,
                              dropdown_w);
    if (shot_type_filter_ != ShotType::TYPE_NOT_SET) {
      ImGui::SameLine();
      if (ImGui::ClearButton("ClearShotType")) {
        shot_type_filter_ = ShotType::TYPE_NOT_SET;
      }
    }

    label("Target score");
    ImGui::SimpleTypeDropdown(
        "TargetScoreFilterDropdown", &target_score_filter_, kTargetScoreFilters, dropdown_w);
    if (target_score_filter_ != TargetScoreFilter::NO_FILTER) {
      ImGui::SameLine();
      if (ImGui::ClearButton("ClearTargetScore")) {
        target_score_filter_ = TargetScoreFilter::NO_FILTER;
      }
    }
    ImGui::Unindent(4);
    ImGui::Dummy(ImVec2(0, 2));
  }

  void DrawItem(const std::string& name, bool is_readonly_object, Result* result) {
    if (!ItemExists(name)) {
      DrawMissingItem(name);
      return;
    }

    bool is_scenario = type_ == ObjectType::SCENARIO;
    bool is_playlist = type_ == ObjectType::PLAYLIST;

    bool is_current = false;
    if (!is_selector_) {
      if (is_scenario) {
        auto current = app_.scenario_manager().GetCurrentScenario();
        is_current = current && current->name == name;
      } else if (is_playlist) {
        auto run = app_.playlist_manager().GetCurrentRun();
        is_current = run && run->playlist.name == name;
      }
    }

    float star_width =
        ImGui::GetIconButtonWidth(icons::kStar) + ImGui::GetStyle().ItemSpacing.x;
    float row_width = ImGui::GetContentRegionAvail().x - star_width;
    ImVec2 row_min = ImGui::GetCursorScreenPos();
    float label_width = row_width - ImGui::GetStyle().ItemSpacing.x;
    std::string label = std::format("{}###{}", ui::Ellipsize(name, label_width), name);
    if (ImGui::Selectable(label.c_str(), is_current, 0, ImVec2(row_width, 0))) {
      result->selected_object_name = name;
    }
    // Double click plays, like the cards.
    if (is_scenario && !is_selector_ && ImGui::IsItemHovered() &&
        ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
      result->selected_object_name = name;
      app_.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
    }
    ImVec2 row_max = ImGui::GetItemRectMax();
    row_max.x += star_width;
    bool row_hovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(row_min, row_max);
    if (ImGui::CalcTextSize(name.c_str()).x > row_width) {
      ImGui::HelpTooltip(name, 0.6);
    }

    DrawItemMenu(name, is_readonly_object, result);

    ImGui::SameLine();
    if (row_hovered || app_.labels_manager().IsStarred(type_, name)) {
      DrawStarButton(type_, name, app_);
    } else {
      ImGui::Dummy(ImVec2(ImGui::GetIconButtonWidth(icons::kStar), ImGui::GetTextLineHeight()));
    }
  }

  // The right click menu of the last item.
  void DrawItemMenu(const std::string& name, bool is_readonly_object, Result* result) {
    bool is_scenario = type_ == ObjectType::SCENARIO;
    if (!is_selector_) {
      const char* menu_id = "ItemMenu";
      if (ImGui::BeginPopupContextItem(menu_id)) {
        NameInfo name_info = GetNameInfo(name);
        auto resource_name = ResourceName::Parse(name);
        bool is_readonly = is_readonly_object ||
                           app_.bundle_manager().IsBundleReadonly(resource_name.bundle_name());

        // What you most likely came for first, then the rest from common to rare.
        if (is_scenario) {
          if (ImGui::Selectable(std::format("{} Play", icons::kPlayArrow))) {
            app_.scenario_manager().SetCurrentScenario(name);
            app_.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
          }
          bool starred = app_.labels_manager().IsStarred(type_, name);
          if (ImGui::Selectable(std::format("{} {}", starred ? icons::kStarBorder : icons::kStar,
                                            starred ? "Unstar" : "Star"))) {
            if (starred) {
              app_.labels_manager().UnstarItem(type_, name);
            } else {
              app_.labels_manager().StarItem(type_, name);
            }
          }
          ImGui::SpacedSeparator();
        }
        if (!is_readonly) {
          if (ImGui::Selectable(std::format("{} Edit", icons::kEdit))) {
            result->edit_object_name = name;
          }
        }

        if (ImGui::Selectable(std::format("{} Duplicate", icons::kContentCopy))) {
          result->copy_object_name = name;
        }

        if (ImGui::Selectable(std::format("{} Choose a variation", icons::kTune))) {
          select_variation_dialog_.NotifyOpen(name);
        }

        if (is_scenario) {
          if (ImGui::BeginMenu(std::format("{} Add to playlist", icons::kPlaylistAdd).c_str())) {
            DrawAddScenarioToPlaylistMenu(name);
            ImGui::EndMenu();
          }
          if (ImGui::BeginMenu(std::format("{} More", icons::kMoreHoriz).c_str())) {
            DrawAdvancedScenarioMenu(name, result);
            ImGui::EndMenu();
          }
        }

        ImGui::SpacedSeparator();
        if (ImGui::Selectable(std::format("{} Remove from recents", icons::kClose))) {
          app_.history_manager().DeleteRecentView(type_, name);
        }
        if (!is_readonly && !name_info.HasDynamicSuffix()) {
          if (ImGui::Selectable(std::format("{} Delete", icons::kDelete))) {
            delete_confirmation_dialog_.NotifyOpen(std::format("Delete \"{}\"?", name), name);
          }
        }
        ImGui::EndPopup();
      }
      ImGui::OpenPopupOnItemClick(menu_id, ImGuiPopupFlags_MouseButtonRight);
    }
  }

  void DrawAddScenarioToPlaylistMenu(const std::string& name) {
    ImGui::LoopId playlist_loop_id;
    std::string selected_playlist;
    auto recent_playlists = app_.history_manager().GetCachedRecentNames(ObjectType::PLAYLIST);
    int playlist_count = 0;
    for (int i = 0; i < recent_playlists->size(); ++i) {
      if (playlist_count >= 6) {
        break;
      }
      const std::string& playlist_name = (*recent_playlists)[i];
      auto id = playlist_loop_id.Get("AddToPlaylist");
      auto maybe_playlist = app_.playlist_manager().GetPlaylist(playlist_name);
      if (!maybe_playlist.has_value() || maybe_playlist->def().has_levels()) {
        continue;
      }
      playlist_count++;
      if (ImGui::MenuItem(playlist_name.c_str())) {
        selected_playlist = playlist_name;
      }
    }
    if (selected_playlist.size() > 0) {
      app_.playlist_manager().AddScenarioToPlaylist(selected_playlist, name);
      app_.bundle_manager().SaveDirtyBundles();
    }
  }

  void DrawAdvancedScenarioMenu(const std::string& name, Result* result) {
    if (ImGui::Selectable("View stats")) {
      app_.PushNextScreen(
          CreateStatsScreen(name, app_.stats_manager().GetLatestRunId(name), false));
    }
    if (ImGui::Selectable("Copy as reference")) {
      ScenarioEditorOptions opts;
      opts.scenario_name = name;
      opts.is_new_copy = true;
      opts.copy_as_reference = true;
      app_.PushNextScreen(CreateScenarioEditorScreen(opts));
    }
    if (ImGui::Selectable("Create levels playlist")) {
      result->create_level_playlist_for_scenario = name;
    }
  }

  void DrawMissingItem(const std::string& name) {
    ImGui::AlignTextToFramePadding();
    ImGui::Text(name);
    if (view_type_ == ViewType::RECENT) {
      ImGui::SameLine();
      if (ImGui::IconButton(icons::kDelete)) {
        app_.history_manager().DeleteRecentView(type_, name);
      }
      ImGui::HelpTooltip("Delete from recents");
    }
    if (view_type_ == ViewType::STARRED) {
      ImGui::SameLine();
      if (ImGui::IconButton(icons::kStar)) {
        app_.labels_manager().UnstarItem(type_, name);
      }
    }
  }

  bool ItemExists(const std::string& name) {
    switch (type_) {
      case ObjectType::SCENARIO:
        return app_.scenario_manager().GetScenario(name).has_value();
      case ObjectType::PLAYLIST:
        return app_.playlist_manager().GetPlaylist(name).has_value();
      case ObjectType::GUIDE:
        return app_.guide_manager().GetGuide(name).has_value();
      case ObjectType::THEME:
      case ObjectType::CROSSHAIR:
        break;
    }
    assert(false && "Unsupported object type");
    return false;
  }

  AllNames GetNames() {
    AllNames all_names;
    if (view_type_ == ViewType::RECENT) {
      all_names.names1 = app_.history_manager().GetCachedRecentNames(type_);
      return all_names;
    }
    if (view_type_ == ViewType::STARRED) {
      auto items = app_.labels_manager().ListStarredItems(type_);
      all_names.names1 = std::shared_ptr<std::vector<std::string>>(items, &items->items);
      return all_names;
    }
    switch (type_) {
      case ObjectType::SCENARIO:
        all_names.names1 = app_.scenario_manager().scenario_names();
        return all_names;
      case ObjectType::PLAYLIST:
        all_names.names1 = app_.playlist_manager().playlist_names();
        if (view_type_ == ViewType::ALL) {
          all_names.names2 = app_.scenario_manager().scenario_playlist_names();
        }
        return all_names;
      case ObjectType::GUIDE:
        all_names.names1 = app_.guide_manager().guide_names();
        if (view_type_ == ViewType::ALL) {
          all_names.names2 = app_.scenario_manager().scenario_guide_names();
          all_names.names3 = app_.playlist_manager().playlist_guide_names();
        }
        return all_names;
      case ObjectType::THEME:
      case ObjectType::CROSSHAIR:
        break;
    }
    assert(false && "Unsupported object type");
    return all_names;
  }

  bool HasAdvancedFilters() {
    return !bundle_name_filter_.empty() || HasAdvancedScenarioFilters();
  }

  // Filters that require reading the scenario definition.
  bool HasAdvancedScenarioFilters() {
    return target_score_filter_ != TargetScoreFilter::NO_FILTER || shot_type_filter_;
  }

  bool AdvancedFiltersHandled() {
    return bundle_name_filter_ == handled_bundle_name_filter_ &&
           target_score_filter_ == handled_target_score_filter_ &&
           shot_type_filter_ == handled_shot_type_filter_;
  }

  void ClearAdvancedFilters() {
    bundle_name_filter_ = "";
    target_score_filter_ = TargetScoreFilter::NO_FILTER;
    shot_type_filter_ = ShotType::TYPE_NOT_SET;
  }

  void UpdateFilteredNames() {
    handled_search_text_ = search_text_;
    handled_bundle_name_filter_ = bundle_name_filter_;
    handled_target_score_filter_ = target_score_filter_;
    handled_shot_type_filter_ = shot_type_filter_;
    if (search_text_.empty() && !HasAdvancedFilters()) {
      // All match. Clear the filter.
      filtered_names_indices_ = {};
      num_matches_ = all_names_.size();
      return;
    }

    auto search_words = GetSearchWords(search_text_);
    if (!filtered_names_indices_) {
      filtered_names_indices_ = std::vector<int>{};
    }
    auto& indices = *filtered_names_indices_;
    indices.clear();
    indices.reserve(all_names_.size());

    for (int i = 0; i < all_names_.size(); ++i) {
      const std::string& name = all_names_.get(i);
      if (!search_text_.empty() && !StringMatchesSearch(name, search_words)) {
        continue;
      }
      if (!MatchesAdvancedFilter(name)) {
        continue;
      }
      indices.push_back(i);
    }

    num_matches_ = indices.size();
  }

  bool MatchesAdvancedFilter(const std::string& name) {
    if (!bundle_name_filter_.empty() && !name.starts_with(bundle_name_filter_ + " ")) {
      return false;
    }
    if (!HasAdvancedScenarioFilters()) {
      return true;
    }

    if (type_ == ObjectType::SCENARIO) {
      return ScenarioMatchesAdvancedFilter(name);
    }
    if (type_ == ObjectType::PLAYLIST) {
      return PlaylistMatchesAdvancedFilter(name);
    }
    if (type_ == ObjectType::GUIDE) {
      NameInfo name_info = GetNameInfo(name);
      if (name_info.is_cm360_variations && name_info.is_level_variations) {
        name_info.is_cm360_variations = false;
        return PlaylistMatchesAdvancedFilter(name_info.GetFullName());
      }
      return false;
    }

    return true;
  }

  bool PlaylistMatchesAdvancedFilter(const std::string& name) {
    auto playlist = app_.playlist_manager().GetPlaylist(name);
    if (!playlist) {
      return false;
    }
    if (!playlist->def().has_levels()) {
      return false;
    }
    return ScenarioMatchesAdvancedFilter(playlist->def().levels().base_scenario(),
                                         playlist->def().levels().target_score());
  }

  bool ScenarioMatchesAdvancedFilter(const std::string& name, float playlist_target_score = 0.0f) {
    auto scenario = app_.scenario_manager().GetEvaluatedScenarioDef(name);
    if (!scenario) {
      return false;
    }

    if (!TargetScoreFilterMatches(
            std::max(scenario->score_targets().target_score(), playlist_target_score))) {
      return false;
    }

    if (shot_type_filter_ != ShotType::TYPE_NOT_SET) {
      if (scenario->shot_type().type_case() != shot_type_filter_) {
        return false;
      }
    }
    return true;
  }

  bool TargetScoreFilterMatches(float target_score) {
    if (target_score_filter_ == TargetScoreFilter::NO_FILTER) {
      return true;
    }
    bool expected_has_target_score =
        target_score_filter_ == TargetScoreFilter::HAS_TARGET_SCORE ? true : false;
    return expected_has_target_score == (target_score > 0);
  }

  Application& app_ = GetUiApp();
  bool is_selector_;
  std::string search_text_;
  std::string handled_search_text_;
  TargetScoreFilter target_score_filter_ = TargetScoreFilter::NO_FILTER;
  TargetScoreFilter handled_target_score_filter_ = TargetScoreFilter::NO_FILTER;
  ShotType::TypeCase shot_type_filter_ = ShotType::TYPE_NOT_SET;
  ShotType::TypeCase handled_shot_type_filter_ = ShotType::TYPE_NOT_SET;
  const ObjectType type_;
  const std::string type_name_ = ObjectTypeToString(type_);
  ViewType view_type_ = ViewType::ALL;
  ImGui::ConfirmationDialog<std::string> delete_confirmation_dialog_{"DeleteConfirmationDialog"};
  AllNames all_names_;
  bool grid_view_ = false;
  ScenarioPreview grid_preview_{GetUiApp()};
  std::optional<std::vector<int>> filtered_names_indices_;
  SelectVariationDialog select_variation_dialog_{"ObjectBrowserVariationDialog", type_};
  Lazy<std::vector<std::string>> bundle_names_;
  std::string bundle_name_filter_;
  std::string handled_bundle_name_filter_;
  i64 num_matches_ = 0;
  bool show_advanced_filters_ = false;

  std::vector<std::pair<ShotType::TypeCase, std::string>> shot_types_{{ShotType::TYPE_NOT_SET, "Any"}};
};

}  // namespace

std::unique_ptr<ObjectBrowser> CreateObjectBrowser(ObjectType type, bool is_selector) {
  return std::make_unique<ObjectBrowserImpl>(type, is_selector);
}

float GetDefaultObjectBrowserWidth() {
  float char_x = ImGui::GetDefaultCharSizeX();
  return char_x * 50;
}

void DrawStarButton(ObjectType type, const std::string& name, Application& app) {
  if (app.labels_manager().IsStarred(type, name)) {
    ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kStar);
    bool clicked = ImGui::IconButton(icons::kStar);
    ImGui::PopStyleColor();
    if (clicked) {
      app.labels_manager().UnstarItem(type, name);
    }
  } else {
    if (ImGui::IconButton(icons::kStarOutline)) {
      app.labels_manager().StarItem(type, name);
    }
  }
}

}  // namespace aim
