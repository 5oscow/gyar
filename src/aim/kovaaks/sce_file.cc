#include "sce_file.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <sstream>

namespace aim::kovaaks {
namespace {

constexpr std::string_view kScenarioSectionType = "Scenario";
constexpr std::string_view kMapDataHeader = "[Map Data]";
constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";

std::string_view TrimView(std::string_view s) {
  while (!s.empty() && std::isspace((unsigned char)s.front())) {
    s.remove_prefix(1);
  }
  while (!s.empty() && std::isspace((unsigned char)s.back())) {
    s.remove_suffix(1);
  }
  return s;
}

std::string Lower(std::string_view s) {
  std::string result(s);
  std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) {
    return (char)std::tolower(c);
  });
  return result;
}

std::optional<float> ParseFloat(std::string_view s) {
  s = TrimView(s);
  if (s.empty()) {
    return {};
  }
  float value = 0;
  auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
  if (ec != std::errc() || ptr != s.data() + s.size()) {
    return {};
  }
  return value;
}

// Next line without its terminator. Handles \n and \r\n.
bool NextLine(std::string_view& text, std::string_view* line) {
  if (text.empty()) {
    return false;
  }
  size_t end = text.find('\n');
  std::string_view l = end == std::string_view::npos ? text : text.substr(0, end);
  text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
  if (!l.empty() && l.back() == '\r') {
    l.remove_suffix(1);
  }
  *line = l;
  return true;
}

std::optional<std::pair<std::string, std::string>> SplitMissingSeparatorBool(std::string_view line) {
  for (std::string_view value : {std::string_view("true"), std::string_view("false")}) {
    if (line.size() <= value.size() || !line.ends_with(value)) {
      continue;
    }
    std::string_view key = line.substr(0, line.size() - value.size());
    bool is_identifier = std::all_of(key.begin(), key.end(), [](unsigned char c) {
      return std::isalnum(c) || c == '_';
    });
    if (is_identifier) {
      return std::make_pair(std::string(key), std::string(value));
    }
  }
  return {};
}

}  // namespace

std::string SceSection::name() const {
  return GetString("Name");
}

std::optional<std::string> SceSection::Get(std::string_view key) const {
  for (const auto& [k, v] : entries_) {
    if (k == key) {
      return v;
    }
  }
  return {};
}

std::vector<std::string> SceSection::GetAll(std::string_view key) const {
  std::vector<std::string> values;
  for (const auto& [k, v] : entries_) {
    if (k == key) {
      values.push_back(v);
    }
  }
  return values;
}

std::string SceSection::GetString(std::string_view key, std::string_view fallback) const {
  auto value = Get(key);
  return value ? *value : std::string(fallback);
}

std::optional<float> SceSection::GetFloat(std::string_view key) const {
  auto value = Get(key);
  if (!value) {
    return {};
  }
  return ParseFloat(*value);
}

float SceSection::GetFloat(std::string_view key, float fallback) const {
  return GetFloat(key).value_or(fallback);
}

std::optional<bool> SceSection::GetBool(std::string_view key) const {
  auto value = Get(key);
  if (!value) {
    return {};
  }
  std::string v = Lower(TrimView(*value));
  if (v == "true" || v == "1") {
    return true;
  }
  if (v == "false" || v == "0") {
    return false;
  }
  return {};
}

bool SceSection::GetBool(std::string_view key, bool fallback) const {
  return GetBool(key).value_or(fallback);
}

std::vector<std::string> SceSection::GetList(std::string_view key, char separator) const {
  std::vector<std::string> items;
  auto value = Get(key);
  if (!value || value->empty()) {
    return items;
  }
  std::string_view rest = *value;
  while (true) {
    size_t pos = rest.find(separator);
    items.emplace_back(rest.substr(0, pos));
    if (pos == std::string_view::npos) {
      break;
    }
    rest.remove_prefix(pos + 1);
  }
  return items;
}

std::optional<glm::vec3> SceSection::GetVec3(std::string_view key) const {
  auto value = Get(key);
  if (!value) {
    return {};
  }
  glm::vec3 result(0);
  bool found[3] = {false, false, false};
  std::string_view rest = *value;
  while (!rest.empty()) {
    rest = TrimView(rest);
    if (rest.size() < 2 || rest[1] != '=') {
      return {};
    }
    char axis = (char)std::toupper((unsigned char)rest[0]);
    rest.remove_prefix(2);
    size_t end = rest.find(' ');
    auto number = ParseFloat(rest.substr(0, end));
    if (!number) {
      return {};
    }
    int index = axis == 'X' ? 0 : axis == 'Y' ? 1 : axis == 'Z' ? 2 : -1;
    if (index < 0) {
      return {};
    }
    result[index] = *number;
    found[index] = true;
    rest.remove_prefix(end == std::string_view::npos ? rest.size() : end);
  }
  if (!found[0] || !found[1] || !found[2]) {
    return {};
  }
  return result;
}

SceMapFormat SceFile::map_format() const {
  std::string_view data = TrimView(map_data);
  if (data.empty()) {
    return SceMapFormat::kNone;
  }
  if (data.front() == '{') {
    return SceMapFormat::kJson;
  }
  if (data.starts_with("reflex map version")) {
    return SceMapFormat::kReflexBrushes;
  }
  return SceMapFormat::kUnknown;
}

std::string StripProfileExtension(std::string_view reference) {
  reference = TrimView(reference);
  size_t dot = reference.rfind('.');
  if (dot != std::string_view::npos && dot > 0) {
    std::string_view ext = reference.substr(dot + 1);
    // Short ones like .bot and .rot, and ability ones like .abilmov and .abilmelee.
    bool looks_like_extension =
        !ext.empty() && (ext.size() <= 5 || ext.starts_with("abil")) &&
        std::all_of(ext.begin(), ext.end(), [](unsigned char c) { return std::isalpha(c); });
    if (looks_like_extension) {
      reference = reference.substr(0, dot);
    }
  }
  return std::string(reference);
}

const SceSection* SceFile::FindProfile(std::string_view type, std::string_view name) const {
  std::string wanted = Lower(StripProfileExtension(name));
  for (const SceSection& profile : profiles) {
    if (profile.type() == type && Lower(StripProfileExtension(profile.name())) == wanted) {
      return &profile;
    }
  }
  return nullptr;
}

std::vector<const SceSection*> SceFile::ProfilesOfType(std::string_view type) const {
  std::vector<const SceSection*> result;
  for (const SceSection& profile : profiles) {
    if (profile.type() == type) {
      result.push_back(&profile);
    }
  }
  return result;
}

const SceSection* SceFile::ResolveAddedBot(std::string_view reference) const {
  std::string lower = Lower(TrimView(reference));
  std::string_view type = lower.ends_with(".rot") ? "Bot Rotation Profile" : "Bot Profile";
  return FindProfile(type, reference);
}

SceParseResult ParseSce(std::string_view text) {
  SceParseResult result;
  if (text.starts_with(kUtf8Bom)) {
    text.remove_prefix(kUtf8Bom.size());
  }
  SceFile file;
  file.scenario = SceSection(std::string(kScenarioSectionType));
  SceSection* current = &file.scenario;

  std::string_view rest = text;
  std::string_view line;
  int line_number = 0;
  while (NextLine(rest, &line)) {
    ++line_number;
    std::string_view trimmed = TrimView(line);
    if (trimmed.empty()) {
      continue;
    }
    if (trimmed == kMapDataHeader) {
      file.map_data = std::string(rest);
      break;
    }
    if (trimmed.front() == '[' && trimmed.back() == ']') {
      file.profiles.emplace_back(std::string(trimmed.substr(1, trimmed.size() - 2)));
      current = &file.profiles.back();
      continue;
    }
    if (trimmed.starts_with("//")) {
      continue;
    }
    size_t eq = line.find('=');
    if (eq == std::string_view::npos) {
      // KovaaK's writes some booleans without the '=', e.g. "ADSResetsChargetrue".
      auto recovered = SplitMissingSeparatorBool(trimmed);
      if (recovered) {
        current->Add(std::move(recovered->first), std::move(recovered->second));
      } else {
        file.warnings.push_back("Line " + std::to_string(line_number) +
                                " ignored, not key=value: " + std::string(trimmed.substr(0, 80)));
      }
      continue;
    }
    current->Add(std::string(TrimView(line.substr(0, eq))), std::string(line.substr(eq + 1)));
  }

  if (file.scenario.name().empty()) {
    result.error = "Missing scenario Name=";
    return result;
  }
  result.file = std::move(file);
  return result;
}

SceParseResult LoadSce(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    SceParseResult result;
    result.error = "Unable to open " + path.string();
    return result;
  }
  std::stringstream buffer;
  buffer << in.rdbuf();
  SceParseResult result = ParseSce(buffer.str());
  if (result.file) {
    result.file->file_name = path.stem().string();
  }
  return result;
}

std::string DecodeSceText(std::string_view value) {
  std::string result;
  result.reserve(value.size());
  constexpr std::string_view kNewline = "[nl]";
  while (!value.empty()) {
    if (value.starts_with(kNewline)) {
      result += '\n';
      value.remove_prefix(kNewline.size());
    } else {
      result += value.front();
      value.remove_prefix(1);
    }
  }
  return result;
}

}  // namespace aim::kovaaks
