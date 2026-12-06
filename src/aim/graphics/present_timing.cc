#include "present_timing.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>

#ifdef __APPLE__
#include <Block.h>
#include <mach/mach_time.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace aim {
namespace {

// Presentations waiting to be taken. Bounded so a caller that never takes them can't grow it.
constexpr size_t kMaxPending = 256;

std::mutex& PendingMutex() {
  static std::mutex mutex;
  return mutex;
}

std::vector<PresentedDrawable>& Pending() {
  static std::vector<PresentedDrawable> pending;
  return pending;
}

// Drawables handed out and not yet reported, oldest first, with when they were handed out.
struct Outstanding {
  u64 id;
  double acquired_seconds;
};
// More than CAMetalLayer ever hands out at once.
constexpr size_t kMaxOutstanding = 8;

std::deque<Outstanding>& OutstandingDrawables() {
  static std::deque<Outstanding> outstanding;
  return outstanding;
}

std::atomic<u64> next_drawable_id{1};
std::atomic<u64> last_drawable_id{0};
std::atomic<bool> timing_enabled{false};

void Record(u64 id, double presented_seconds) {
  const double reported = HostSeconds();
  std::lock_guard<std::mutex> lock(PendingMutex());
  std::vector<PresentedDrawable>& pending = Pending();
  if (pending.size() >= kMaxPending) {
    pending.erase(pending.begin());
  }
  pending.push_back({id, presented_seconds, reported});
  std::deque<Outstanding>& outstanding = OutstandingDrawables();
  auto it = std::find_if(outstanding.begin(), outstanding.end(), [&](const Outstanding& o) {
    return o.id == id;
  });
  if (it != outstanding.end()) {
    outstanding.erase(it);
  }
}

#ifdef __APPLE__
IMP original_next_drawable = nullptr;

// Replacement for -[CAMetalLayer nextDrawable].
id HookedNextDrawable(id self, SEL cmd) {
  id drawable = reinterpret_cast<id (*)(id, SEL)>(original_next_drawable)(self, cmd);
  if (drawable == nullptr) {
    return drawable;
  }
  u64 drawable_id = next_drawable_id.fetch_add(1);
  last_drawable_id.store(drawable_id);
  if (!timing_enabled.load(std::memory_order_relaxed)) {
    return drawable;
  }
  {
    std::lock_guard<std::mutex> lock(PendingMutex());
    std::deque<Outstanding>& outstanding = OutstandingDrawables();
    if (outstanding.size() >= kMaxOutstanding) {
      outstanding.pop_front();
    }
    outstanding.push_back({drawable_id, HostSeconds()});
  }
  void (^handler)(id) = ^(id presented) {
    double seconds =
        reinterpret_cast<double (*)(id, SEL)>(objc_msgSend)(presented, sel_registerName("presentedTime"));
    Record(drawable_id, seconds);
  };
  // Metal keeps its own copy of the handler.
  void (^copy)(id) = Block_copy(handler);
  reinterpret_cast<void (*)(id, SEL, void*)>(objc_msgSend)(
      drawable, sel_registerName("addPresentedHandler:"), reinterpret_cast<void*>(copy));
  Block_release(copy);
  return drawable;
}
#endif

}  // namespace

double HostSeconds() {
#ifdef __APPLE__
  static const double seconds_per_tick = [] {
    mach_timebase_info_data_t info;
    mach_timebase_info(&info);
    return (double)info.numer / (double)info.denom * 1e-9;
  }();
  return (double)mach_absolute_time() * seconds_per_tick;
#else
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
#endif
}

bool InstallPresentTimingHook() {
#ifdef __APPLE__
  static const bool installed = [] {
    Class layer_class = objc_getClass("CAMetalLayer");
    if (layer_class == nullptr) {
      return false;
    }
    Method method = class_getInstanceMethod(layer_class, sel_registerName("nextDrawable"));
    if (method == nullptr) {
      return false;
    }
    original_next_drawable =
        method_setImplementation(method, reinterpret_cast<IMP>(&HookedNextDrawable));
    return original_next_drawable != nullptr;
  }();
  return installed;
#else
  return false;
#endif
}

void SetPresentTimingEnabled(bool enabled) {
  if (timing_enabled.exchange(enabled) == enabled) {
    return;
  }
  // Drawables handed out while it was off never report; ones handed out before it went off still
  // do, so they are forgotten either way.
  std::lock_guard<std::mutex> lock(PendingMutex());
  OutstandingDrawables().clear();
}

int QueuedDrawables(double max_age_seconds) {
  const double oldest = HostSeconds() - max_age_seconds;
  std::lock_guard<std::mutex> lock(PendingMutex());
  std::deque<Outstanding>& outstanding = OutstandingDrawables();
  while (!outstanding.empty() && outstanding.front().acquired_seconds < oldest) {
    outstanding.pop_front();
  }
  return (int)outstanding.size();
}

u64 LastAcquiredDrawableId() {
  return last_drawable_id.load();
}

void TakePresentedDrawables(std::vector<PresentedDrawable>* out) {
  std::lock_guard<std::mutex> lock(PendingMutex());
  std::vector<PresentedDrawable>& pending = Pending();
  out->insert(out->end(), pending.begin(), pending.end());
  pending.clear();
}

}  // namespace aim
