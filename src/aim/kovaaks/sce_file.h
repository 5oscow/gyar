#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "glm/vec3.hpp"

// Reader for KovaaK's scenario files (.sce).
//
// A .sce file is a self contained text file. It starts with the scenario's own key=value settings,
// followed by every profile the scenario uses, each introduced by a "[Profile Type]" line (e.g.
// "[Bot Profile]", "[Character Profile]", "[Weapon Profile]") and identified by its Name= key. The
// file ends with a "[Map Data]" section holding the map, which is either a Reflex Arena style
// brush map ("reflex map version 8") or a JSON map.
//
// The reader is lossless: entries keep their order and duplicate keys, so nothing is dropped
// before the converter decides what it understands.
namespace aim::kovaaks {

class SceSection {
 public:
  SceSection() = default;
  explicit SceSection(std::string type) : type_(std::move(type)) {}

  // "Scenario" for the leading settings, otherwise the bracketed type, e.g. "Bot Profile".
  const std::string& type() const {
    return type_;
  }
  // The section's Name= value.
  std::string name() const;

  const std::vector<std::pair<std::string, std::string>>& entries() const {
    return entries_;
  }
  void Add(std::string key, std::string value) {
    entries_.emplace_back(std::move(key), std::move(value));
  }

  // First value for the key. Keys are matched exactly (KovaaK's keys are case sensitive).
  std::optional<std::string> Get(std::string_view key) const;
  // Every value for a key that appears more than once.
  std::vector<std::string> GetAll(std::string_view key) const;

  std::string GetString(std::string_view key, std::string_view fallback = "") const;
  std::optional<float> GetFloat(std::string_view key) const;
  float GetFloat(std::string_view key, float fallback) const;
  std::optional<bool> GetBool(std::string_view key) const;
  bool GetBool(std::string_view key, bool fallback) const;
  // Values separated by ';', e.g. "AddedBots=a.bot;a.bot;b.bot". Empty items are kept so
  // positional lists stay aligned (e.g. BotTeams lines up with AddedBots).
  std::vector<std::string> GetList(std::string_view key, char separator = ';') const;
  // Unreal vector text, e.g. "X=500.000 Y=0.000 Z=0.000".
  std::optional<glm::vec3> GetVec3(std::string_view key) const;

 private:
  std::string type_;
  std::vector<std::pair<std::string, std::string>> entries_;
};

enum class SceMapFormat {
  kNone,
  kReflexBrushes,
  kJson,
  kUnknown,
};

struct SceFile {
  // The scenario's own settings (Timelimit, ScorePerKill, AddedBots, ...).
  SceSection scenario;
  // Every profile in file order.
  std::vector<SceSection> profiles;
  // Raw text after "[Map Data]", unparsed.
  std::string map_data;
  // Lines that were skipped because they could not be read.
  std::vector<std::string> warnings;

  // The file name without ".sce", when loaded from a file. KovaaK's identifies a scenario by its
  // file name; the Name= setting can be stale (several Elite files say "Advanced").
  std::string file_name;

  std::string name() const {
    return file_name.empty() ? scenario.name() : file_name;
  }
  SceMapFormat map_format() const;

  // Finds a profile by type and name. Names are matched case insensitively and a trailing file
  // extension is ignored, because references like "knocker 2a.bot" name the profile
  // "Knocker 2a".
  const SceSection* FindProfile(std::string_view type, std::string_view name) const;
  std::vector<const SceSection*> ProfilesOfType(std::string_view type) const;

  // Resolves an AddedBots entry: "x.bot" is a Bot Profile, "x.rot" a Bot Rotation Profile (a
  // spawn slot that cycles through several bots).
  const SceSection* ResolveAddedBot(std::string_view reference) const;
};

struct SceParseResult {
  std::optional<SceFile> file;
  std::string error;
};

// Parses .sce text. Accepts a UTF-8 byte order mark, CRLF line endings and "//" comment lines.
// Unreadable lines become warnings; only a missing scenario Name= is an error.
SceParseResult ParseSce(std::string_view text);
SceParseResult LoadSce(const std::filesystem::path& path);

// KovaaK's stores line breaks in text values as "[nl]".
std::string DecodeSceText(std::string_view value);

// "Pasu Bot.bot" -> "Pasu Bot".
std::string StripProfileExtension(std::string_view reference);

}  // namespace aim::kovaaks
