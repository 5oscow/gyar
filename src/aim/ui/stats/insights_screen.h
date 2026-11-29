#pragma once

#include <memory>

#include "aim/ui/ui_screen.h"

namespace aim {

// Charts and takeaways across the whole run history: activity, streaks, personal bests, and per
// scenario trends.
std::unique_ptr<UiScreen> CreateInsightsScreen();

}  // namespace aim
