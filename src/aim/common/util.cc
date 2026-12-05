#include "util.h"

#include <stdlib.h>

#include <cmath>

#include <string>

#include "absl/strings/ascii.h"
#include "aim/common/simple_types.h"
#include "aim/proto/common.pb.h"
#include "glm/ext/scalar_common.hpp"  // IWYU pragma: keep
#include "glm/vec2.hpp"               // IWYU pragma: keep
#include "glm/vec3.hpp"               // IWYU pragma: keep
#include "glm/vec4.hpp"               // IWYU pragma: keep
#include "imgui.h"

namespace aim {
namespace {

constexpr const int kMaxRgbValue = 255;

unsigned int HexStrToInt(const std::string& val) {
  unsigned int x;
  std::stringstream ss;
  ss << std::hex << val;
  ss >> x;
  return x;
}

}  // namespace

glm::vec3 ToVec3(const StoredVec3& v) {
  return glm::vec3(v.x(), v.y(), v.z());
}

glm::vec2 ToVec2(const StoredVec2& v) {
  return glm::vec2(v.x(), v.y());
}

StoredVec3 ToStoredVec3(float x, float y, float z) {
  StoredVec3 result;
  result.set_x(x);
  result.set_y(y);
  result.set_z(z);
  return result;
}

Rgb HexToRgb(std::string hex) {
  if (hex[0] == '#') {
    hex = hex.substr(1);
  }
  absl::AsciiStrToUpper(&hex);

  if (hex.length() != 6) {
    return Rgb();
  }
  Rgb v;
  v.r = HexStrToInt(hex.substr(0, 2));
  v.g = HexStrToInt(hex.substr(2, 2));
  v.b = HexStrToInt(hex.substr(4, 2));
  return v;
}

ImColor HexToImColor(std::string hex) {
  Rgb rgb = HexToRgb(hex);
  return ImColor(rgb.r, rgb.g, rgb.b);
}

std::string ToHexString(const StoredColor& c) {
  return ToHexString(ToStoredRgb(c));
}

std::string ToHexString(const StoredRgb& c) {
  int r = c.r();
  int g = c.g();
  int b = c.b();

  std::stringstream ss;
  ss << "#" << std::hex << std::setw(2) << std::setfill('0') << r << std::hex << std::setw(2)
     << std::setfill('0') << g << std::hex << std::setw(2) << std::setfill('0') << b;
  return ss.str();
}

StoredRgb ToStoredRgb(const StoredColor& c) {
  float mult = c.has_multiplier() ? c.multiplier() : 1.0f;

  int r = c.r();
  int g = c.g();
  int b = c.b();
  if (c.has_hex()) {
    auto v = HexToRgb(c.hex());
    r = v.r;
    g = v.g;
    b = v.b;
  }
  StoredRgb result;
  result.set_r(glm::clamp((int)(r * mult), 0, kMaxRgbValue));
  result.set_g(glm::clamp((int)(g * mult), 0, kMaxRgbValue));
  result.set_b(glm::clamp((int)(b * mult), 0, kMaxRgbValue));
  return result;
}

StoredRgb ToStoredRgb(i32 r, i32 g, i32 b) {
  StoredRgb result;
  result.set_r(r);
  result.set_g(g);
  result.set_b(b);
  return result;
}

StoredColor ToStoredColor(const std::string& hex) {
  StoredColor c;
  c.set_hex(hex);
  return c;
}

StoredColor ToStoredColor(i32 r, i32 g, i32 b) {
  StoredColor result;
  result.set_r(r);
  result.set_g(g);
  result.set_b(b);
  return result;
}

StoredColor ToStoredColor(float gray_value) {
  StoredColor result;
  int val = kMaxRgbValue * gray_value;
  result.set_r(val);
  result.set_g(val);
  result.set_b(val);
  return result;
}

ImU32 ToImCol32(const StoredRgb& c, uint8_t alpha) {
  return IM_COL32(c.r(), c.g(), c.b(), alpha);
}

ImU32 ToImCol32(const StoredColor& c) {
  int a = kMaxRgbValue;
  StoredRgb v = ToStoredRgb(c);
  return IM_COL32(v.r(), v.g(), v.b(), a);
}

glm::vec3 ToVec3(const StoredColor& c) {
  StoredRgb v = ToStoredRgb(c);
  return ToVec3(v);
}

glm::vec3 ToVec3(const StoredRgb& v) {
  return glm::vec3(
      (float)v.r() / kMaxRgbValue, (float)v.g() / kMaxRgbValue, (float)v.b() / kMaxRgbValue);
}

std::string MaybeIntToString(float value, int decimal_places) {
  // Use absl::StrFormat as it is indedendent of libc impl and locale which can
  // vary per machine.
  std::string s = absl::StrFormat("%.6f", value);
  size_t dot_pos = s.find('.');
  if (dot_pos == std::string::npos) {
    return s;
  }

  size_t decimals_start = dot_pos + 1;

  int last_non_zero = -1;
  for (size_t i = 0; i < decimal_places && (decimals_start + i) < s.size(); ++i) {
    bool keep = s[decimals_start + i] != '0';
    if (keep) {
      last_non_zero = i;
    }
  }

  if (last_non_zero < 0) {
    return s.substr(0, dot_pos);
  }
  return s.substr(0, decimals_start + last_non_zero + 1);
}

float FirstNonZero(float v1, float v2) {
  return v1 != 0 ? v1 : v2;
}

i32 FloatColorTo255(float value) {
  i32 result = 255 * value;
  if (result < 0) {
    return 0;
  }
  if (result > 255) {
    return 255;
  }
  return result;
}

StoredColor FloatToStoredColor(float r, float g, float b) {
  return ToStoredColor(FloatColorTo255(r), FloatColorTo255(g), FloatColorTo255(b));
}

StoredRgb FloatToStoredRgb(float r, float g, float b) {
  return ToStoredRgb(FloatToStoredColor(r, g, b));
}

namespace {

// sRGB <-> CIELAB (D65 white).
constexpr float kLabWhiteX = 0.95047f;
constexpr float kLabWhiteZ = 1.08883f;

float SrgbToLinear(float u) {
  u = glm::clamp(u, 0.0f, 1.0f);
  return u <= 0.04045f ? u / 12.92f : std::pow((u + 0.055f) / 1.055f, 2.4f);
}

float LinearToSrgb(float u) {
  u = glm::clamp(u, 0.0f, 1.0f);
  return u <= 0.0031308f ? u * 12.92f : 1.055f * std::pow(u, 1 / 2.4f) - 0.055f;
}

float LabF(float t) {
  return t > 0.008856f ? std::cbrt(t) : 7.787f * t + 16.0f / 116.0f;
}

float LabFInverse(float f) {
  float cubed = f * f * f;
  return cubed > 0.008856f ? cubed : (f - 16.0f / 116.0f) / 7.787f;
}

glm::vec3 SrgbToLab(const glm::vec3& c) {
  float r = SrgbToLinear(c.r);
  float g = SrgbToLinear(c.g);
  float b = SrgbToLinear(c.b);
  float fx = LabF((0.4124f * r + 0.3576f * g + 0.1805f * b) / kLabWhiteX);
  float fy = LabF(0.2126f * r + 0.7152f * g + 0.0722f * b);
  float fz = LabF((0.0193f * r + 0.1192f * g + 0.9505f * b) / kLabWhiteZ);
  return glm::vec3(116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz));
}

// Colours outside sRGB are clipped to it.
glm::vec3 LabToSrgb(const glm::vec3& lab) {
  float fy = (lab.x + 16) / 116;
  float x = LabFInverse(fy + lab.y / 500) * kLabWhiteX;
  float y = LabFInverse(fy);
  float z = LabFInverse(fy - lab.z / 200) * kLabWhiteZ;
  return glm::vec3(LinearToSrgb(3.2406f * x - 1.5372f * y - 0.4986f * z),
                   LinearToSrgb(-0.9689f * x + 1.8758f * y + 0.0415f * z),
                   LinearToSrgb(0.0557f * x - 0.2040f * y + 1.0570f * z));
}

}  // namespace

float ColorDifference(const glm::vec3& a, const glm::vec3& b) {
  glm::vec3 d = SrgbToLab(a) - SrgbToLab(b);
  return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
}

glm::vec3 DistinctGhostColor(const glm::vec3& target_color, const glm::vec3& ghost_color) {
  float difference = ColorDifference(target_color, ghost_color);
  if (difference >= kMinGhostColorDifference) {
    return ghost_color;
  }
  glm::vec3 target = SrgbToLab(target_color);
  glm::vec3 ghost = SrgbToLab(ghost_color);
  // Away from the target's lightness; when the two are as light as each other, toward the side
  // with more room.
  float away = std::abs(ghost.x - target.x) > 0.5f ? (ghost.x > target.x ? 1.0f : -1.0f)
                                                    : (target.x < 50 ? 1.0f : -1.0f);
  glm::vec3 best = ghost_color;
  float best_difference = difference;
  // Black comes out of the conversion a hair below 0, so start inside the range.
  float start = glm::clamp(ghost.x, 0.0f, 100.0f);
  // The ghost's own hue first. A saturated colour can run out of sRGB before it is light or dark
  // enough, so then less of it, and last a grey, which always gets there: its lightness can be at
  // least 50 from any target's.
  for (float saturation : {1.0f, 0.5f, 0.0f}) {
    for (float direction : {away, -away}) {
      for (int step = 0; step <= 200; ++step) {
        float lightness = start + direction * 0.5f * step;
        if (lightness < 0 || lightness > 100) {
          break;
        }
        glm::vec3 candidate =
            LabToSrgb(glm::vec3(lightness, ghost.y * saturation, ghost.z * saturation));
        float candidate_difference = ColorDifference(target_color, candidate);
        if (candidate_difference >= kMinGhostColorDifference) {
          return candidate;
        }
        if (candidate_difference > best_difference) {
          best = candidate;
          best_difference = candidate_difference;
        }
      }
    }
  }
  return best;
}

}  // namespace aim
