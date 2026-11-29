#pragma once

#include <vector>

#include "aim/common/simple_types.h"

// When presented frames actually reached the display.
//
// On macOS, Metal reports the time each drawable went on screen (MTLDrawable presentedTime).
// SDL hides its drawables, so a hook on -[CAMetalLayer nextDrawable] numbers every drawable it
// hands out and asks Metal to report when that drawable is shown.
namespace aim {

// Seconds on the host clock that presented times use (CACurrentMediaTime on macOS).
double HostSeconds();

// Installs the hook. Returns whether presentation times will be reported (macOS only).
bool InstallPresentTimingHook();

// Id of the last drawable handed out (0 for none or unsupported). Ids start at 1 and increase.
u64 LastAcquiredDrawableId();

struct PresentedDrawable {
  u64 id = 0;
  // Host seconds when the drawable went on screen; 0 when it was never shown.
  double presented_seconds = 0;
};

// Moves the presentations reported since the last call into out (oldest first).
void TakePresentedDrawables(std::vector<PresentedDrawable>* out);

}  // namespace aim
