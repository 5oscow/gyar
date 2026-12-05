#include "stats_screen.h"

#include <algorithm>
#include <cassert>
#include <format>
#include <optional>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/time/time.h"
#include "aim/common/collections.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/name_util.h"
#include "aim/common/proto_util.h"
#include "aim/common/simple_types.h"
#include "aim/common/util.h"
#include "aim/core/perf.h"
#include "aim/core/replay_manager.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/settings_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/proto/stats.pb.h"
#include "aim/scenario/replay.h"
#include "aim/scenario/scenario_details.h"
#include "aim/scenario/scenario_overrides.h"
#include "aim/scenario/replay_viewer.h"
#include "aim/ui/playlist_ui.h"
#include "aim/ui/quick_settings_screen.h"
#include "aim/ui/stats/history_plot.h"
#include "aim/ui/stats/perf_ui.h"
#include "aim/ui/stats/run_analysis_ui.h"
#include "aim/ui/stats/run_insights.h"
#include "aim/ui/app_shell.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"
#include "implot.h"

namespace aim {
namespace {

const ImVec4 kTopThresholdColor(0.9, 0.2, 0.4, 0.9);
const ImVec4 kMidThresholdColor(0.4, 0.4, 0.5, 0.7);

struct ScoresOverTime {
  ScoresOverTime(const std::vector<float>& replay_scores) {
    scores.reserve(replay_scores.size());
    times.reserve(replay_scores.size());
    for (int i = 0; i < replay_scores.size(); ++i) {
      float score = replay_scores[i];
      scores.push_back(score);
      float t = i / static_cast<float>(kRecordScoresPerSecond);

      if (t >= 2) {
        // Don't count the very beginning scores as they will be unpredictable
        min_score = std::min(score, min_score);
        max_score = std::max(score, max_score);
      }

      times.push_back(t);
    }
  }

  std::vector<float> scores;
  std::vector<float> times;

  float max_score = 0;
  float min_score = 12000000;
};

std::vector<std::string> GetAllVariationNames(const NameInfo& name_info, Application& app) {
  std::vector<std::string> names;
  for (const std::string& candidate :
       app.db().GetScenarioNamesWithPrefixAndStats(name_info.base_name)) {
    if (GetNameInfo(candidate).base_name == name_info.base_name) {
      names.push_back(candidate);
    }
  }
  return names;
}

class ClearHistoryDialog {
 public:
  void NotifyOpen(const std::string& current_name) {
    name_info_ = GetNameInfo(current_name);
    variation_names_ = GetAllVariationNames(name_info_, app_);
    popup_.Open();
    all_variations_ = false;
  }

  bool Draw() {
    ImGui::IdGuard cid("ClearHistory");
    if (!popup_.Begin()) {
      return false;
    }
    auto cleanup = absl::MakeCleanup([&]() { popup_.End(); });

    ImGui::TextFmt("Delete history for \"{}\"?", name_info_.GetFullName());
    ImGui::AlignTextToFramePadding();
    ImGui::TextFmt("Delete history for all variations ({})", variation_names_.size());
    ImGui::SameLine();
    aim::ui::Toggle("##VariationsCheckbox", &all_variations_);

    ImGui::SpacedSeparator();

    if (ImGui::Button("Delete history")) {
      if (all_variations_) {
        for (const std::string& variation : variation_names_) {
          app_.stats_manager().DeleteAllStats(variation);
        }
      } else {
        app_.stats_manager().DeleteAllStats(name_info_.GetFullName());
      }
      popup_.Close();
      return true;
    }

    ImGui::SameLine();
    if (ImGui::Button("Cancel")) {
      popup_.Close();
      return false;
    }

    ImGui::SpacedSeparator();
    if (all_variations_) {
      ImGui::BeginChild("VariationScroll", ImVec2(-1, app_.screen_info().height / 3.0f));
      for (const std::string& variation : variation_names_) {
        ImGui::Text(variation);
      }
      ImGui::EndChild();
    } else {
      ImGui::Text(name_info_.GetFullName());
    }

    return false;
  }

 private:
  Application& app_ = GetUiApp();
  ImGui::Popup popup_{"ClearHistoryDialog"};
  NameInfo name_info_;
  std::vector<std::string> variation_names_;
  bool all_variations_ = false;
};

void DrawScoresOverTimePlot(const std::string& scenario_name,
                            i64 run_id,
                            ScoresOverTime& scores_over_time,
                            float score_target) {
  std::vector<float>& scores = scores_over_time.scores;
  std::vector<float>& times = scores_over_time.times;
  if (scores.empty()) {
    return;
  }
  if (scores.size() != times.size()) {
    assert(false && "Scores and times not the same size");
    return;
  }

  double threshold = scores.back();
  double double_score_target = score_target;

  ImPlot::PushStyleColor(ImPlotCol_PlotBg, ui::color::kSurface);
  ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2(0, 0));
  auto style_cleanup = absl::MakeCleanup([]() {
    ImPlot::PopStyleColor(1);
    ImPlot::PopStyleVar(1);
  });
  std::string id = std::format("Scores Over Time##{}_{}", scenario_name, run_id);
  ImPlotFlags plot_flags = ImPlotFlags_NoTitle | ImPlotFlags_NoLegend | ImPlotFlags_NoMenus |
                           ImPlotFlags_NoBoxSelect | ImPlotFlags_NoMouseText;
  // As tall as the room left under the tables, within reason, so it is seen without scrolling.
  float plot_height = std::clamp(ImGui::GetContentRegionAvail().y - 8, 150.0f, 280.0f);
  if (!ImPlot::BeginPlot(id.c_str(), ImVec2(-1, plot_height), plot_flags)) {
    return;
  }

  auto axis_flags =
      ImPlotAxisFlags_NoDecorations | ImPlotAxisFlags_NoHighlight | ImPlotAxisFlags_NoSideSwitch;
  ImPlot::SetupAxis(ImAxis_X1, "Time", axis_flags);
  ImPlot::SetupAxis(ImAxis_Y1, "Score", axis_flags);

  ImPlot::SetupAxisLimits(ImAxis_X1, times.front(), times.back(), ImPlotCond_Always);
  ImPlot::SetupAxisLimits(
      ImAxis_Y1, scores_over_time.min_score * 0.95, scores_over_time.max_score * 1.05);

  // ImPlot::PlotShaded("Score History", times.data(), scores.data(), scores.size(), 0);
  ImPlotSpec line_spec;
  line_spec.LineColor = ui::color::kAccent;
  line_spec.LineWeight = 1.5f;
  ImPlot::PlotLine("Score History", times.data(), scores.data(), scores.size(), line_spec);

  ImPlot::DragLineY(0, &threshold, kTopThresholdColor, 1.0f, ImPlotDragToolFlags_NoInputs);
  if (double_score_target > 0) {
    ImPlot::DragLineY(
        1, &double_score_target, kMidThresholdColor, 1.0f, ImPlotDragToolFlags_NoInputs);
  }

  if (ImPlot::IsPlotHovered()) {
    ImPlotPoint mouse_pos = ImPlot::GetPlotMousePos(ImAxis_X1, ImAxis_Y1);

    float time = mouse_pos.x;

    int closest_index = std::round(time * kRecordScoresPerSecond);

    if (IsValidIndex(scores, closest_index)) {
      float x_val = mouse_pos.x;
      float y_val = scores[closest_index];
      ImGui::BeginTooltip();
      ImGui::Text("Score: %.2f", y_val);
      ImGui::Text("Time: %.2f", x_val);
      ImGui::EndTooltip();

      ImPlotSpec spec;
      spec.Marker = ImPlotMarker_Circle;
      spec.MarkerSize = 4.0f;
      spec.MarkerFillColor = ImVec4(1, 0, 0, 1);
      spec.MarkerLineColor = ImVec4(1, 0, 0, 1);
      spec.LineWeight = IMPLOT_AUTO;
      ImPlot::PlotScatter("MouseDot", &x_val, &y_val, 1, spec);
    }
  }

  ImPlot::EndPlot();
}

enum class SelectedScreen : int {
  STATS = 1,
  HISTORY = 2,
  PERF = 3,
  ANALYSIS = 4,
};

struct HistoryRow {
  int run_number = 0;
  std::string time_ago;
  std::string timestamp;
  float score;
  i64 stats_id;
  float cm_per_360 = 0;
};

struct StatsComparison {
  float score_diff = 0;
  float score_diff_percent = 0;
  std::string score_diff_percent_string;
  std::string score_diff_string;
};

StatsComparison GetStatsComparison(const StatsDbRow& current_stats,
                                   const StatsDbRow& comparison_stats) {
  StatsComparison r;
  r.score_diff = current_stats.score - comparison_stats.score;
  std::string plus_minus = r.score_diff < 0 ? "-" : "+";
  // A percentage of a zero score is meaningless (it would print as inf), so leave it empty.
  if (comparison_stats.score != 0) {
    r.score_diff_percent = r.score_diff / comparison_stats.score;
    std::string percent_diff_str = MaybeIntToString(abs(r.score_diff_percent) * 100, 1);
    r.score_diff_percent_string = std::format("{}{}%", plus_minus, percent_diff_str);
  }
  std::string abs_diff_str = MaybeIntToString(abs(r.score_diff), 2);
  r.score_diff_string = std::format("{}{}", plus_minus, abs_diff_str);
  return r;
}

class StatsScreen : public UiScreen {
 public:
  StatsScreen(std::string scenario_name, i64 run_id, bool delay_display)
      : UiScreen(),
        scenario_name_(scenario_name),
        run_id_(run_id),
        replay_(app_.replay_manager().GetReplay(run_id)),
        delay_display_(delay_display) {
    screen_start_time_millis_ = GetNowEpochMillis();
    scenario_ = app_.scenario_manager().GetScenario(scenario_name);
    evaluated_scenario_def_ = app_.scenario_manager().GetEvaluatedScenarioDef(scenario_name);
    if (scenario_) {
      reference_scenario_name_ = scenario_->unevaluated_def.reference_def().scenario_name();
    }

    is_valid_ = app_.stats_manager().GetStatsDetails(scenario_name_, run_id_, &details_);

    performance_stats_ = state_.GetPerformanceStats(scenario_name, run_id);

    ImVec2 char_size = ImGui::CalcTextSize("A");
    char_x_ = char_size.x;

    compare_to_scenarios_ = GetCompareToList();
    if (replay_ && replay_->scores.size() > 0) {
      scores_over_time_ = ScoresOverTime(replay_->scores);
    }
    if (replay_) {
      run_analysis_ = AnalyzeRun(*replay_);
    }
    ComputeInsights();
  }

 protected:
  void OnAttachUi() override {
    if (scenario_name_ != app_.scenario_manager().GetCurrentScenarioName()) {
      app_.scenario_manager().SetCurrentScenario(scenario_name_);
    }
    playlist_run_ = app_.playlist_manager().GetCurrentRun();
    if (!playlist_run_) {
      return;
    }
    bool playlist_has_scenario = false;
    for (auto& item : playlist_run_->progress_list) {
      if (item.item.scenario() == scenario_name_) {
        playlist_has_scenario = true;
        break;
      }
    }
    if (!playlist_has_scenario) {
      playlist_run_ = nullptr;
    }
  }

  bool HasAccuracyPenalty() {
    if (evaluated_scenario_def_) {
      switch (evaluated_scenario_def_->shot_type().type_case()) {
        case ShotType::kClickSingle:
        case ShotType::kClickMulti:
          return !evaluated_scenario_def_->shot_type().has_reload();
        default:
          break;
      }
    }
    return false;
  }

  bool IsScreenOlderThan(i64 millis) {
    i64 age_millis = GetNowEpochMillis() - screen_start_time_millis_;
    return age_millis > millis;
  }

  // The content is on glass panels of its own.
  bool WantsFocusScrim() override {
    return false;
  }

  void DrawScreen() override {
    ImGui::IdGuard cid("StatsScreen");

    if (reset_stats_) {
      reset_stats_ = false;
      history_rows_ = {};
      details_ = {};
      is_valid_ = app_.stats_manager().GetStatsDetails(scenario_name_, run_id_, &details_);
      ComputeInsights();
    }

    if (!is_valid_) {
      PopSelf();
      return;
    }

    i64 age_millis = GetNowEpochMillis() - screen_start_time_millis_;
    if (delay_display_ && !IsScreenOlderThan(200)) {
      return;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    bool visible = app_.BeginFullscreenWindow();
    ImGui::PopStyleVar();
    if (visible) {
      DrawScreenInternal();
    }
    ImGui::End();
  }

  void DrawScreenInternal() {
    if (evaluated_scenario_def_) {
      score_target_ = GetTargetScore(scenario_name_, *evaluated_scenario_def_, playlist_run_);
    }

    AppShell::Options shell_options;
    shell_options.page = ShellPage::RESULTS;
    shell_options.subtitle_override = scenario_name_;
    AppShell::Result shell_result;
    app_shell_->Draw(shell_options, &shell_result, [&]() { DrawResultsContent(); });
  }

  void DrawResultsContent() {
    std::vector<std::pair<SelectedScreen, std::string>> tabs = {
        {SelectedScreen::STATS, "Summary"},
        {SelectedScreen::HISTORY, "History"},
    };
    if (run_analysis_) {
      tabs.insert(tabs.begin() + 1, {SelectedScreen::ANALYSIS, "Analysis"});
    }
    if (performance_stats_) {
      std::string label = "Performance";
      if (kIsDebugBuild) {
        auto& worst_times = performance_stats_->worst_times;
        float total_ms = (worst_times.end - worst_times.start) / 1000.0;
        label += " " + MaybeIntToString(1000 / total_ms, 0);
      }
      tabs.push_back({SelectedScreen::PERF, label});
    }
    ui::SegmentedControl("ResultsTabs", &selected_screen_, tabs);
    if (replay_) {
      ImGui::SameLine(0, 12);
      if (ui::GhostButton(std::format("{}  Watch replay", icons::kLiveTv))) {
        PushNextScreen(CreateReplayViewerScreen(replay_, &app_));
      }
    }
    // What the keys do from here, since after a run that is the next question.
    {
      Settings settings = app_.settings_manager().PeekSettingsForScenario(scenario_name_);
      std::vector<std::pair<std::string, std::string>> hints;
      auto add = [&](const std::string& key, const char* label) {
        if (!key.empty()) {
          hints.push_back({key, label});
        }
      };
      add(settings.keybinds().restart_scenario().mapping1(), "again");
      add(settings.keybinds().next_scenario().mapping1(), playlist_run_ ? "next in playlist" : "next");
      hints.push_back({"Esc", "menus"});
      float gap = std::round(ImGui::GetFontSize() * 0.9f);
      float total = 0;
      {
        auto small = app_.font_manager().UseSize(app_.font_manager().small_font_size() - 1.0f);
        for (const auto& [key, label] : hints) {
          total += ImGui::CalcTextSize(key.c_str()).x + 12 + 6;
        }
      }
      for (const auto& [key, label] : hints) {
        total += ImGui::CalcTextSize(label.c_str()).x + gap;
      }
      total -= gap;
      float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
      ImGui::SameLine();
      float x = right - total;
      if (x > ImGui::GetCursorScreenPos().x + gap) {
        float y = ImGui::GetCursorScreenPos().y;
        for (const auto& [key, label] : hints) {
          ImGui::SetCursorScreenPos(ImVec2(x, y + 3));
          ui::KeyCap(key);
          x = ImGui::GetItemRectMax().x + 6;
          ImGui::SetCursorScreenPos(ImVec2(x, y));
          ImGui::AlignTextToFramePadding();
          ui::MutedText(label);
          x = ImGui::GetItemRectMax().x + gap;
        }
      } else {
        ImGui::NewLine();
      }
    }
    ImGui::Dummy(ImVec2(0, 4));

    if (ImGui::BeginChild("PrimaryContent")) {
      if (selected_screen_ == SelectedScreen::STATS) {
        DrawStatsPanel();
      }
      if (selected_screen_ == SelectedScreen::PERF) {
        if (performance_stats_) {
          DrawPerformanceStats(*performance_stats_);
        }
      }
      if (selected_screen_ == SelectedScreen::HISTORY) {
        DrawHistoryPanel();
      }
      if (selected_screen_ == SelectedScreen::ANALYSIS && run_analysis_) {
        DrawRunAnalysis(*run_analysis_, GetRunAnalysisHeader());
      }
    }
    ImGui::EndChild();
  }

  void DrawHistoryPanel() {
    if (clear_history_dialog_.Draw()) {
      PopSelf();
    }
    DrawHistory();
  }

  void DrawStatsTable(bool is_comparisons = false) {
    ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
    int num_cols = 6;
    if (HasAccuracyPenalty()) {
      num_cols++;
    }
    ImVec2 table_size = ImVec2(0, 0);
    if (!is_comparisons) {
      // Just tall enough for its rows: the header, this run, and up to three to compare with.
      int rows = 2;
      if (details_.all_stats.size() > 1) {
        rows += 2;
      }
      if (details_.all_stats.size() > 2) {
        rows += 1;
      }
      table_size.y = (ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2) * rows + 4;
    } else {
      table_size.y = ImGui::GetFrameHeight() * 100;
    }
    if (ImGui::BeginTable("StatsTable", num_cols, flags, table_size)) {
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Diff", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Score", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Accuracy", ImGuiTableColumnFlags_WidthStretch);
      if (HasAccuracyPenalty()) {
        ImGui::TableSetupColumn("Penalty", ImGuiTableColumnFlags_WidthStretch);
      }
      ImGui::TableSetupColumn("cm/360", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthStretch);

      // Always pin current at top for scrolling.
      ImGui::TableSetupScrollFreeze(0, 2);

      ImGui::TableHeadersRow();

      DrawStatsTableRow("Current", details_.stats, details_.stats);
      if (!is_comparisons) {
        if (details_.all_stats.size() > 1) {
          DrawStatsTableRow("Best", details_.stats, details_.previous_high_score_stats);
        }
        if (details_.all_stats.size() > 2) {
          DrawStatsTableRow("Average", details_.stats, details_.average_stats);
        }

        if (details_.all_stats.size() > 1) {
          DrawStatsTableRow(
              "Previous", details_.stats, details_.all_stats[details_.all_stats.size() - 2]);
        }

      } else {
        if (details_.all_stats.size() > 1) {
          int prev_index = 1;
          for (int i = (details_.all_stats.size() - 2); i >= 0; --i) {
            if (prev_index >= 5) {
              break;
            }
            DrawStatsTableRow(
                std::format("Previous{}", prev_index), details_.stats, details_.all_stats[i]);
            prev_index++;
          }
        }
        for (const std::string& scenario : compare_to_scenarios_) {
          auto compare_stats = app_.stats_manager().GetAggregateStats(scenario);
          if (compare_stats.total_runs > 0) {
            DrawStatsTableRow(scenario, details_.stats, compare_stats.high_score_stats);
          }
        }
      }

      ImGui::EndTable();
    }
  }

  void DrawStatsTableRow(const std::string& name,
                         const StatsDbRow& current_stats,
                         const StatsDbRow& comparison_stats) {
    ImGui::TableNextRow();

    ImGui::TableNextColumn();
    if (name == scenario_name_) {
      ImGui::Text("*" + name);
    } else {
      ImGui::Text(name);
    }

    auto comparison = GetStatsComparison(current_stats, comparison_stats);

    // Percent diff
    ImGui::TableNextColumn();
    if (comparison.score_diff != 0) {
      ImGui::Text(comparison.score_diff_percent_string);
    }

    // Score
    ImGui::TableNextColumn();
    ImGui::TextFmt("{}", MaybeIntToString(comparison_stats.score, 2));
    // if (comparison.score_diff != 0) {
    //  ImGui::TextFmt(
    //      "{} ({})", MaybeIntToString(comparison_stats.score, 2), comparison.score_diff_string);

    // Accuracy
    ImGui::TableNextColumn();
    ImGui::Text(GetHitPercentageString(comparison_stats));

    if (HasAccuracyPenalty()) {
      // Penalty
      ImGui::TableNextColumn();

      float max_score = comparison_stats.info.num_hits();
      float penalty = max_score - comparison_stats.score;
      float penalty_percent = 100 * (penalty / max_score);

      if (penalty > 0) {
        ImGui::TextFmt("{}% ({})", MaybeIntToString(penalty_percent, 2), MaybeIntToString(penalty));
      }
    }

    // cm/360
    ImGui::TableNextColumn();
    ImGui::Text(MaybeIntToString(comparison_stats.mm_per_360 / 10.0));

    // time
    ImGui::TableNextColumn();
    std::string time_ago;
    i64 epoch_seconds = comparison_stats.epoch_seconds;
    if (epoch_seconds > 0) {
      ImGui::Text(GetHowLongAgoStringFromEpochSeconds(epoch_seconds, GetNowEpochSeconds()));
    }
    ImGui::HelpTooltip([epoch_seconds]() { return EpochSecondsToString(epoch_seconds); });
  }

  bool BeginMainWindow(const std::string& name, float width_multiple) {
    float padding = char_x_ * 0.3;
    float start_y = ImGui::GetCursorPosY() + ImGui::GetTextLineHeight() * 0.9;
    float end_y = app_.screen_info().height - padding;
    float width = app_.screen_info().width * width_multiple;
    float height = end_y - start_y;

    ImGui::SetNextWindowPos(ImVec2((app_.screen_info().width - width) / 2.0, start_y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    return ImGui::Begin(
        name.c_str(), nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
  }

  void DrawCurrentStatsPanel() {
    StatsDbRow stats = details_.stats;
    const auto& all_stats = details_.all_stats;
    float previous_high_score = details_.previous_high_score_stats.score;
    bool has_previous_high_score = all_stats.size() > 0 && previous_high_score > 0;

    float percent_diff = 0;
    std::string percent_diff_string;
    if (has_previous_high_score) {
      auto comparison = GetStatsComparison(details_.stats, details_.previous_high_score_stats);
      percent_diff = comparison.score_diff_percent;
      percent_diff_string = comparison.score_diff_percent_string;
    }
    const bool is_new_high = percent_diff > 0;
    std::string high_score_time;
    if (has_previous_high_score) {
      high_score_time = GetHowLongAgoStringFromEpochSeconds(
          details_.previous_high_score_stats.epoch_seconds, GetNowEpochSeconds());
    }
    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    ImGui::Dummy(ImVec2(0, 6));
    if (is_new_high) {
      auto font = app_.font_manager().UseSemiBold((float)app_.font_manager().small_font_size());
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kStar);
      ImGui::TextUnformatted(std::format("{}  NEW HIGH SCORE", icons::kStar).c_str());
      ImGui::PopStyleColor();
    } else {
      ui::SectionLabel("Score");
    }

    // The score, large, with how it compares and the level it reached next to it.
    const float start_x = ImGui::GetCursorPosX();
    const float score_top = ImGui::GetCursorPosY();
    {
      auto font = app_.font_manager().UseSemiBold(std::round(ImGui::GetFontSize() * 2.6f));
      ImGui::TextUnformatted(MaybeIntToString(stats.score, 2).c_str());
    }
    const float score_height = ImGui::GetItemRectSize().y;
    auto pill = [&](const std::string& text, const ImVec4& color, const std::string& tooltip) {
      ImGui::SameLine(0, 14);
      ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
      ImVec2 pad(11, 4);
      ImVec2 size(std::round(text_size.x + pad.x * 2), std::round(text_size.y + pad.y * 2));
      ImGui::SetCursorPosY(score_top + std::round((score_height - size.y) * 0.5f) + 2);
      ImVec2 pos = ImGui::GetCursorScreenPos();
      ImGui::Dummy(size);
      draw_list->AddRectFilled(
          pos, ImVec2(pos.x + size.x, pos.y + size.y), ui::ToU32(color, 0.15f), size.y * 0.5f);
      draw_list->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y), ui::ToU32(color), text.c_str());
      if (!tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", tooltip.c_str());
      }
    };
    if (has_previous_high_score) {
      const ImVec4& color = percent_diff > 0   ? ui::color::kSuccess
                            : percent_diff < 0 ? ui::color::kDanger
                                               : ui::color::kTextMuted;
      std::string prefix = is_new_high ? "Previous high score" : "Current high score";
      pill(percent_diff_string,
           color,
           std::format(
               "{}: {} ({})", prefix, MaybeIntToString(previous_high_score, 2), high_score_time));
    }
    if (evaluated_scenario_def_) {
      float score_level = GetScenarioScoreLevel(stats.score, score_target_);
      if (score_level > 0) {
        std::string text = score_level < 5
                               ? std::format("Level {} {}", MaybeIntToString(score_level, 2), icons::kBolt)
                               : std::format("Level 5 {}", icons::kVerified);
        pill(text,
             score_level < 5 ? ui::color::kAccentSoft : ui::color::kStar,
             std::format("Target score: {}", MaybeIntToString(score_target_, 1)));
      }
    }
    ImGui::SetCursorPos(ImVec2(start_x, score_top + score_height + 8));
    ImGui::Dummy(ImVec2(0, 0));
    if (!verdict_.empty()) {
      ui::MutedText(verdict_);
      ImGui::Dummy(ImVec2(0, 6));
    }

    // Supporting numbers as tiles.
    bool first_tile = true;
    auto next_tile = [&]() {
      if (!first_tile) {
        ImGui::SameLine(0, 8);
      }
      first_tile = false;
    };

    float num_shots = stats.info.num_shots();
    float num_hits = stats.info.num_hits();
    if (stats.info.has_proximity_percentiles() && num_shots > 0) {
      const auto& p = stats.info.proximity_percentiles();
      float hit_percent = (100 * num_hits) / num_shots;

      std::string prox_string;
      auto add_percentile = [&](const std::string& percentile,
                                u32 percent_value,
                                std::optional<u32> old_percent_value) {
        i32 diff = 0;
        if (old_percent_value) {
          diff = percent_value - *old_percent_value;
        }
        std::string diff_str;
        if (diff < 0) {
          diff_str = std::format(" ({})", diff);
        } else if (diff > 0) {
          diff_str = std::format(" (+{})", diff);
        }
        prox_string += std::format("{}th: {}%{}\n", percentile, percent_value, diff_str);
      };
      ProximityPercentiles prev_p = details_.previous_high_score_stats.info.proximity_percentiles();
      bool has_prev = !IsDefaultInstance(prev_p);
      float prev_hits = details_.previous_high_score_stats.info.num_hits();
      float prev_shots = details_.previous_high_score_stats.info.num_shots();
      std::optional<u32> none;
      add_percentile("100",
                     hit_percent,
                     prev_shots > 0 ? static_cast<u32>(100 * (prev_hits / prev_shots)) : none);
      add_percentile(" 90", p.p90(), has_prev ? prev_p.p90() : none);
      add_percentile(" 80", p.p80(), has_prev ? prev_p.p80() : none);
      add_percentile(" 70", p.p70(), has_prev ? prev_p.p70() : none);
      add_percentile(" 60", p.p60(), has_prev ? prev_p.p60() : none);
      add_percentile(" 50", p.p50(), has_prev ? prev_p.p50() : none);
      add_percentile(" 40", p.p40(), has_prev ? prev_p.p40() : none);
      add_percentile(" 30", p.p30(), has_prev ? prev_p.p30() : none);
      add_percentile(" 20", p.p20(), has_prev ? prev_p.p20() : none);
      add_percentile(" 10", p.p10(), has_prev ? prev_p.p10() : none);

      next_tile();
      ui::StatTile("OnTarget",
                   "On target",
                   std::format("{:.0f}%", hit_percent),
                   std::format("50%: {}%   20%: {}%", p.p50(), p.p20()));
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(
            "%s\nTime spent within the middle part of the target. 100%% is anywhere on the "
            "target, 50%% the center half, 20%% the center fifth.",
            prox_string.c_str());
      }
    } else if (num_shots > 0) {
      next_tile();
      bool tracking = false;
      if (evaluated_scenario_def_) {
        switch (GetEffectiveShotType(ApplyScenarioOverrides(*evaluated_scenario_def_))) {
          case ShotType::kTrackingInvincible:
          case ShotType::kTrackingKill:
          case ShotType::kTrackingProximity:
            tracking = true;
            break;
          default:
            break;
        }
      }
      ui::StatTile("Accuracy",
                   tracking ? "On target" : "Accuracy",
                   std::format("{:.1f}%", 100 * num_hits / num_shots),
                   tracking ? std::format("{}s of {}s",
                                          MaybeIntToString(num_hits, 1),
                                          MaybeIntToString(num_shots, 1))
                            : std::format("{} / {} hits",
                                          MaybeIntToString(num_hits, 1),
                                          MaybeIntToString(num_shots, 1)));
    }
    if (has_previous_high_score) {
      next_tile();
      ui::StatTile("HighScore",
                   is_new_high ? "Previous best" : "Best",
                   MaybeIntToString(previous_high_score, 2),
                   high_score_time);
    }
    if (all_stats.size() > 2 && details_.average_stats.score > 0) {
      auto avg_comparison = GetStatsComparison(details_.stats, details_.average_stats);
      next_tile();
      ui::StatTile("Average",
                   "Vs average",
                   avg_comparison.score_diff_percent_string,
                   std::format("Average {}", MaybeIntToString(details_.average_stats.score, 1)));
    }
    if (all_stats.size() > 1) {
      next_tile();
      ui::StatTile("Runs", "Runs", std::to_string(all_stats.size()));
    }
    ImGui::Dummy(ImVec2(0, 4));
  }

  void ComputeInsights() {
    std::vector<double> scores;
    std::vector<i64> times;
    scores.reserve(details_.all_stats.size());
    times.reserve(details_.all_stats.size());
    for (const StatsDbRow& row : details_.all_stats) {
      scores.push_back(row.score);
      times.push_back(row.epoch_seconds);
    }
    verdict_ = GetScoreVerdict(scores);
    trend_ = ComputeTrend(scores);
    consistency_ = ComputeConsistency(scores);
    session_ = ComputeSession(times, scores);
    pace_ = {};
    if (replay_ && !replay_->scores.empty()) {
      pace_ = ComputePace(replay_->scores, kRecordScoresPerSecond);
    }
  }

  static std::string FormatPercent(double fraction) {
    double percent = std::abs(fraction) * 100;
    return percent < 10 ? std::format("{:.1f}%", percent) : std::format("{:.0f}%", percent);
  }

  // An icon, a title and a muted line of detail.
  void InsightRow(const char* icon,
                  const ImVec4& icon_color,
                  const std::string& title,
                  const std::string& detail,
                  const std::string& tooltip = "") {
    ImVec2 pos = ImGui::GetCursorScreenPos();
    const float icon_width = std::round(ImGui::GetFontSize() * 1.75f);
    ImGui::GetWindowDrawList()->AddText(pos, ui::ToU32(icon_color), icon);
    ImGui::SetCursorScreenPos(ImVec2(pos.x + icon_width, pos.y));
    ImGui::BeginGroup();
    {
      auto font = app_.font_manager().UseSemiBold();
      ImGui::TextUnformatted(title.c_str());
    }
    if (!detail.empty()) {
      auto font = app_.font_manager().UseSize((float)app_.font_manager().small_font_size());
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextMuted);
      ImGui::PushTextWrapPos(0);
      ImGui::TextUnformatted(detail.c_str());
      ImGui::PopTextWrapPos();
      ImGui::PopStyleColor();
    }
    ImGui::EndGroup();
    if (!tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      ImGui::SetTooltip("%s", tooltip.c_str());
    }
    ImGui::Dummy(ImVec2(0, 12));
  }

  void DrawPaceBars(const PaceInsight& pace) {
    const float values[3] = {pace.first, pace.middle, pace.last};
    const char* labels[3] = {"Start", "Middle", "End"};
    const float max_value = std::max({pace.first, pace.middle, pace.last, 0.0001f});
    const float indent = std::round(ImGui::GetFontSize() * 1.75f);
    const float label_width = std::round(ImGui::GetFontSize() * 4.2f);
    const float value_width = std::round(ImGui::GetFontSize() * 4.0f);
    const float bar_height = std::round(ImGui::GetFontSize() * 0.5f);
    const float row_height = std::round(ImGui::GetFontSize() * 1.35f);
    const ImVec4 end_color = pace.change >= 0.05f    ? ui::color::kSuccess
                             : pace.change <= -0.05f ? ui::color::kDanger
                                                     : ui::color::kAccent;
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    auto font = app_.font_manager().UseSize((float)app_.font_manager().small_font_size());
    for (int i = 0; i < 3; ++i) {
      ImVec2 pos = ImGui::GetCursorScreenPos();
      pos.x += indent;
      const float bar_space =
          std::max(40.0f, ImGui::GetContentRegionAvail().x - indent - label_width - value_width);
      const float text_y = pos.y + std::round((row_height - ImGui::GetFontSize()) * 0.5f);
      draw_list->AddText(ImVec2(pos.x, text_y), ui::ToU32(ui::color::kTextMuted), labels[i]);
      ImVec2 bar_min(pos.x + label_width, pos.y + std::round((row_height - bar_height) * 0.5f));
      ImVec2 bar_max(bar_min.x + bar_space, bar_min.y + bar_height);
      draw_list->AddRectFilled(bar_min, bar_max, ui::ToU32(ui::color::kWhite, 0.05f), bar_height);
      float fill = std::clamp(values[i] / max_value, 0.0f, 1.0f) * bar_space;
      if (fill >= 1) {
        const ImVec4& color = i == 2 ? end_color : ui::color::kAccent;
        draw_list->AddRectFilled(bar_min,
                                 ImVec2(bar_min.x + std::max(fill, bar_height), bar_max.y),
                                 ui::ToU32(color, i == 2 ? 0.95f : 0.55f),
                                 bar_height);
      }
      std::string value = MaybeIntToString(values[i], 1);
      draw_list->AddText(ImVec2(bar_max.x + 12, text_y), ui::ToU32(ui::color::kText), value.c_str());
      ImGui::Dummy(ImVec2(indent + label_width + bar_space + value_width, row_height));
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(
            "The score you were on pace for during the %s third of the run.",
            i == 0 ? "first" : (i == 1 ? "middle" : "last"));
      }
    }
    ImGui::Dummy(ImVec2(0, 12));
  }

  void DrawInsightsPanel() {
    ImGui::Indent(20);
    ImGui::Dummy(ImVec2(0, 6));
    ui::SectionLabel("Insights");
    ImGui::Dummy(ImVec2(0, 8));

    bool any = false;
    if (pace_) {
      any = true;
      const float change = pace_->change;
      if (change >= 0.05f) {
        InsightRow(icons::kTimeline,
                   ui::color::kSuccess,
                   "Strong finish",
                   std::format("Last third {} above the first.", FormatPercent(change)));
      } else if (change <= -0.05f) {
        InsightRow(icons::kTimeline,
                   ui::color::kDanger,
                   "Faded late",
                   std::format("Last third {} below the first.", FormatPercent(change)));
      } else {
        InsightRow(icons::kTimeline,
                   ui::color::kAccentSoft,
                   "Steady pace",
                   std::format("Within {} from start to finish.", FormatPercent(change)));
      }
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6);
      DrawPaceBars(*pace_);
    }

    if (trend_) {
      any = true;
      const double change = trend_->change;
      std::string detail = std::format("Last {} runs average {}, the {} before {}.",
                                       trend_->window,
                                       MaybeIntToString(trend_->recent_average, 1),
                                       trend_->window,
                                       MaybeIntToString(trend_->previous_average, 1));
      if (change >= 0.01) {
        InsightRow(icons::kTrendingUp,
                   ui::color::kSuccess,
                   std::format("Trending up {}", FormatPercent(change)),
                   detail);
      } else if (change <= -0.01) {
        InsightRow(icons::kTrendingDown,
                   ui::color::kDanger,
                   std::format("Trending down {}", FormatPercent(change)),
                   detail);
      } else {
        InsightRow(icons::kTrendingFlat, ui::color::kTextMuted, "Holding steady", detail);
      }
    }

    if (consistency_) {
      any = true;
      const double spread = consistency_->spread;
      std::string label = spread <= 0.03   ? "Very consistent"
                          : spread <= 0.07 ? "Consistent"
                                           : "Up and down";
      InsightRow(icons::kEqualizer,
                 spread <= 0.07 ? ui::color::kAccentSoft : ui::color::kWarning,
                 std::format("{}  ±{}", label, FormatPercent(spread)),
                 std::format("How much your last {} scores vary.", consistency_->window),
                 "Standard deviation of the scores as a percent of their average.");
    }

    if (session_.runs >= 2) {
      any = true;
      if (session_.current_is_session_best) {
        InsightRow(icons::kStar,
                   ui::color::kStar,
                   "Best of this session",
                   std::format("Run {} of this sitting.", session_.runs));
      } else {
        InsightRow(icons::kSchedule,
                   ui::color::kTextMuted,
                   std::format("Run {} this session", session_.runs),
                   std::format("Session best {}.", MaybeIntToString(session_.best, 1)));
      }
    }

    if (!any) {
      ui::MutedText("Play a few more runs to see your trend and consistency here.");
    }
    ImGui::Unindent(20);
  }

  void DrawStatsPanel() {
    ImGui::BeginChild("StatsPanelContainer", ImVec2(0, 0));
    ImGuiTableFlags flags = ImGuiTableFlags_BordersInnerV;
    if (ImGui::BeginTable("StatsPanelTable", 2, flags)) {
      ImGui::TableSetupColumn(
          "", ImGuiTableColumnFlags_WidthFixed, ImGui::GetDefaultCharSizeX() * 70);
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableNextRow();

      ImGui::TableNextColumn();
      DrawCurrentStatsPanel();

      ImGui::Dummy(ImVec2(0, 6));
      DrawStatsTable();

      if (details_.scores.size() >= 2) {
        ImGui::Dummy(ImVec2(0, 14));
        ui::SectionLabel("Score history");
        ImGui::Dummy(ImVec2(0, 4));
        DrawHistoryPlot(std::format("##ScoreHistory_{}_{}", scenario_name_, run_id_),
                        details_,
                        250,
                        score_target_,
                        scores_over_time_
                            ? 170.0f
                            : std::clamp(ImGui::GetContentRegionAvail().y - 8, 150.0f, 260.0f));
      }

      if (scores_over_time_) {
        ImGui::Dummy(ImVec2(0, 14));
        ui::SectionLabel("Pace during this run");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
          ImGui::SetTooltip(
              "The score you were on track to finish with at each moment of the run.\nThe red "
              "line is where you ended up.");
        }
        ImGui::Dummy(ImVec2(0, 4));
        DrawScoresOverTimePlot(scenario_name_, run_id_, *scores_over_time_, score_target_);
      }

      // if (compare_to_scenarios_.size() > 0) {
      //   ImGui::SpacedSeparator();
      //   if (ImGui::TreeNode("More comparisons")) {
      //     ImGui::IdGuard cid("MoreComparisons");
      //     DrawStatsTable(/*is_comparisons=*/true);
      //     ImGui::TreePop();
      //   }
      // }

      ImGui::TableNextColumn();
      DrawInsightsPanel();
      if (playlist_run_) {
        ImGui::Dummy(ImVec2(0, 4));
        PlaylistRunComponent("PlaylistRun", playlist_run_);
      }

      ImGui::EndTable();
    }
    ImGui::EndChild();
  }

  void DrawPlaylistItem(int i, const PlaylistItemProgress& progress, PlaylistRun* run) {
    bool allow_click = IsScreenOlderThan(500);
    if (ImGui::Button(progress.item.scenario()) && allow_click) {
      app_.scenario_manager().SetCurrentScenario(progress.item.scenario());
      state_.scenario_run_option = ScenarioRunOption::START_CURRENT;
      run->current_index = i;
      ReturnHome();
    }
    ImGui::SameLine();
    ImGui::TextFmt("{}/{}", progress.runs_done, progress.item.num_plays());
  }

  void DrawHistory() {
    DrawHistoryPlot(std::format("##FullScoreHistory_{}_{}", scenario_name_, run_id_),
                    details_,
                    60,
                    score_target_);
    DrawHistoryListTable();
  }

  void DrawHistoryListTable() {
    ImGui::Spacing();
    if (ImGui::Button("Clear history")) {
      clear_history_dialog_.NotifyOpen(scenario_name_);
    }
    ImGui::AlignTextToFramePadding();
    ImGui::Text("Sort by score");
    ImGui::SameLine();
    if (aim::ui::Toggle("##HistorySortByScore", &sort_by_score_)) {
      history_rows_ = {};
    }

    if (!history_rows_) {
      history_rows_ = std::vector<HistoryRow>();
      history_rows_->reserve(details_.all_stats.size());
      int run_number = 0;
      i64 now_micros = GetNowEpochMicros();
      for (StatsDbRow& stats : details_.all_stats) {
        run_number++;
        HistoryRow row;
        row.stats_id = stats.stats_id;
        row.run_number = run_number;
        row.score = stats.score;
        row.cm_per_360 = stats.mm_per_360 / 10.0f;

        i64 time_micros = stats.epoch_seconds * 1000000;
        if (time_micros > 0) {
          row.time_ago = GetHowLongAgoStringFromEpochMicros(time_micros, now_micros);
        }
        row.timestamp = absl::FormatTime(
            "%Y-%m-%d %H:%M", absl::FromTimeT(stats.epoch_seconds), absl::LocalTimeZone());
        history_rows_->push_back(row);
      }
      if (sort_by_score_) {
        std::sort(
            history_rows_->begin(),
            history_rows_->end(),
            [](const HistoryRow& lhs, const HistoryRow& rhs) { return lhs.score > rhs.score; });
      } else {
        // Newest runs first
        absl::c_reverse(*history_rows_);
      }
    }

    bool allow_delete = IsScreenOlderThan(1300);

    float remaining_height = ImGui::GetContentRegionAvail().y;
    ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_BordersV | ImGuiTableFlags_ScrollY;
    if (ImGui::BeginTable("HistoryTable", 5, flags, ImVec2(0, remaining_height))) {
      ImGui::TableSetupColumn("Run", ImGuiTableColumnFlags_WidthFixed, char_x_ * 4);
      ImGui::TableSetupColumn("Score", ImGuiTableColumnFlags_WidthFixed, char_x_ * 8);
      ImGui::TableSetupColumn("cm/360", ImGuiTableColumnFlags_WidthFixed, char_x_ * 7);
      ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, char_x_ * 12);
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, char_x_ * 10);
      ImGui::TableHeadersRow();

      ImGui::LoopId loop_id;
      for (const HistoryRow& row : *history_rows_) {
        auto lid = loop_id.Get();
        ImGui::TableNextRow();

        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextFmt("{}", row.run_number);

        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextFmt("{}", MaybeIntToString(row.score, 2));

        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextFmt("{}", MaybeIntToString(row.cm_per_360, 1));

        ImGui::TableNextColumn();
        if (row.time_ago.size() > 0) {
          ImGui::AlignTextToFramePadding();
          ImGui::Text(row.time_ago);
          ImGui::HelpTooltip(row.timestamp);
        }

        ImGui::TableNextColumn();
        ImGui::SetButtonCursorAtRight(icons::kDelete);
        if (!allow_delete) {
          ImGui::BeginDisabled();
        }
        if (ImGui::Button(icons::kDelete)) {
          app_.stats_manager().DeleteStats(scenario_name_, row.stats_id);
          reset_stats_ = true;
        }
        if (!allow_delete) {
          ImGui::EndDisabled();
        }
      }

      ImGui::EndTable();
    }
  }

  void OnEvent(const SDL_Event& event, bool user_is_typing) override {
    if (IsEscapeKeyDown(event)) {
      PopSelf();
    }
    HandleDefaultScenarioEvents(event, user_is_typing, scenario_name_);
  }

 private:
  RunAnalysisHeader GetRunAnalysisHeader() {
    RunAnalysisHeader header;
    const StatsInfo& info = details_.stats.info;
    header.hits = static_cast<int>(std::lround(info.num_hits()));
    header.shots = static_cast<int>(std::lround(info.num_shots()));
    if (info.num_shots() > 0) {
      header.accuracy = info.num_hits() / info.num_shots();
    }
    header.cm_per_360 = details_.stats.mm_per_360 / 10.0f;
    header.fov = replay_ && replay_->room.horizontal_fov() > 0 ? replay_->room.horizontal_fov()
                                                                : 103;
    return header;
  }

  std::vector<std::string> GetCompareToList() {
    NameInfo name_info = GetNameInfo(scenario_name_);
    std::vector<NameInfo> candidate_scenarios;
    for (const std::string& candidate : app_.db().GetScenarioNamesWithPrefix(name_info.base_name)) {
      candidate_scenarios.push_back(GetNameInfo(candidate));
    }

    std::vector<std::string> result = GetSortedLevelNames(name_info, candidate_scenarios);

    if (reference_scenario_name_.size() > 0) {
      if (!VectorContains(result, reference_scenario_name_)) {
        result.push_back(reference_scenario_name_);
      }
    }

    for (const auto& candidate : candidate_scenarios) {
      if (candidate.base_name == name_info.base_name) {
        std::string name = candidate.GetFullName();
        if (!VectorContains(result, name)) {
          result.push_back(name);
        }
      }
    }
    return result;
  }

  std::string scenario_name_;
  i64 run_id_;

  StatsDetails details_;

  bool is_valid_ = false;

  float char_x_ = 0;
  std::optional<ScenarioItem> scenario_;
  std::optional<ScenarioDef> evaluated_scenario_def_;
  std::string reference_scenario_name_;

  std::optional<QuickSettingsType> show_settings_;
  std::string show_settings_release_key_;
  std::optional<RunPerformanceStats> performance_stats_;
  ClearHistoryDialog clear_history_dialog_;
  std::shared_ptr<PlaylistRun> playlist_run_;

  bool reset_stats_ = false;
  bool sort_by_score_ = false;
  std::optional<std::vector<HistoryRow>> history_rows_;
  i64 screen_start_time_millis_;

  std::vector<std::string> compare_to_scenarios_;

  SelectedScreen selected_screen_ = SelectedScreen::STATS;
  std::shared_ptr<Replay> replay_;
  std::optional<ScoresOverTime> scores_over_time_;
  std::optional<RunAnalysis> run_analysis_;
  std::string verdict_;
  std::optional<PaceInsight> pace_;
  std::optional<TrendInsight> trend_;
  std::optional<ConsistencyInsight> consistency_;
  SessionInsight session_;
  float score_target_ = 0;
  bool delay_display_;
  std::unique_ptr<AppShell> app_shell_ = CreateAppShell();
};

}  // namespace

std::unique_ptr<UiScreen> CreateStatsScreen(const std::string& scenario_name,
                                            i64 run_id,
                                            bool delay_display) {
  return std::make_unique<StatsScreen>(scenario_name, run_id, delay_display);
}

}  // namespace aim
