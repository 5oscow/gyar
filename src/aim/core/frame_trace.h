#pragma once

#include "aim/common/simple_types.h"

// A per-frame timing recorder for finding stutters and input latency. Off unless the environment
// variable GYAR_FRAME_TRACE names a CSV file to write when the app quits. Each main loop pass is
// split into phases by Mark(): the time since the previous mark goes to the phase named. A pass
// is recorded when it rendered a frame or took over 1 ms.
namespace aim::trace {

enum Phase : int {
  kTickStart,
  kRawMouse,
  kPump,
  kEvents,
  kWindowSize,
  kInterface,
  kCompositing,
  kPreUpdate,
  kUpdate,
  kShouldRender,
  kHud,
  kImguiRender,
  kAcquireCommandBuffer,
  kAcquireSwapchain,
  kPrepareDrawData,
  kDrawScene,
  kMotionBlur,
  kSubmit,
  kGpuWait,
  kTickRest,
  kScreenStack,
  kCapture,
  kNumPhases,
};

bool Enabled();

void BeginLoop();
void Mark(Phase phase);
// The pass drew a frame.
void SetRendered();
// The pass drew a motion blur sub-frame (not presented).
void SetAccumulated();
// A mouse movement (SDL_GetTicksNS clock) applied to the camera this pass.
void NoteInput(u64 timestamp_ns);
void EndLoop();

// Writes the CSV (when enabled).
void Dump();

}  // namespace aim::trace
