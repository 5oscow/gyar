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

// Game updates the bot played, and in how many it held fire, for the sound sweep's timeline.
struct AutoplayCounters {
  long long updates = 0;
  long long held = 0;
};
AutoplayCounters& GetAutoplayCounters();

// The sweep's check that a shot hits what is drawn under the crosshair (Scenario::AuditShot),
// counted over the bot's shots and held tracking updates.
struct ShotAudit {
  long long checks = 0;
  // What was drawn under the crosshair.
  long long on_live = 0;
  long long on_ghost = 0;
  long long on_nothing = 0;
  // Too near an outline to tell (within a few percent of the radius): not judged.
  long long edge = 0;
  // Shapes the check does not model (boxes, heads, stretched spheres, tilted pills).
  long long unmodeled = 0;
  // A ghost was drawn in front of the live target the shot went through to.
  long long through_ghost = 0;
  // Several targets were drawn under the crosshair (overlapping on screen).
  long long overlap = 0;
  // Problems: a different target was hit than the one drawn under the crosshair; nothing was hit
  // although a live target was drawn there; or a target was hit with no live target drawn there.
  long long wrong_target = 0;
  long long missed_drawn = 0;
  long long phantom_hit = 0;
  std::string first_problem;
};
ShotAudit& GetShotAudit();

// What the running scenario's aim is doing, for scripted end to end checks of sensitivity and
// field of view (the "aim" and "aimdump" script actions).
struct AimProbe {
  bool valid = false;
  std::string scenario;
  double yaw_degrees = 0;
  double pitch_degrees = 0;
  double x_degrees_per_count = 0;
  double y_degrees_per_count = 0;
  double cm_per_360 = 0;
  double dpi = 0;
  double view_horizontal = 0;
  double view_vertical = 0;
  // Mouse movement the scenario has turned by, in counts.
  long long motion_reports = 0;
  double total_x_counts = 0;
  double total_y_counts = 0;
};
void SetAimProbe(const AimProbe& probe);
const AimProbe& GetAimProbe();

}  // namespace aim::testing
