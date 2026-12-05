#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "aim/proto/scenario.pb.h"
#include "aim/proto/settings.pb.h"

// Sensitivity and field of view math, modelled on KovaaK's: a sensitivity scale turns the number
// a game shows into degrees turned per mouse count, and a FOV scale (FILM notation) turns the
// field of view number a game shows into the view actually drawn at the screen's aspect ratio.
namespace aim {

inline constexpr double kCmPerInch = 2.54;
inline constexpr double kDefaultFov = 103;
inline constexpr std::string_view kCmPer360ScaleName = "cm/360";
inline constexpr std::string_view kCustomYawScaleName = "Custom yaw";
inline constexpr std::string_view kDefaultFovScaleName = "Clamped Horizontal";

// Degrees turned for one mouse count at the given cm/360 and DPI.
double DegreesPerCountForCmPer360(double cm_per_360, double dpi);
// cm of mouse movement for a full turn when each count turns `degrees_per_count`.
double CmPer360ForDegreesPerCount(double degrees_per_count, double dpi);

// A formula in KovaaK's sensitivity scale syntax: numbers, + - * / ^ (power), parentheses and
// the variables Sens, FOV, DPI, Inches, Yaw and _pi (names ignore case).
class SensFormula {
 public:
  struct Vars {
    double sens = 0;
    double fov = kDefaultFov;
    double dpi = 800;
    double inches = 0;
    double yaw = 0;
  };

  // Returns nullptr and sets *error when the formula does not parse.
  static std::shared_ptr<const SensFormula> Parse(std::string_view text, std::string* error);

  virtual ~SensFormula() = default;
  virtual double Evaluate(const Vars& vars) const = 0;
  // Whether the formula reads the FOV variable.
  virtual bool UsesFov() const = 0;
};

// What a scale needs besides its own number.
struct SensContext {
  double dpi = 800;
  // The player's field of view number, for scales whose turn rate depends on it.
  double fov = kDefaultFov;
  // Degrees per count at sensitivity 1 for the custom yaw scale.
  double custom_yaw = 0;
};

// One entry of the scale list: a sensitivity scale, a FOV scale, or both (like KovaaK's
// FovSensConfig.json entries).
struct SensScale {
  std::string name;
  bool from_user_file = false;

  // Sensitivity part. Empty increment_text when the entry is a FOV scale only.
  std::string increment_text;
  std::string inches_text;
  std::shared_ptr<const SensFormula> increment;
  std::shared_ptr<const SensFormula> inches;

  // FOV part. Empty films when the entry is a sensitivity scale only.
  std::string films;
  float fov_slider_min = 0;
  float fov_slider_max = 0;

  bool has_sens() const {
    return increment != nullptr;
  }
  bool has_fov() const {
    return !films.empty();
  }
  bool sens_depends_on_fov() const {
    return increment != nullptr && increment->UsesFov();
  }

  // Degrees per count for the scale's number `sens`. Empty when the result is not a positive
  // finite number (or the entry has no sensitivity part).
  std::optional<double> DegreesPerCount(double sens, const SensContext& context) const;

  // The scale's number that turns `degrees_per_count`. Uses the scale's inverse formula when it
  // has one (as KovaaK's does) and otherwise solves numerically. Empty when no positive number
  // gives that turn rate.
  std::optional<double> SensForDegreesPerCount(double degrees_per_count,
                                               const SensContext& context) const;
};

class SensScales {
 public:
  // The built in scales.
  SensScales();

  // Adds the scales in a KovaaK's style JSON array (the FovSensConfigPersonal.json format):
  // [{"ScaleName": ..., "Sens": {"IncrementFormula": ..., "InchesFormula": ...},
  //   "FOV": {"FILMS": ..., "SliderMin": ..., "SliderMax": ...}}, ...].
  // An entry named like a built in scale replaces it. Returns the problems found (entries with
  // problems are skipped).
  std::vector<std::string> AddFromJson(std::string_view json);

  const SensScale* Find(std::string_view name) const;
  const std::vector<SensScale>& all() const {
    return scales_;
  }

  // The sensitivity scale named by the settings, falling back to cm/360.
  const SensScale& SensScaleFor(const SensitivitySettings& settings) const;
  // The FOV scale named, falling back to Clamped Horizontal.
  const SensScale& FovScaleFor(std::string_view name) const;

 private:
  std::vector<SensScale> scales_;
};

// The scales in use: the built in ones plus the user's sens_scales.json.
const SensScales& GetSensScales();
// Rereads <user data>/sens_scales.json. Returns the problems found.
std::vector<std::string> LoadUserSensScales(const std::filesystem::path& path);

// The angles of view actually drawn, in degrees.
struct FovView {
  double horizontal = 0;
  double vertical = 0;
};

// The view drawn for `fov` measured as the FILM notation `films` says ("hML", "vML", "dML",
// "4ML3", "16ML9", "16MF9", "16MI9", "16MS9", or any "<w>M<L|F|I|S><h>") on a screen of aspect
// ratio `aspect` (width / height). Empty for unknown notation or an out of range fov.
std::optional<FovView> ViewForFov(std::string_view films, double fov, double aspect);

// The number a game using `films` would need to show to draw `horizontal_degrees` across a
// screen of `aspect`.
std::optional<double> FovForHorizontal(std::string_view films,
                                       double horizontal_degrees,
                                       double aspect);

// The view a scenario is played at: its own field of view, or the player's (FovSettings) clamped
// to the room's fov_lock.
FovView GetEffectiveView(const Room& room, const FovSettings& settings, double aspect);

// The context for sensitivity scales given the current settings.
SensContext GetSensContext(const Settings& settings, double dpi);

// Radians turned per mouse count on each axis. y is negative when the vertical axis is inverted.
struct TurnRates {
  double x = 0;
  double y = 0;
};
TurnRates GetTurnRates(double cm_per_360, double dpi, const SensitivitySettings& settings);

// Degrees per count for `cm_per_360` (the settings' own or a scenario's): from the precise typed
// sensitivity (SensitivitySettings.value) when it still gives exactly that cm_per_360, otherwise
// from cm_per_360 itself.
double GetDegreesPerCount(const Settings& settings, float cm_per_360, double dpi);
TurnRates GetTurnRates(const Settings& settings, float cm_per_360, double dpi);

// The cm_per_360 saved for a turn rate (the same rounding everywhere, so the precise value can be
// matched to it).
float CmPer360ToSave(double degrees_per_count, double dpi);

// The vertical ratio the settings ask for (1 when unset).
double GetVerticalRatio(const SensitivitySettings& settings);

// Formats a sensitivity number the way it should be shown and typed: up to `max_decimals`
// decimals, trailing zeros dropped.
std::string FormatSens(double value, int max_decimals = 6);

}  // namespace aim
