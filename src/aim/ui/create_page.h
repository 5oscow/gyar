#pragma once

#include <memory>

namespace aim {

class CreatePage {
 public:
  virtual ~CreatePage() {}
  // Draws the page into the space available.
  virtual void Draw() = 0;
};

std::unique_ptr<CreatePage> CreateCreatePage();

}  // namespace aim
