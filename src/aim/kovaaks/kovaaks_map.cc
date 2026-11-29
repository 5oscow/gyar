#include "kovaaks_map.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <map>
#include <sstream>

#include "aim/common/util.h"
#include "glm/geometric.hpp"
#include "glm/gtc/constants.hpp"
#include "glm/trigonometric.hpp"
#include "nlohmann/json.h"

namespace aim::kovaaks {
namespace {

// Unreal "Cube" brushes are 100 units per unit of scale.
constexpr float kBrushUnitSize = 100.0f;
// Number of flat strips used to draw a curved quarter cylinder.
constexpr int kCurveSegments = 24;
// Number of sides of round pieces (cylinders, cones), and of strips drawing cylinder caps.
constexpr int kRoundSegments = 32;
constexpr int kCapStrips = 16;
constexpr float kParallelogramTolerance = 0.01f;

using Json = nlohmann::json;

// A face in brush local space, before transforming to the world.
struct LocalFace {
  glm::vec3 origin;
  glm::vec3 u;
  glm::vec3 v;
};

std::vector<float> ParseFloatList(const std::string& text) {
  std::vector<float> values;
  std::string item;
  std::stringstream in(text);
  while (std::getline(in, item, ',')) {
    try {
      values.push_back(std::stof(item));
    } catch (...) {
      return {};
    }
  }
  return values;
}

std::optional<glm::vec3> ParseVec3String(const Json& value) {
  if (!value.is_string()) {
    return {};
  }
  std::vector<float> values = ParseFloatList(value.get<std::string>());
  if (values.size() != 3) {
    return {};
  }
  return glm::vec3(values[0], values[1], values[2]);
}

class MapBuilder {
 public:
  MapBuilder(float position_scale, glm::vec3 player_forward_hint)
      : scale_(position_scale), forward_hint_(player_forward_hint) {}

  // Adds a face given in world axes (already scaled). solid_center is a point inside the solid the
  // face belongs to, used to make the face visible from the outside of the solid.
  void AddFace(glm::vec3 origin, glm::vec3 u, glm::vec3 v, const glm::vec3& solid_center) {
    if (glm::length(glm::cross(u, v)) <= 1e-6f) {
      return;
    }
    glm::vec3 center = origin + 0.5f * (u + v);
    glm::vec3 normal = glm::cross(u, v);
    if (glm::dot(normal, center - solid_center) < 0) {
      // Visible side must face away from the solid.
      origin = origin + u;
      u = -u;
      normal = -normal;
    }
    normal = glm::normalize(normal);

    MapFace face;
    *face.mutable_origin() = ToStoredVec3(origin);
    *face.mutable_u() = ToStoredVec3(u);
    *face.mutable_v() = ToStoredVec3(v);
    if (normal.z > 0.7f) {
      face.set_surface(MAP_SURFACE_FLOOR);
    } else if (normal.z < -0.7f) {
      face.set_surface(MAP_SURFACE_CEILING);
    } else if (glm::dot(normal, -forward_hint_) > 0.7f) {
      face.set_surface(MAP_SURFACE_FRONT_WALL);
    } else {
      face.set_surface(MAP_SURFACE_SIDE_WALL);
    }
    map_.faces.push_back(face);
    for (const glm::vec3& p : {origin, origin + u, origin + v, origin + u + v}) {
      ExpandBounds(p);
    }
  }

  // Adds a convex solid from three points on each of its faces (world axes, already scaled).
  // center is a point inside the solid.
  void AddSolid(const std::vector<std::array<glm::vec3, 3>>& faces,
                const glm::vec3& center,
                bool see_through = false) {
    KovaaksSolid solid;
    solid.set_see_through(see_through);
    for (const auto& f : faces) {
      glm::vec3 normal = glm::cross(f[1] - f[0], f[2] - f[0]);
      float length = glm::length(normal);
      if (length <= 1e-8f) {
        continue;
      }
      normal /= length;
      float distance = glm::dot(normal, f[0]);
      if (glm::dot(normal, center) > distance) {
        normal = -normal;
        distance = -distance;
      }
      KovaaksPlane* plane = solid.add_planes();
      *plane->mutable_normal() = ToStoredVec3(normal);
      plane->set_distance(distance);
    }
    if (solid.planes_size() >= 4) {
      map_.solids.push_back(std::move(solid));
    }
  }

  void AddSpawn(const MapSpawnPoint& spawn) {
    map_.spawn_points.push_back(spawn);
    ExpandBounds(spawn.position);
  }

  void AddNote(std::string note) {
    map_.notes.push_back(std::move(note));
  }

  float scale() const {
    return scale_;
  }

  ConvertedMap Finish() {
    return std::move(map_);
  }

 private:
  void ExpandBounds(const glm::vec3& p) {
    if (!has_bounds_) {
      map_.bounds_min = p;
      map_.bounds_max = p;
      has_bounds_ = true;
      return;
    }
    map_.bounds_min = glm::min(map_.bounds_min, p);
    map_.bounds_max = glm::max(map_.bounds_max, p);
  }

  float scale_;
  glm::vec3 forward_hint_;
  ConvertedMap map_;
  bool has_bounds_ = false;
};

// ---------- JSON maps (Unreal coordinates) ----------

std::vector<LocalFace> GetCubeFaces() {
  // Unit cube [0, 1]^3.
  glm::vec3 x(1, 0, 0), y(0, 1, 0), z(0, 0, 1), o(0);
  return {
      {o, y, z},
      {x, y, z},
      {o, x, z},
      {y, x, z},
      {o, x, y},
      {z, x, y},
  };
}

// The curved face of a "Concave" brush: a quarter cylinder carved out of the unit cube around the
// (1, 1) edge, so four of them rotated around a point make a round room.
std::vector<LocalFace> GetConcaveFaces() {
  std::vector<LocalFace> faces;
  auto point = [](float t) { return glm::vec3(1 - std::cos(t), 1 - std::sin(t), 0); };
  for (int i = 0; i < kCurveSegments; ++i) {
    float t0 = glm::half_pi<float>() * i / kCurveSegments;
    float t1 = glm::half_pi<float>() * (i + 1) / kCurveSegments;
    glm::vec3 a = point(t0);
    glm::vec3 b = point(t1);
    faces.push_back({a, b - a, glm::vec3(0, 0, 1)});
  }
  return faces;
}

// The side and caps of a "Cylinder" brush: radius 0.5 around the z axis, from z = 0 to 1. The
// caps are drawn as strips, since map faces are parallelograms.
std::vector<LocalFace> GetCylinderFaces() {
  std::vector<LocalFace> faces;
  auto point = [](int i) {
    float t = glm::two_pi<float>() * i / kRoundSegments;
    return glm::vec3(0.5f * std::cos(t), 0.5f * std::sin(t), 0);
  };
  glm::vec3 up(0, 0, 1);
  for (int i = 0; i < kRoundSegments; ++i) {
    glm::vec3 a = point(i);
    faces.push_back({a, point(i + 1) - a, up});
  }
  for (int i = 0; i < kCapStrips; ++i) {
    // The strip's width is the chord at its middle.
    float y0 = -0.5f + (float)i / kCapStrips;
    float y1 = -0.5f + (float)(i + 1) / kCapStrips;
    float mid = 0.5f * (y0 + y1);
    float half_width = std::sqrt(std::max(0.0f, 0.25f - mid * mid));
    for (float z : {0.0f, 1.0f}) {
      faces.push_back(
          {glm::vec3(-half_width, y0, z), glm::vec3(2 * half_width, 0, 0), glm::vec3(0, y1 - y0, 0)});
    }
  }
  return faces;
}

struct LocalSolid {
  // Three points on each face.
  std::vector<std::array<glm::vec3, 3>> faces;
  glm::vec3 center{0};
};

std::vector<LocalSolid> GetLocalSolids(const std::string& mesh) {
  glm::vec3 x(1, 0, 0), y(0, 1, 0), up(0, 0, 1), o(0);
  if (mesh == "Cube") {
    LocalSolid solid;
    solid.center = glm::vec3(0.5f);
    for (const LocalFace& face : GetCubeFaces()) {
      solid.faces.push_back({face.origin, face.origin + face.u, face.origin + face.v});
    }
    return {solid};
  }
  if (mesh == "Concave") {
    // The solid between the (0, 0) edge and the curve, as a fan of convex wedges.
    std::vector<LocalSolid> solids;
    auto point = [](float t) { return glm::vec3(1 - std::cos(t), 1 - std::sin(t), 0); };
    for (int i = 0; i < kCurveSegments; ++i) {
      glm::vec3 a = point(glm::half_pi<float>() * i / kCurveSegments);
      glm::vec3 b = point(glm::half_pi<float>() * (i + 1) / kCurveSegments);
      LocalSolid solid;
      solid.faces = {
          {o, a, b}, {o + up, a + up, b + up}, {o, a, a + up}, {a, b, b + up}, {b, o, o + up}};
      solid.center = (o + a + b) / 3.0f + 0.5f * up;
      solids.push_back(std::move(solid));
    }
    return solids;
  }
  auto ring = [](int i) {
    float t = glm::two_pi<float>() * i / kRoundSegments;
    return glm::vec3(0.5f * std::cos(t), 0.5f * std::sin(t), 0);
  };
  if (mesh == "Cylinder" || mesh == "Cone") {
    // A cone has its base at z = 0 and its tip at z = 1.
    bool cone = mesh == "Cone";
    LocalSolid solid;
    solid.center = glm::vec3(0, 0, cone ? 0.25f : 0.5f);
    solid.faces.push_back({o, x, y});
    if (!cone) {
      solid.faces.push_back({up, up + x, up + y});
    }
    for (int i = 0; i < kRoundSegments; ++i) {
      glm::vec3 a = ring(i);
      glm::vec3 b = ring(i + 1);
      solid.faces.push_back({a, b, cone ? up : a + up});
    }
    return {solid};
  }
  if (mesh == "Sphere") {
    // Planes touching the sphere (radius 0.5 around (0, 0, 0.5)) in evenly spread directions.
    LocalSolid solid;
    solid.center = glm::vec3(0, 0, 0.5f);
    constexpr int kDirections = 64;
    for (int i = 0; i < kDirections; ++i) {
      float nz = 1 - 2 * (i + 0.5f) / kDirections;
      float r = std::sqrt(std::max(0.0f, 1 - nz * nz));
      float t = glm::pi<float>() * (3 - std::sqrt(5.0f)) * i;
      glm::vec3 n(r * std::cos(t), r * std::sin(t), nz);
      glm::vec3 p = solid.center + 0.5f * n;
      glm::vec3 a = glm::normalize(glm::cross(n, std::abs(n.z) < 0.9f ? up : x));
      glm::vec3 b = glm::cross(n, a);
      solid.faces.push_back({p, p + a, p + b});
    }
    return {solid};
  }
  return {};
}

class JsonMapReader {
 public:
  JsonMapReader(const SceFile& sce, float map_scale) : sce_(sce), map_scale_(map_scale) {}

  MapConversion Read() {
    MapConversion result;
    Json root = Json::parse(sce_.map_data, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) {
      result.error = "The map data is not valid JSON";
      return result;
    }
    const Json& objects = root["objects"];
    if (!objects.is_array()) {
      result.error = "The map has no objects";
      return result;
    }

    // Spawns first so walls can be classified relative to the player's view.
    std::vector<MapSpawnPoint> spawns;
    for (const Json& object : objects) {
      if (object.value("type", "") == "gameObject" && object.value("name", "") == "SpawnPoint") {
        auto spawn = ReadSpawn(object);
        if (spawn) {
          spawns.push_back(*spawn);
        }
      }
    }
    glm::vec3 forward_hint = GuessPlayerForward(spawns);

    MapBuilder builder(map_scale_ * kWorldUnitsPerUnrealUnit, forward_hint);
    for (const MapSpawnPoint& spawn : spawns) {
      builder.AddSpawn(spawn);
    }

    std::map<std::string, int> skipped_meshes;
    std::map<std::string, int> skipped_objects;
    for (const Json& object : objects) {
      std::string type = object.value("type", "");
      if (type == "brush") {
        std::string mesh = object.value("mesh", "");
        if (!AddBrush(object, mesh, &builder)) {
          skipped_meshes[mesh]++;
        }
      } else if (type == "gameObject") {
        std::string name = object.value("name", "");
        if (name != "SpawnPoint") {
          skipped_objects[name]++;
        }
      }
    }
    for (const auto& [mesh, count] : skipped_meshes) {
      builder.AddNote(std::format("{} \"{}\" map piece{} not drawn", count, mesh,
                                  count == 1 ? "" : "s"));
    }
    for (const auto& [name, count] : skipped_objects) {
      builder.AddNote(std::format("{} \"{}\" map object{} ignored", count, name,
                                  count == 1 ? "" : "s"));
    }
    result.map = builder.Finish();
    return result;
  }

 private:
  glm::vec3 ToWorldPosition(const glm::vec3& unreal) const {
    return UnrealToWorldAxes(unreal) * (map_scale_ * kWorldUnitsPerUnrealUnit);
  }

  std::optional<MapSpawnPoint> ReadSpawn(const Json& object) {
    auto location = ParseVec3String(object["location"]);
    if (!location) {
      return {};
    }
    MapSpawnPoint spawn;
    spawn.position = ToWorldPosition(*location);
    auto rotation = ParseVec3String(object["rotation"]);
    // Rotation is (roll, pitch, yaw).
    spawn.yaw_degrees = rotation ? rotation->z : 0;
    spawn.team_mask = 0b11;
    spawn.weight = 1;
    if (object["properties"].is_array()) {
      for (const Json& property : object["properties"]) {
        std::string name = property.value("name", "");
        const Json& value = property["value"];
        if (name == "TeamMask" && value.is_number()) {
          spawn.team_mask = value.get<int>();
        } else if (name == "Weight" && value.is_number()) {
          spawn.weight = value.get<float>();
        } else if (name == "PermittedCharacterProfiles" && value.is_string()) {
          spawn.characters = ParseCharacterList(value.get<std::string>());
        }
      }
    }
    return spawn;
  }

  // How a brush takes part in the map, from its name.
  struct BrushKind {
    bool drawn = true;
    bool solid = true;
    // Doesn't block sight (e.g. for helper bots that only push what they can see).
    bool see_through = false;
  };

  static std::optional<BrushKind> GetBrushKind(const std::string& name) {
    if (name == "Clip") {
      // Invisible walls. They block bots: ControlTS's only ceiling is a Clip brush. Pasu's
      // knockers push bots through Clip walls, so Clip doesn't block sight.
      return BrushKind{.drawn = false, .solid = true, .see_through = true};
    }
    if (name == "FullClip") {
      return BrushKind{.drawn = false, .solid = true};
    }
    if (name == "DefaultNoCollision") {
      return BrushKind{.drawn = true, .solid = false};
    }
    if (name == "WeaponClip") {
      // Only stops shots.
      return {};
    }
    return BrushKind{};
  }

  bool AddBrush(const Json& object, const std::string& mesh, MapBuilder* builder) {
    bool known = mesh == "Cube" || mesh == "Concave" || mesh == "Cylinder" || mesh == "Cone" ||
                 mesh == "Sphere";
    if (!known) {
      return false;
    }
    std::optional<BrushKind> kind = GetBrushKind(object.value("name", "Default"));
    if (!kind) {
      return true;
    }
    // Cones and spheres are only used as invisible walls in the converted maps.
    if (kind->drawn && (mesh == "Cone" || mesh == "Sphere")) {
      return false;
    }
    auto location = ParseVec3String(object["location"]);
    auto rotation = ParseVec3String(object["rotation"]);
    auto scale = ParseVec3String(object["scale"]);
    if (!location || !rotation || !scale) {
      return false;
    }
    glm::vec3 size = *scale * kBrushUnitSize;
    float roll = rotation->x;
    float pitch = rotation->y;
    float yaw = rotation->z;
    auto to_world_point = [&](const glm::vec3& local) {
      glm::vec3 unreal = *location + RotateUnreal(local * size, pitch, yaw, roll);
      return ToWorldPosition(unreal);
    };
    auto to_world_vector = [&](const glm::vec3& local) {
      return ToWorldPosition(RotateUnreal(local * size, pitch, yaw, roll));
    };

    // Cubes and Concave pieces fill the unit cube from their location. Round pieces are centred on
    // their location and rise from it: Aether's floor and ceiling are flat cylinders that only
    // line up with its round room that way.
    std::vector<LocalFace> faces;
    glm::vec3 local_center(0.5f);
    if (mesh == "Cube") {
      faces = GetCubeFaces();
    } else if (mesh == "Concave") {
      faces = GetConcaveFaces();
      // The solid is on the far side of the curve from the (1, 1) edge.
      local_center = glm::vec3(0, 0, 0.5f);
    } else if (mesh == "Cylinder") {
      faces = GetCylinderFaces();
      local_center = glm::vec3(0, 0, 0.5f);
    }
    if (kind->drawn) {
      glm::vec3 solid_center = to_world_point(local_center);
      for (const LocalFace& face : faces) {
        builder->AddFace(to_world_point(face.origin),
                         to_world_vector(face.u),
                         to_world_vector(face.v),
                         solid_center);
      }
    }
    if (kind->solid) {
      for (const LocalSolid& solid : GetLocalSolids(mesh)) {
        std::vector<std::array<glm::vec3, 3>> world_faces;
        for (const auto& f : solid.faces) {
          world_faces.push_back({to_world_point(f[0]), to_world_point(f[1]), to_world_point(f[2])});
        }
        builder->AddSolid(world_faces, to_world_point(solid.center), kind->see_through);
      }
    }
    return true;
  }

  // The player's spawn is the one only team 1 may use.
  glm::vec3 GuessPlayerForward(const std::vector<MapSpawnPoint>& spawns) {
    for (const MapSpawnPoint& spawn : spawns) {
      if (spawn.team_mask == 1) {
        return YawToForward(spawn.yaw_degrees);
      }
    }
    return glm::vec3(0, 1, 0);
  }

  const SceFile& sce_;
  float map_scale_;
};

// ---------- Reflex brush maps (Y up) ----------

glm::vec3 ReflexToWorldAxes(const glm::vec3& reflex) {
  return glm::vec3(reflex.x, reflex.z, reflex.y);
}

struct ReflexBrush {
  std::vector<glm::vec3> vertices;
  std::vector<std::vector<int>> faces;
};

struct ReflexEntity {
  std::string type;
  std::map<std::string, std::vector<std::string>> fields;
};

class ReflexMapReader {
 public:
  ReflexMapReader(const SceFile& sce, float map_scale) : sce_(sce), map_scale_(map_scale) {}

  MapConversion Read() {
    MapConversion result;
    if (!Parse(&result.error)) {
      return result;
    }
    std::vector<MapSpawnPoint> spawns;
    int ignored_entities = 0;
    for (const ReflexEntity& entity : entities_) {
      if (entity.type == "PlayerSpawn") {
        spawns.push_back(ToSpawn(entity));
      } else if (entity.type != "WorldSpawn") {
        ++ignored_entities;
      }
    }
    glm::vec3 forward_hint(0, 1, 0);
    for (const MapSpawnPoint& spawn : spawns) {
      if (spawn.team_mask == 1) {
        forward_hint = YawToForward(spawn.yaw_degrees);
        break;
      }
    }

    MapBuilder builder(Scale(), forward_hint);
    for (const MapSpawnPoint& spawn : spawns) {
      builder.AddSpawn(spawn);
    }
    int skipped_faces = 0;
    for (const ReflexBrush& brush : brushes_) {
      if (brush.vertices.empty()) {
        continue;
      }
      glm::vec3 center(0);
      for (const glm::vec3& v : brush.vertices) {
        center += v;
      }
      center = ToWorld(center / (float)brush.vertices.size());
      std::vector<std::array<glm::vec3, 3>> solid_faces;
      for (const std::vector<int>& face : brush.faces) {
        if (!AddFace(brush, face, center, &builder)) {
          ++skipped_faces;
        }
        if (face.size() >= 3 && std::all_of(face.begin(), face.end(), [&](int index) {
              return index >= 0 && index < (int)brush.vertices.size();
            })) {
          solid_faces.push_back({ToWorld(brush.vertices[face[0]]),
                                 ToWorld(brush.vertices[face[1]]),
                                 ToWorld(brush.vertices[face[2]])});
        }
      }
      builder.AddSolid(solid_faces, center);
    }
    if (skipped_faces > 0) {
      builder.AddNote(std::format("{} map face{} with a non-rectangular shape not drawn",
                                  skipped_faces,
                                  skipped_faces == 1 ? "" : "s"));
    }
    if (ignored_entities > 0) {
      builder.AddNote(std::format("{} map entit{} ignored", ignored_entities,
                                  ignored_entities == 1 ? "y" : "ies"));
    }
    result.map = builder.Finish();
    return result;
  }

 private:
  float Scale() const {
    return map_scale_ * kWorldUnitsPerUnrealUnit;
  }

  glm::vec3 ToWorld(const glm::vec3& reflex) const {
    return ReflexToWorldAxes(reflex) * Scale();
  }

  bool AddFace(const ReflexBrush& brush,
               const std::vector<int>& indices,
               const glm::vec3& solid_center,
               MapBuilder* builder) {
    if (indices.size() != 4) {
      return false;
    }
    glm::vec3 p[4];
    for (int i = 0; i < 4; ++i) {
      int index = indices[i];
      if (index < 0 || index >= (int)brush.vertices.size()) {
        return false;
      }
      p[i] = ToWorld(brush.vertices[index]);
    }
    glm::vec3 u = p[1] - p[0];
    glm::vec3 v = p[3] - p[0];
    // Must be a parallelogram: p0 + u + v == p2.
    float size = std::max(glm::length(u), glm::length(v));
    if (glm::length(p[0] + u + v - p[2]) > kParallelogramTolerance * std::max(size, 1.0f)) {
      return false;
    }
    builder->AddFace(p[0], u, v, solid_center);
    return true;
  }

  MapSpawnPoint ToSpawn(const ReflexEntity& entity) {
    MapSpawnPoint spawn;
    auto get_vec3 = [&](const std::string& name) -> glm::vec3 {
      auto it = entity.fields.find(name);
      if (it == entity.fields.end() || it->second.size() < 3) {
        return glm::vec3(0);
      }
      try {
        return glm::vec3(
            std::stof(it->second[0]), std::stof(it->second[1]), std::stof(it->second[2]));
      } catch (...) {
        return glm::vec3(0);
      }
    };
    auto get_bool = [&](const std::string& name, bool fallback) {
      auto it = entity.fields.find(name);
      if (it == entity.fields.end() || it->second.empty()) {
        return fallback;
      }
      return it->second[0] != "0";
    };
    spawn.position = ToWorld(get_vec3("position"));
    // Reflex angles are (yaw, pitch, roll).
    spawn.yaw_degrees = get_vec3("angles").x;
    bool team_a = get_bool("teamA", true);
    bool team_b = get_bool("teamB", true);
    spawn.team_mask = (team_a ? 1 : 0) | (team_b ? 2 : 0);
    spawn.weight = 1;
    return spawn;
  }

  bool Parse(std::string* error) {
    std::stringstream in(sce_.map_data);
    std::string line;
    enum class Block { kNone, kEntity, kBrushVertices, kBrushFaces, kBrushOther };
    Block block = Block::kNone;
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      size_t indent = line.find_first_not_of('\t');
      if (indent == std::string::npos) {
        continue;
      }
      std::stringstream tokens(line.substr(indent));
      std::vector<std::string> words;
      std::string word;
      while (tokens >> word) {
        words.push_back(word);
      }
      if (words.empty()) {
        continue;
      }
      if (indent <= 1) {
        if (words[0] == "entity") {
          entities_.emplace_back();
          block = Block::kEntity;
        } else if (words[0] == "brush") {
          brushes_.emplace_back();
          block = Block::kBrushOther;
        } else {
          block = Block::kNone;
        }
        continue;
      }
      if (block == Block::kEntity) {
        ReflexEntity& entity = entities_.back();
        if (words[0] == "type" && words.size() >= 2) {
          entity.type = words[1];
        } else if (words.size() >= 2) {
          // "<Type> <name> <values...>"
          entity.fields[words[1]] = std::vector<std::string>(words.begin() + 2, words.end());
        }
        continue;
      }
      if (block == Block::kBrushOther || block == Block::kBrushVertices ||
          block == Block::kBrushFaces) {
        if (indent == 2) {
          if (words[0] == "vertices") {
            block = Block::kBrushVertices;
          } else if (words[0] == "faces") {
            block = Block::kBrushFaces;
          } else {
            block = Block::kBrushOther;
          }
          continue;
        }
        ReflexBrush& brush = brushes_.back();
        try {
          if (block == Block::kBrushVertices && words.size() >= 3) {
            brush.vertices.emplace_back(
                std::stof(words[0]), std::stof(words[1]), std::stof(words[2]));
          } else if (block == Block::kBrushFaces && words.size() > 5) {
            // u offset, v offset, u scale, v scale, rotation, vertex indices..., material.
            std::vector<int> face;
            for (size_t i = 5; i < words.size(); ++i) {
              if (words[i].starts_with("0x") || !std::isdigit((unsigned char)words[i][0])) {
                break;
              }
              face.push_back(std::stoi(words[i]));
            }
            brush.faces.push_back(face);
          }
        } catch (...) {
          *error = "Unable to read map brush: " + line.substr(0, 80);
          return false;
        }
      }
    }
    return true;
  }

  const SceFile& sce_;
  float map_scale_;
  std::vector<ReflexBrush> brushes_;
  std::vector<ReflexEntity> entities_;
};

}  // namespace

std::string NormalizeCharacterName(const std::string& name) {
  size_t begin = name.find_first_not_of(" \t");
  if (begin == std::string::npos) {
    return "";
  }
  size_t end = name.find_last_not_of(" \t");
  std::string out = name.substr(begin, end - begin + 1);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return (char)std::tolower(c);
  });
  return out;
}

std::vector<std::string> ParseCharacterList(const std::string& text) {
  std::vector<std::string> names;
  std::string current;
  auto flush = [&] {
    std::string name = NormalizeCharacterName(current);
    if (!name.empty()) {
      names.push_back(std::move(name));
    }
    current.clear();
  };
  for (char c : text) {
    if (c == ';' || c == ',') {
      flush();
    } else {
      current += c;
    }
  }
  flush();
  return names;
}

glm::vec3 YawToForward(float yaw_degrees) {
  float a = glm::radians(yaw_degrees);
  return glm::vec3(std::sin(a), std::cos(a), 0);
}

glm::vec3 YawToRight(float yaw_degrees) {
  float a = glm::radians(yaw_degrees);
  return glm::vec3(std::cos(a), -std::sin(a), 0);
}

glm::vec3 UnrealToWorldAxes(const glm::vec3& unreal) {
  return glm::vec3(unreal.y, unreal.x, unreal.z);
}

glm::vec3 RotateUnreal(const glm::vec3& v, float pitch, float yaw, float roll) {
  // Unreal's FRotationMatrix. Rows are the rotated X, Y and Z axes.
  float sp = std::sin(glm::radians(pitch)), cp = std::cos(glm::radians(pitch));
  float sy = std::sin(glm::radians(yaw)), cy = std::cos(glm::radians(yaw));
  float sr = std::sin(glm::radians(roll)), cr = std::cos(glm::radians(roll));
  glm::vec3 x_axis(cp * cy, cp * sy, sp);
  glm::vec3 y_axis(sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp);
  glm::vec3 z_axis(-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp);
  return v.x * x_axis + v.y * y_axis + v.z * z_axis;
}

MapConversion ConvertMap(const SceFile& sce, float map_scale) {
  if (map_scale <= 0) {
    map_scale = 1;
  }
  switch (sce.map_format()) {
    case SceMapFormat::kJson:
      return JsonMapReader(sce, map_scale).Read();
    case SceMapFormat::kReflexBrushes:
      return ReflexMapReader(sce, map_scale).Read();
    case SceMapFormat::kNone:
      return {.map = {}, .error = "The scenario has no map data"};
    case SceMapFormat::kUnknown:
      break;
  }
  return {.map = {}, .error = "Unknown map format"};
}

}  // namespace aim::kovaaks
