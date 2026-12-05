#include "aim/core/mac_input.h"

#import <AppKit/AppKit.h>
#import <GameController/GameController.h>

#include <mutex>
#include <string>

#include "aim/common/log.h"

namespace aim {
namespace {

std::mutex g_mutex;
// Guarded by g_mutex: written on the raw mouse queue, read on the main thread.
std::vector<MouseMotion> g_pending;
bool g_capture = false;
bool g_delivered = false;

// Main thread only.
bool g_started = false;
dispatch_queue_t g_queue = nil;
id g_connect_observer = nil;
id g_disconnect_observer = nil;
bool g_logged_raw_this_capture = false;
bool g_chrome_hidden = false;
NSApplicationPresentationOptions g_saved_options = NSApplicationPresentationDefault;

void OnMouseConnected(GCMouse* mouse) {
  std::string name = mouse.vendorName != nil ? [mouse.vendorName UTF8String] : "mouse";
  dispatch_async(dispatch_get_main_queue(), ^{
    Logger::get()->info("Raw mouse input available from {}", name);
  });
  // Handlers run on a dedicated high priority queue, so movement is timestamped as it arrives
  // rather than when the main thread next pumps its run loop.
  mouse.handlerQueue = g_queue;
  mouse.mouseInput.mouseMovedHandler = ^(GCMouseInput*, float delta_x, float delta_y) {
    u64 now = SDL_GetTicksNS();
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_capture) {
      return;
    }
    // GameController's y axis points up; SDL's (and the camera's) points down.
    g_pending.push_back({now, delta_x, -delta_y});
    g_delivered = true;
  };
}

void OnMouseDisconnected(GCMouse* mouse) {
  mouse.mouseInput.mouseMovedHandler = nil;
  // Fall back to SDL's motion until a remaining mouse delivers raw movement.
  std::lock_guard<std::mutex> lock(g_mutex);
  g_delivered = false;
}

}  // namespace

void StartRawMouseInput() {
  if (g_started) {
    return;
  }
  g_started = true;
  @autoreleasepool {
    dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    g_queue = dispatch_queue_create("gyar.raw-mouse", attr);

    // Mice are found asynchronously after the first observer is registered, and a connect
    // notification can arrive for a mouse already listed; setting the handlers again is harmless.
    NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
    g_connect_observer = [center addObserverForName:GCMouseDidConnectNotification
                                             object:nil
                                              queue:nil
                                         usingBlock:^(NSNotification* note) {
                                           OnMouseConnected((GCMouse*)note.object);
                                         }];
    g_disconnect_observer = [center addObserverForName:GCMouseDidDisconnectNotification
                                                object:nil
                                                 queue:nil
                                            usingBlock:^(NSNotification* note) {
                                              OnMouseDisconnected((GCMouse*)note.object);
                                            }];
    for (GCMouse* mouse in [GCMouse mice]) {
      OnMouseConnected(mouse);
    }
  }
}

void SetRawMouseCapture(bool capture) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (capture == g_capture) {
    return;
  }
  g_capture = capture;
  g_pending.clear();
  g_delivered = false;
  g_logged_raw_this_capture = false;
}

bool DrainRawMouseMotion(std::vector<MouseMotion>* out) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_delivered) {
    return false;
  }
  out->insert(out->end(), g_pending.begin(), g_pending.end());
  g_pending.clear();
  if (!g_logged_raw_this_capture) {
    g_logged_raw_this_capture = true;
    Logger::get()->info("Using raw mouse input");
  }
  return true;
}

void SetFullscreenChromeHidden(SDL_Window* window, bool hide) {
  @autoreleasepool {
    NSWindow* nswindow = (__bridge NSWindow*)SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
    bool fullscreen =
        nswindow != nil && ([nswindow styleMask] & NSWindowStyleMaskFullScreen) != 0;
    bool want_hidden = hide && fullscreen;
    if (want_hidden == g_chrome_hidden) {
      return;
    }
    @try {
      if (want_hidden) {
        g_saved_options = [NSApp presentationOptions];
        [NSApp setPresentationOptions:NSApplicationPresentationFullScreen |
                                      NSApplicationPresentationHideDock |
                                      NSApplicationPresentationHideMenuBar];
        // SDL re-shows the menu bar whenever the window becomes key in a fullscreen Space it
        // did not enter itself; this keeps it hidden.
        SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_MENU_VISIBILITY, "0");
        Logger::get()->info("Hid the menu bar and Dock while aiming in fullscreen");
      } else {
        SDL_ResetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_MENU_VISIBILITY);
        // After leaving fullscreen AppKit has already put back the options it had before.
        if (([NSApp presentationOptions] & NSApplicationPresentationFullScreen) != 0) {
          [NSApp setPresentationOptions:g_saved_options];
        }
      }
    } @catch (NSException* e) {
      Logger::get()->warn("Could not change the menu bar and Dock: {}", [[e reason] UTF8String]);
    }
    g_chrome_hidden = want_hidden;
  }
}

}  // namespace aim
