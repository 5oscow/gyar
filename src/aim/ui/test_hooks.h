#pragma once

#include <string>
#include <vector>

#include "imgui.h"

namespace aim::testing {

// Every widget drawn in the last frame, with its label and where it is, for scripted UI tests
// (see --gyar_capture_script). Only recorded once EnableItemRecording() is called.
struct RecordedItem {
  ImGuiID id = 0;
  std::string label;
  ImVec2 min;
  ImVec2 max;
  // Part of it is inside its window's visible area.
  bool visible = false;
};

void EnableItemRecording();
bool IsItemRecordingEnabled();
const std::vector<RecordedItem>& LastFrameItems();

// Gives the last item a label tests can find it by (for widgets drawn without one, e.g. tiles).
void LabelLastItem(const std::string& label);

// Scripted tests can have a bot play runs (it aims and shoots like the preview bot), so whole runs
// can be played through without a mouse.
void SetAutoplay(bool enabled);
bool Autoplay();

}  // namespace aim::testing
