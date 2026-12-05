#include "test_hooks.h"

#include <cstdarg>

#include "imgui_internal.h"

namespace aim::testing {
namespace {

struct Recorder {
  bool enabled = false;
  int frame = -1;
  std::vector<RecordedItem> current;
  std::vector<RecordedItem> last;
};

Recorder& R() {
  static Recorder recorder;
  return recorder;
}

void StartFrameIfNeeded(ImGuiContext* ctx) {
  Recorder& r = R();
  if (ctx->FrameCount != r.frame) {
    r.last.swap(r.current);
    r.current.clear();
    r.frame = ctx->FrameCount;
  }
}

}  // namespace

void EnableItemRecording() {
  R().enabled = true;
  ImGui::GetCurrentContext()->TestEngineHookItems = true;
}

bool IsItemRecordingEnabled() {
  return R().enabled;
}

const std::vector<RecordedItem>& LastFrameItems() {
  return R().last;
}

namespace {
bool g_autoplay = false;
}  // namespace

void SetAutoplay(bool enabled) {
  g_autoplay = enabled;
}

bool Autoplay() {
  return g_autoplay;
}

AutoplayCounters& GetAutoplayCounters() {
  static AutoplayCounters counters;
  return counters;
}

ShotAudit& GetShotAudit() {
  static ShotAudit audit;
  return audit;
}

namespace {
AimProbe g_aim_probe;
}  // namespace

void SetAimProbe(const AimProbe& probe) {
  g_aim_probe = probe;
}

const AimProbe& GetAimProbe() {
  return g_aim_probe;
}

void LabelLastItem(const std::string& label) {
  if (!R().enabled) {
    return;
  }
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  StartFrameIfNeeded(ctx);
  ImGuiID id = ctx->LastItemData.ID;
  for (auto it = R().current.rbegin(); it != R().current.rend(); ++it) {
    if (it->id == id) {
      it->label = label;
      return;
    }
  }
}

}  // namespace aim::testing

// Dear ImGui's test engine hooks (IMGUI_ENABLE_TEST_ENGINE), used to record widgets.
void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx,
                                 ImGuiID id,
                                 const ImRect& bb,
                                 const ImGuiLastItemData* item_data) {
  using namespace aim::testing;
  if (!R().enabled || id == 0) {
    return;
  }
  StartFrameIfNeeded(ctx);
  RecordedItem item;
  item.id = id;
  item.min = bb.Min;
  item.max = bb.Max;
  ImGuiWindow* window = ctx->CurrentWindow;
  if (window != nullptr) {
    ImRect clip = window->ClipRect;
    item.visible = bb.Overlaps(clip) && clip.GetWidth() > 0 && clip.GetHeight() > 0 &&
                   window->Active && !window->Hidden;
    // Only the visible part can be clicked.
    item.min = ImMax(bb.Min, clip.Min);
    item.max = ImMin(bb.Max, clip.Max);
  }
  R().current.push_back(std::move(item));
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext* ctx,
                                  ImGuiID id,
                                  const char* label,
                                  ImGuiItemStatusFlags flags) {
  using namespace aim::testing;
  if (!R().enabled || label == nullptr) {
    return;
  }
  StartFrameIfNeeded(ctx);
  for (auto it = R().current.rbegin(); it != R().current.rend(); ++it) {
    if (it->id == id) {
      if (it->label.empty()) {
        it->label = label;
      }
      return;
    }
  }
}

void ImGuiTestEngineHook_Log(ImGuiContext* ctx, const char* fmt, ...) {}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext* ctx, ImGuiID id) {
  return nullptr;
}
