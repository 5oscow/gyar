#include "aim/core/display_clock.h"

#import <AppKit/AppKit.h>
#import <CoreVideo/CoreVideo.h>
#include <mach/mach_time.h>

#include <atomic>
#include <mutex>

#include "SDL3/SDL.h"
#include "aim/common/log.h"
#include "aim/graphics/present_timing.h"

// CVDisplayLink is deprecated in favour of CADisplayLink, which only reports on the main run loop
// (SDL pumps it at unpredictable times). The CVDisplayLink thread reports every refresh.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

namespace aim {
namespace {

std::mutex g_mutex;
DisplayTiming g_timing;
bool g_has_timing = false;
// Last time the display link reported, to notice a stopped link.
double g_reported_seconds = 0;

// Main thread only.
CVDisplayLinkRef g_link = nullptr;
CGDirectDisplayID g_display = 0;

double TicksToSeconds(u64 ticks) {
  static const double seconds_per_tick = [] {
    mach_timebase_info_data_t info;
    mach_timebase_info(&info);
    return (double)info.numer / (double)info.denom * 1e-9;
  }();
  return (double)ticks * seconds_per_tick;
}

CVReturn OnRefresh(CVDisplayLinkRef link,
                   const CVTimeStamp* now,
                   const CVTimeStamp* output_time,
                   CVOptionFlags,
                   CVOptionFlags*,
                   void*) {
  const CVTimeStamp* stamp = output_time != nullptr ? output_time : now;
  if (stamp == nullptr || (stamp->flags & kCVTimeStampHostTimeValid) == 0) {
    return kCVReturnSuccess;
  }
  double period = CVDisplayLinkGetActualOutputVideoRefreshPeriod(link);
  if (!(period > 0.001 && period < 0.1) && stamp->videoTimeScale > 0 &&
      stamp->videoRefreshPeriod > 0) {
    period = (double)stamp->videoRefreshPeriod / (double)stamp->videoTimeScale;
  }
  if (!(period > 0.001 && period < 0.1)) {
    return kCVReturnSuccess;
  }
  double vsync = TicksToSeconds(stamp->hostTime);
  std::lock_guard<std::mutex> lock(g_mutex);
  g_timing.vsync_seconds = vsync;
  g_timing.period_seconds = period;
  g_has_timing = true;
  g_reported_seconds = HostSeconds();
  return kCVReturnSuccess;
}

void StopLink() {
  if (g_link != nullptr) {
    CVDisplayLinkStop(g_link);
    CVDisplayLinkRelease(g_link);
    g_link = nullptr;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  g_has_timing = false;
}

}  // namespace

void UpdateDisplayClock(SDL_Window* window) {
  if (window == nullptr) {
    return;
  }
  @autoreleasepool {
    NSWindow* nswindow = (__bridge NSWindow*)SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
    NSScreen* screen = nswindow != nil && nswindow.screen != nil ? nswindow.screen
                                                                 : [NSScreen mainScreen];
    NSNumber* number = screen.deviceDescription[@"NSScreenNumber"];
    CGDirectDisplayID display = number != nil ? (CGDirectDisplayID)number.unsignedIntValue
                                              : CGMainDisplayID();
    if (display == g_display && g_link != nullptr) {
      return;
    }
    StopLink();
    g_display = display;
    if (CVDisplayLinkCreateWithCGDisplay(display, &g_link) != kCVReturnSuccess || g_link == nullptr) {
      g_link = nullptr;
      Logger::get()->warn("No display clock for display {}", display);
      return;
    }
    CVDisplayLinkSetOutputCallback(g_link, &OnRefresh, nullptr);
    if (CVDisplayLinkStart(g_link) != kCVReturnSuccess) {
      Logger::get()->warn("Could not start the display clock for display {}", display);
      StopLink();
      return;
    }
    CVTime nominal = CVDisplayLinkGetNominalOutputVideoRefreshPeriod(g_link);
    double hz = nominal.timeValue > 0 ? (double)nominal.timeScale / (double)nominal.timeValue : 0;
    Logger::get()->info("Display clock: display {} at {:.3f} Hz", display, hz);
  }
}

std::optional<DisplayTiming> GetDisplayTiming() {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_has_timing) {
    return std::nullopt;
  }
  // A link that stopped reporting (display asleep, unplugged) is not trusted.
  if (HostSeconds() - g_reported_seconds > 0.25) {
    return std::nullopt;
  }
  return g_timing;
}

}  // namespace aim
