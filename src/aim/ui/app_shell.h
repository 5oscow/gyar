#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "aim/core/application_state.h"

namespace aim {

enum class ShellPage {
  HOME,
  CREATE,
  CUSTOMIZE,
  GUIDES,
  PLAYLISTS,
  SCENARIOS,
  BUNDLES,
  RESULTS,
  INSIGHTS,
  BENCHMARKS,
};

ShellPage ToShellPage(AppScreen screen);

// The frame shared by the main screens: a top bar with every main page, a player bar at the bottom
// with the current scenario and its play button, and a command palette (Cmd/Ctrl+K). Page content
// is drawn by the caller in the space that remains.
class AppShell {
 public:
  virtual ~AppShell() {}

  struct Options {
    ShellPage page = ShellPage::PLAYLISTS;
    // The home screen switches pages itself. Other screens return home first.
    bool is_home_screen = false;
    bool update_available = false;
    std::string title_override;
    std::string subtitle_override;
    // Pages that draw their own heading (the home dashboard).
    bool hide_title = false;
    // The play dock along the bottom. Off where it would repeat the page (home) or mislead (the
    // create page builds a different scenario than the selected one).
    bool show_dock = true;
    // A sheet of glass behind the page, so lists and forms read over the live background. Off for
    // pages made of tiles.
    bool page_panel = true;
  };

  struct Result {
    // Set when a main page was picked on the home screen.
    std::optional<AppScreen> navigate_to;
    bool do_update_clicked = false;
  };

  // Draws the shell into the current full screen window and calls draw_content for the page area.
  virtual void Draw(const Options& options,
                    Result* result,
                    const std::function<void()>& draw_content) = 0;
};

std::unique_ptr<AppShell> CreateAppShell();

// Opens the command palette the next time a shell is drawn.
void RequestOpenCommandPalette();

}  // namespace aim
