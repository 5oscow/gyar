#pragma once

#include <string>
#include <vector>

#include "aim/proto/scenario.pb.h"

namespace aim {

// Short facts about a scenario to show next to it, e.g. "60s", "3 targets", "0.4s to kill",
// "103° FOV". def is the evaluated def (references resolved); its overrides are applied here.
std::vector<std::string> GetScenarioDetails(const ScenarioDef& def);

// The shot type the scenario plays with: its own, or its type's default when it has none.
ShotType::TypeCase GetEffectiveShotType(const ScenarioDef& def);

}  // namespace aim
