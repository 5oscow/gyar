#include "aim/core/sensitivity.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <mutex>
#include <numbers>

#include "aim/common/files.h"
#include "aim/common/log.h"
#include "nlohmann/json.h"

namespace aim {
namespace {

constexpr double kPi = std::numbers::pi;

double ToRadians(double degrees) {
  return degrees * kPi / 180.0;
}

double ToDegrees(double radians) {
  return radians * 180.0 / kPi;
}

bool IsPositiveFinite(double v) {
  return std::isfinite(v) && v > 0;
}

std::string Lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) {
    c = (char)std::tolower((unsigned char)c);
  }
  return out;
}

// --- Formulas ---------------------------------------------------------------------------------

enum class Var { kSens, kFov, kDpi, kInches, kYaw };

struct Node {
  enum Kind { kNumber, kVariable, kNegate, kAdd, kSubtract, kMultiply, kDivide, kPower };
  Kind kind = kNumber;
  double number = 0;
  Var var = Var::kSens;
  std::unique_ptr<Node> a;
  std::unique_ptr<Node> b;

  double Eval(const SensFormula::Vars& v) const {
    switch (kind) {
      case kNumber:
        return number;
      case kVariable:
        switch (var) {
          case Var::kSens:
            return v.sens;
          case Var::kFov:
            return v.fov;
          case Var::kDpi:
            return v.dpi;
          case Var::kInches:
            return v.inches;
          case Var::kYaw:
            return v.yaw;
        }
        return 0;
      case kNegate:
        return -a->Eval(v);
      case kAdd:
        return a->Eval(v) + b->Eval(v);
      case kSubtract:
        return a->Eval(v) - b->Eval(v);
      case kMultiply:
        return a->Eval(v) * b->Eval(v);
      case kDivide:
        return a->Eval(v) / b->Eval(v);
      case kPower:
        return std::pow(a->Eval(v), b->Eval(v));
    }
    return 0;
  }

  bool Uses(Var which) const {
    if (kind == kVariable) {
      return var == which;
    }
    return (a && a->Uses(which)) || (b && b->Uses(which));
  }
};

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  std::unique_ptr<Node> ParseAll(std::string* error) {
    auto node = ParseSum();
    SkipSpace();
    if (node != nullptr && pos_ < text_.size()) {
      Fail(std::format("unexpected \"{}\"", text_.substr(pos_, 1)));
    }
    if (!error_.empty()) {
      *error = error_;
      return nullptr;
    }
    return node;
  }

 private:
  void Fail(const std::string& message) {
    if (error_.empty()) {
      error_ = std::format("{} at character {}", message, pos_ + 1);
    }
  }

  void SkipSpace() {
    while (pos_ < text_.size() && std::isspace((unsigned char)text_[pos_])) {
      ++pos_;
    }
  }

  bool Accept(char c) {
    SkipSpace();
    if (pos_ < text_.size() && text_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }

  static std::unique_ptr<Node> Binary(Node::Kind kind,
                                      std::unique_ptr<Node> a,
                                      std::unique_ptr<Node> b) {
    auto n = std::make_unique<Node>();
    n->kind = kind;
    n->a = std::move(a);
    n->b = std::move(b);
    return n;
  }

  // sum := product (('+' | '-') product)*
  std::unique_ptr<Node> ParseSum() {
    auto left = ParseProduct();
    while (left != nullptr) {
      if (Accept('+')) {
        auto right = ParseProduct();
        if (right == nullptr) return nullptr;
        left = Binary(Node::kAdd, std::move(left), std::move(right));
      } else if (Accept('-')) {
        auto right = ParseProduct();
        if (right == nullptr) return nullptr;
        left = Binary(Node::kSubtract, std::move(left), std::move(right));
      } else {
        break;
      }
    }
    return left;
  }

  // product := unary (('*' | '/') unary)*
  std::unique_ptr<Node> ParseProduct() {
    auto left = ParseUnary();
    while (left != nullptr) {
      if (Accept('*')) {
        auto right = ParseUnary();
        if (right == nullptr) return nullptr;
        left = Binary(Node::kMultiply, std::move(left), std::move(right));
      } else if (Accept('/')) {
        auto right = ParseUnary();
        if (right == nullptr) return nullptr;
        left = Binary(Node::kDivide, std::move(left), std::move(right));
      } else {
        break;
      }
    }
    return left;
  }

  // unary := ('-' | '+') unary | power
  std::unique_ptr<Node> ParseUnary() {
    if (Accept('-')) {
      auto inner = ParseUnary();
      if (inner == nullptr) return nullptr;
      auto n = std::make_unique<Node>();
      n->kind = Node::kNegate;
      n->a = std::move(inner);
      return n;
    }
    if (Accept('+')) {
      return ParseUnary();
    }
    return ParsePower();
  }

  // power := primary ('^' unary)?   (right associative, so 2^3^2 = 2^9 and 2^-1 = 0.5)
  std::unique_ptr<Node> ParsePower() {
    auto base = ParsePrimary();
    if (base != nullptr && Accept('^')) {
      auto exponent = ParseUnary();
      if (exponent == nullptr) return nullptr;
      return Binary(Node::kPower, std::move(base), std::move(exponent));
    }
    return base;
  }

  std::unique_ptr<Node> ParsePrimary() {
    SkipSpace();
    if (pos_ >= text_.size()) {
      Fail("formula ends early");
      return nullptr;
    }
    char c = text_[pos_];
    if (c == '(') {
      ++pos_;
      auto inner = ParseSum();
      if (inner == nullptr) return nullptr;
      if (!Accept(')')) {
        Fail("missing \")\"");
        return nullptr;
      }
      return inner;
    }
    if (std::isdigit((unsigned char)c) || c == '.') {
      size_t start = pos_;
      while (pos_ < text_.size() &&
             (std::isdigit((unsigned char)text_[pos_]) || text_[pos_] == '.')) {
        ++pos_;
      }
      // Exponent part, like 1e-3.
      if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
        size_t save = pos_;
        ++pos_;
        if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) {
          ++pos_;
        }
        if (pos_ < text_.size() && std::isdigit((unsigned char)text_[pos_])) {
          while (pos_ < text_.size() && std::isdigit((unsigned char)text_[pos_])) {
            ++pos_;
          }
        } else {
          pos_ = save;
        }
      }
      std::string number(text_.substr(start, pos_ - start));
      char* end = nullptr;
      double value = std::strtod(number.c_str(), &end);
      if (end != number.c_str() + number.size()) {
        Fail(std::format("bad number \"{}\"", number));
        return nullptr;
      }
      auto n = std::make_unique<Node>();
      n->kind = Node::kNumber;
      n->number = value;
      return n;
    }
    if (std::isalpha((unsigned char)c) || c == '_') {
      size_t start = pos_;
      while (pos_ < text_.size() &&
             (std::isalnum((unsigned char)text_[pos_]) || text_[pos_] == '_')) {
        ++pos_;
      }
      std::string name = Lower(text_.substr(start, pos_ - start));
      auto n = std::make_unique<Node>();
      if (name == "_pi" || name == "pi") {
        n->kind = Node::kNumber;
        n->number = kPi;
        return n;
      }
      n->kind = Node::kVariable;
      if (name == "sens") {
        n->var = Var::kSens;
      } else if (name == "fov") {
        n->var = Var::kFov;
      } else if (name == "dpi") {
        n->var = Var::kDpi;
      } else if (name == "inches") {
        n->var = Var::kInches;
      } else if (name == "yaw") {
        n->var = Var::kYaw;
      } else {
        pos_ = start;
        Fail(std::format("unknown name \"{}\"", text_.substr(start, name.size())));
        return nullptr;
      }
      return n;
    }
    Fail(std::format("unexpected \"{}\"", text_.substr(pos_, 1)));
    return nullptr;
  }

  std::string_view text_;
  size_t pos_ = 0;
  std::string error_;
};

class TreeFormula : public SensFormula {
 public:
  explicit TreeFormula(std::unique_ptr<Node> root) : root_(std::move(root)) {}

  double Evaluate(const Vars& vars) const override {
    return root_->Eval(vars);
  }

  bool UsesFov() const override {
    return root_->Uses(Var::kFov);
  }

 private:
  std::unique_ptr<Node> root_;
};

// --- Built in scales --------------------------------------------------------------------------

struct BuiltIn {
  const char* name;
  const char* increment;  // nullptr: FOV scale only
  const char* inches;     // nullptr: no inverse formula
  const char* films;      // nullptr: sensitivity scale only
  float fov_min;
  float fov_max;
};

// KovaaK's scale list (FovSensConfig.json, 2026), same names, formulas and FOV notation, in the
// same order. Then gyar's own additions.
constexpr BuiltIn kBuiltIns[] = {
    {"Quake/Source", "Sens * 0.022", "360 / (Inches * 0.022 * DPI)", "4ML3", 60, 140},
    {"Quake Champions", "Sens * 0.022", "360 / (Inches * 0.022 * DPI)", "16ML9", 60, 140},
    {"Overwatch", "Sens * 0.0066", "360 / (Inches * 0.0066 * DPI)", "16MF9", 80, 103},
    {"Valorant", "Sens * 0.06996", "360 / (Inches * 0.06996 * DPI)", "16MS9", 103, 103},
    {"Apex Legends", "Sens * 0.022", "360 / (Inches * 0.022 * DPI)", "4ML3", 60, 140},
    {"Fortnite", "Sens * 0.005555", "360 / (Inches * 0.005555 * DPI)", "16ML9", 80, 80},
    {"Fortnite Legacy", nullptr, nullptr, "16MI9", 80, 80},
    {"Splitgate",
     "Sens * 0.104156 * FOV * 0.001",
     "360 / (Inches * 0.104156 * FOV * 0.001 * DPI)",
     "16ML9",
     60,
     140},
    {"Counter-Strike", "Sens * 0.022", "360 / (Inches * 0.022 * DPI)", "4ML3", 90, 90},
    {"Call of Duty", "Sens * 0.0066", "360 / (Inches * 0.0066 * DPI)", "16MF9", 80, 103},
    {"Rainbow 6: Siege", "Sens * 0.018 / _pi", "360 / (Inches * 0.018 / _pi * DPI)", "vML", 60, 115},
    {"Diabotical", "Sens / 60", "360 / (Inches / 60 * DPI)", "vML", 60, 115},
    {"Destiny 2", "Sens * 0.0066", "360 / (Inches * 0.0066 * DPI)", "16MF9", 80, 103},
    {"Battlefield V/1/Hardline",
     "(Sens * 0.0034377486) + 0.011459162",
     "(360 - 0.011459162 * DPI * Inches) / (DPI * Inches * 0.0034377486)",
     "16ML9",
     60,
     140},
    {"Paladins",
     "Sens * 0.091176 * FOV * 0.001",
     "360 / (Inches * 0.091176 * FOV * 0.001 * DPI)",
     "16ML9",
     60,
     140},
    {"Halo", "Sens * 0.022222", "360 / (Inches * 0.022222 * DPI)", "16ML9", 60, 140},
    {"Rust", "Sens * 0.1125", "360 / (Inches * 0.1125 * DPI)", "16ML9", 60, 140},
    {"Reflex Arena", "Sens * 0.018 / _pi", "360 / (Inches * 0.018 / _pi * DPI)", "4ML3", 60, 140},
    {"Batallion", "Sens * 0.017501", "360 / (Inches * 0.017501 * DPI)", "hML", 60, 140},
    {"UE4", "Sens * 0.07", "360 / (Inches * 0.07 * DPI)", "hML", 60, 140},
    {"PUBG", "0.00005555 * 10 ^ (Sens / 50) * FOV", nullptr, "16ML9", 60, 140},
    {"Hunt: Showdown",
     "Sens * 0.0429718162181364",
     "360 / (Inches * 0.0429718162181364 * DPI)",
     nullptr,
     0,
     0},
    {"Gundam Evolution",
     "Sens * 0.0003888500001",
     "360 / (Inches * 0.0003888500001 * DPI)",
     nullptr,
     0,
     0},
    {"The FINALS", "Sens * 0.001", "360 / (Inches * 0.001 * DPI)", "vML", 45, 100},
    {"Roblox", "Sens * 1.01061008", "360 / (Inches * 1.01061008 * DPI)", nullptr, 0, 0},
    {"Roblox Arsenal", "Sens * 0.375", "360 / (Inches * 0.375 * DPI)", nullptr, 0, 0},
    {"Marvel Rivals", "Sens * 0.0175", "360 / (Inches * 0.0175 * DPI)", nullptr, 0, 0},
    {"Deadlock", "Sens * 0.044", "360 / (Inches * 0.044 * DPI)", nullptr, 0, 0},
    {"CSGO", "Sens * 0.022", "360 / (Inches * 0.022 * DPI)", "4ML3", 90, 90},
    {"Fragpunk", "Sens * 0.05555", "360 / (Inches * 0.05555 * DPI)", "16ML9", 70, 125},
    {"GTA 5",
     "Sens * 0.005446 + 0.032809",
     "(360 - 0.032809* DPI * Inches) / (DPI * Inches * 0.005446 )",
     nullptr,
     0,
     0},
    {"Strinova", "Sens * 0.01388194363", "360 / (Inches * 0.01388194363 * DPI)", nullptr, 0, 0},
    {"Delta Force", "Sens * 0.03", "360 / (Inches * 0.03 * DPI)", "16ML9", 60, 140},
    {"Battlefield 6",
     "(Sens * 0.0017362342283) + 0.002314981532",
     "(360 - 0.002314981532* DPI * Inches) / (DPI * Inches * 0.0017362342283)",
     "16ML9",
     85,
     120},
    {"counts/360", "360 / Sens", "(Inches * DPI)", nullptr, 0, 0},
    {"cm/360", "2.54 * 360 / (Sens * DPI)", nullptr, nullptr, 0, 0},
    {"in/360", "360 / (Sens * DPI)", nullptr, nullptr, 0, 0},
    {"Horizontal (16:9)", nullptr, nullptr, "16ML9", 60, 140},
    {"Horizontal (4:3)", nullptr, nullptr, "4ML3", 60, 140},
    {"Vertical (1:1)", nullptr, nullptr, "vML", 60, 115},
    {"Clamped Horizontal", nullptr, nullptr, "hML", 60, 140},
    // gyar: any game whose degrees per count at sensitivity 1 ("yaw") you know.
    {"Custom yaw", "Sens * Yaw", "360 / (Inches * Yaw * DPI)", nullptr, 0, 0},
    // gyar: Minecraft Java. Sens is the percentage the game shows (its slider value * 200). The
    // game turns (value * 0.6f + 0.2f)^3 * 8 * 0.15f degrees per count (MouseHandler.turnPlayer
    // and Entity.turn); the constants are those floats exactly. Its FOV is vertical, 30-110
    // ("Quake Pro" is 110).
    {"Minecraft",
     "((Sens / 200) * 0.6000000238418579 + 0.20000000298023224) ^ 3 * 8 * 0.15000000596046448",
     "((360 / (Inches * DPI) / (8 * 0.15000000596046448)) ^ (1 / 3) - 0.20000000298023224) / "
     "0.6000000238418579 * 200",
     "vML",
     30,
     110},
};

std::optional<SensScale> MakeScale(const std::string& name,
                                   const std::string& increment,
                                   const std::string& inches,
                                   const std::string& films,
                                   float fov_min,
                                   float fov_max,
                                   std::vector<std::string>* problems) {
  SensScale scale;
  scale.name = name;
  if (!increment.empty()) {
    std::string error;
    scale.increment = SensFormula::Parse(increment, &error);
    if (scale.increment == nullptr) {
      problems->push_back(std::format("{}: IncrementFormula: {}", name, error));
      return {};
    }
    scale.increment_text = increment;
    if (!inches.empty()) {
      scale.inches = SensFormula::Parse(inches, &error);
      if (scale.inches == nullptr) {
        problems->push_back(std::format("{}: InchesFormula: {}", name, error));
        return {};
      }
      scale.inches_text = inches;
    }
  }
  if (!films.empty()) {
    if (!ViewForFov(films, 90, 16.0 / 9.0).has_value()) {
      problems->push_back(std::format("{}: unknown FILMS notation \"{}\"", name, films));
      return {};
    }
    scale.films = films;
    scale.fov_slider_min = fov_min;
    scale.fov_slider_max = fov_max;
  }
  if (!scale.has_sens() && !scale.has_fov()) {
    problems->push_back(std::format("{}: has neither a Sens nor a FOV part", name));
    return {};
  }
  return scale;
}

std::mutex g_scales_mutex;
std::shared_ptr<const SensScales> g_scales;

}  // namespace

std::shared_ptr<const SensFormula> SensFormula::Parse(std::string_view text, std::string* error) {
  Parser parser(text);
  std::string parse_error;
  auto root = parser.ParseAll(&parse_error);
  if (root == nullptr) {
    if (error != nullptr) {
      *error = parse_error.empty() ? "empty formula" : parse_error;
    }
    return nullptr;
  }
  return std::make_shared<TreeFormula>(std::move(root));
}

double DegreesPerCountForCmPer360(double cm_per_360, double dpi) {
  // A full turn takes cm_per_360 / 2.54 inches, which is that many inches times DPI counts.
  return 360.0 / (cm_per_360 / kCmPerInch * dpi);
}

double CmPer360ForDegreesPerCount(double degrees_per_count, double dpi) {
  return 360.0 * kCmPerInch / (degrees_per_count * dpi);
}

std::optional<double> SensScale::DegreesPerCount(double sens, const SensContext& context) const {
  if (increment == nullptr) {
    return {};
  }
  SensFormula::Vars vars;
  vars.sens = sens;
  vars.fov = context.fov;
  vars.dpi = context.dpi;
  vars.yaw = context.custom_yaw;
  double result = increment->Evaluate(vars);
  if (!IsPositiveFinite(result)) {
    return {};
  }
  return result;
}

std::optional<double> SensScale::SensForDegreesPerCount(double degrees_per_count,
                                                        const SensContext& context) const {
  if (increment == nullptr || !IsPositiveFinite(degrees_per_count) ||
      !IsPositiveFinite(context.dpi)) {
    return {};
  }
  if (inches != nullptr) {
    SensFormula::Vars vars;
    vars.inches = 360.0 / (degrees_per_count * context.dpi);
    vars.fov = context.fov;
    vars.dpi = context.dpi;
    vars.yaw = context.custom_yaw;
    double sens = inches->Evaluate(vars);
    if (IsPositiveFinite(sens)) {
      return sens;
    }
    return {};
  }

  // No inverse formula: every scale turns faster or slower the higher its number goes, so find
  // two numbers whose turn rates straddle the target and bisect between them (in log space, since
  // scale numbers span many orders of magnitude).
  auto turn = [&](double log_sens) -> std::optional<double> {
    return DegreesPerCount(std::exp(log_sens), context);
  };
  constexpr double kLogMin = -40;  // about 4e-18
  constexpr double kLogMax = 40;   // about 2e17
  constexpr int kSamples = 800;
  std::optional<double> lo;
  std::optional<double> hi;
  double prev_x = kLogMin;
  std::optional<double> prev_y = turn(prev_x);
  for (int i = 1; i <= kSamples && !lo.has_value(); ++i) {
    double x = kLogMin + (kLogMax - kLogMin) * i / kSamples;
    std::optional<double> y = turn(x);
    if (prev_y.has_value() && y.has_value()) {
      double a = *prev_y - degrees_per_count;
      double b = *y - degrees_per_count;
      if (a == 0) {
        return std::exp(prev_x);
      }
      if (b == 0) {
        return std::exp(x);
      }
      if ((a < 0) != (b < 0)) {
        lo = prev_x;
        hi = x;
      }
    }
    prev_x = x;
    prev_y = y;
  }
  if (!lo.has_value()) {
    return {};
  }
  double a = *lo;
  double b = *hi;
  double fa = *turn(a) - degrees_per_count;
  for (int i = 0; i < 200 && a != b; ++i) {
    double mid = 0.5 * (a + b);
    if (mid == a || mid == b) {
      break;
    }
    std::optional<double> fm = turn(mid);
    if (!fm.has_value()) {
      return {};
    }
    double m = *fm - degrees_per_count;
    if (m == 0) {
      return std::exp(mid);
    }
    if ((m < 0) == (fa < 0)) {
      a = mid;
      fa = m;
    } else {
      b = mid;
    }
  }
  return std::exp(0.5 * (a + b));
}

SensScales::SensScales() {
  std::vector<std::string> problems;
  for (const BuiltIn& b : kBuiltIns) {
    auto scale = MakeScale(b.name,
                           b.increment ? b.increment : "",
                           b.inches ? b.inches : "",
                           b.films ? b.films : "",
                           b.fov_min,
                           b.fov_max,
                           &problems);
    if (scale.has_value()) {
      scales_.push_back(std::move(*scale));
    }
  }
  for (const std::string& problem : problems) {
    Logger::get()->error("Built in sensitivity scale: {}", problem);
  }
}

std::vector<std::string> SensScales::AddFromJson(std::string_view json) {
  std::vector<std::string> problems;
  nlohmann::json root = nlohmann::json::parse(json, nullptr, /*allow_exceptions=*/false);
  if (root.is_discarded()) {
    problems.push_back("not valid JSON");
    return problems;
  }
  if (root.is_object()) {
    // A single entry.
    root = nlohmann::json::array({root});
  }
  if (!root.is_array()) {
    problems.push_back("expected a JSON array of scales");
    return problems;
  }
  auto get_string = [](const nlohmann::json& obj, const char* key) -> std::string {
    auto it = obj.find(key);
    if (it == obj.end()) {
      return "";
    }
    if (it->is_string()) {
      return it->get<std::string>();
    }
    if (it->is_number()) {
      return std::format("{}", it->get<double>());
    }
    return "";
  };
  auto get_number = [](const nlohmann::json& obj, const char* key, float fallback) -> float {
    auto it = obj.find(key);
    if (it == obj.end()) {
      return fallback;
    }
    if (it->is_number()) {
      return it->get<float>();
    }
    if (it->is_string()) {
      char* end = nullptr;
      std::string s = it->get<std::string>();
      float v = std::strtof(s.c_str(), &end);
      return end != s.c_str() ? v : fallback;
    }
    return fallback;
  };
  int index = 0;
  for (const nlohmann::json& entry : root) {
    ++index;
    if (!entry.is_object()) {
      problems.push_back(std::format("entry {} is not an object", index));
      continue;
    }
    std::string name = get_string(entry, "ScaleName");
    if (name.empty()) {
      problems.push_back(std::format("entry {} has no ScaleName", index));
      continue;
    }
    std::string increment;
    std::string inches;
    auto sens = entry.find("Sens");
    if (sens != entry.end() && sens->is_object()) {
      increment = get_string(*sens, "IncrementFormula");
      inches = get_string(*sens, "InchesFormula");
      if (increment.empty()) {
        problems.push_back(std::format("{}: Sens has no IncrementFormula", name));
        continue;
      }
    }
    std::string films;
    float fov_min = 0;
    float fov_max = 0;
    auto fov = entry.find("FOV");
    if (fov != entry.end() && fov->is_object()) {
      films = get_string(*fov, "FILMS");
      fov_min = get_number(*fov, "SliderMin", 60);
      fov_max = get_number(*fov, "SliderMax", 140);
    }
    auto scale = MakeScale(name, increment, inches, films, fov_min, fov_max, &problems);
    if (!scale.has_value()) {
      continue;
    }
    scale->from_user_file = true;
    auto existing = std::find_if(scales_.begin(), scales_.end(), [&](const SensScale& s) {
      return Lower(s.name) == Lower(name);
    });
    if (existing != scales_.end()) {
      *existing = std::move(*scale);
    } else {
      scales_.push_back(std::move(*scale));
    }
  }
  return problems;
}

const SensScale* SensScales::Find(std::string_view name) const {
  std::string lower = Lower(name);
  for (const SensScale& scale : scales_) {
    if (Lower(scale.name) == lower) {
      return &scale;
    }
  }
  return nullptr;
}

const SensScale& SensScales::SensScaleFor(const SensitivitySettings& settings) const {
  const SensScale* scale = Find(settings.scale());
  if (scale != nullptr && scale->has_sens()) {
    return *scale;
  }
  return *Find(kCmPer360ScaleName);
}

const SensScale& SensScales::FovScaleFor(std::string_view name) const {
  const SensScale* scale = Find(name);
  if (scale != nullptr && scale->has_fov()) {
    return *scale;
  }
  return *Find(kDefaultFovScaleName);
}

const SensScales& GetSensScales() {
  std::lock_guard<std::mutex> lock(g_scales_mutex);
  if (g_scales == nullptr) {
    g_scales = std::make_shared<SensScales>();
  }
  // LoadUserSensScales keeps replaced lists alive, so the reference never dangles.
  return *g_scales;
}

std::vector<std::string> LoadUserSensScales(const std::filesystem::path& path) {
  auto scales = std::make_shared<SensScales>();
  std::vector<std::string> problems;
  auto content = ReadFileContentAsString(path);
  if (content.has_value()) {
    problems = scales->AddFromJson(*content);
    for (const std::string& problem : problems) {
      Logger::get()->warn("{}: {}", path.filename().string(), problem);
    }
  }
  std::lock_guard<std::mutex> lock(g_scales_mutex);
  // References handed out earlier stay valid: the old list is kept (it is small and reloads are
  // rare).
  static std::vector<std::shared_ptr<const SensScales>> retired;
  if (g_scales != nullptr) {
    retired.push_back(g_scales);
  }
  g_scales = scales;
  return problems;
}

std::optional<FovView> ViewForFov(std::string_view films, double fov, double aspect) {
  if (!(fov > 0 && fov < 180) || !IsPositiveFinite(aspect)) {
    return {};
  }
  double t = std::tan(ToRadians(fov) / 2);
  double tan_h = 0;
  double tan_v = 0;
  std::string code = Lower(films);
  if (code == "hml") {
    tan_h = t;
    tan_v = t / aspect;
  } else if (code == "vml") {
    tan_v = t;
    tan_h = t * aspect;
  } else if (code == "dml") {
    // Diagonal locked: tan(d/2)^2 = tan(h/2)^2 + tan(v/2)^2 with tan(h/2) = aspect * tan(v/2).
    tan_v = t / std::sqrt(1 + aspect * aspect);
    tan_h = tan_v * aspect;
  } else {
    // <w>M<mode><h>: measured horizontally at a w:h reference screen.
    size_t m = code.find('m');
    if (m == std::string::npos || m == 0 || m + 2 > code.size()) {
      return {};
    }
    std::string w_text = code.substr(0, m);
    char mode = code[m + 1];
    std::string h_text = code.substr(m + 2);
    if (h_text.empty() || w_text.find_first_not_of("0123456789.") != std::string::npos ||
        h_text.find_first_not_of("0123456789.") != std::string::npos) {
      return {};
    }
    double ref = std::strtod(w_text.c_str(), nullptr) / std::strtod(h_text.c_str(), nullptr);
    if (!IsPositiveFinite(ref)) {
      return {};
    }
    switch (mode) {
      case 'l':
        // The reference screen's vertical view is kept; width follows the screen.
        tan_v = t / ref;
        tan_h = tan_v * aspect;
        break;
      case 'f':
        // The reference image is scaled to cover the screen, cropping what does not fit.
        tan_h = t * std::min(1.0, aspect / ref);
        tan_v = t * std::min(1.0 / aspect, 1.0 / ref);
        break;
      case 'i':
        // The reference image is fitted inside the screen and the rest is drawn around it.
        tan_h = t * std::max(1.0, aspect / ref);
        tan_v = t * std::max(1.0 / aspect, 1.0 / ref);
        break;
      case 's':
        // The reference view is stretched or squished to the screen.
        tan_h = t;
        tan_v = t / ref;
        break;
      default:
        return {};
    }
  }
  FovView view;
  view.horizontal = ToDegrees(2 * std::atan(tan_h));
  view.vertical = ToDegrees(2 * std::atan(tan_v));
  return view;
}

std::optional<double> FovForHorizontal(std::string_view films,
                                       double horizontal_degrees,
                                       double aspect) {
  if (!(horizontal_degrees > 0 && horizontal_degrees < 180)) {
    return {};
  }
  // The drawn width grows with the number in every notation, so bisect over (0, 180).
  double a = 1e-9;
  double b = 180 - 1e-9;
  auto width = [&](double fov) -> std::optional<double> {
    auto view = ViewForFov(films, fov, aspect);
    if (!view.has_value()) {
      return {};
    }
    return view->horizontal;
  };
  auto wa = width(a);
  auto wb = width(b);
  if (!wa.has_value() || !wb.has_value() || horizontal_degrees < *wa ||
      horizontal_degrees > *wb) {
    return {};
  }
  for (int i = 0; i < 200; ++i) {
    double mid = 0.5 * (a + b);
    if (mid == a || mid == b) {
      break;
    }
    if (*width(mid) < horizontal_degrees) {
      a = mid;
    } else {
      b = mid;
    }
  }
  return 0.5 * (a + b);
}

FovView GetEffectiveView(const Room& room, const FovSettings& settings, double aspect) {
  if (!IsPositiveFinite(aspect)) {
    aspect = 16.0 / 9.0;
  }
  const SensScales& scales = GetSensScales();
  double room_fov = room.horizontal_fov() > 0 ? room.horizontal_fov() : kDefaultFov;
  FovView view = *ViewForFov("hML", std::clamp(room_fov, 1.0, 179.0), aspect);
  if (settings.use_custom()) {
    double value = settings.value() > 0 ? settings.value() : kDefaultFov;
    std::optional<FovView> custom =
        ViewForFov(scales.FovScaleFor(settings.scale()).films, value, aspect);
    if (custom.has_value()) {
      view = *custom;
    }
  }
  if (room.has_fov_lock()) {
    // Clamped at the actual screen shape, in the scale the range is measured in.
    const FovLock& lock = room.fov_lock();
    const std::string& lock_films = scales.FovScaleFor(lock.scale()).films;
    double lo = std::min(lock.min(), lock.max());
    double hi = std::max(lock.min(), lock.max());
    std::optional<FovView> lo_view = ViewForFov(lock_films, lo, aspect);
    std::optional<FovView> hi_view = ViewForFov(lock_films, hi, aspect);
    if (lo_view.has_value() && view.horizontal < lo_view->horizontal) {
      return *lo_view;
    }
    if (hi_view.has_value() && view.horizontal > hi_view->horizontal) {
      return *hi_view;
    }
  }
  return view;
}

SensContext GetSensContext(const Settings& settings, double dpi) {
  SensContext context;
  context.dpi = dpi;
  context.fov = settings.fov().value() > 0 ? settings.fov().value() : kDefaultFov;
  context.custom_yaw = settings.sensitivity().custom_yaw();
  return context;
}

double GetVerticalRatio(const SensitivitySettings& settings) {
  double ratio = settings.vertical_ratio();
  return ratio > 0 && std::isfinite(ratio) ? ratio : 1.0;
}

float CmPer360ToSave(double degrees_per_count, double dpi) {
  return (float)CmPer360ForDegreesPerCount(degrees_per_count, dpi);
}

double GetDegreesPerCount(const Settings& settings, float cm_per_360, double dpi) {
  const SensitivitySettings& sens = settings.sensitivity();
  if (sens.has_value() && IsPositiveFinite(sens.value())) {
    const SensScale& scale = GetSensScales().SensScaleFor(sens);
    std::optional<double> precise = scale.DegreesPerCount(sens.value(), GetSensContext(settings, dpi));
    if (precise.has_value() && CmPer360ToSave(*precise, dpi) == cm_per_360) {
      return *precise;
    }
  }
  return DegreesPerCountForCmPer360(cm_per_360, dpi);
}

TurnRates GetTurnRates(const Settings& settings, float cm_per_360, double dpi) {
  TurnRates rates;
  rates.x = ToRadians(GetDegreesPerCount(settings, cm_per_360, dpi));
  const SensitivitySettings& sens = settings.sensitivity();
  rates.y = rates.x * GetVerticalRatio(sens) * (sens.invert_y() ? -1.0 : 1.0);
  return rates;
}

TurnRates GetTurnRates(double cm_per_360, double dpi, const SensitivitySettings& settings) {
  TurnRates rates;
  rates.x = ToRadians(DegreesPerCountForCmPer360(cm_per_360, dpi));
  rates.y = rates.x * GetVerticalRatio(settings) * (settings.invert_y() ? -1.0 : 1.0);
  return rates;
}

std::string FormatSens(double value, int max_decimals) {
  std::string s = std::format("{:.{}f}", value, max_decimals);
  if (s.find('.') != std::string::npos) {
    while (!s.empty() && s.back() == '0') {
      s.pop_back();
    }
    if (!s.empty() && s.back() == '.') {
      s.pop_back();
    }
  }
  return s;
}

}  // namespace aim
