#pragma once

#include <span>
#include <string>

#include "aim/common/simple_types.h"
#include "aim/core/screen.h"
#include "aim/ui/ui_app.h"

namespace aim {

class Application;

class UiScreen : public Screen {
 public:
  UiScreen() : Screen(GetUiApp()) {}
  explicit UiScreen(Application& app) : Screen(app) {}
  virtual ~UiScreen() {}

 protected:
  virtual void DrawScreen() = 0;
  virtual void Render();
  virtual void OnAttachUi() {}
  virtual void OnDetachUi() {}
  // Whether the menus' live background goes behind this screen. Screens that render a scene of
  // their own under the UI (a theme or room being edited) return false while they do.
  virtual bool WantsLiveBackground() {
    return true;
  }
  // Whether to dim the live background further behind this screen (see ui::DrawFocusScrim).
  // Screens that put their content on glass panels of their own return false.
  virtual bool WantsFocusScrim() {
    return true;
  }

  virtual void OnEvent(const SDL_Event& event, bool user_is_typing) {}

  void OnEvents(std::span<SDL_Event> events) override;

  void OnTickStart() override;
  void OnTick() override;
  void OnAttach() override;
  void OnDetach() override;

  void HandleDefaultScenarioEvents(const SDL_Event& event,
                                   bool user_is_typing,
                                   const std::string& scenario_name);

 private:
  bool has_rendered_ = false;
  i64 last_event_time_micros_ = -1;
};

}  // namespace aim
