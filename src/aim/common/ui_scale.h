#pragma once

#include <algorithm>
#include <cmath>

namespace aim {

// The UI is laid out for a window the size of the display (maximized or fullscreen) and shrunk
// as a whole for smaller windows, so text, spacing and everything else keep their proportions.
inline constexpr float kMinUiScale = 0.5f;

// The scale for a window of the given size on a display whose usable area is reference_*: 1 when
// the window fills it (or more), smaller as the window shrinks, never below kMinUiScale. Rounded to
// steps of 1/40 so fonts aren't rebuilt for every pixel of a resize.
inline float ComputeUiScale(int window_width,
                            int window_height,
                            int reference_width,
                            int reference_height) {
  if (window_width <= 0 || window_height <= 0 || reference_width <= 0 || reference_height <= 0) {
    return 1;
  }
  float scale = std::min(static_cast<float>(window_width) / reference_width,
                         static_cast<float>(window_height) / reference_height);
  scale = std::clamp(scale, kMinUiScale, 1.0f);
  return std::round(scale * 40) / 40;
}

}  // namespace aim
