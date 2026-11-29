#include "crosshair_codes.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <unordered_map>
#include <vector>

#include "absl/strings/escaping.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "aim/common/util.h"

namespace aim {
namespace {

// Our plus and dot layers are sized from the crosshair size. These turn pixels (at the imported
// crosshair size) into layer units; see CrosshairRenderer::DrawLayerShape.
float PlusWidthUnits(float pixels) {
  return pixels / (0.22f * kImportedCrosshairSize);
}
float PlusLengthUnits(float pixels) {
  return pixels / (0.275f * kImportedCrosshairSize);
}

StoredColor RgbColor(int r, int g, int b) {
  return ToStoredColor(r, g, b);
}

std::string Trim(std::string_view s) {
  while (!s.empty() && std::isspace((unsigned char)s.front())) {
    s.remove_prefix(1);
  }
  while (!s.empty() && std::isspace((unsigned char)s.back())) {
    s.remove_suffix(1);
  }
  return std::string(s);
}

std::optional<float> ParseFloat(std::string_view s) {
  float value = 0;
  auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
  if (ec != std::errc() || ptr != s.data() + s.size()) {
    return {};
  }
  return value;
}

// A plus layer whose visible lines are `length` long and `thickness` wide, starting `offset` from
// the centre, with an outline `outline` pixels thick around them (all pixels at the imported
// size).
CrosshairLayer MakeLinesLayer(float horizontal_length,
                              float vertical_length,
                              float thickness,
                              float offset,
                              float outline,
                              float alpha,
                              const StoredColor& color,
                              bool t_style) {
  CrosshairLayer layer;
  layer.mutable_override_color()->CopyFrom(color);
  layer.mutable_override_outline_color()->CopyFrom(RgbColor(0, 0, 0));
  layer.set_alpha(std::clamp(alpha, 0.01f, 1.0f));
  PlusCrosshair* plus = layer.mutable_plus();
  // The outline is drawn inside the shape's size, so grow the shape to keep the lines as asked.
  float o = std::max(0.0f, outline);
  plus->set_thickness(PlusWidthUnits(thickness + 2 * o));
  float gap = offset > 0 ? std::max(0.0f, offset - o) : 0;
  float grow = offset > 0 ? 2 * o : o;
  plus->set_horizontal_size(horizontal_length > 0 ? PlusLengthUnits(horizontal_length + grow) : 0);
  plus->set_vertical_size(vertical_length > 0 ? PlusLengthUnits(vertical_length + grow) : 0);
  plus->set_horizontal_gap_size(PlusLengthUnits(gap));
  plus->set_vertical_gap_size(PlusLengthUnits(gap));
  if (o > 0) {
    plus->set_outline_thickness(o);
  }
  if (t_style) {
    plus->set_t_style(true);
  }
  return layer;
}

CrosshairLayer MakeSquareDotLayer(float size_px, float outline, float alpha, const StoredColor& color) {
  CrosshairLayer layer;
  layer.mutable_override_color()->CopyFrom(color);
  layer.mutable_override_outline_color()->CopyFrom(RgbColor(0, 0, 0));
  layer.set_alpha(std::clamp(alpha, 0.01f, 1.0f));
  // A dot's side is half the layer size.
  layer.set_scale(std::max(0.01f, 2 * size_px / kImportedCrosshairSize));
  layer.mutable_dot()->set_square(true);
  if (outline > 0) {
    layer.mutable_dot()->set_outline_thickness(outline);
  }
  return layer;
}

// ---------------------------------------------------------------------------------------------
// CS2 share codes: bytes written as a base 57 number, least significant character first. The
// first byte is a checksum of the rest and the second the layout version.

constexpr std::string_view kCs2Dictionary =
    "ABCDEFGHJKLMNOPQRSTUVWXYZabcdefhijkmnopqrstuvwxyz23456789";
constexpr int kLegacyBytes = 18;
constexpr int kLegacyChars = 25;
constexpr int kCs2Bytes = 32;
constexpr int kCs2Chars = 44;

std::optional<std::vector<uint8_t>> CharsToBytes(std::string_view chars,
                                                 int byte_count,
                                                 std::string* error) {
  std::vector<uint8_t> bytes(byte_count, 0);
  for (int i = (int)chars.size() - 1; i >= 0; --i) {
    size_t digit = kCs2Dictionary.find(chars[i]);
    if (digit == std::string_view::npos) {
      *error = std::format("\"{}\" can't appear in a CS2 crosshair code.", chars[i]);
      return {};
    }
    // bytes = bytes * 57 + digit, big endian.
    int carry = (int)digit;
    for (int b = byte_count - 1; b >= 0; --b) {
      int v = bytes[b] * (int)kCs2Dictionary.size() + carry;
      bytes[b] = (uint8_t)(v & 0xFF);
      carry = v >> 8;
    }
  }
  int sum = 0;
  for (int b = 1; b < byte_count; ++b) {
    sum += bytes[b];
  }
  if ((sum & 0xFF) != bytes[0]) {
    *error = "That CS2 code doesn't check out. Copy it again from the game.";
    return {};
  }
  return bytes;
}

std::string BytesToChars(std::vector<uint8_t> bytes, int char_count) {
  int sum = 0;
  for (size_t b = 1; b < bytes.size(); ++b) {
    sum += bytes[b];
  }
  bytes[0] = (uint8_t)(sum & 0xFF);
  std::string chars;
  for (int i = 0; i < char_count; ++i) {
    // bytes = bytes / 57; the remainder is the next (least significant) digit.
    int remainder = 0;
    for (size_t b = 0; b < bytes.size(); ++b) {
      int v = (remainder << 8) | bytes[b];
      bytes[b] = (uint8_t)(v / (int)kCs2Dictionary.size());
      remainder = v % (int)kCs2Dictionary.size();
    }
    chars.push_back(kCs2Dictionary[remainder]);
  }
  return chars;
}

}  // namespace

std::optional<Cs2CrosshairFields> DecodeCs2CrosshairFields(std::string_view code,
                                                           std::string* error) {
  std::string s = Trim(code);
  std::string_view view = s;
  Cs2CrosshairFields f;
  if (view.starts_with("CSGO") || view.starts_with("csgo")) {
    view.remove_prefix(4);
    std::string chars;
    for (char c : view) {
      if (c != '-') {
        chars.push_back(c);
      }
    }
    if ((int)chars.size() != kLegacyChars) {
      *error = "A CSGO- crosshair code has 25 characters after \"CSGO-\".";
      return {};
    }
    auto bytes = CharsToBytes(chars, kLegacyBytes, error);
    if (!bytes) {
      return {};
    }
    const auto& b = *bytes;
    f.version = b[1];
    if (f.version == 1) {
      f.gap = (int8_t)b[2] / 10.0f;
      f.outline_thickness = b[3] / 2.0f;
      f.red = b[4];
      f.green = b[5];
      f.blue = b[6];
      f.alpha = b[7];
      f.color_index = b[10] & 7;
      f.outline = (b[10] & 8) != 0;
      f.thickness = b[12] / 10.0f;
      f.center_dot = ((b[13] >> 4) & 1) != 0;
      f.alpha_enabled = ((b[13] >> 4) & 4) != 0;
      f.t_style = ((b[13] >> 4) & 8) != 0;
      f.style = (b[13] & 0xF) >> 1;
      f.length = b[14] / 10.0f;
      return f;
    }
    if (f.version == 3 || f.version == 4) {
      uint32_t bits = b[10] | (b[11] << 8) | (b[12] << 16) | ((uint32_t)b[13] << 24);
      f.style = b[2] & 0xF;
      f.center_dot = (b[2] & 0x40) != 0;
      f.t_style = (b[2] & 0x80) != 0;
      f.red = b[3];
      f.green = b[4];
      f.blue = b[5];
      f.alpha = b[6];
      f.gap = b[7];
      f.length = b[8];
      f.thickness = (float)((bits >> 23) & 0x1F);
      f.screen_height = std::max(240, b[14] | (b[15] << 8));
      if (f.version == 3) {
        f.outline = (b[2] & 0x20) != 0;
      } else {
        f.outline_mode = (b[13] >> 4) & 3;
        f.outline = f.outline_mode != 0;
      }
      return f;
    }
    *error = "This CS2 code's version isn't supported.";
    return {};
  }
  if (view.starts_with("CS") && (int)view.size() == 2 + kCs2Chars) {
    auto bytes = CharsToBytes(view.substr(2), kCs2Bytes, error);
    if (!bytes) {
      return {};
    }
    const auto& b = *bytes;
    if (b[1] != 1) {
      *error = "This CS2 code's version isn't supported.";
      return {};
    }
    f.version = 101;
    f.screen_height = std::max(240, b[2] | (b[3] << 8));
    f.style = std::min(b[4] & 0x1F, 9);
    f.center_dot = (b[4] & 0x40) != 0;
    f.t_style = (b[4] & 0x80) != 0;
    f.red = b[5];
    f.green = b[6];
    f.blue = b[7];
    f.alpha = b[8];
    f.outline_mode = std::min(b[13] >> 6, 2);
    f.outline = f.outline_mode != 0;
    f.thickness = (float)std::min(b[13] & 0x3F, 32);
    f.gap = (float)(int16_t)(b[14] | (b[15] << 8));
    f.length = b[16];
    return f;
  }
  *error = "That isn't a CS2 crosshair code.";
  return {};
}

std::string EncodeCs2CrosshairFields(const Cs2CrosshairFields& f) {
  auto u8 = [](float v) { return (uint8_t)std::clamp((int)std::lround(v), 0, 255); };
  if (f.version == 101) {
    std::vector<uint8_t> b(kCs2Bytes, 0);
    b[1] = 1;
    b[2] = f.screen_height & 0xFF;
    b[3] = (f.screen_height >> 8) & 0xFF;
    b[4] = (uint8_t)(std::clamp(f.style, 0, 9) | (f.center_dot ? 0x40 : 0) | (f.t_style ? 0x80 : 0));
    b[5] = u8(f.red);
    b[6] = u8(f.green);
    b[7] = u8(f.blue);
    b[8] = u8(f.alpha);
    b[13] = (uint8_t)(std::clamp((int)f.thickness, 0, 32) | (std::clamp(f.outline_mode, 0, 2) << 6));
    int gap = std::clamp((int)std::lround(f.gap), -3840, 3840);
    b[14] = gap & 0xFF;
    b[15] = (gap >> 8) & 0xFF;
    b[16] = u8(f.length);
    return "CS" + BytesToChars(b, kCs2Chars);
  }
  std::vector<uint8_t> b(kLegacyBytes, 0);
  b[1] = 1;
  b[2] = (uint8_t)(int8_t)std::lround(f.gap * 10);
  b[3] = (uint8_t)std::lround(f.outline_thickness * 2);
  b[4] = u8(f.red);
  b[5] = u8(f.green);
  b[6] = u8(f.blue);
  b[7] = u8(f.alpha);
  b[10] = (uint8_t)((f.color_index & 7) | (f.outline ? 8 : 0));
  b[12] = (uint8_t)std::lround(f.thickness * 10);
  b[13] = (uint8_t)(((f.style & 7) << 1) | ((f.center_dot ? 1 : 0) << 4) |
                    ((f.alpha_enabled ? 4 : 0) << 4) | ((f.t_style ? 8 : 0) << 4));
  b[14] = u8(f.length * 10);
  std::string chars = BytesToChars(b, kLegacyChars);
  std::string out = "CSGO";
  for (int i = 0; i < kLegacyChars; ++i) {
    if (i % 5 == 0) {
      out += '-';
    }
    out += chars[i];
  }
  return out;
}

std::optional<ImportedCrosshair> ImportCs2CrosshairCode(std::string_view code, std::string* error) {
  auto f = DecodeCs2CrosshairFields(code, error);
  if (!f) {
    return {};
  }
  ImportedCrosshair result;
  result.source = "CS2";
  StoredColor color = RgbColor(f->red, f->green, f->blue);
  float alpha = f->alpha / 255.0f;
  float thickness = 0;
  float length = 0;
  float gap = 0;
  if (f->version == 1) {
    switch (f->color_index) {
      case 0:
        color = RgbColor(250, 50, 50);
        break;
      case 1:
        color = RgbColor(50, 250, 50);
        break;
      case 2:
        color = RgbColor(250, 250, 50);
        break;
      case 3:
        color = RgbColor(50, 50, 250);
        break;
      case 4:
        color = RgbColor(50, 250, 250);
        break;
      default:
        break;
    }
    if (!f->alpha_enabled) {
      alpha = 1;
    }
    // Old CS units: 640x480 scaled to the screen height, so 2.25 pixels each at 1080p.
    constexpr float kScale = 1080.0f / 480.0f;
    thickness = std::max(1.0f, std::round(f->thickness * kScale));
    length = f->length * kScale;
    gap = std::max(0.0f, (4.0f + f->gap) * kScale * 0.5f);
  } else {
    // Pixels at the code's screen height, scaled to 1080p.
    float scale = 1080.0f / (float)std::max(240, f->screen_height);
    thickness = std::max(1.0f, f->thickness * scale);
    length = f->length * scale;
    gap = std::max(0.0f, f->gap * scale);
  }
  float outline = f->outline ? std::max(1.0f, f->version == 1 ? f->outline_thickness : 1.0f) : 0;
  if (length > 0) {
    result.crosshair.add_layers()->CopyFrom(
        MakeLinesLayer(length, length, thickness, gap, outline, alpha, color, f->t_style));
  }
  if (f->center_dot) {
    result.crosshair.add_layers()->CopyFrom(MakeSquareDotLayer(thickness, outline, alpha, color));
  }
  if (result.crosshair.layers_size() == 0) {
    *error = "That CS2 crosshair has nothing to draw.";
    return {};
  }
  result.notes = "CS2 sizes are converted approximately";
  bool dynamic = f->version == 1 ? (f->style != 4 && f->style != 1) : (f->style != 4 && f->style != 3 && f->style != 8);
  result.notes += dynamic ? "; the dynamic style is shown static." : ".";
  return result;
}

std::optional<ImportedCrosshair> ImportValorantCrosshairCode(std::string_view code,
                                                             std::string* error) {
  // "0;P;c;5;h;0;0l;4;..." : sections P (primary), A (aim down sights), S (sniper), each followed
  // by key;value pairs.
  std::vector<std::string> tokens = absl::StrSplit(Trim(code), ';', absl::SkipEmpty());
  std::unordered_map<std::string, std::string> primary;
  std::string section;
  bool any_section = false;
  for (size_t i = 0; i < tokens.size(); ++i) {
    const std::string& t = tokens[i];
    if (t == "P" || t == "A" || t == "S") {
      section = t;
      any_section = true;
      continue;
    }
    if (i == 0 && ParseFloat(t)) {
      continue;  // Profile number.
    }
    if (i + 1 >= tokens.size()) {
      break;
    }
    if (section == "P" || section.empty()) {
      primary[t] = tokens[i + 1];
    }
    ++i;
  }
  if (!any_section && primary.empty()) {
    *error = "That isn't a Valorant crosshair code.";
    return {};
  }
  auto get = [&](const char* key, float fallback) {
    auto it = primary.find(key);
    if (it == primary.end()) {
      return fallback;
    }
    return ParseFloat(it->second).value_or(fallback);
  };

  ImportedCrosshair result;
  result.source = "Valorant";
  static const std::array<const char*, 8> kColors = {
      "#FFFFFF", "#00FF00", "#7FFF00", "#DFFF00", "#FFFF00", "#00FFFF", "#FF00FF", "#FF0000"};
  int color_index = (int)get("c", 0);
  StoredColor color = ToStoredColor(std::string(kColors[0]));
  if (color_index >= 0 && color_index < (int)kColors.size()) {
    color = ToStoredColor(std::string(kColors[color_index]));
  }
  if (color_index == 8 && primary.contains("u")) {
    std::string hex = primary["u"];
    if (hex.size() >= 6) {
      color = ToStoredColor("#" + hex.substr(0, 6));
    }
  }
  bool outlines = get("h", 1) != 0;
  float outline = outlines ? get("t", 1) : 0;
  bool outline_faded = outlines && get("o", 0.5f) < 0.99f;

  // Outer lines first so inner lines and the dot draw over them.
  struct Lines {
    const char* prefix;
    float show, thickness, length, offset, alpha;
  };
  const Lines kLines[] = {{"1", 1, 2, 2, 10, 0.35f}, {"0", 1, 2, 6, 3, 0.8f}};
  for (const Lines& d : kLines) {
    std::string p = d.prefix;
    if (get((p + "b").c_str(), d.show) == 0) {
      continue;
    }
    float alpha = get((p + "a").c_str(), d.alpha);
    float thickness = get((p + "t").c_str(), d.thickness);
    float length = get((p + "l").c_str(), d.length);
    float vertical = get((p + "g").c_str(), 0) != 0 ? get((p + "v").c_str(), length) : length;
    float offset = get((p + "o").c_str(), d.offset);
    if (alpha <= 0 || thickness <= 0 || (length <= 0 && vertical <= 0)) {
      continue;
    }
    result.crosshair.add_layers()->CopyFrom(
        MakeLinesLayer(length, vertical, thickness, offset, outline, alpha, color, false));
  }
  if (get("d", 0) != 0) {
    float alpha = get("a", 1);
    float size = get("z", 2);
    if (alpha > 0 && size > 0) {
      result.crosshair.add_layers()->CopyFrom(MakeSquareDotLayer(size, outline, alpha, color));
    }
  }
  if (result.crosshair.layers_size() == 0) {
    *error = "That Valorant crosshair has nothing to draw.";
    return {};
  }
  std::vector<std::string> notes;
  if (outline_faded) {
    notes.push_back("outlines are drawn solid");
  }
  if (get("0f", 1) != 0 || get("0m", 0) != 0 || get("1f", 1) != 0 || get("1m", 0) != 0) {
    notes.push_back("movement and firing error are left out");
  }
  if (!notes.empty()) {
    result.notes = "Valorant: ";
    for (size_t i = 0; i < notes.size(); ++i) {
      result.notes += (i > 0 ? ", " : "") + notes[i];
    }
    result.notes += ".";
  }
  return result;
}

std::string ExportCrosshairCode(const Crosshair& crosshair, float crosshair_size) {
  std::string bytes;
  crosshair.SerializeToString(&bytes);
  return std::format("GYAR1-{}-{}", (int)std::lround(crosshair_size * 10),
                     absl::WebSafeBase64Escape(bytes));
}

std::optional<ImportedCrosshair> ImportGyarCrosshairCode(std::string_view code, std::string* error) {
  std::string s = Trim(code);
  std::string_view view = s;
  // FAF1- is the same format from FpsAimForge, which gyar was forked from.
  if (!absl::ConsumePrefix(&view, "GYAR1-") && !absl::ConsumePrefix(&view, "FAF1-")) {
    *error = "That isn't a gyar crosshair code.";
    return {};
  }
  size_t dash = view.find('-');
  if (dash == std::string_view::npos) {
    *error = "That gyar code is cut short.";
    return {};
  }
  auto size = ParseFloat(view.substr(0, dash));
  std::string bytes;
  if (!size || !absl::WebSafeBase64Unescape(view.substr(dash + 1), &bytes)) {
    *error = "That gyar code is damaged.";
    return {};
  }
  ImportedCrosshair result;
  result.source = "gyar";
  if (!result.crosshair.ParseFromString(bytes) || result.crosshair.layers_size() == 0) {
    *error = "That gyar code is damaged.";
    return {};
  }
  result.crosshair_size = *size / 10.0f;
  return result;
}

std::optional<ImportedCrosshair> ImportCrosshairCode(std::string_view code, std::string* error) {
  std::string s = Trim(code);
  if (s.empty()) {
    *error = "Paste a crosshair code first.";
    return {};
  }
  if (s.starts_with("GYAR1-") || s.starts_with("FAF1-")) {
    return ImportGyarCrosshairCode(s, error);
  }
  if (s.starts_with("CSGO") || s.starts_with("csgo") ||
      (s.starts_with("CS") && s.size() == 2 + 44)) {
    return ImportCs2CrosshairCode(s, error);
  }
  if (s.find(';') != std::string::npos) {
    return ImportValorantCrosshairCode(s, error);
  }
  *error = "Paste a Valorant, CS2 or gyar (GYAR1-...) crosshair code.";
  return {};
}

}  // namespace aim
