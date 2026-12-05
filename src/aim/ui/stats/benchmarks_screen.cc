#include "benchmarks_screen.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "aim/common/files.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/name_util.h"
#include "aim/common/util.h"
#include "aim/core/application_state.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/settings_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/kovaaks/kovaaks_importer.h"
#include "aim/kovaaks/voltaic_benchmarks.h"
#include "aim/ui/app_shell.h"
#include "aim/ui/scenario_preview.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"
#include "implot.h"

namespace aim {
namespace {

using namespace ui::color;
using kovaaks::BenchmarkScenario;
using kovaaks::BenchmarkSubcategory;
using kovaaks::BenchmarkTier;
using kovaaks::ScenarioProgress;
using kovaaks::TierProgress;

// The tier picked last, kept while the app runs.
std::string g_selected_tier;

ImVec4 Rgb(int hex) {
  return ImVec4(((hex >> 16) & 0xFF) / 255.0f, ((hex >> 8) & 0xFF) / 255.0f, (hex & 0xFF) / 255.0f, 1);
}

ImVec4 RankColor(const std::string& rank) {
  static const std::unordered_map<std::string, int> kColors = {
      {"Iron", 0x9AA3AE},
      {"Bronze", 0xD08A4E},
      {"Silver", 0xC9D3DE},
      {"Gold", 0xF4C04E},
      {"Platinum", 0x4FD6C8},
      {"Diamond", 0x6AB7FF},
      {"Jade", 0x3DDC84},
      {"Master", 0xE45BD6},
      {"Grandmaster", 0xFF5A5A},
      {"Nova", 0xA98BFF},
      {"Astra", 0xFF7FB0},
      {"Celestial", 0xF2F5FF},
      {"Stellaris", 0x7FE3FF},
      {"Lunara", 0xC6B8FF},
      {"Solara", 0xFFB347},
  };
  auto it = kColors.find(rank);
  return it != kColors.end() ? Rgb(it->second) : kAccent;
}

std::string FormatNumber(double value) {
  return MaybeIntToString((float)value, 1);
}

// A thin horizontal bar on the current line.
void ProgressBar(float fraction, const ImVec4& color, float width) {
  fraction = std::clamp(fraction, 0.0f, 1.0f);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  float line = ImGui::GetTextLineHeight();
  float height = std::max(4.0f, std::round(line * 0.3f));
  ImVec2 min(pos.x, pos.y + std::round((line - height) / 2));
  ImVec2 max(min.x + width, min.y + height);
  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->AddRectFilled(min, max, ui::ToU32(kSurfaceHigh), height / 2);
  if (fraction > 0) {
    draw->AddRectFilled(
        min, ImVec2(min.x + std::max(height, width * fraction), max.y), ui::ToU32(color), height / 2);
  }
  ImGui::Dummy(ImVec2(width, line));
}

class BenchmarksScreen : public UiScreen {
 public:
  BenchmarksScreen() : UiScreen() {}

 protected:
  void OnAttachUi() override {
    Load();
  }

  // The content is on glass panels of its own.
  bool WantsFocusScrim() override {
    return false;
  }

  void DrawScreen() override {
    ImGui::IdGuard cid("BenchmarksScreen");
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    bool visible = app_.BeginFullscreenWindow();
    ImGui::PopStyleVar();
    if (visible) {
      AppShell::Options shell_options;
      shell_options.page = ShellPage::BENCHMARKS;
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
    tiers_.clear();
    load_error_.clear();
    std::filesystem::path path =
        app_.file_system().GetUserDataPath("kovaaks-import") / "voltaic_benchmarks.json";
    std::optional<std::string> json = ReadFileContentAsString(path);
    if (!json) {
      load_error_ = std::format("No benchmark list found at {}", path.string());
      return;
    }
    tiers_ = kovaaks::ParseVoltaicBenchmarks(*json, &load_error_);

    // Best score per scenario. A run at a fixed cm/360 ("X 45cm") counts for X.
    best_scores_.clear();
    for (const HistoryRun& run : app_.stats_manager().GetAllRuns()) {
      std::string name = kovaaks::BenchmarkScenarioName(run.scenario_name);
      if (name.empty()) {
        continue;
      }
      auto [it, inserted] = best_scores_.try_emplace(name, run.stats.score);
      if (!inserted) {
        it->second = std::max(it->second, run.stats.score);
      }
    }

    progress_.clear();
    for (const BenchmarkTier& tier : tiers_) {
      progress_.push_back(kovaaks::ComputeTierProgress(tier, best_scores_));
    }

    selected_ = -1;
    for (int i = 0; i < (int)tiers_.size(); ++i) {
      if (tiers_[i].label() == g_selected_tier) {
        selected_ = i;
      }
    }
    if (selected_ < 0 && !tiers_.empty()) {
      // The tier with the most scenarios played, else the first one listed (S5 Novice).
      selected_ = 0;
      for (int i = 1; i < (int)tiers_.size(); ++i) {
        if (progress_[i].played_scenarios > progress_[selected_].played_scenarios) {
          selected_ = i;
        }
      }
    }
  }

  void DrawContent() {
    if (tiers_.empty()) {
      ui::MutedText(load_error_.empty() ? "No benchmarks found." : load_error_);
      return;
    }
    DrawTierPicker();
    const BenchmarkTier& tier = tiers_[selected_];
    const TierProgress& progress = progress_[selected_];
    ImGui::Dummy(ImVec2(0, 4));
    if (preview_scenario_.empty() || preview_tier_ != selected_) {
      preview_tier_ = selected_;
      preview_scenario_ = FirstPlayableScenario(tier);
    }

    // The scenario last pointed at plays beside the table when there's room, otherwise above it.
    float font = ImGui::GetFontSize();
    float spacing = std::round(font * 1.2f);
    float avail_width = ImGui::GetContentRegionAvail().x;
    float side_width = std::clamp(std::round(avail_width * 0.26f), font * 16, font * 28);
    bool side_panel = !preview_scenario_.empty() && avail_width - side_width - spacing >= font * 46;
    if (ImGui::BeginChild("BenchmarkContent",
                          ImVec2(side_panel ? avail_width - side_width - spacing : 0, 0))) {
      if (!side_panel && !preview_scenario_.empty()) {
        preview_card_.Draw(preview_scenario_, std::round(font * 12));
        ImGui::Dummy(ImVec2(0, 6));
      }
      DrawSummary(tier, progress);
      ImGui::Dummy(ImVec2(0, 6));
      DrawEnergyChart(tier, progress);
      ImGui::Dummy(ImVec2(0, 6));
      DrawScenarioTable(tier, progress);
      ImGui::Dummy(ImVec2(0, 6));
      ui::MutedText(
          "Ranks follow Voltaic's energy rules: each subcategory counts its best scenario, and the "
          "overall energy is their harmonic mean once every subcategory has a score.");
    }
    ImGui::EndChild();
    if (side_panel) {
      ImGui::SameLine(0, spacing);
      if (ImGui::BeginChild("BenchmarkPreview")) {
        preview_card_.Draw(preview_scenario_);
      }
      ImGui::EndChild();
    }
  }

  std::string FirstPlayableScenario(const BenchmarkTier& tier) {
    std::string prefix = std::format("{} ", kovaaks::kKovaaksBundleName);
    for (const BenchmarkSubcategory& sub : tier.subcategories) {
      for (const BenchmarkScenario& scenario : sub.scenarios) {
        if (app_.scenario_manager().GetScenario(prefix + scenario.name).has_value()) {
          return prefix + scenario.name;
        }
      }
    }
    return "";
  }

  void DrawTierPicker() {
    std::vector<std::string> seasons;
    for (const BenchmarkTier& tier : tiers_) {
      if (std::find(seasons.begin(), seasons.end(), tier.season) == seasons.end()) {
        seasons.push_back(tier.season);
      }
    }
    std::string season = tiers_[selected_].season;
    std::vector<std::pair<std::string, std::string>> season_options;
    for (const std::string& s : seasons) {
      season_options.push_back({s, "Season " + s.substr(s.starts_with("S") ? 1 : 0)});
    }
    if (ui::SegmentedControl<std::string>("Season", &season, season_options)) {
      // The first tier of that season.
      for (int i = 0; i < (int)tiers_.size(); ++i) {
        if (tiers_[i].season == season) {
          SelectTier(i);
          break;
        }
      }
    }
    ImGui::SameLine(0, 12);
    int selected = selected_;
    std::vector<std::pair<int, std::string>> tier_options;
    for (int i = 0; i < (int)tiers_.size(); ++i) {
      if (tiers_[i].season == tiers_[selected_].season) {
        tier_options.push_back({i, tiers_[i].tier});
      }
    }
    if (ui::SegmentedControl<int>("Tier", &selected, tier_options)) {
      SelectTier(selected);
    }
  }

  void SelectTier(int index) {
    selected_ = index;
    g_selected_tier = tiers_[index].label();
  }

  void DrawSummary(const BenchmarkTier& tier, const TierProgress& progress) {
    int num_subs = (int)tier.subcategories.size();
    int num_scenarios = 0;
    for (const BenchmarkSubcategory& sub : tier.subcategories) {
      num_scenarios += sub.scenarios.size();
    }

    // The rank, big, with the way to the next one under it.
    ImGui::BeginGroup();
    ui::SectionLabel(std::format("Voltaic {} rank", tier.label()));
    std::string rank_text = progress.overall_rank >= 0 ? tier.rank_names[progress.overall_rank]
                                                       : "Unranked";
    ImVec4 rank_color =
        progress.overall_rank >= 0 ? RankColor(tier.rank_names[progress.overall_rank]) : kTextMuted;
    {
      auto font = app_.font_manager().UseLargeBold();
      ImGui::TextColored(rank_color, "%s", rank_text.c_str());
    }
    float bar_width = ImGui::GetFontSize() * 20;
    if (progress.overall_energy) {
      double energy = *progress.overall_energy;
      int next = progress.overall_rank + 1;
      if (next < (int)tier.rank_names.size()) {
        double from = progress.overall_rank >= 0 ? tier.RankEnergy(progress.overall_rank) : 0;
        double to = tier.RankEnergy(next);
        ProgressBar((float)((energy - from) / (to - from)), RankColor(tier.rank_names[next]), bar_width);
        ui::MutedText(std::format("{:.0f} energy, {:.0f} more for {}",
                                  energy,
                                  std::ceil(to - energy),
                                  tier.rank_names[next]));
      } else {
        ProgressBar(1, rank_color, bar_width);
        ui::MutedText(std::format("{:.0f} energy, the top rank of this tier", energy));
      }
    } else {
      ProgressBar((float)progress.scored_subcategories / std::max(1, num_subs), kTextMuted, bar_width);
      ui::MutedText(std::format("Score in every subcategory for a rank: {} of {} so far",
                                progress.scored_subcategories,
                                num_subs));
    }
    ImGui::EndGroup();

    ImGui::SameLine(0, 24);
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0, 4));
    std::string energy = progress.overall_energy ? std::format("{:.0f}", *progress.overall_energy) : "-";
    ui::StatTile("Energy",
                 "Overall energy",
                 energy,
                 std::format("{:.0f} to {:.0f} in this tier", tier.first_rank_energy, tier.MaxEnergy()));
    ImGui::SameLine(0, 8);
    ui::StatTile("Played",
                 "Scenarios played",
                 std::format("{} / {}", progress.played_scenarios, num_scenarios),
                 std::format("{} of {} subcategories", progress.scored_subcategories, num_subs));
    ImGui::SameLine(0, 8);
    ui::StatTile("Complete",
                 "Every scenario at",
                 progress.complete_rank >= 0 ? tier.rank_names[progress.complete_rank] : "-",
                 "How KovaaK's ranks in game");
    ImGui::EndGroup();
  }

  void DrawEnergyChart(const BenchmarkTier& tier, const TierProgress& progress) {
    ui::SectionLabel("Energy by subcategory");
    int n = (int)tier.subcategories.size();
    std::vector<std::string> label_text;
    std::vector<double> label_positions;
    for (int i = 0; i < n; ++i) {
      label_text.push_back(tier.subcategories[i].name);
      label_positions.push_back(i);
    }
    std::vector<const char*> labels;
    for (const std::string& text : label_text) {
      labels.push_back(text.c_str());
    }
    std::vector<double> rank_energies;
    std::vector<std::string> rank_label_text;
    for (int r = 0; r < (int)tier.rank_names.size(); ++r) {
      rank_energies.push_back(tier.RankEnergy(r));
      rank_label_text.push_back(tier.rank_names[r]);
    }
    std::vector<const char*> rank_labels;
    for (const std::string& text : rank_label_text) {
      rank_labels.push_back(text.c_str());
    }

    ImPlot::PushStyleColor(ImPlotCol_PlotBg, kSurface);
    ImPlot::PushStyleColor(ImPlotCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2(6, 6));
    float height = std::round(ImGui::GetFontSize() * 11);
    ImPlotFlags flags = ImPlotFlags_NoTitle | ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect |
                        ImPlotFlags_NoMouseText | ImPlotFlags_NoLegend | ImPlotFlags_NoInputs;
    if (ImPlot::BeginPlot("##Energy", ImVec2(-1, height), flags)) {
      ImPlot::SetupAxis(ImAxis_X1, nullptr, ImPlotAxisFlags_NoGridLines);
      ImPlot::SetupAxis(ImAxis_Y1, nullptr, ImPlotAxisFlags_NoGridLines);
      ImPlot::SetupAxisLimits(ImAxis_X1, -0.6, n - 0.4, ImPlotCond_Always);
      ImPlot::SetupAxisLimits(ImAxis_Y1, 0, tier.MaxEnergy() + 60, ImPlotCond_Always);
      ImPlot::SetupAxisTicks(ImAxis_X1, label_positions.data(), n, labels.data());
      ImPlot::SetupAxisTicks(
          ImAxis_Y1, rank_energies.data(), rank_energies.size(), rank_labels.data());

      for (int r = 0; r < (int)rank_energies.size(); ++r) {
        ImPlotSpec line;
        line.LineColor = ui::WithAlpha(RankColor(tier.rank_names[r]), 0.35f);
        line.LineWeight = 1.0f;
        line.Flags = ImPlotInfLinesFlags_Horizontal;
        ImPlot::PlotInfLines(std::format("##rank{}", r).c_str(), &rank_energies[r], 1, line);
      }
      for (int i = 0; i < n; ++i) {
        const auto& sub = progress.subcategories[i];
        if (!sub.has_score) {
          continue;
        }
        int rank = -1;
        for (int r = 0; r < (int)tier.rank_names.size(); ++r) {
          if (sub.energy + 1e-6 >= tier.RankEnergy(r)) {
            rank = r;
          }
        }
        ImVec4 color = rank >= 0 ? RankColor(tier.rank_names[rank]) : kTextMuted;
        ImPlotSpec bar;
        bar.FillColor = ui::WithAlpha(color, 0.85f);
        bar.LineColor = color;
        double x = i;
        double y = sub.energy;
        ImPlot::PlotBars(std::format("##sub{}", i).c_str(), &x, &y, 1, 0.6, bar);
        ImPlot::PlotText(std::format("{:.0f}", sub.energy).c_str(), x, y, ImVec2(0, -10));
      }
      if (progress.overall_energy) {
        ImPlotSpec overall;
        overall.LineColor = kWhite;
        overall.LineWeight = 2.0f;
        overall.Flags = ImPlotInfLinesFlags_Horizontal;
        double energy = *progress.overall_energy;
        ImPlot::PlotInfLines("##overall", &energy, 1, overall);
      }
      ImPlot::EndPlot();
    }
    ImPlot::PopStyleColor(2);
    ImPlot::PopStyleVar(1);
  }

  void DrawScenarioTable(const BenchmarkTier& tier, const TierProgress& progress) {
    int num_ranks = (int)tier.rank_names.size();
    int num_columns = 6 + num_ranks;
    ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_BordersInnerH;
    if (!ImGui::BeginTable("BenchmarkScenarios", num_columns, flags)) {
      return;
    }
    ImGui::TableSetupColumn("Subcategory", ImGuiTableColumnFlags_WidthStretch, 1.6f);
    ImGui::TableSetupColumn("Scenario", ImGuiTableColumnFlags_WidthStretch, 3.4f);
    ImGui::TableSetupColumn("Best", ImGuiTableColumnFlags_WidthStretch, 1);
    ImGui::TableSetupColumn("Rank", ImGuiTableColumnFlags_WidthStretch, 1.3f);
    ImGui::TableSetupColumn("Next rank", ImGuiTableColumnFlags_WidthStretch, 2.4f);
    for (const std::string& rank : tier.rank_names) {
      ImGui::TableSetupColumn(rank.c_str(), ImGuiTableColumnFlags_WidthStretch, 1);
    }
    ImGui::TableSetupColumn("Energy", ImGuiTableColumnFlags_WidthStretch, 1);
    ImGui::TableHeadersRow();

    std::string prefix = std::format("{} ", kovaaks::kKovaaksBundleName);
    std::string last_category;
    for (int s = 0; s < (int)tier.subcategories.size(); ++s) {
      const BenchmarkSubcategory& sub = tier.subcategories[s];
      const auto& sub_progress = progress.subcategories[s];
      if (sub.category != last_category) {
        last_category = sub.category;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        auto font = app_.font_manager().UseSemiBold();
        ImGui::TextColored(kAccentSoft, "%s", sub.category.c_str());
      }
      for (int i = 0; i < (int)sub.scenarios.size(); ++i) {
        const BenchmarkScenario& scenario = sub.scenarios[i];
        const ScenarioProgress& p = sub_progress.scenarios[i];
        ImGui::TableNextRow();
        ImGui::IdGuard row_id(scenario.name);

        ImGui::TableNextColumn();
        if (i == 0) {
          ImGui::TextFmt("{}", sub.name);
        }

        ImGui::TableNextColumn();
        std::string full_name = prefix + scenario.name;
        bool playable = app_.scenario_manager().GetScenario(full_name).has_value();
        bool counts = p.energy > 0 && p.energy + 1e-9 >= sub_progress.energy;
        if (playable) {
          std::string label = std::format("{}  {}", icons::kPlayArrow, scenario.name);
          if (ImGui::Selectable(label.c_str(),
                                full_name == preview_scenario_,
                                ImGuiSelectableFlags_SpanAllColumns)) {
            Play(full_name);
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_NoSharedDelay)) {
            preview_scenario_ = full_name;
          }
        } else {
          ImGui::TextColored(kTextFaint, "%s", scenario.name.c_str());
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Not playable yet: the converter can't handle this scenario. See "
                              "import_report.txt in the kovaaks-import folder.");
          }
        }

        ImGui::TableNextColumn();
        if (p.best_score) {
          ImGui::TextFmt("{}", FormatNumber(*p.best_score));
        } else {
          ImGui::TextColored(kTextFaint, "-");
        }

        ImGui::TableNextColumn();
        if (p.rank >= 0) {
          ImGui::TextColored(RankColor(tier.rank_names[p.rank]), "%s", tier.rank_names[p.rank].c_str());
        } else if (p.best_score) {
          ImGui::TextColored(kTextMuted, "Unranked");
        }

        ImGui::TableNextColumn();
        if (p.best_score) {
          int next = p.rank + 1;
          float width = std::max(20.0f, ImGui::GetContentRegionAvail().x * 0.4f);
          if (next < num_ranks) {
            double from = p.rank >= 0 ? scenario.thresholds[p.rank] : 0;
            double to = scenario.thresholds[next];
            ProgressBar((float)((*p.best_score - from) / (to - from)),
                        RankColor(tier.rank_names[next]),
                        width);
            ImGui::SameLine(0, 6);
            ui::MutedText(std::format("+{} {}", FormatNumber(to - *p.best_score), tier.rank_names[next]));
          } else {
            ProgressBar(1, RankColor(tier.rank_names[num_ranks - 1]), width);
            ImGui::SameLine(0, 6);
            ui::MutedText("Maxed");
          }
        }

        for (int r = 0; r < num_ranks; ++r) {
          ImGui::TableNextColumn();
          bool reached = p.rank >= r;
          ImGui::TextColored(reached ? RankColor(tier.rank_names[r]) : kTextFaint,
                             "%s",
                             FormatNumber(scenario.thresholds[r]).c_str());
        }

        ImGui::TableNextColumn();
        if (p.best_score) {
          ImGui::TextColored(counts ? kText : kTextMuted, "%.0f", p.energy);
          if (counts && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("The best in %s, so this counts toward your rank", sub.name.c_str());
          }
        }
      }
    }
    ImGui::EndTable();
  }

  void Play(const std::string& full_name) {
    app_.scenario_manager().SetCurrentScenario(full_name);
    app_.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
    app_.ReturnToHomeScreen();
  }

  std::unique_ptr<AppShell> app_shell_ = CreateAppShell();
  std::vector<BenchmarkTier> tiers_;
  std::vector<TierProgress> progress_;
  std::unordered_map<std::string, double> best_scores_;
  std::string load_error_;
  int selected_ = -1;
  ScenarioPreviewCard preview_card_{app_};
  std::string preview_scenario_;
  int preview_tier_ = -1;
};

}  // namespace

std::unique_ptr<UiScreen> CreateBenchmarksScreen() {
  return std::make_unique<BenchmarksScreen>();
}

}  // namespace aim
