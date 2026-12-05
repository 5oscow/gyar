#include "aim/core/display_clock.h"

namespace aim {

void UpdateDisplayClock(SDL_Window*) {}

std::optional<DisplayTiming> GetDisplayTiming() {
  return std::nullopt;
}

}  // namespace aim
