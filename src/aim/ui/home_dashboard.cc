#include "home_dashboard.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <unordered_set>

#include "aim/common/util.h"
#include "aim/scenario/scenario.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/object_type.h"
#include "aim/core/application.h"
#include "aim/core/history_manager.h"
#include "aim/core/labels_manager.h"
#include "aim/core/playlist_manager.h"
#include "aim/core/scenario_manager.h"
#include "aim/core/stats_manager.h"
#include "aim/ui/crosshair_editor_screen.h"
#include "aim/ui/editor/scenario_editor_screen.h"
#include "aim/ui/reaction_time_screen.h"
#include "aim/ui/scenario_preview.h"
#include "aim/ui/stats/benchmarks_screen.h"
#include "aim/ui/stats/insights_screen.h"
#include "aim/ui/theme_editor_screen.h"
#include "aim/ui/ui_app.h"
#include "aim/ui/ui_style.h"
#include "imgui.h"

namespace aim {
namespace {

using namespace ui::color;

constexpr i64 kDaySeconds = 24 * 60 * 60;

std::string FormatScore(double score) {
  // The same rule as every other score in the app (see MaybeIntToString), so one score never
  // reads as two different numbers on the same screen.
  return MaybeIntToString((float)score, std::abs(score) >= 10000 ? 0 : 1);
}

std::string FormatDuration(int seconds) {
  if (seconds >= 3600) {
    return std::format("{}h {}m", seconds / 3600, (seconds % 3600) / 60);
  }
  if (seconds >= 60) {
    return std::format("{}m", seconds / 60);
  }
  return std::format("{}s", seconds);
}

// Local midnight at or before t.
i64 LocalDayStart(i64 t) {
  std::time_t tt = (std::time_t)t;
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &tt);
#else
  localtime_r(&tt, &local);
#endif
  local.tm_hour = 0;
  local.tm_min = 0;
  local.tm_sec = 0;
  return (i64)std::mktime(&local);
}

const char* Greeting() {
  std::time_t now = std::time(nullptr);
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  if (local.tm_hour < 5) {
    return "Late session";
  }
  if (local.tm_hour < 12) {
    return "Good morning";
  }
  if (local.tm_hour < 18) {
    return "Good afternoon";
  }
  return "Good evening";
}

struct Activity {
  // Runs per day for the last 14 days, oldest first.
  std::vector<float> daily_runs;
  int runs_this_week = 0;
  int seconds_this_week = 0;
  int streak_days = 0;
  int scenarios_this_week = 0;
  int total_runs = 0;
};

class HomeDashboardImpl : public HomeDashboard {
 public:
  void Draw() override {
    ImGui::IdGuard cid("HomeDashboard");
    Refresh();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x,
                                                          ImGui::GetStyle().ItemSpacing.y));
    if (ImGui::BeginChild("HomeScroll", ImVec2(0, 0), 0, ImGuiWindowFlags_NoBackground)) {
      DrawGreeting();
      DrawHero();
      DrawScenarioRow("Recent", recent_, "Scenarios you pick or play show up here.",
                      "recent");
      if (!starred_.empty()) {
        DrawScenarioRow("Starred", starred_, "", "starred");
      }
      DrawQuickTiles();
      ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
  }

 private:
  void Refresh() {
    int frame = ImGui::GetFrameCount();
    if (frame - last_refresh_frame_ < 120 && last_refresh_frame_ >= 0) {
      return;
    }
    last_refresh_frame_ = frame;
    recent_ = app_.history_manager().GetRecentUniqueNames(ObjectType::SCENARIO, 16);
    // Only ones that still exist.
    std::erase_if(recent_, [&](const std::string& name) {
      return !app_.scenario_manager().GetScenario(name).has_value();
    });
    auto starred = app_.labels_manager().ListStarredItems(ObjectType::SCENARIO);
    starred_ = starred ? starred->items : std::vector<std::string>{};
    std::erase_if(starred_, [&](const std::string& name) {
      return !app_.scenario_manager().GetScenario(name).has_value();
    });

    activity_ = {};
    i64 now = (i64)std::time(nullptr);
    i64 today = LocalDayStart(now);
    activity_.daily_runs.assign(14, 0);
    std::unordered_set<i64> days_with_runs;
    std::unordered_set<std::string> week_scenarios;
    for (const HistoryRun& run : app_.stats_manager().GetAllRuns()) {
      i64 t = run.stats.epoch_seconds;
      if (t <= 0) {
        continue;
      }
      ++activity_.total_runs;
      i64 day = LocalDayStart(t);
      days_with_runs.insert(day);
      int days_ago = (int)std::llround((today - day) / (double)kDaySeconds);
      if (days_ago >= 0 && days_ago < 14) {
        activity_.daily_runs[13 - days_ago] += 1;
      }
      if (days_ago >= 0 && days_ago < 7) {
        ++activity_.runs_this_week;
        week_scenarios.insert(run.scenario_name);
      }
    }
    activity_.scenarios_this_week = (int)week_scenarios.size();
    for (const HistoryPlayTime& time : app_.stats_manager().GetAllPlayTime()) {
      if (time.epoch_seconds >= today - 6 * kDaySeconds) {
        activity_.seconds_this_week += time.duration_seconds;
      }
    }
    // Days in a row with a run, counting back from today (or yesterday, so a streak isn't lost
    // before today's session).
    i64 day = days_with_runs.contains(today) ? today : LocalDayStart(today - kDaySeconds / 2);
    while (days_with_runs.contains(day)) {
      ++activity_.streak_days;
      day = LocalDayStart(day - kDaySeconds / 2);
    }
  }

  void DrawGreeting() {
    float font = ImGui::GetFontSize();
    std::string line;
    if (activity_.streak_days > 1) {
      line = std::format("{} day streak. Keep it going.", activity_.streak_days);
    } else if (activity_.runs_this_week > 0) {
      line = std::format("{} runs this week across {} scenarios.",
                         activity_.runs_this_week,
                         activity_.scenarios_this_week);
    } else {
      line = "Warm up, then pick up where you left off.";
    }
    // The same heading as every other page.
    ui::PageTitle(Greeting(), line);
    ImGui::Dummy(ImVec2(0, std::round(font * 0.9f)));
  }

  void DrawHero() {
    float font = ImGui::GetFontSize();
    float avail = ImGui::GetContentRegionAvail().x;
    float gap = std::round(font * 0.9f);
    bool stacked = avail < font * 44;
    float hero_w = stacked ? avail : std::round(avail * 0.62f);
    float side_w = stacked ? avail : avail - hero_w - gap;
    float hero_h = std::round(std::clamp(hero_w * 9.0f / 16.0f * 0.72f, font * 14, font * 24));

    auto current = app_.scenario_manager().GetCurrentScenario();
    ImVec2 start = ImGui::GetCursorScreenPos();
    if (current) {
      DrawContinueHero(current->name, ImVec2(hero_w, hero_h));
    } else {
      ui::TileState tile = ui::BeginTile("EmptyHero", ImVec2(hero_w, hero_h));
      ui::Caption("Get started");
      ImGui::Dummy(ImVec2(0, 4));
      {
        auto f = app_.font_manager().UseDisplay(std::round(font * 1.5f));
        ImGui::TextUnformatted("Pick your first scenario");
      }
      ui::MutedText("Browse the library, follow a guide, or press Cmd/Ctrl+K to search.");
      ui::EndTile();
      if (tile.clicked) {
        app_.state().go_to_app_screen = AppScreen::SCENARIOS;
      }
    }

    float side_h_each = std::round((hero_h - gap) * 0.5f);
    if (stacked) {
      ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y));
      float w = std::round((avail - gap) * 0.5f);
      DrawPlaylistTile(ImVec2(w, font * 9));
      ImGui::SameLine(0, gap);
      DrawWeekTile(ImVec2(avail - w - gap, font * 9));
    } else {
      ImGui::SetCursorScreenPos(ImVec2(start.x + hero_w + gap, start.y));
      ImGui::BeginGroup();
      DrawPlaylistTile(ImVec2(side_w, side_h_each));
      ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y * 2));
      DrawWeekTile(ImVec2(side_w, hero_h - side_h_each - gap));
      ImGui::EndGroup();
      ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + hero_h));
      ImGui::Dummy(ImVec2(avail, 0));
    }
    ImGui::Dummy(ImVec2(0, std::round(font * 0.8f)));
  }

  void DrawContinueHero(const std::string& current_name, const ImVec2& size) {
    float font = ImGui::GetFontSize();
    // In a playlist whose current item is finished, offer the next one instead.
    auto run = app_.playlist_manager().GetCurrentRun();
    bool in_playlist = false;
    bool advance = false;
    std::string name = current_name;
    if (run && run->current_index >= 0 && run->current_index < (int)run->progress_list.size() &&
        run->progress_list[run->current_index].item.scenario() == current_name) {
      in_playlist = true;
      if (run->progress_list[run->current_index].IsDone()) {
        std::optional<int> next = run->NextIndex();
        if (next && *next != run->current_index && !run->progress_list[*next].IsDone()) {
          advance = true;
          name = run->progress_list[*next].item.scenario();
        } else {
          in_playlist = false;
        }
      }
    }
    // With this scenario's run paused, the button carries on with it (home has no dock to do it).
    auto* paused =
        dynamic_cast<Scenario*>(app_.scenario_manager().GetCurrentRunningScenario().get());
    bool resume = !advance && paused != nullptr && paused->is_running() &&
                  paused->scenario_name() == name;
    auto play = [&] {
      app_.state().scenario_run_option = resume    ? ScenarioRunOption::RESUME_CURRENT
                                         : advance ? ScenarioRunOption::PLAYLIST_NEXT
                                                   : ScenarioRunOption::START_CURRENT;
    };
    ui::TileState tile = ui::BeginTile("Hero", size, false, 0);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float rounding = ui::CardRounding();
    ImVec2 pic_min(tile.min.x + 1, tile.min.y + 1);
    ImVec2 pic_max(tile.max.x - 1, tile.max.y - 1);
    hero_preview_.DrawAt(dl, name, pic_min, pic_max, rounding - 1);

    // Darken the left and bottom so the text reads over any theme.
    float w = pic_max.x - pic_min.x;
    float h = pic_max.y - pic_min.y;
    dl->AddRectFilledMultiColor(pic_min,
                                ImVec2(pic_min.x + w * 0.62f, pic_max.y),
                                ui::ToU32(kAppBg, 0.82f),
                                ui::ToU32(kAppBg, 0.0f),
                                ui::ToU32(kAppBg, 0.0f),
                                ui::ToU32(kAppBg, 0.82f));
    dl->AddRectFilledMultiColor(ImVec2(pic_min.x, pic_max.y - h * 0.45f),
                                pic_max,
                                ui::ToU32(kAppBg, 0.0f),
                                ui::ToU32(kAppBg, 0.0f),
                                ui::ToU32(kAppBg, 0.78f),
                                ui::ToU32(kAppBg, 0.78f));

    float pad = std::round(font * 1.5f);
    float text_w = w * 0.58f;
    ImGui::SetCursorScreenPos(ImVec2(tile.min.x + pad, tile.min.y + pad));
    ImGui::BeginGroup();
    ui::Caption(resume        ? "Paused"
                : in_playlist ? std::format("Up next in {}", run->playlist.name)
                              : "Continue training",
                kAccentSoft);
    ImGui::Dummy(ImVec2(0, 2));
    {
      auto f = app_.font_manager().UseDisplay(std::round(font * 1.75f));
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + text_w);
      ImGui::TextUnformatted(name.c_str());
      ImGui::PopTextWrapPos();
    }
    if (hero_tags_name_ != name || ImGui::GetFrameCount() - hero_tags_frame_ > 120) {
      hero_tags_name_ = name;
      hero_tags_frame_ = ImGui::GetFrameCount();
      auto def = app_.scenario_manager().GetEvaluatedScenarioDef(name);
      hero_tags_ = def ? GetScenarioTags(*def) : ScenarioTags{};
      hero_stats_ = app_.stats_manager().GetAggregateStats(name);
    }
    ImGui::Dummy(ImVec2(0, 2));
    ImGui::PushItemWidth(text_w);
    ImGui::BeginGroup();
    ImGui::PushClipRect(ImGui::GetCursorScreenPos(),
                        ImVec2(ImGui::GetCursorScreenPos().x + text_w, tile.max.y), true);
    DrawScenarioTags(hero_tags_);
    ImGui::PopClipRect();
    ImGui::EndGroup();
    ImGui::PopItemWidth();
    ImGui::EndGroup();

    // Bottom row: Play, then best and runs.
    float play_h = std::round(font * 2.6f);
    float play_w = std::round(font * 9);
    ImVec2 play_pos(tile.min.x + pad, tile.max.y - pad - play_h);
    ImGui::SetCursorScreenPos(play_pos);
    if (ui::PlayButton("HeroPlay", resume ? "Resume" : "Play", ImVec2(play_w, play_h))) {
      play();
    }
    float sx = play_pos.x + play_w + font * 1.5f;
    float caption_size = std::round(app_.font_manager().small_font_size() - 2.0f);
    float value_size = std::round(font * 1.3f);
    float sy = play_pos.y + (play_h - caption_size - 3 - value_size) * 0.5f;
    auto stat = [&](const std::string& caption, const std::string& value, const ImVec4& color) {
      ui::DrawCaption(dl, ImVec2(sx, sy), caption, ui::ToU32(kTextMuted));
      float w;
      {
        auto f = app_.font_manager().UseSemiBold(value_size);
        dl->AddText(ImVec2(sx, sy + caption_size + 3), ui::ToU32(color), value.c_str());
        w = ImGui::CalcTextSize(value.c_str()).x;
      }
      sx += std::max(w, ui::CaptionWidth(caption)) + font * 1.6f;
    };
    if (hero_stats_.total_runs > 0) {
      stat("Best", FormatScore(hero_stats_.high_score_stats.score), kHighlight);
      stat("Last", FormatScore(hero_stats_.last_run_stats.score), kText);
      stat("Runs", std::format("{}", hero_stats_.total_runs), kText);
    } else {
      stat("Best", "None yet", kTextMuted);
    }
    ui::EndTile();
    if (tile.double_clicked) {
      play();
    }
  }

  void DrawPlaylistTile(const ImVec2& size) {
    float font = ImGui::GetFontSize();
    auto run = app_.playlist_manager().GetCurrentRun();
    ui::TileState tile = ui::BeginTile("PlaylistTile", size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float badge = std::round(font * 2.2f);
    ui::DrawIconBadge(dl,
                      ImVec2(tile.max.x - font - badge * 0.5f, tile.min.y + font + badge * 0.5f),
                      icons::kList,
                      badge,
                      kAccent);
    ui::Caption("Playlist");
    ImGui::Dummy(ImVec2(0, 2));
    if (!run) {
      auto f = app_.font_manager().UseSemiBold(std::round(font * 1.2f));
      ImGui::TextUnformatted("No playlist yet");
      ui::MutedText("Sets of scenarios to play in order.");
    } else {
      int done = 0;
      for (const auto& p : run->progress_list) {
        if (p.IsDone()) {
          ++done;
        }
      }
      int count = (int)run->progress_list.size();
      {
        auto f = app_.font_manager().UseSemiBold(std::round(font * 1.2f));
        std::string name = ui::Ellipsize(run->playlist.name, size.x - font * 2 - badge - 8);
        ImGui::TextUnformatted(name.c_str());
      }
      ui::MutedText(done >= count && count > 0 ? "All done. Nice work."
                                               : std::format("{} of {} done", done, count));
      int next_index = run->current_index;
      if (next_index >= 0 && next_index < count && run->progress_list[next_index].IsDone()) {
        next_index = run->NextIndex().value_or(next_index);
      }
      if (next_index >= 0 && next_index < count && done < count) {
        ImGui::Dummy(ImVec2(0, 2));
        auto f = app_.font_manager().UseSmall();
        std::string next = run->progress_list[next_index].item.scenario();
        ImGui::PushStyleColor(ImGuiCol_Text, kTextFaint);
        ImGui::TextUnformatted("Up next");
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextUnformatted(ui::Ellipsize(next, size.x - font * 6).c_str());
      }
      float bar_y = tile.max.y - font * 1.3f - 6;
      ImGui::SetCursorScreenPos(ImVec2(tile.min.x + font * 0.95f, bar_y));
      ui::ProgressBar(count > 0 ? done / (float)count : 0,
                      ImVec2(size.x - font * 1.9f, 6),
                      done >= count && count > 0 ? kSuccess : kAccent);
    }
    ui::EndTile();
    if (tile.clicked) {
      app_.state().go_to_app_screen = AppScreen::PLAYLISTS;
    }
  }

  void DrawWeekTile(const ImVec2& size) {
    float font = ImGui::GetFontSize();
    ui::TileState tile = ui::BeginTile("WeekTile", size);
    ui::Caption("This week");
    ImGui::Dummy(ImVec2(0, 2));
    float col = std::round((size.x - font * 2) / 3);
    ImVec2 row = ImGui::GetCursorPos();
    auto big = [&](float x, const std::string& value, const std::string& label) {
      ImGui::SetCursorPos(ImVec2(row.x + x, row.y));
      ImGui::BeginGroup();
      {
        auto f = app_.font_manager().UseDisplay(std::round(font * 1.45f));
        ImGui::TextUnformatted(value.c_str());
      }
      {
        auto f = app_.font_manager().UseSmall();
        ui::MutedText(label);
      }
      ImGui::EndGroup();
    };
    big(0, std::format("{}", activity_.runs_this_week), "runs");
    big(col, FormatDuration(activity_.seconds_this_week), "played");
    big(col * 2,
        activity_.streak_days > 0 ? std::format("{}", activity_.streak_days) : "—",
        activity_.streak_days == 0 ? "no streak yet" : "day streak");
    float spark_h = std::round(font * 2.2f);
    float y = tile.max.y - font * 0.95f - spark_h;
    if (y > ImGui::GetCursorScreenPos().y + 4) {
      ImGui::SetCursorScreenPos(ImVec2(tile.min.x + font * 0.95f, y));
      ui::Sparkline(activity_.daily_runs, ImVec2(size.x - font * 1.9f, spark_h), kAccent);
    }
    ui::EndTile();
    if (tile.hovered) {
      ImGui::SetTooltip("Runs per day over the last two weeks");
    }
    if (tile.clicked) {
      app_.PushNextScreen(CreateInsightsScreen());
    }
  }

  void DrawScenarioRow(const std::string& title,
                       const std::vector<std::string>& names,
                       const std::string& empty_text,
                       const char* id) {
    ImGui::PushID(id);
    float font = ImGui::GetFontSize();
    bool see_all = ui::SectionHeader(title, names.empty() ? "" : "Browse all");
    if (see_all) {
      app_.state().go_to_app_screen = AppScreen::SCENARIOS;
    }
    ImGui::Dummy(ImVec2(0, 2));
    if (names.empty()) {
      ui::MutedText(empty_text);
      ImGui::Dummy(ImVec2(0, font));
      ImGui::PopID();
      return;
    }
    float avail = ImGui::GetContentRegionAvail().x;
    float gap = std::round(font * 0.8f);
    float min_w = font * 13;
    int per_row = std::max(1, (int)((avail + gap) / (min_w + gap)));
    float card_w = std::floor((avail - gap * (per_row - 1)) / per_row);
    float card_h = ScenarioCardHeight(card_w);
    auto current = app_.scenario_manager().GetCurrentScenario();
    int shown = std::min((int)names.size(), per_row);
    for (int i = 0; i < shown; ++i) {
      if (i > 0) {
        ImGui::SameLine(0, gap);
      }
      const std::string& name = names[i];
      ImGui::PushID(i);
      std::string detail = CardDetail(name);
      ScenarioCardState card = DrawScenarioCard(
          name, ImVec2(card_w, card_h), current && current->name == name, detail, &card_preview_);
      if (card.clicked) {
        app_.scenario_manager().SetCurrentScenario(name);
      }
      if (card.double_clicked) {
        app_.scenario_manager().SetCurrentScenario(name);
        app_.state().scenario_run_option = ScenarioRunOption::START_CURRENT;
      }
      ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, std::round(font * 0.8f)));
    ImGui::PopID();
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
                             : "Not played yet";
    card_details_[name] = {detail, frame};
    return detail;
  }

  void DrawQuickTiles() {
    float font = ImGui::GetFontSize();
    ui::SectionHeader("Shortcuts");
    ImGui::Dummy(ImVec2(0, 2));
    struct Quick {
      const char* icon;
      const char* title;
      const char* detail;
      ImVec4 tint;
      std::function<void()> run;
    };
    std::vector<Quick> quicks = {
        {icons::kDesignServices,
         "Create",
         "Build a scenario from a template",
         kAccent,
         [this]() { app_.state().go_to_app_screen = AppScreen::CREATE; }},
        {icons::kMyLocation,
         "Crosshair",
         "Presets, layers and codes",
         ui::Mix(kAccent, kHighlight, 0.5f),
         [this]() { app_.PushNextScreen(CreateCrosshairEditorScreen()); }},
        {icons::kPalette,
         "Customize",
         "Interface, HUD and hit feedback",
         kHighlight,
         [this]() { app_.state().go_to_app_screen = AppScreen::CUSTOMIZE; }},
        {icons::kMilitaryTech,
         "Benchmarks",
         "See where you rank",
         ImVec4(0.69f, 0.49f, 1.0f, 1.0f),
         [this]() { app_.PushNextScreen(CreateBenchmarksScreen()); }},
        {icons::kTimer,
         "Reaction test",
         "Measure your reaction time",
         kSuccess,
         [this]() { app_.PushNextScreen(CreateReactionTimeScreen()); }},
        {icons::kShowChart,
         "Insights",
         "Trends across your training",
         ImVec4(0.29f, 0.64f, 1.0f, 1.0f),
         [this]() { app_.PushNextScreen(CreateInsightsScreen()); }},
    };
    float avail = ImGui::GetContentRegionAvail().x;
    float gap = std::round(font * 0.8f);
    int per_row = std::clamp((int)((avail + gap) / (font * 14 + gap)), 1, (int)quicks.size());
    // Even rows rather than a lone tile on the last one (6 → 3 + 3, not 5 + 1).
    int rows = ((int)quicks.size() + per_row - 1) / per_row;
    per_row = ((int)quicks.size() + rows - 1) / rows;
    float w = std::floor((avail - gap * (per_row - 1)) / per_row);
    float h = std::round(font * 4.6f);
    for (int i = 0; i < (int)quicks.size(); ++i) {
      if (i % per_row != 0) {
        ImGui::SameLine(0, gap);
      } else if (i > 0) {
        ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y * 2));
      }
      const Quick& q = quicks[i];
      ui::TileState tile = ui::BeginTile(q.title, ImVec2(w, h));
      ImDrawList* dl = ImGui::GetWindowDrawList();
      float badge = std::round(font * 2.4f);
      float pad = std::round(font * 0.95f);
      ui::DrawIconBadge(dl,
                        ImVec2(tile.min.x + pad + badge * 0.5f, (tile.min.y + tile.max.y) * 0.5f),
                        q.icon,
                        badge,
                        q.tint);
      float tx = tile.min.x + pad + badge + font * 0.8f;
      float block = font + 3 + app_.font_manager().small_font_size();
      float ty = (tile.min.y + tile.max.y - block) * 0.5f;
      {
        auto f = app_.font_manager().UseSemiBold();
        dl->AddText(ImVec2(tx, ty), ui::ToU32(kText), q.title);
      }
      {
        auto f = app_.font_manager().UseSmall();
        std::string d = ui::Ellipsize(q.detail, tile.max.x - tx - pad);
        dl->AddText(ImVec2(tx, ty + font + 3), ui::ToU32(kTextMuted), d.c_str());
      }
      float arrow_a = ui::Animate(ImGui::GetID(q.title), tile.hovered ? 1.0f : 0.0f);
      if (arrow_a > 0.01f) {
        dl->AddText(ImVec2(tile.max.x - pad - font + 4 * arrow_a, (tile.min.y + tile.max.y - font) * 0.5f),
                    ui::ToU32(kAccentSoft, arrow_a),
                    icons::kArrowForward);
      }
      ui::EndTile();
      if (tile.clicked) {
        q.run();
      }
    }
  }

  Application& app_ = GetUiApp();
  int last_refresh_frame_ = -1;
  std::vector<std::string> recent_;
  std::vector<std::string> starred_;
  Activity activity_;
  ScenarioPreview hero_preview_{GetUiApp()};
  ScenarioPreview card_preview_{GetUiApp()};
  std::string hero_tags_name_;
  int hero_tags_frame_ = -1000;
  ScenarioTags hero_tags_;
  AggregateScenarioStats hero_stats_;
  std::unordered_map<std::string, std::pair<std::string, int>> card_details_;
};

}  // namespace

std::unique_ptr<HomeDashboard> CreateHomeDashboard() {
  return std::make_unique<HomeDashboardImpl>();
}

}  // namespace aim
