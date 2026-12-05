#include "aim/core/sensitivity.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <numbers>
#include <random>

#include "aim/core/camera.h"

namespace aim {
namespace {

using ::testing::DoubleNear;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;

constexpr double kPi = std::numbers::pi;

// Relative closeness, for numbers that span many orders of magnitude.
::testing::Matcher<double> Near(double expected, double relative = 1e-12) {
  return DoubleNear(expected, std::abs(expected) * relative);
}

double Eval(std::string_view formula, SensFormula::Vars vars = {}) {
  std::string error;
  auto f = SensFormula::Parse(formula, &error);
  EXPECT_NE(f, nullptr) << formula << ": " << error;
  return f == nullptr ? NAN : f->Evaluate(vars);
}

const SensScale& Scale(std::string_view name) {
  const SensScale* scale = GetSensScales().Find(name);
  EXPECT_NE(scale, nullptr) << name;
  static SensScale empty;
  return scale != nullptr ? *scale : empty;
}

SensContext Context(double dpi, double fov = 103) {
  SensContext c;
  c.dpi = dpi;
  c.fov = fov;
  return c;
}

// cm/360 for a game whose yaw is `yaw` degrees per count at sensitivity 1, worked out directly:
// a full turn is 360 / (sens * yaw) counts, and DPI counts is one inch (2.54 cm).
double CmFor(double sens, double yaw, double dpi) {
  double counts = 360.0 / (sens * yaw);
  return counts / dpi * 2.54;
}

// --- Formulas ---------------------------------------------------------------------------------

TEST(SensFormulaTest, Arithmetic) {
  EXPECT_DOUBLE_EQ(Eval("1 + 2 * 3"), 7);
  EXPECT_DOUBLE_EQ(Eval("(1 + 2) * 3"), 9);
  EXPECT_DOUBLE_EQ(Eval("10 / 4 / 5"), 0.5);
  EXPECT_DOUBLE_EQ(Eval("10 - 4 - 3"), 3);
  EXPECT_DOUBLE_EQ(Eval("2 ^ 3 ^ 2"), 512);  // right associative
  EXPECT_DOUBLE_EQ(Eval("2 ^ -1"), 0.5);
  EXPECT_DOUBLE_EQ(Eval("-2 ^ 2"), -4);
  EXPECT_DOUBLE_EQ(Eval("3 * 10 ^ 2"), 300);
  EXPECT_DOUBLE_EQ(Eval("--3"), 3);
  EXPECT_DOUBLE_EQ(Eval("1.5e2 + .5"), 150.5);
  EXPECT_DOUBLE_EQ(Eval("_pi"), kPi);
}

TEST(SensFormulaTest, Variables) {
  SensFormula::Vars v;
  v.sens = 2;
  v.fov = 90;
  v.dpi = 800;
  v.inches = 10;
  v.yaw = 0.5;
  EXPECT_DOUBLE_EQ(Eval("Sens * 0.022", v), 0.044);
  EXPECT_DOUBLE_EQ(Eval("sens * FOV * dpi * INCHES * Yaw", v), 2.0 * 90 * 800 * 10 * 0.5);
  EXPECT_DOUBLE_EQ(Eval("0.00005555 * 10 ^ (Sens / 50) * FOV", v),
                   0.00005555 * std::pow(10, 2.0 / 50) * 90);
}

TEST(SensFormulaTest, Errors) {
  std::string error;
  EXPECT_EQ(SensFormula::Parse("Sens *", &error), nullptr);
  EXPECT_THAT(error, Not(IsEmpty()));
  EXPECT_EQ(SensFormula::Parse("Sens * Speed", &error), nullptr);
  EXPECT_THAT(error, ::testing::HasSubstr("Speed"));
  EXPECT_EQ(SensFormula::Parse("(Sens * 2", &error), nullptr);
  EXPECT_EQ(SensFormula::Parse("Sens 2", &error), nullptr);
  EXPECT_EQ(SensFormula::Parse("", &error), nullptr);
}

TEST(SensFormulaTest, UsesFov) {
  EXPECT_TRUE(SensFormula::Parse("Sens * FOV", nullptr)->UsesFov());
  EXPECT_FALSE(SensFormula::Parse("Sens * 0.022", nullptr)->UsesFov());
}

// --- cm/360 basics ----------------------------------------------------------------------------

TEST(SensitivityTest, CmPer360AndDegreesPerCount) {
  // 45 cm at 800 DPI: 45 / 2.54 inches * 800 = 14173.228... counts per turn.
  double counts = 45 / 2.54 * 800;
  EXPECT_THAT(DegreesPerCountForCmPer360(45, 800), Near(360 / counts));
  EXPECT_THAT(CmPer360ForDegreesPerCount(360 / counts, 800), Near(45));
  EXPECT_THAT(CmPer360ForDegreesPerCount(0.022, 800), Near(51.954545454545454));
}

// --- Scales against values worked out independently ------------------------------------------

TEST(SensScalesTest, KovaaksListIsComplete) {
  // Every entry of KovaaK's FovSensConfig.json.
  const char* names[] = {"Quake/Source",
                         "Quake Champions",
                         "Overwatch",
                         "Valorant",
                         "Apex Legends",
                         "Fortnite",
                         "Fortnite Legacy",
                         "Splitgate",
                         "Counter-Strike",
                         "Call of Duty",
                         "Rainbow 6: Siege",
                         "Diabotical",
                         "Destiny 2",
                         "Battlefield V/1/Hardline",
                         "Paladins",
                         "Halo",
                         "Rust",
                         "Reflex Arena",
                         "Batallion",
                         "UE4",
                         "PUBG",
                         "Hunt: Showdown",
                         "Gundam Evolution",
                         "The FINALS",
                         "Roblox",
                         "Roblox Arsenal",
                         "Marvel Rivals",
                         "Deadlock",
                         "CSGO",
                         "Fragpunk",
                         "GTA 5",
                         "Strinova",
                         "Delta Force",
                         "Battlefield 6",
                         "counts/360",
                         "cm/360",
                         "in/360",
                         "Horizontal (16:9)",
                         "Horizontal (4:3)",
                         "Vertical (1:1)",
                         "Clamped Horizontal"};
  for (const char* name : names) {
    EXPECT_NE(GetSensScales().Find(name), nullptr) << name;
  }
  EXPECT_EQ(Scale("Fortnite Legacy").has_sens(), false);
  EXPECT_EQ(Scale("Hunt: Showdown").has_fov(), false);
  EXPECT_NE(GetSensScales().Find("valorant"), nullptr);  // names ignore case
}

TEST(SensScalesTest, LinearYaws) {
  struct Case {
    const char* name;
    double yaw;
  };
  const Case cases[] = {
      {"Quake/Source", 0.022},
      {"Quake Champions", 0.022},
      {"Apex Legends", 0.022},
      {"Counter-Strike", 0.022},
      {"CSGO", 0.022},
      {"Overwatch", 0.0066},
      {"Call of Duty", 0.0066},
      {"Destiny 2", 0.0066},
      {"Valorant", 0.06996},
      {"UE4", 0.07},
      {"Fortnite", 0.005555},
      {"Halo", 0.022222},
      {"Rust", 0.1125},
      {"Rainbow 6: Siege", 0.018 / kPi},
      {"Reflex Arena", 0.018 / kPi},
      {"Diabotical", 1.0 / 60},
      {"Batallion", 0.017501},
      {"Hunt: Showdown", 0.0429718162181364},
      {"Gundam Evolution", 0.0003888500001},
      {"The FINALS", 0.001},
      {"Roblox", 1.01061008},
      {"Roblox Arsenal", 0.375},
      {"Marvel Rivals", 0.0175},
      {"Deadlock", 0.044},
      {"Fragpunk", 0.05555},
      {"Strinova", 0.01388194363},
      {"Delta Force", 0.03},
  };
  for (const Case& c : cases) {
    for (double dpi : {400.0, 800.0, 1600.0, 3200.0}) {
      for (double sens : {0.05, 0.35, 1.0, 2.5, 7.0, 50.0}) {
        SCOPED_TRACE(std::format("{} sens {} dpi {}", c.name, sens, dpi));
        const SensScale& scale = Scale(c.name);
        EXPECT_THAT(scale.DegreesPerCount(sens, Context(dpi)), Optional(Near(sens * c.yaw)));
        double cm = CmFor(sens, c.yaw, dpi);
        EXPECT_THAT(CmPer360ForDegreesPerCount(*scale.DegreesPerCount(sens, Context(dpi)), dpi),
                    Near(cm));
        EXPECT_THAT(scale.SensForDegreesPerCount(DegreesPerCountForCmPer360(cm, dpi),
                                                 Context(dpi)),
                    Optional(Near(sens, 1e-11)));
      }
    }
  }
}

TEST(SensScalesTest, KnownValues) {
  // Values people quote, worked out by hand.
  // CS2 1.0 at 800 DPI: 51.95 cm/360.
  EXPECT_THAT(CmPer360ForDegreesPerCount(*Scale("CSGO").DegreesPerCount(1, Context(800)), 800),
              Near(51.954545454545454));
  // Valorant 0.15 at 1600 DPI with KovaaK's 0.06996 yaw: 54.46 cm/360.
  EXPECT_THAT(
      CmPer360ForDegreesPerCount(*Scale("Valorant").DegreesPerCount(0.15, Context(1600)), 1600),
      DoubleNear(54.46, 0.005));
  // Overwatch 5 at 800 DPI: 34.64 cm/360.
  EXPECT_THAT(
      CmPer360ForDegreesPerCount(*Scale("Overwatch").DegreesPerCount(5, Context(800)), 800),
      DoubleNear(34.636, 0.001));
}

TEST(SensScalesTest, DistanceScales) {
  SensContext c = Context(800);
  // cm/360 shows cm/360 itself.
  EXPECT_THAT(Scale("cm/360").DegreesPerCount(45, c), Optional(Near(DegreesPerCountForCmPer360(45, 800))));
  EXPECT_THAT(Scale("cm/360").SensForDegreesPerCount(DegreesPerCountForCmPer360(45, 800), c),
              Optional(Near(45, 1e-11)));
  // in/360 is cm / 2.54.
  EXPECT_THAT(Scale("in/360").SensForDegreesPerCount(DegreesPerCountForCmPer360(45, 800), c),
              Optional(Near(45 / 2.54, 1e-11)));
  // counts/360 is inches * DPI.
  EXPECT_THAT(Scale("counts/360").SensForDegreesPerCount(DegreesPerCountForCmPer360(45, 800), c),
              Optional(Near(45 / 2.54 * 800, 1e-11)));
  // DPI changes cm/360 for the same counts/360.
  EXPECT_THAT(CmPer360ForDegreesPerCount(*Scale("counts/360").DegreesPerCount(14000, Context(1600)), 1600),
              Near(14000.0 / 1600 * 2.54));
}

TEST(SensScalesTest, AffineScales) {
  struct Case {
    const char* name;
    double slope;
    double offset;
  };
  const Case cases[] = {
      {"Battlefield V/1/Hardline", 0.0034377486, 0.011459162},
      {"Battlefield 6", 0.0017362342283, 0.002314981532},
      {"GTA 5", 0.005446, 0.032809},
  };
  for (const Case& c : cases) {
    for (double sens : {1.0, 10.0, 25.0, 60.0}) {
      SCOPED_TRACE(std::format("{} {}", c.name, sens));
      double dpc = sens * c.slope + c.offset;
      EXPECT_THAT(Scale(c.name).DegreesPerCount(sens, Context(800)), Optional(Near(dpc)));
      EXPECT_THAT(Scale(c.name).SensForDegreesPerCount(dpc, Context(800)),
                  Optional(Near(sens, 1e-9)));
    }
    // Slower than the scale's slowest setting: no sensitivity number does it.
    EXPECT_EQ(Scale(c.name).SensForDegreesPerCount(c.offset * 0.5, Context(800)), std::nullopt);
  }
}

TEST(SensScalesTest, FovDependentScales) {
  for (double fov : {80.0, 103.0, 120.0}) {
    SensContext c = Context(800, fov);
    EXPECT_THAT(Scale("Splitgate").DegreesPerCount(2, c), Optional(Near(2 * 0.104156 * fov * 0.001)));
    EXPECT_THAT(Scale("Paladins").DegreesPerCount(2, c), Optional(Near(2 * 0.091176 * fov * 0.001)));
    // PUBG has no inverse formula; the numeric solve must find the exact number.
    for (double sens : {1.0, 30.0, 50.0, 75.0}) {
      double dpc = 0.00005555 * std::pow(10, sens / 50) * fov;
      EXPECT_THAT(Scale("PUBG").DegreesPerCount(sens, c), Optional(Near(dpc)));
      EXPECT_THAT(Scale("PUBG").SensForDegreesPerCount(dpc, c), Optional(Near(sens, 1e-10)));
    }
  }
  EXPECT_TRUE(Scale("Splitgate").sens_depends_on_fov());
  EXPECT_FALSE(Scale("Valorant").sens_depends_on_fov());
}

TEST(SensScalesTest, InverseFormulasMatchNumericSolve) {
  // Each scale's own inverse formula (what KovaaK's uses) and the numeric solve agree, so a
  // scale typed into a user file without an inverse converts the same.
  for (const SensScale& scale : GetSensScales().all()) {
    if (!scale.has_sens() || scale.inches == nullptr) {
      continue;
    }
    SensScale numeric = scale;
    numeric.inches = nullptr;
    for (double dpi : {400.0, 1600.0}) {
      for (double cm : {15.0, 34.0, 52.5, 90.0}) {
        SensContext c = Context(dpi, 95);
        c.custom_yaw = 0.0123;
        double dpc = DegreesPerCountForCmPer360(cm, dpi);
        auto a = scale.SensForDegreesPerCount(dpc, c);
        auto b = numeric.SensForDegreesPerCount(dpc, c);
        SCOPED_TRACE(std::format("{} cm {} dpi {}", scale.name, cm, dpi));
        ASSERT_EQ(a.has_value(), b.has_value());
        if (a.has_value()) {
          EXPECT_THAT(*b, Near(*a, 1e-10));
          // And converting back gives the same cm/360.
          EXPECT_THAT(CmPer360ForDegreesPerCount(*scale.DegreesPerCount(*a, c), dpi), Near(cm, 1e-12));
        }
      }
    }
  }
}

TEST(SensScalesTest, CustomYaw) {
  SensContext c = Context(800);
  c.custom_yaw = 0.0125;
  EXPECT_THAT(Scale("Custom yaw").DegreesPerCount(3, c), Optional(Near(0.0375)));
  EXPECT_THAT(Scale("Custom yaw").SensForDegreesPerCount(0.0375, c), Optional(Near(3)));
  // No yaw set: no turn rate.
  c.custom_yaw = 0;
  EXPECT_EQ(Scale("Custom yaw").DegreesPerCount(3, c), std::nullopt);
}

TEST(SensScalesTest, Minecraft) {
  // Minecraft Java: d = value * 0.6f + 0.2f, degrees per count = d^3 * 8 * 0.15f, where the shown
  // percentage is value * 200.
  auto expected = [](double percent) {
    double d = percent / 200 * (double)0.6f + (double)0.2f;
    return d * d * d * 8.0 * (double)0.15f;
  };
  const SensScale& mc = Scale("Minecraft");
  for (double percent : {1.0, 51.0, 100.0, 137.0, 200.0}) {
    EXPECT_THAT(mc.DegreesPerCount(percent, Context(800)), Optional(Near(expected(percent))));
    EXPECT_THAT(mc.SensForDegreesPerCount(expected(percent), Context(800)),
                Optional(Near(percent, 1e-12)));
  }
  // 100% is 0.15 degrees per count (0.5^3 * 1.2), to float precision.
  EXPECT_THAT(*mc.DegreesPerCount(100, Context(800)), DoubleNear(0.15, 1e-7));
  // 51% at 800 DPI is 21.654 cm/360.
  EXPECT_THAT(CmPer360ForDegreesPerCount(*mc.DegreesPerCount(51, Context(800)), 800),
              DoubleNear(21.6541, 1e-3));
  EXPECT_EQ(mc.films, "vML");
}

TEST(SensScalesTest, UserFile) {
  SensScales scales;
  auto problems = scales.AddFromJson(R"([
    {"ScaleName": "My Game", "Sens": {"IncrementFormula": "Sens * 0.0123"}},
    {"ScaleName": "My FOV", "FOV": {"FILMS": "16ML9", "SliderMin": 70, "SliderMax": 120}},
    {"ScaleName": "valorant", "Sens": {"IncrementFormula": "Sens * 0.07"},
     "FOV": {"FILMS": "16MS9", "SliderMin": 103, "SliderMax": 103}},
    {"ScaleName": "Broken", "Sens": {"IncrementFormula": "Sens * Speed"}},
    {"ScaleName": "Bad FOV", "FOV": {"FILMS": "12XY3"}},
    {"Sens": {"IncrementFormula": "Sens"}}
  ])");
  EXPECT_EQ(problems.size(), 3u);
  ASSERT_NE(scales.Find("My Game"), nullptr);
  EXPECT_TRUE(scales.Find("My Game")->from_user_file);
  EXPECT_THAT(scales.Find("My Game")->DegreesPerCount(2, Context(800)), Optional(Near(0.0246)));
  // No inverse formula given: solved numerically.
  EXPECT_THAT(scales.Find("My Game")->SensForDegreesPerCount(0.0246, Context(800)),
              Optional(Near(2, 1e-10)));
  ASSERT_NE(scales.Find("My FOV"), nullptr);
  EXPECT_EQ(scales.Find("My FOV")->fov_slider_max, 120);
  // Replaces the built in entry of the same name.
  EXPECT_THAT(scales.Find("Valorant")->DegreesPerCount(1, Context(800)), Optional(Near(0.07)));
  EXPECT_EQ(scales.Find("Broken"), nullptr);
  EXPECT_FALSE(scales.AddFromJson("not json").empty());
}

TEST(SensScalesTest, FallbackScales) {
  SensitivitySettings s;
  EXPECT_EQ(GetSensScales().SensScaleFor(s).name, "cm/360");
  s.set_scale("No Such Game");
  EXPECT_EQ(GetSensScales().SensScaleFor(s).name, "cm/360");
  s.set_scale("Fortnite Legacy");  // FOV only
  EXPECT_EQ(GetSensScales().SensScaleFor(s).name, "cm/360");
  s.set_scale("Overwatch");
  EXPECT_EQ(GetSensScales().SensScaleFor(s).name, "Overwatch");
  EXPECT_EQ(GetSensScales().FovScaleFor("").films, "hML");
  EXPECT_EQ(GetSensScales().FovScaleFor("Hunt: Showdown").films, "hML");  // sens only
  EXPECT_EQ(GetSensScales().FovScaleFor("Overwatch").films, "16MF9");
}

// --- Field of view ----------------------------------------------------------------------------

constexpr double k169 = 16.0 / 9.0;

TEST(FovTest, KovaaksWorkedExamples) {
  // kovaak.com/film-notation: 90 4ML3 is 106.26 horizontal and 73.74 vertical at 16:9.
  auto v = ViewForFov("4ML3", 90, k169);
  ASSERT_TRUE(v.has_value());
  EXPECT_THAT(v->horizontal, DoubleNear(106.2602047, 1e-6));
  EXPECT_THAT(v->vertical, DoubleNear(73.7397953, 1e-6));
  // 110 4ML3 at 16:9 is 124.587073 horizontal (vertical 93.9329235).
  v = ViewForFov("4ML3", 110, k169);
  EXPECT_THAT(v->horizontal, DoubleNear(124.587073, 1e-6));
  EXPECT_THAT(v->vertical, DoubleNear(93.9329235, 1e-6));
  // 30 vML is 50.9419751 horizontal at 16:9.
  v = ViewForFov("vML", 30, k169);
  EXPECT_THAT(v->horizontal, DoubleNear(50.9419751, 1e-6));
  EXPECT_DOUBLE_EQ(v->vertical, 30);
  // kovaak.com/sens-scaling: tan(50.9419751/2) / tan(103/2) = 0.37890917574.
  EXPECT_THAT(std::tan(v->horizontal * kPi / 360) / std::tan(103 * kPi / 360),
              DoubleNear(0.37890917574, 1e-9));  // the page rounds 50.9419751
}

TEST(FovTest, Notations) {
  // hML: the horizontal angle is the number, whatever the screen.
  for (double aspect : {4.0 / 3, k169, 21.0 / 9}) {
    EXPECT_DOUBLE_EQ(ViewForFov("hML", 103, aspect)->horizontal, 103);
  }
  // Every 16:9 notation draws exactly its number across a 16:9 screen.
  for (const char* films : {"16ML9", "16MF9", "16MI9", "16MS9"}) {
    EXPECT_THAT(ViewForFov(films, 103, k169)->horizontal, DoubleNear(103, 1e-9)) << films;
    EXPECT_THAT(ViewForFov(films, 103, k169)->vertical, DoubleNear(70.5328, 1e-4)) << films;
  }
  // Fill (Overwatch): a 16:10 screen loses the sides (vertical kept), 21:9 loses top and bottom.
  EXPECT_THAT(ViewForFov("16MF9", 103, 16.0 / 10)->horizontal, DoubleNear(97.058364, 1e-6));
  EXPECT_THAT(ViewForFov("16MF9", 103, 16.0 / 10)->vertical, DoubleNear(70.5328, 1e-4));
  EXPECT_DOUBLE_EQ(ViewForFov("16MF9", 103, 21.0 / 9)->horizontal, 103);
  EXPECT_LT(ViewForFov("16MF9", 103, 21.0 / 9)->vertical, 70.5);
  // Inscribe (Fortnite before 2019): the opposite.
  EXPECT_DOUBLE_EQ(ViewForFov("16MI9", 103, 16.0 / 10)->horizontal, 103);
  EXPECT_GT(ViewForFov("16MI9", 103, 16.0 / 10)->vertical, 70.6);
  EXPECT_GT(ViewForFov("16MI9", 103, 21.0 / 9)->horizontal, 103);
  EXPECT_THAT(ViewForFov("16MI9", 103, 21.0 / 9)->vertical, DoubleNear(70.5328, 1e-4));
  // Stretch (Valorant): both angles stay put on any screen.
  EXPECT_DOUBLE_EQ(ViewForFov("16MS9", 103, 4.0 / 3)->horizontal, 103);
  EXPECT_THAT(ViewForFov("16MS9", 103, 4.0 / 3)->vertical, DoubleNear(70.5328, 1e-4));
  // 16ML9 (Fortnite, Quake Champions) is 4ML3 with a different reference: 90 16ML9 keeps 90
  // across 16:9 and gets wider on 21:9.
  EXPECT_GT(ViewForFov("16ML9", 90, 21.0 / 9)->horizontal, 90);
  // Diagonal.
  auto d = ViewForFov("dML", 100, k169);
  double th = std::tan(d->horizontal * kPi / 360);
  double tv = std::tan(d->vertical * kPi / 360);
  EXPECT_THAT(std::sqrt(th * th + tv * tv), DoubleNear(std::tan(50 * kPi / 180), 1e-12));
  EXPECT_THAT(th / tv, DoubleNear(k169, 1e-12));
  // Bad input.
  EXPECT_EQ(ViewForFov("16XY9", 90, k169), std::nullopt);
  EXPECT_EQ(ViewForFov("hML", 0, k169), std::nullopt);
  EXPECT_EQ(ViewForFov("hML", 180, k169), std::nullopt);
}

TEST(FovTest, FovForHorizontalRoundTrips) {
  for (const char* films : {"hML", "vML", "dML", "4ML3", "16ML9", "16MF9", "16MI9", "16MS9"}) {
    for (double aspect : {4.0 / 3, 16.0 / 10, k169, 21.0 / 9, 32.0 / 9}) {
      for (double fov : {40.0, 80.0, 103.0, 120.0}) {
        auto view = ViewForFov(films, fov, aspect);
        ASSERT_TRUE(view.has_value());
        EXPECT_THAT(FovForHorizontal(films, view->horizontal, aspect),
                    Optional(DoubleNear(fov, 1e-9)))
            << films << " " << aspect << " " << fov;
      }
    }
  }
}

TEST(FovTest, EffectiveView) {
  Room room;
  FovSettings settings;
  // The room's own view by default.
  EXPECT_DOUBLE_EQ(GetEffectiveView(room, settings, k169).horizontal, 103);
  room.set_horizontal_fov(90);
  EXPECT_DOUBLE_EQ(GetEffectiveView(room, settings, k169).horizontal, 90);
  // The player's own field of view, in their scale.
  settings.set_use_custom(true);
  settings.set_value(90);
  settings.set_scale("Quake/Source");
  EXPECT_THAT(GetEffectiveView(room, settings, k169).horizontal, DoubleNear(106.2602047, 1e-6));
  // Clamped to a scenario's locked range, measured in the range's scale.
  room.mutable_fov_lock()->set_min(70);
  room.mutable_fov_lock()->set_max(100);
  EXPECT_DOUBLE_EQ(GetEffectiveView(room, settings, k169).horizontal, 100);
  room.mutable_fov_lock()->set_scale("Vertical (1:1)");
  // 90 4ML3 is 73.74 vertical, inside 70-100 vertical.
  EXPECT_THAT(GetEffectiveView(room, settings, k169).vertical, DoubleNear(73.7397953, 1e-6));
  settings.set_value(60);  // 46.8 vertical: raised to 70 vertical.
  EXPECT_THAT(GetEffectiveView(room, settings, k169).vertical, DoubleNear(70, 1e-9));
  // A scenario fixed at one field of view.
  room.mutable_fov_lock()->set_min(80);
  room.mutable_fov_lock()->set_max(80);
  room.mutable_fov_lock()->clear_scale();
  settings.set_value(120);
  EXPECT_DOUBLE_EQ(GetEffectiveView(room, settings, k169).horizontal, 80);
}

TEST(FovTest, PerspectiveDrawsTheView) {
  // A point at the right edge of the view projects to x = 1 in clip space, and one at the top
  // edge to y = 1, including a stretched view.
  for (FovView view : {FovView{103, 70.5328}, FovView{103, 90}, FovView{60, 30}}) {
    glm::mat4 p = GetPerspectiveTransformation(view, 1000);
    double z = -10;
    glm::vec4 right(-z * std::tan(view.horizontal * kPi / 360), 0, z, 1);
    glm::vec4 top(0, -z * std::tan(view.vertical * kPi / 360), z, 1);
    glm::vec4 r = p * right;
    glm::vec4 t = p * top;
    EXPECT_NEAR(r.x / r.w, 1, 1e-5);
    EXPECT_NEAR(t.y / t.w, 1, 1e-5);
  }
}

// --- Turning ----------------------------------------------------------------------------------

TEST(TurnTest, OneFullTurn) {
  SensitivitySettings s;
  for (double cm : {20.0, 45.0, 71.5}) {
    for (double dpi : {400.0, 800.0, 1600.0, 3200.0}) {
      TurnRates rates = GetTurnRates(cm, dpi, s);
      double counts = cm / 2.54 * dpi;
      EXPECT_THAT(rates.x * counts, DoubleNear(2 * kPi, 1e-12));
      EXPECT_DOUBLE_EQ(rates.y, rates.x);
    }
  }
}

TEST(TurnTest, VerticalRatioAndInvert) {
  SensitivitySettings s;
  s.set_vertical_ratio(0.5);
  TurnRates rates = GetTurnRates(45, 800, s);
  EXPECT_DOUBLE_EQ(rates.y, rates.x * 0.5);
  s.set_invert_y(true);
  rates = GetTurnRates(45, 800, s);
  EXPECT_DOUBLE_EQ(rates.y, -rates.x * 0.5);
}

TEST(TurnTest, CameraTurnsExactlyWithManySmallMovements) {
  // A full turn made of thousands of small, uneven mouse reports lands exactly on a full turn:
  // nothing is lost to rounding as the yaw grows.
  SensitivitySettings s;
  double cm = 45;
  double dpi = 1600;
  TurnRates rates = GetTurnRates(cm, dpi, s);
  double counts_per_turn = cm / 2.54 * dpi;  // 28346.45...
  Camera camera;
  std::mt19937 rng(7);
  std::uniform_int_distribution<int> step(1, 40);
  double total = 0;
  int turns = 20;
  double target = counts_per_turn * turns;
  while (total < target) {
    double c = std::min<double>(step(rng), target - total);
    camera.Update(c, 0, rates.x, rates.y);
    total += c;
  }
  EXPECT_NEAR(camera.GetYaw(), 2 * kPi * turns, 1e-4);
  // Back the other way to where it started.
  total = 0;
  while (total < target) {
    double c = std::min<double>(step(rng), target - total);
    camera.Update(-c, 0, rates.x, rates.y);
    total += c;
  }
  EXPECT_NEAR(camera.GetYaw(), 0, 1e-9);
}

TEST(TurnTest, VerticalTurnAndClamp) {
  SensitivitySettings s;
  TurnRates rates = GetTurnRates(45, 800, s);
  Camera camera;
  double counts_per_degree = 45 / 2.54 * 800 / 360;
  // Mouse moved toward the user (positive y) looks down.
  camera.Update(0, 10 * counts_per_degree, rates.x, rates.y);
  EXPECT_NEAR(camera.GetPitch(), -10 * kPi / 180, 1e-6);
  s.set_invert_y(true);
  rates = GetTurnRates(45, 800, s);
  camera.Update(0, 20 * counts_per_degree, rates.x, rates.y);
  EXPECT_NEAR(camera.GetPitch(), 10 * kPi / 180, 1e-6);
  // Pitch stops just short of straight up.
  camera.Update(0, 1000 * counts_per_degree, rates.x, rates.y);
  EXPECT_NEAR(camera.GetPitch(), GetMaxPitch(), 1e-6);
}

TEST(TurnTest, PreciseTypedSensitivity) {
  // cm/360 is saved as a float; the typed number keeps the turn rate exact while it matches.
  Settings s;
  s.set_dpi(1600);
  s.mutable_sensitivity()->set_scale("Valorant");
  s.mutable_sensitivity()->set_value(0.35);
  double exact = 0.35 * 0.06996;
  float cm = CmPer360ToSave(exact, 1600);
  s.set_cm_per_360(cm);
  EXPECT_DOUBLE_EQ(GetDegreesPerCount(s, cm, 1600), exact);
  EXPECT_NE(DegreesPerCountForCmPer360(cm, 1600), exact);  // what the float alone would give
  EXPECT_THAT(GetTurnRates(s, cm, 1600).x * 180 / kPi, Near(exact, 1e-15));
  // cm/360 changed some other way (quick settings, a scenario's own cm/360): cm/360 wins.
  EXPECT_DOUBLE_EQ(GetDegreesPerCount(s, 30, 1600), DegreesPerCountForCmPer360(30, 1600));
  // The typed number belongs to its scale: switching scale without retyping ignores it.
  s.mutable_sensitivity()->set_scale("Overwatch");
  EXPECT_DOUBLE_EQ(GetDegreesPerCount(s, cm, 1600), DegreesPerCountForCmPer360(cm, 1600));
  // Vertical ratio and invert apply on top.
  s.mutable_sensitivity()->set_scale("Valorant");
  s.mutable_sensitivity()->set_vertical_ratio(0.8);
  s.mutable_sensitivity()->set_invert_y(true);
  TurnRates rates = GetTurnRates(s, cm, 1600);
  EXPECT_DOUBLE_EQ(rates.y, -rates.x * 0.8);
}

TEST(SensFormatTest, Format) {
  EXPECT_EQ(FormatSens(0.35), "0.35");
  EXPECT_EQ(FormatSens(45), "45");
  EXPECT_EQ(FormatSens(0.123456789), "0.123457");
  EXPECT_EQ(FormatSens(2.5, 2), "2.5");
}

}  // namespace
}  // namespace aim
