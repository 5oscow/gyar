#pragma once

#include <memory>
#include <optional>
#include <string>

#include "aim/common/object_type.h"

namespace aim {

class Application;

float GetDefaultObjectBrowserWidth();

class ObjectBrowser {
 public:
  virtual ~ObjectBrowser() {}

  struct Result {
    std::optional<std::string> selected_object_name{};
    std::optional<std::string> copy_object_name{};
    std::optional<std::string> edit_object_name{};
    std::optional<std::string> create_level_playlist_for_scenario{};
    // The "New" button in the toolbar was clicked.
    bool create_new_clicked = false;
  };

  virtual void Draw(Result* result) = 0;

  // Scenarios can be shown as a grid of cards with pictures instead of a list.
  virtual bool IsGridView() const {
    return false;
  }
};

std::unique_ptr<ObjectBrowser> CreateObjectBrowser(ObjectType type, bool is_selector = false);

void DrawStarButton(ObjectType type, const std::string& name, Application& app);

}  // namespace aim
