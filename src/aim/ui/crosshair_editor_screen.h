#pragma once

#include <memory>
#include <string>

#include "aim/ui/ui_screen.h"

namespace aim {

struct CrosshairEditorOptions {
  // Open straight into this crosshair (leaving the editor goes back to where it was opened from
  // instead of the list).
  std::string selected_crosshair;
  // Open straight into a new crosshair.
  bool create_new = false;
  // Make the crosshair the one in use once it is saved.
  bool use_after_save = false;
};

std::unique_ptr<UiScreen> CreateCrosshairEditorScreen(CrosshairEditorOptions options = {});

}  // namespace aim
