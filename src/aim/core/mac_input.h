#pragma once

#include <vector>

#include "SDL3/SDL.h"  // IWYU pragma: keep
#include "aim/common/simple_types.h"

namespace aim {

// One mouse movement in mouse counts, timestamped on SDL's clock (SDL_GetTicksNS) so it can be
// ordered against SDL input events.
struct MouseMotion {
  u64 timestamp_ns = 0;
  float dx = 0;
  float dy = 0;
};

#ifdef __APPLE__

// macOS mouse events carry the pointer's movement after acceleration and the tracking speed
// setting, so the same hand movement turns more or less depending on how fast it is made, and
// cm/360 does not hold. GameController's GCMouse reports the mouse's own counts instead.
// Starts watching for mice. Call once, on the main thread, after SDL's video subsystem is up.
void StartRawMouseInput();

// While on, raw movement is collected for DrainRawMouseMotion. On while the mouse is locked.
void SetRawMouseCapture(bool capture);

// Appends the raw movement collected since the last call and returns true. Returns false, and
// appends nothing, until raw movement has arrived since capture was turned on (no GCMouse, or
// none has moved yet); SDL's own motion events should be used then.
bool DrainRawMouseMotion(std::vector<MouseMotion>* out);

// In fullscreen, macOS only auto-hides the menu bar and Dock, and fast mouse movement with the
// cursor locked can still pull them out; a click then lands on them instead of the game. While
// `hide` is true and the window is fullscreen they are hidden outright.
void SetFullscreenChromeHidden(SDL_Window* window, bool hide);

#else

inline void StartRawMouseInput() {}
inline void SetRawMouseCapture(bool) {}
inline bool DrainRawMouseMotion(std::vector<MouseMotion>*) {
  return false;
}
inline void SetFullscreenChromeHidden(SDL_Window*, bool) {}

#endif

}  // namespace aim
