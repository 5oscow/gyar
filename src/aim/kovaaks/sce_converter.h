#pragma once

#include <optional>
#include <string>
#include <vector>

#include "aim/kovaaks/sce_file.h"
#include "aim/proto/scenario.pb.h"

// Converts a KovaaK's scenario into an FpsAimForge scenario played by KovaaksScenario.
//
// Only what the runtime reproduces faithfully is converted. A scenario that relies on anything
// else (moving bots, abilities, projectiles, special scoring rules, ...) is refused, with the
// reasons listed, rather than imported as something that plays differently from KovaaK's.
namespace aim::kovaaks {

struct SceConversion {
  std::string name;
  std::optional<ScenarioDef> def;
  // Why the scenario can't be converted yet. Non-empty exactly when def is empty.
  std::vector<std::string> unsupported;
  // Differences that don't change how the scenario plays, e.g. map pieces that are not drawn.
  std::vector<std::string> notes;
};

SceConversion ConvertSce(const SceFile& sce);

}  // namespace aim::kovaaks
