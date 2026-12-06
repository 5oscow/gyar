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

// Whether drawables handed out from now on report when they are shown. Off, the hook costs
// nothing per frame (unsynced presentation has no use for it).
void SetPresentTimingEnabled(bool enabled);

// Drawables handed out in the last max_age_seconds that the display has neither shown nor dropped
// yet: with vsync, the frames queued for it. Older ones are left out, so one Metal never reports
// can't hold anything up for long.
int QueuedDrawables(double max_age_seconds);

// Id of the last drawable handed out (0 for none or unsupported). Ids start at 1 and increase.
u64 LastAcquiredDrawableId();

struct PresentedDrawable {
  u64 id = 0;
  // Host seconds when the drawable went on screen; 0 when it was never shown.
  double presented_seconds = 0;
  // Host seconds when Metal reported it.
  double reported_seconds = 0;
};

// Moves the presentations reported since the last call into out (oldest first).
void TakePresentedDrawables(std::vector<PresentedDrawable>* out);

}  // namespace aim
