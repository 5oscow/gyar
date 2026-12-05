#pragma once

#include <optional>

struct SDL_Window;

// When the display the window is on refreshes, from the display's own vsync clock (CVDisplayLink
// on macOS). Times are in HostSeconds() (present_timing.h).
namespace aim {

struct DisplayTiming {
  // A time a refresh (vblank) happens at. May be in the near future.
  double vsync_seconds = 0;
  // The measured time between refreshes.
  double period_seconds = 0;
};

// Follows the display `window` is on (cheap when it has not moved; call it now and then).
void UpdateDisplayClock(SDL_Window* window);

// The latest refresh timing, or empty when unknown (no display clock on this platform, or it
// stopped reporting).
std::optional<DisplayTiming> GetDisplayTiming();

}  // namespace aim
