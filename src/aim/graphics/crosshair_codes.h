#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "aim/proto/crosshair.pb.h"

// Converting crosshairs to and from share codes: gyar's own codes (exact) and codes from
// other games (as close as our layers allow).
namespace aim {

// The crosshair size the converted crosshairs are designed for. Other games measure crosshairs in
// pixels at 1080p, which this size turns into our layer units.
inline constexpr float kImportedCrosshairSize = 20;

struct ImportedCrosshair {
  Crosshair crosshair;
  // Set settings.crosshair_size to this for the crosshair to look as in the other game.
  float crosshair_size = kImportedCrosshairSize;
  // Where the code came from ("Valorant", "CS2", "gyar").
  std::string source;
  // What could not be carried over, for the user.
  std::string notes;
};

// Recognises the kind of code and converts it. Returns an error message on failure.
std::optional<ImportedCrosshair> ImportCrosshairCode(std::string_view code, std::string* error);

// Valorant profile codes like "0;P;c;5;h;0;0l;4;0o;2;0a;1;0f;0;1b;0". Uses the primary profile.
std::optional<ImportedCrosshair> ImportValorantCrosshairCode(std::string_view code,
                                                             std::string* error);

// CS2 / CS:GO share codes like "CSGO-XXXXX-XXXXX-XXXXX-XXXXX-XXXXX".
std::optional<ImportedCrosshair> ImportCs2CrosshairCode(std::string_view code, std::string* error);

// gyar codes ("GYAR1-..."), which hold the crosshair exactly. Import also takes the identical
// "FAF1-..." codes from FpsAimForge, which gyar was forked from.
std::string ExportCrosshairCode(const Crosshair& crosshair, float crosshair_size);
std::optional<ImportedCrosshair> ImportGyarCrosshairCode(std::string_view code, std::string* error);

// The decoded fields of a CS2 share code, exposed for tests. Covers the old "CSGO-" codes (versions
// 1, 3 and 4) and the 44 character "CS..." codes CS2 makes now.
struct Cs2CrosshairFields {
  // 1, 3 or 4 for "CSGO-" codes; 101 for "CS..." codes.
  int version = 1;
  int style = 4;
  bool center_dot = false;
  bool t_style = false;
  int red = 50;
  int green = 250;
  int blue = 50;
  int alpha = 200;
  // Version 1 only: CS units (640x480 scaled to the screen) and a colour preset.
  bool alpha_enabled = true;
  int color_index = 1;
  float outline_thickness = 1;
  // Version 1 and 3: whether there's an outline.
  bool outline = false;
  // Version 4 and CS codes: 0 none, 1 full, 2 half.
  int outline_mode = 0;
  // In CS units for version 1, pixels at screen_height otherwise.
  float gap = 0;
  float length = 0;
  float thickness = 0;
  int screen_height = 0;
};
std::optional<Cs2CrosshairFields> DecodeCs2CrosshairFields(std::string_view code,
                                                           std::string* error);
// Encodes fields back into a share code (for tests and exporting to CS2).
std::string EncodeCs2CrosshairFields(const Cs2CrosshairFields& fields);

}  // namespace aim
