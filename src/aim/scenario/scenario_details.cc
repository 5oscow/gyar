#include "scenario_details.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "aim/common/util.h"
#include "aim/scenario/scenario_overrides.h"

namespace aim {
namespace {

std::string FormatSeconds(float seconds) {
  if (seconds >= 120 && std::fmod(seconds, 60.0f) < 0.05f) {
    return std::format("{}m", static_cast<int>(std::round(seconds / 60)));
  }
  return MaybeIntToString(seconds, seconds < 10 ? 2 : 1) + "s";
}

}  // namespace

ShotType::TypeCase GetEffectiveShotType(const ScenarioDef& def) {
  if (def.shot_type().type_case() != ShotType::TYPE_NOT_SET) {
    return def.shot_type().type_case();
  }
  switch (def.type_case()) {
    case ScenarioDef::kKovaaksDef:
      return def.kovaaks_def().weapon().full_auto() ? ShotType::kTrackingKill
                                                    : ShotType::kClickSingle;
    case ScenarioDef::kAngleStrafeDef:
    case ScenarioDef::kBounceDef:
    case ScenarioDef::kCenteringDef:
    case ScenarioDef::kCircleDef:
    case ScenarioDef::kSineDef:
    case ScenarioDef::kWallArcDef:
    case ScenarioDef::kStrafeDef:
    case ScenarioDef::kWaypointDef:
      return ShotType::kTrackingInvincible;
    default:
      return ShotType::kClickSingle;
  }
}

std::vector<std::string> GetScenarioDetails(const ScenarioDef& unapplied_def) {
  ScenarioDef def = ApplyScenarioOverrides(unapplied_def);
  std::vector<std::string> details;

  float duration = def.duration_seconds();
  int targets = def.target_def().num_targets();
  if (def.has_kovaaks_def()) {
    const KovaaksScenarioDef& k = def.kovaaks_def();
    if (k.duration_seconds() > 0) {
      duration = k.duration_seconds();
    }
    targets = static_cast<int>(std::count_if(
        k.bots().begin(), k.bots().end(), [](const KovaaksBot& bot) { return !bot.helper(); }));
  }
  if (duration > 0) {
    details.push_back(FormatSeconds(duration));
  }
  if (targets > 0) {
    details.push_back(std::format("{} target{}", targets, targets == 1 ? "" : "s"));
  }

  const ShotType& shot = def.shot_type();
  ShotType::TypeCase shot_type = GetEffectiveShotType(def);
  // KovaaK's scenarios kill by weapon damage against bot health instead.
  if (shot_type == ShotType::kTrackingKill && shot.health_seconds() > 0 && !def.has_kovaaks_def()) {
    details.push_back(FormatSeconds(shot.health_seconds()) + " to kill");
  }
  if (shot_type == ShotType::kClickMulti && shot.health_clicks() > 1) {
    details.push_back(std::format("{} clicks to kill", shot.health_clicks()));
  }

  if (def.has_kovaaks_def()) {
    const KovaaksScenarioDef& k = def.kovaaks_def();
    if (k.end_after_kills() > 0) {
      details.push_back(std::format("Ends at {} kills", k.end_after_kills()));
    }
    if (k.has_player_movement()) {
      details.push_back("You move");
    }
    if (k.timescale() > 0 && std::abs(k.timescale() - 1) > 0.005f) {
      details.push_back(MaybeIntToString(k.timescale(), 2) + "x speed");
    }
  }

  float fov = def.room().horizontal_fov();
  if (fov > 0) {
    details.push_back(std::format("{}° FOV", MaybeIntToString(fov, 1)));
  }
  return details;
}

}  // namespace aim
