#include "insights_screen.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/simple_types.h"
#include "aim/common/util.h"
#include "aim/core/settings_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/ui/app_shell.h"
#include "aim/ui/stats/history_insights.h"
#include "aim/ui/stats/stats_screen.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"
#include "implot.h"

namespace aim {
namespace {

using namespace ui::color;

// Scenarios not played for this long are left out of "Improving" and "Slipping".
constexpr i64 kActiveScenarioSeconds = 30 * 24 * 60 * 60;
constexpr int kNumActivityDays = 30;
constexpr int kNumRecentRuns = 15;
constexpr int kNumTrendScenarios = 5;

i64 LocalUtcOffsetSeconds(i64 now) {
  std::time_t t = (std::time_t)now;
  std::tm local{};
  std::tm utc{};
#ifdef _WIN32
  localtime_s(&local, &t);
  gmtime_s(&utc, &t);
#else
  localtime_r(&t, &local);
  gmtime_r(&t, &utc);
#endif
  int day_diff = local.tm_yday - utc.tm_yday;
  if (local.tm_year != utc.tm_year) {
    day_diff = local.tm_year > utc.tm_year ? 1 : -1;
  }
  return (i64)day_diff * 86400 + (local.tm_hour - utc.tm_hour) * 3600 +
         (local.tm_min - utc.tm_min) * 60;
}

std::string FormatDuration(int seconds) {
  if (seconds <= 0) {
    return "-";
  }
  if (seconds < 60) {
    return std::format("{}s", seconds);
  }
  int minutes = seconds / 60;
  if (minutes < 60) {
    return std::format("{}m", minutes);
  }
  return std::format("{}h {}m", minutes / 60, minutes % 60);
}

std::string FormatLocalDate(i64 epoch_seconds, const char* format) {
  std::time_t t = (std::time_t)epoch_seconds;
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &t);
#else
  localtime_r(&t, &local);
#endif
  char buffer[64];
  std::strftime(buffer, sizeof(buffer), format, &local);
  return buffer;
}

std::string FormatAgo(i64 epoch_seconds, i64 now) {
  i64 age = std::max<i64>(0, now - epoch_seconds);
  if (age < 60) {
    return "just now";
  }
  if (age < 3600) {
    return std::format("{} min ago", age / 60);
  }
  if (age < 86400) {
    return std::format("{}h ago", age / 3600);
  }
  if (age < 7 * 86400) {
    i64 days = age / 86400;
    return days == 1 ? "yesterday" : std::format("{} days ago", days);
  }
  return FormatLocalDate(epoch_seconds, "%b %d");
}

std::string FormatScore(double score) {
  return MaybeIntToString((float)score, 1);
}

std::string FormatPercentChange(double change) {
  return std::format("{}{:.1f}%", change >= 0 ? "+" : "", change * 100);
}

void BeginPlotStyle() {
  ImPlot::PushStyleColor(ImPlotCol_PlotBg, kSurface);
  ImPlot::PushStyleColor(ImPlotCol_FrameBg, ImVec4(0, 0, 0, 0));
  ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2(6, 6));
}

void EndPlotStyle() {
  ImPlot::PopStyleColor(2);
  ImPlot::PopStyleVar(1);
}

constexpr ImPlotFlags kPlotFlags = ImPlotFlags_NoTitle | ImPlotFlags_NoMenus |
                                   ImPlotFlags_NoBoxSelect | ImPlotFlags_NoMouseText;

enum class InsightsTab { OVERVIEW, SCENARIOS };

enum ScenarioColumn {
  kNameColumn,
  kRunsColumn,
  kBestColumn,
  kAverageColumn,
  kTrendColumn,
  kAccuracyColumn,
  kTimeColumn,
  kLastPlayedColumn,
};

class InsightsScreen : public UiScreen {
 public:
  InsightsScreen() : UiScreen() {}

 protected:
  void OnAttachUi() override {
    Load();
  }

  // The content is on glass panels of its own.
  bool WantsFocusScrim() override {
    return false;
  }

  void DrawScreen() override {
    ImGui::IdGuard cid("InsightsScreen");
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    bool visible = app_.BeginFullscreenWindow();
    ImGui::PopStyleVar();
    if (visible) {
      AppShell::Options shell_options;
      shell_options.page = ShellPage::INSIGHTS;
      AppShell::Result shell_result;
      app_shell_->Draw(shell_options, &shell_result, [&]() { DrawContent(); });
    }
    ImGui::End();
  }

  void OnEvent(const SDL_Event& event, bool user_is_typing) override {
    if (IsEscapeKeyDown(event)) {
      PopSelf();
    }
  }

 private:
  void Load() {
    now_ = (i64)std::time(nullptr);
    utc_offset_ = LocalUtcOffsetSeconds(now_);
    runs_ = app_.stats_manager().GetAllRuns();
    play_time_ = app_.stats_manager().GetAllPlayTime();
    duplicates_ = FindDuplicateRuns(runs_);
    scenarios_ = SummarizeScenarios(runs_, play_time_);
    overview_ = SummarizeOverview(runs_, duplicates_, play_time_, now_, utc_offset_,
                                  kNumActivityDays);
    scenario_index_by_name_.clear();
    for (int i = 0; i < (int)scenarios_.size(); ++i) {
      scenario_index_by_name_[scenarios_[i].name] = i;
    }
    if (selected_scenario_ >= (int)scenarios_.size()) {
      selected_scenario_ = -1;
    }
    if (selected_scenario_ < 0 && !scenarios_.empty()) {
      // Start on the most recently played scenario.
      selected_scenario_ = 0;
      for (int i = 1; i < (int)scenarios_.size(); ++i) {
        if (scenarios_[i].last_played > scenarios_[selected_scenario_].last_played) {
          selected_scenario_ = i;
        }
      }
    }
    sort_dirty_ = true;
  }

  void DrawContent() {
    if (runs_.empty()) {
      ui::MutedText("Play a scenario and your insights will show up here.");
      return;
    }
    ui::SegmentedControl<InsightsTab>("InsightsTabs",
                                      &tab_,
                                      {{InsightsTab::OVERVIEW, "Overview"},
                                       {InsightsTab::SCENARIOS, "Scenarios"}});
    ImGui::Dummy(ImVec2(0, 4));
    if (ImGui::BeginChild("InsightsContent")) {
      if (tab_ == InsightsTab::OVERVIEW) {
        DrawOverview();
      } else {
        DrawScenarios();
      }
    }
    ImGui::EndChild();
  }

  //
  // Overview
  //

  void DrawOverview() {
    const OverviewSummary& o = overview_;
    bool first = true;
    auto tile = [&](const char* id,
                    const std::string& caption,
                    const std::string& value,
                    const std::string& detail) {
      if (!first) {
        ImGui::SameLine(0, 8);
      }
      first = false;
      ui::StatTile(id, caption, value, detail);
    };
    tile("Streak",
         "Streak",
         o.streak_days == 1 ? "1 day" : std::format("{} days", o.streak_days),
         o.today.runs > 0 ? "Played today" : (o.streak_days > 0 ? "Play today to keep it" : ""));
    tile("Today",
         "Today",
         o.today.runs == 1 ? "1 run" : std::format("{} runs", o.today.runs),
         FormatDuration(o.today.seconds));
    tile("Session",
         "This session",
         o.session_runs == 1 ? "1 run" : std::format("{} runs", o.session_runs),
         o.session_runs > 0 ? FormatDuration(o.session_seconds) : "No recent runs");
    tile("Week",
         "Personal bests",
         std::format("{}", o.week_personal_bests),
         "in the last 7 days");
    tile("AllTime",
         "All time",
         std::format("{} runs", o.total_runs),
         std::format("{:.1f} hours played", o.total_seconds / 3600.0f));

    ImGui::Dummy(ImVec2(0, 6));
    DrawActivityChart();

    ImGui::Dummy(ImVec2(0, 6));
    float half = (ImGui::GetContentRegionAvail().x - 8) / 2;
    ImGui::BeginGroup();
    DrawTrendList("Improving", true, half);
    ImGui::EndGroup();
    ImGui::SameLine(0, 8);
    ImGui::BeginGroup();
    DrawTrendList("Slipping", false, half);
    ImGui::EndGroup();

    ImGui::Dummy(ImVec2(0, 6));
    DrawRecentRuns();
  }

  void DrawActivityChart() {
    ui::SectionLabel(std::format("Minutes played, last {} days", kNumActivityDays));
    const std::vector<DayActivity>& days = overview_.days;
    std::vector<double> xs;
    std::vector<double> minutes;
    for (int i = 0; i < (int)days.size(); ++i) {
      xs.push_back(i);
      minutes.push_back(days[i].seconds / 60.0);
    }
    // A label every week, ending today.
    std::vector<double> tick_values;
    std::vector<std::string> tick_text;
    for (int i = (int)days.size() - 1; i >= 0; i -= 7) {
      tick_values.insert(tick_values.begin(), i);
      i64 noon = days[i].day * 86400 + 12 * 3600 - utc_offset_;
      tick_text.insert(tick_text.begin(),
                       i == (int)days.size() - 1 ? "Today" : FormatLocalDate(noon, "%b %d"));
    }
    std::vector<const char*> tick_labels;
    for (const std::string& text : tick_text) {
      tick_labels.push_back(text.c_str());
    }

    BeginPlotStyle();
    float height = std::round(ImGui::GetFontSize() * 9);
    if (ImPlot::BeginPlot("##Activity", ImVec2(-1, height), kPlotFlags | ImPlotFlags_NoLegend)) {
      ImPlot::SetupAxis(ImAxis_X1, nullptr, ImPlotAxisFlags_NoGridLines);
      ImPlot::SetupAxis(ImAxis_Y1, nullptr, ImPlotAxisFlags_AutoFit);
      ImPlot::SetupAxisLimits(ImAxis_X1, -0.7, days.size() - 0.3, ImPlotCond_Always);
      ImPlot::SetupAxisTicks(
          ImAxis_X1, tick_values.data(), tick_values.size(), tick_labels.data());
      ImPlot::SetupAxisLimitsConstraints(ImAxis_Y1, 0, INFINITY);
      ImPlotSpec spec;
      spec.FillColor = kAccent;
      spec.LineColor = kAccent;
      ImPlot::PlotBars("Minutes", xs.data(), minutes.data(), xs.size(), 0.7, spec);
      if (ImPlot::IsPlotHovered()) {
        int index = (int)std::lround(ImPlot::GetPlotMousePos().x);
        if (index >= 0 && index < (int)days.size()) {
          const DayActivity& day = days[index];
          i64 noon = day.day * 86400 + 12 * 3600 - utc_offset_;
          ImGui::BeginTooltip();
          ImGui::TextFmt("{}", FormatLocalDate(noon, "%A, %b %d"));
          ImGui::TextFmt("{} runs, {}", day.runs, FormatDuration(day.seconds));
          ImGui::EndTooltip();
        }
      }
      ImPlot::EndPlot();
    }
    EndPlotStyle();
  }

  void DrawTrendList(const char* title, bool improving, float width) {
    std::vector<int> candidates;
    for (int i = 0; i < (int)scenarios_.size(); ++i) {
      const ScenarioHistory& s = scenarios_[i];
      if (!s.trend || now_ - s.last_played > kActiveScenarioSeconds) {
        continue;
      }
      if (improving ? s.trend->change > 0 : s.trend->change < 0) {
        candidates.push_back(i);
      }
    }
    std::sort(candidates.begin(), candidates.end(), [&](int a, int b) {
      double ca = scenarios_[a].trend->change;
      double cb = scenarios_[b].trend->change;
      return improving ? ca > cb : ca < cb;
    });
    if (candidates.size() > kNumTrendScenarios) {
      candidates.resize(kNumTrendScenarios);
    }

    ImGui::IdGuard cid(title);
    ui::SectionLabel(title);
    // As tall as what there is to show, so a short list doesn't leave a hole in the page.
    ImGui::BeginChild("List",
                      ImVec2(width, ImGui::GetFrameHeight() * 2.2f *
                                        std::max<size_t>(candidates.size(), 1)));
    if (candidates.empty()) {
      ui::MutedText(improving ? "Nothing trending up yet: play a scenario a few more times."
                              : "Nothing slipping. Nice.");
    }
    for (int index : candidates) {
      const ScenarioHistory& s = scenarios_[index];
      std::string detail = std::format("{} over the last {} runs  ·  avg {}  ·  best {}",
                                       FormatPercentChange(s.trend->change),
                                       s.trend->window,
                                       FormatScore(s.recent_average),
                                       FormatScore(s.best));
      if (ui::ListRow(s.name.c_str(), s.name, detail, false)) {
        OpenScenarioStats(index);
      }
    }
    ImGui::EndChild();
  }

  void DrawRecentRuns() {
    ui::SectionLabel("Recent runs");
    ImGuiTableFlags flags =
        ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH;
    if (!ImGui::BeginTable("RecentRuns", 4, flags)) {
      return;
    }
    ImGui::TableSetupColumn("Scenario", ImGuiTableColumnFlags_WidthStretch, 4);
    ImGui::TableSetupColumn("Score", ImGuiTableColumnFlags_WidthStretch, 1);
    ImGui::TableSetupColumn("vs best before", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn("When", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableHeadersRow();
    int shown = 0;
    for (int i = (int)runs_.size() - 1; i >= 0 && shown < kNumRecentRuns; --i) {
      if (duplicates_[i]) {
        continue;
      }
      shown++;
      const HistoryRun& run = runs_[i];
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      if (ImGui::Selectable(std::format("{}##run{}", run.scenario_name, i).c_str(),
                            false,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        PushNextScreen(CreateStatsScreen(run.scenario_name, run.stats.stats_id, false));
      }
      ImGui::TableNextColumn();
      ImGui::TextFmt("{}", FormatScore(run.stats.score));
      ImGui::TableNextColumn();
      DrawVersusBest(i);
      ImGui::TableNextColumn();
      ui::MutedText(FormatAgo(run.stats.epoch_seconds, now_));
    }
    ImGui::EndTable();
  }

  // The run against the scenario's best before it.
  void DrawVersusBest(int run_index) {
    auto it = scenario_index_by_name_.find(runs_[run_index].scenario_name);
    if (it == scenario_index_by_name_.end()) {
      return;
    }
    const std::vector<int>& scenario_runs = scenarios_[it->second].runs;
    auto position = std::find(scenario_runs.begin(), scenario_runs.end(), run_index);
    if (position == scenario_runs.begin() || position == scenario_runs.end()) {
      ui::MutedText("first run");
      return;
    }
    double best_before = 0;
    for (auto p = scenario_runs.begin(); p != position; ++p) {
      best_before = std::max(best_before, runs_[*p].stats.score);
    }
    double score = runs_[run_index].stats.score;
    if (score > best_before) {
      ImGui::TextColored(kStar, "%s New best", icons::kStar);
    } else if (best_before > 0) {
      ImGui::TextColored(kTextMuted, "%s", FormatPercentChange(score / best_before - 1).c_str());
    }
  }

  //
  // Scenarios
  //

  void DrawScenarios() {
    if (ui::SearchField("Search", "Filter scenarios", &search_, ImGui::GetFontSize() * 18)) {
      sort_dirty_ = true;
    }
    ImGui::Dummy(ImVec2(0, 2));
    float table_height = std::round(ImGui::GetContentRegionAvail().y * 0.45f);
    DrawScenarioTable(table_height);
    ImGui::Dummy(ImVec2(0, 6));
    if (selected_scenario_ >= 0) {
      DrawScenarioDetail(scenarios_[selected_scenario_]);
    }
  }

  void UpdateRowOrder(ImGuiTableSortSpecs* specs) {
    std::string filter = search_;
    std::transform(filter.begin(), filter.end(), filter.begin(), ::tolower);
    rows_.clear();
    for (int i = 0; i < (int)scenarios_.size(); ++i) {
      std::string name = scenarios_[i].name;
      std::transform(name.begin(), name.end(), name.begin(), ::tolower);
      if (filter.empty() || name.find(filter) != std::string::npos) {
        rows_.push_back(i);
      }
    }
    int column = kLastPlayedColumn;
    bool ascending = false;
    if (specs != nullptr && specs->SpecsCount > 0) {
      column = specs->Specs[0].ColumnIndex;
      ascending = specs->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
    }
    auto key = [&](int i) -> double {
      const ScenarioHistory& s = scenarios_[i];
      switch (column) {
        case kRunsColumn:
          return s.runs.size();
        case kBestColumn:
          return s.best;
        case kAverageColumn:
          return s.recent_average;
        case kTrendColumn:
          return s.trend ? s.trend->change : -1e9;
        case kAccuracyColumn:
          return s.recent_accuracy.value_or(-1);
        case kTimeColumn:
          return s.play_seconds;
        case kLastPlayedColumn:
        default:
          return s.last_played;
      }
    };
    std::stable_sort(rows_.begin(), rows_.end(), [&](int a, int b) {
      if (column == kNameColumn) {
        return ascending ? scenarios_[a].name < scenarios_[b].name
                         : scenarios_[a].name > scenarios_[b].name;
      }
      return ascending ? key(a) < key(b) : key(a) > key(b);
    });
  }

  void DrawScenarioTable(float height) {
    ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Sortable;
    if (!ImGui::BeginTable("Scenarios", 8, flags, ImVec2(0, height))) {
      return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Scenario", ImGuiTableColumnFlags_WidthStretch, 4);
    ImGui::TableSetupColumn(
        "Runs", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_PreferSortDescending, 1);
    ImGui::TableSetupColumn(
        "Best", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_PreferSortDescending, 1);
    ImGui::TableSetupColumn("Avg last 10",
                            ImGuiTableColumnFlags_WidthStretch |
                                ImGuiTableColumnFlags_PreferSortDescending,
                            1.2f);
    ImGui::TableSetupColumn(
        "Trend", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_PreferSortDescending, 1);
    ImGui::TableSetupColumn("Accuracy",
                            ImGuiTableColumnFlags_WidthStretch |
                                ImGuiTableColumnFlags_PreferSortDescending,
                            1);
    ImGui::TableSetupColumn(
        "Time", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_PreferSortDescending, 1);
    ImGui::TableSetupColumn("Last played",
                            ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort |
                                ImGuiTableColumnFlags_PreferSortDescending,
                            1.3f);
    ImGui::TableHeadersRow();
    ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
    if (sort_dirty_ || (specs != nullptr && specs->SpecsDirty)) {
      UpdateRowOrder(specs);
      sort_dirty_ = false;
      if (specs != nullptr) {
        specs->SpecsDirty = false;
      }
    }

    for (int index : rows_) {
      const ScenarioHistory& s = scenarios_[index];
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      if (ImGui::Selectable(std::format("{}##s{}", s.name, index).c_str(),
                            index == selected_scenario_,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        selected_scenario_ = index;
      }
      ImGui::TableNextColumn();
      ImGui::TextFmt("{}", s.runs.size());
      ImGui::TableNextColumn();
      ImGui::TextFmt("{}", FormatScore(s.best));
      ImGui::TableNextColumn();
      ImGui::TextFmt("{}", FormatScore(s.recent_average));
      ImGui::TableNextColumn();
      if (s.trend) {
        ImVec4 color = s.trend->change >= 0.005  ? kSuccess
                       : s.trend->change <= -0.005 ? kDanger
                                                  : kTextMuted;
        ImGui::TextColored(color, "%s", FormatPercentChange(s.trend->change).c_str());
      } else {
        ui::MutedText("-");
      }
      ImGui::TableNextColumn();
      if (s.recent_accuracy) {
        ImGui::TextFmt("{:.1f}%", *s.recent_accuracy * 100);
      } else {
        ui::MutedText("-");
      }
      ImGui::TableNextColumn();
      ImGui::TextFmt("{}", FormatDuration(s.play_seconds));
      ImGui::TableNextColumn();
      ui::MutedText(FormatAgo(s.last_played, now_));
    }
    ImGui::EndTable();
  }

  void DrawScenarioDetail(const ScenarioHistory& s) {
    ImGui::IdGuard cid("Detail");
    ImGui::AlignTextToFramePadding();
    {
      auto font = app_.font_manager().UseSemiBold();
      ImGui::TextFmt("{}", s.name);
    }
    ImGui::SameLine(0, 12);
    if (ui::GhostButton(std::format("{}  Open stats", icons::kInsights))) {
      OpenScenarioStats(selected_scenario_);
    }

    std::vector<double> xs;
    std::vector<double> scores;
    std::vector<double> rolling;
    std::vector<double> bests;
    std::vector<double> accuracy_xs;
    std::vector<double> accuracies;
    double best = -1e300;
    double window_sum = 0;
    for (int i = 0; i < (int)s.runs.size(); ++i) {
      const StatsDbRow& stats = runs_[s.runs[i]].stats;
      xs.push_back(i + 1);
      scores.push_back(stats.score);
      best = std::max(best, stats.score);
      bests.push_back(best);
      window_sum += stats.score;
      if (i >= kRecentRuns) {
        window_sum -= runs_[s.runs[i - kRecentRuns]].stats.score;
      }
      rolling.push_back(window_sum / std::min(i + 1, kRecentRuns));
      if (auto accuracy = RunAccuracy(stats)) {
        accuracy_xs.push_back(i + 1);
        accuracies.push_back(*accuracy * 100);
      }
    }

    bool has_accuracy = accuracies.size() >= 2;
    float width = ImGui::GetContentRegionAvail().x;
    float height = std::max(ImGui::GetContentRegionAvail().y - 4, ImGui::GetFontSize() * 8);
    float score_width = has_accuracy ? (width - 8) * 0.62f : width;

    BeginPlotStyle();
    if (ImPlot::BeginPlot("##Scores", ImVec2(score_width, height), kPlotFlags)) {
      ImPlot::SetupAxis(ImAxis_X1, "Run", ImPlotAxisFlags_AutoFit);
      ImPlot::SetupAxis(ImAxis_Y1, "Score", ImPlotAxisFlags_AutoFit);
      ImPlot::SetupLegend(ImPlotLocation_NorthWest);
      ImPlotSpec points;
      points.Marker = ImPlotMarker_Circle;
      points.MarkerSize = 2.5f;
      points.MarkerFillColor = ui::WithAlpha(kAccentSoft, 0.7f);
      points.MarkerLineColor = ui::WithAlpha(kAccentSoft, 0.7f);
      ImPlot::PlotScatter("Score", xs.data(), scores.data(), xs.size(), points);
      ImPlotSpec average;
      average.LineColor = kAccent;
      average.LineWeight = 2.0f;
      ImPlot::PlotLine("Average of 10", xs.data(), rolling.data(), xs.size(), average);
      ImPlotSpec best_line;
      best_line.LineColor = kStar;
      best_line.LineWeight = 1.5f;
      ImPlot::PlotStairs("Best", xs.data(), bests.data(), xs.size(), best_line);
      if (ImPlot::IsPlotHovered()) {
        int index = (int)std::lround(ImPlot::GetPlotMousePos().x) - 1;
        if (index >= 0 && index < (int)s.runs.size()) {
          const StatsDbRow& stats = runs_[s.runs[index]].stats;
          ImGui::BeginTooltip();
          ImGui::TextFmt("Run {}: {}", index + 1, FormatScore(stats.score));
          ImGui::TextFmt("{}", FormatLocalDate(stats.epoch_seconds, "%b %d %Y, %H:%M"));
          if (auto accuracy = RunAccuracy(stats)) {
            ImGui::TextFmt("Accuracy {:.1f}%", *accuracy * 100);
          }
          ImGui::TextFmt("Click to open this run");
          ImGui::EndTooltip();
          if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            PushNextScreen(CreateStatsScreen(s.name, stats.stats_id, false));
          }
        }
      }
      ImPlot::EndPlot();
    }
    if (has_accuracy) {
      ImGui::SameLine(0, 8);
      if (ImPlot::BeginPlot("##Accuracy", ImVec2(-1, height), kPlotFlags | ImPlotFlags_NoLegend)) {
        ImPlot::SetupAxis(ImAxis_X1, "Run", ImPlotAxisFlags_AutoFit);
        ImPlot::SetupAxis(ImAxis_Y1, "Accuracy %", ImPlotAxisFlags_AutoFit);
        ImPlotSpec line;
        line.LineColor = kSuccess;
        line.LineWeight = 1.5f;
        ImPlot::PlotLine("Accuracy", accuracy_xs.data(), accuracies.data(), accuracy_xs.size(), line);
        ImPlot::EndPlot();
      }
    }
    EndPlotStyle();
  }

  void OpenScenarioStats(int scenario_index) {
    if (scenario_index < 0 || scenario_index >= (int)scenarios_.size()) {
      return;
    }
    const ScenarioHistory& s = scenarios_[scenario_index];
    if (s.runs.empty()) {
      return;
    }
    PushNextScreen(CreateStatsScreen(s.name, runs_[s.runs.back()].stats.stats_id, false));
  }

  std::unique_ptr<AppShell> app_shell_ = CreateAppShell();
  InsightsTab tab_ = InsightsTab::OVERVIEW;

  i64 now_ = 0;
  i64 utc_offset_ = 0;
  std::vector<HistoryRun> runs_;
  std::vector<HistoryPlayTime> play_time_;
  std::vector<bool> duplicates_;
  std::vector<ScenarioHistory> scenarios_;
  std::unordered_map<std::string, int> scenario_index_by_name_;
  OverviewSummary overview_;

  std::string search_;
  std::vector<int> rows_;
  bool sort_dirty_ = true;
  int selected_scenario_ = -1;
};

}  // namespace

std::unique_ptr<UiScreen> CreateInsightsScreen() {
  return std::make_unique<InsightsScreen>();
}

}  // namespace aim
