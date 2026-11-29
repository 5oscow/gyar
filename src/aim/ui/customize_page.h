#pragma once

#include <memory>
#include <string>

namespace aim {

class CustomizePage {
 public:
  virtual ~CustomizePage() {}
  // Draws the page into the space available.
  virtual void Draw() = 0;
};

std::unique_ptr<CustomizePage> CreateCustomizePage();

// Opens a section of the page the next time it's drawn ("crosshair", "theme", "interface",
// "hud", "hit", "sounds").
void RequestCustomizeSection(const std::string& section);

}  // namespace aim
