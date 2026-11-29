#include "aim/graphics/crosshair_codes.h"

#include <gtest/gtest.h>

namespace aim {
namespace {

TEST(CrosshairCodesTest, ValorantDefaultsGiveInnerAndOuterLines) {
  std::string error;
  auto result = ImportValorantCrosshairCode("0;P", &error);
  ASSERT_TRUE(result) << error;
  ASSERT_EQ(result->crosshair.layers_size(), 2);
  // Outer first, inner last so the inner lines draw on top.
  const auto& inner = result->crosshair.layers(1);
  ASSERT_TRUE(inner.has_plus());
  EXPECT_NEAR(inner.alpha(), 0.8f, 1e-4);
  EXPECT_GT(inner.plus().horizontal_gap_size(), 0);
  EXPECT_EQ(inner.plus().outline_thickness(), 1);
  EXPECT_EQ(result->source, "Valorant");
}

TEST(CrosshairCodesTest, ValorantDotOnlyCyan) {
  std::string error;
  auto result = ImportValorantCrosshairCode("0;P;c;5;h;0;d;1;z;3;0b;0;1b;0", &error);
  ASSERT_TRUE(result) << error;
  ASSERT_EQ(result->crosshair.layers_size(), 1);
  const auto& dot = result->crosshair.layers(0);
  ASSERT_TRUE(dot.has_dot());
  EXPECT_TRUE(dot.dot().square());
  EXPECT_NEAR(dot.scale(), 2 * 3 / kImportedCrosshairSize, 1e-4);
  EXPECT_EQ(dot.override_color().hex(), "#00FFFF");
}

TEST(CrosshairCodesTest, ValorantCustomColor) {
  std::string error;
  auto result = ImportValorantCrosshairCode("0;P;c;8;u;FF8800FF;1b;0", &error);
  ASSERT_TRUE(result) << error;
  ASSERT_EQ(result->crosshair.layers_size(), 1);
  EXPECT_EQ(result->crosshair.layers(0).override_color().hex(), "#FF8800");
}

TEST(CrosshairCodesTest, ValorantNothingToDraw) {
  std::string error;
  EXPECT_FALSE(ImportValorantCrosshairCode("0;P;0b;0;1b;0", &error));
  EXPECT_FALSE(error.empty());
}

TEST(CrosshairCodesTest, Cs2RoundTrip) {
  Cs2CrosshairFields fields;
  fields.gap = -2.5f;
  fields.outline_thickness = 1;
  fields.red = 10;
  fields.green = 200;
  fields.blue = 30;
  fields.alpha = 180;
  fields.color_index = 5;
  fields.outline = true;
  fields.thickness = 0.5f;
  fields.center_dot = true;
  fields.alpha_enabled = true;
  fields.t_style = true;
  fields.style = 4;
  fields.length = 2.5f;
  std::string code = EncodeCs2CrosshairFields(fields);
  EXPECT_EQ(code.size(), std::string("CSGO-XXXXX-XXXXX-XXXXX-XXXXX-XXXXX").size());
  std::string error;
  auto decoded = DecodeCs2CrosshairFields(code, &error);
  ASSERT_TRUE(decoded) << error;
  EXPECT_NEAR(decoded->gap, -2.5f, 1e-4);
  EXPECT_EQ(decoded->red, 10);
  EXPECT_EQ(decoded->green, 200);
  EXPECT_EQ(decoded->blue, 30);
  EXPECT_EQ(decoded->alpha, 180);
  EXPECT_TRUE(decoded->outline);
  EXPECT_NEAR(decoded->thickness, 0.5f, 1e-4);
  EXPECT_TRUE(decoded->center_dot);
  EXPECT_TRUE(decoded->t_style);
  EXPECT_EQ(decoded->style, 4);
  EXPECT_NEAR(decoded->length, 2.5f, 1e-4);

  auto imported = ImportCrosshairCode(code, &error);
  ASSERT_TRUE(imported) << error;
  EXPECT_EQ(imported->source, "CS2");
  ASSERT_EQ(imported->crosshair.layers_size(), 2);
  EXPECT_TRUE(imported->crosshair.layers(0).plus().t_style());
}

TEST(CrosshairCodesTest, Cs2RejectsDamagedCodes) {
  Cs2CrosshairFields fields;
  fields.length = 3;
  fields.thickness = 1;
  std::string code = EncodeCs2CrosshairFields(fields);
  std::string damaged = code;
  damaged[6] = damaged[6] == 'A' ? 'B' : 'A';
  std::string error;
  EXPECT_FALSE(DecodeCs2CrosshairFields(damaged, &error));
  EXPECT_FALSE(DecodeCs2CrosshairFields("CSGO-AAAA", &error));
  EXPECT_FALSE(DecodeCs2CrosshairFields("CSGO-IIIII-IIIII-IIIII-IIIII-IIIII", &error));
}

// Real codes with known values, from the test suite of the csgo-sharecode library.
struct Cs2Sample {
  const char* code;
  int version;
  int style;
  float gap;
  float length;
  float thickness;
  int red, green, blue, alpha;
  bool center_dot;
  bool t_style;
  bool outline;
  int screen_height;
};

TEST(CrosshairCodesTest, Cs2RealCodesDecode) {
  const Cs2Sample samples[] = {
      {"CSGO-Cn37R-YE7vo-pLCAL-aURmZ-z6zkG", 1, 2, -1.3f, 4.6f, 1.2f, 175, 81, 213, 137, true, true, true, 0},
      {"CSGO-LibdP-VCVEd-ESayK-rSivi-2UBtG", 1, 3, 1, 5, 0.5f, 50, 250, 50, 200, false, false, false, 0},
      {"CSGO-WsnnD-eHaMw-QNDf9-oxuDh-ydOUD", 1, 2, -2.2f, 10, 0.6f, 50, 250, 50, 200, false, false, true, 0},
      {"CSGO-ZrEjo-yASEP-OAdce-Sf44w-rhK5O", 1, 2, -1.2f, 7.2f, 1.5f, 232, 88, 227, 136, true, true, false, 0},
      {"CSGO-MnUCC-89iG7-2cVar-wy7Yn-amCpF", 3, 6, 4, 8, 3, 252, 15, 192, 255, true, false, true, 1080},
      {"CSGO-tsJdC-2PFX6-fw8qD-6GDaX-rYCUM", 3, 4, 0, 0, 3, 0, 40, 255, 255, true, false, false, 768},
      {"CSGO-cA4U9-hiJwT-Wo9NA-YmTS8-WfH4C", 3, 6, 2, 2, 2, 0, 255, 14, 255, false, false, true, 960},
      {"CSGO-G8oAC-RyvWc-Hi3CZ-voSwn-QJbfE", 4, 8, 25, 7, 20, 124, 57, 57, 255, true, false, true, 768},
      {"CSGO-sP6xU-TSyN9-sZcO5-2D48M-UppkP", 4, 2, 0, 5, 1, 255, 0, 0, 255, true, false, false, 768},
      {"CSvbPubOq37zTGqtsPTP5QTrp5CB4xFXiKRLfzJsm49ZRe", 101, 2, 0, 5, 1, 255, 0, 0, 255, true, false, false, 768},
      {"CSAB6Oby2JUDOrBRy4jRcsR6JOQdhbszKF9GuKQGhKVwAc", 101, 9, -7, 255, 12, 10, 20, 30, 200, false, true, true, 1440},
  };
  for (const auto& s : samples) {
    SCOPED_TRACE(s.code);
    std::string error;
    auto f = DecodeCs2CrosshairFields(s.code, &error);
    ASSERT_TRUE(f) << error;
    EXPECT_EQ(f->version, s.version);
    EXPECT_EQ(f->style, s.style);
    EXPECT_NEAR(f->gap, s.gap, 1e-4);
    EXPECT_NEAR(f->length, s.length, 1e-4);
    EXPECT_NEAR(f->thickness, s.thickness, 1e-4);
    EXPECT_EQ(f->red, s.red);
    EXPECT_EQ(f->green, s.green);
    EXPECT_EQ(f->blue, s.blue);
    EXPECT_EQ(f->alpha, s.alpha);
    EXPECT_EQ(f->center_dot, s.center_dot);
    EXPECT_EQ(f->t_style, s.t_style);
    EXPECT_EQ(f->outline, s.outline);
    if (s.version != 1) {
      EXPECT_EQ(f->screen_height, s.screen_height);
    }
    EXPECT_TRUE(ImportCrosshairCode(s.code, &error) || s.length == 0) << error;
  }
}

TEST(CrosshairCodesTest, Cs2NewFormatRoundTrip) {
  Cs2CrosshairFields fields;
  fields.version = 101;
  fields.style = 4;
  fields.gap = -3;
  fields.length = 6;
  fields.thickness = 2;
  fields.outline_mode = 1;
  fields.center_dot = true;
  fields.screen_height = 1080;
  std::string code = EncodeCs2CrosshairFields(fields);
  EXPECT_EQ(code.size(), 46u);
  std::string error;
  auto decoded = DecodeCs2CrosshairFields(code, &error);
  ASSERT_TRUE(decoded) << error;
  EXPECT_EQ(decoded->version, 101);
  EXPECT_NEAR(decoded->gap, -3, 1e-4);
  EXPECT_NEAR(decoded->length, 6, 1e-4);
  EXPECT_EQ(decoded->outline_mode, 1);
  EXPECT_TRUE(decoded->center_dot);
  EXPECT_EQ(decoded->screen_height, 1080);
}

TEST(CrosshairCodesTest, GyarRoundTrip) {
  Crosshair crosshair;
  auto* layer = crosshair.add_layers();
  layer->mutable_plus()->set_t_style(true);
  layer->set_rotation(45);
  crosshair.add_layers()->mutable_circle()->set_segments(4);
  std::string code = ExportCrosshairCode(crosshair, 17.5f);
  EXPECT_TRUE(code.starts_with("GYAR1-")) << code;
  std::string error;
  auto imported = ImportCrosshairCode(code, &error);
  ASSERT_TRUE(imported) << error;
  EXPECT_EQ(imported->source, "gyar");
  EXPECT_NEAR(imported->crosshair_size, 17.5f, 1e-4);
  ASSERT_EQ(imported->crosshair.layers_size(), 2);
  EXPECT_TRUE(imported->crosshair.layers(0).plus().t_style());
  EXPECT_EQ(imported->crosshair.layers(0).rotation(), 45);
  EXPECT_EQ(imported->crosshair.layers(1).circle().segments(), 4);
}

TEST(CrosshairCodesTest, ImportsFpsAimForgeCodes) {
  Crosshair crosshair;
  crosshair.add_layers()->mutable_circle()->set_segments(3);
  std::string code = ExportCrosshairCode(crosshair, 12);
  ASSERT_TRUE(code.starts_with("GYAR1-"));
  std::string legacy = "FAF1-" + code.substr(6);
  std::string error;
  auto imported = ImportCrosshairCode(legacy, &error);
  ASSERT_TRUE(imported) << error;
  EXPECT_NEAR(imported->crosshair_size, 12, 1e-4);
  ASSERT_EQ(imported->crosshair.layers_size(), 1);
  EXPECT_EQ(imported->crosshair.layers(0).circle().segments(), 3);
}

TEST(CrosshairCodesTest, UnknownCodes) {
  std::string error;
  EXPECT_FALSE(ImportCrosshairCode("", &error));
  EXPECT_FALSE(ImportCrosshairCode("hello", &error));
  EXPECT_FALSE(ImportCrosshairCode("FAF1-150-!!!", &error));
  EXPECT_FALSE(ImportCrosshairCode("GYAR1-150-!!!", &error));
}

}  // namespace
}  // namespace aim
