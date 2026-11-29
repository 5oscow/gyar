#pragma once

#include <memory>

#include "aim/ui/ui_screen.h"

namespace aim {

// Voltaic benchmark ranks from the best scores of the imported KovaaK's scenarios: the overall
// rank and energy per tier, energy per subcategory, and every scenario against its thresholds.
std::unique_ptr<UiScreen> CreateBenchmarksScreen();

}  // namespace aim
