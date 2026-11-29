#pragma once

#include <string>
#include <vector>

#include "aim/kovaaks/sce_file.h"
#include "aim/proto/scenario.pb.h"
#include "glm/vec3.hpp"

// Converts the [Map Data] of a KovaaK's scenario into world geometry and spawn points.
//
// Coordinates. KovaaK's (Unreal) uses X forward, Y right, Z up. Reflex brush maps use Y up. The
// world uses x right, y forward, z up, so Unreal (X, Y, Z) becomes (Y, X, Z) and Reflex (x, y, z)
// becomes (x, z, y). Positions are multiplied by the scenario's MapScale and then by
// kWorldUnitsPerUnrealUnit. Character sizes are not affected by MapScale.
//
// Yaw. A yaw of a degrees faces (sin a, cos a, 0), i.e. 0 faces +y and positive yaw turns right.
// Unreal yaw and Reflex yaw both map to this directly.
namespace aim::kovaaks {

inline constexpr float kWorldUnitsPerUnrealUnit = 0.1f;

struct MapSpawnPoint {
  glm::vec3 position{0};
  float yaw_degrees = 0;
  // Bit (team - 1) is set for each team that may spawn here.
  int team_mask = 0;
  float weight = 1;
  // When not empty, only characters with these names (lower case) spawn here.
  std::vector<std::string> characters;
};

// Splits a list of character profile names (";" or "," separated) into trimmed lower case names.
std::vector<std::string> ParseCharacterList(const std::string& text);

// Lower case, without surrounding spaces, for comparing character names.
std::string NormalizeCharacterName(const std::string& name);

struct ConvertedMap {
  std::vector<MapFace> faces;
  // Convex pieces bots collide with.
  std::vector<KovaaksSolid> solids;
  std::vector<MapSpawnPoint> spawn_points;
  // Parts of the map that could not be converted, in plain language.
  std::vector<std::string> notes;

  glm::vec3 bounds_min{0};
  glm::vec3 bounds_max{0};
};

struct MapConversion {
  std::optional<ConvertedMap> map;
  std::string error;
};

MapConversion ConvertMap(const SceFile& sce, float map_scale);

// Forward direction for a yaw in degrees.
glm::vec3 YawToForward(float yaw_degrees);
// Right direction for a yaw in degrees.
glm::vec3 YawToRight(float yaw_degrees);

// Unreal location/rotation helpers, exposed for tests.
// Converts an Unreal position or direction (X forward, Y right, Z up) to world axes, unscaled.
glm::vec3 UnrealToWorldAxes(const glm::vec3& unreal);
// Rotates an Unreal space vector by an Unreal rotator in degrees.
glm::vec3 RotateUnreal(const glm::vec3& v, float pitch, float yaw, float roll);

}  // namespace aim::kovaaks
