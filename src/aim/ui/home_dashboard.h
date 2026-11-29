#pragma once

#include <memory>

namespace aim {

class HomeDashboard {
 public:
  virtual ~HomeDashboard() {}
  // Draws the page into the space available.
  virtual void Draw() = 0;
};

std::unique_ptr<HomeDashboard> CreateHomeDashboard();

}  // namespace aim
