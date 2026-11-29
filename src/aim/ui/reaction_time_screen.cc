#include "reaction_time_screen.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "absl/strings/ascii.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/util.h"
#include "aim/core/application.h"
#include "aim/core/settings_manager.h"
#include "aim/graphics/renderer.h"
#include "aim/ui/ui_style.h"
#include "imgui/backends/imgui_impl_sdl3.h"

namespace aim {
namespace {

struct ReactionTimeOptions {
  bool is_audio = false;
  float min_time = 1.0f;
  float max_time = 3.0f;
};

struct ReactionTimeResult {
  i64 reaction_micros = -1;
  bool click_too_early = false;
};

class SingleReactionTimeScreen : public Screen {
 public:
  SingleReactionTimeScreen(Application* app,
                           const Settings& settings,
                           const ReactionTimeOptions& options,
                           ReactionTimeResult* result)
      : Screen(*app), settings_(settings), result_(result), options_(options) {
    app->SetPresentMode(settings.present_mode());
  }

  void OnEvents(std::span<SDL_Event> events) override {
    for (const SDL_Event& event : events) {
      if (IsQuitEvent(event)) {
        app_.RequestExit();
      }
      OnEvent(event);
    }
  }

  void OnEvent(const SDL_Event& event) {
    if (IsEscapeKeyDown(event)) {
      PopSelf();
    }
    if (IsMappableKeyDownEvent(event)) {
      bool waiting_for_reaction = react_start_time_ > 0;
      if (waiting_for_reaction) {
        i64 now_micros = stopwatch_.GetElapsedMicros();
        result_->reaction_micros = now_micros - react_start_time_;
      } else {
        result_->click_too_early = true;
      }
      PopSelf();
    }
  }

  void DrawSquare(ImU32 color) {
    ScreenInfo screen = app_.screen_info();
    float char_x = ImGui::GetDefaultCharSizeX();
    float width = char_x * 14;

    ImVec2 upper_left;
    upper_left.x = screen.center.x - width;
    upper_left.y = screen.center.y - width;

    ImVec2 bottom_right;
    bottom_right.x = screen.center.x + width;
    bottom_right.y = screen.center.y + width;

    ImGui::GetWindowDrawList()->AddRectFilled(upper_left, bottom_right, color);
  }

  void OnTick() override {
    if (initial_wait_time_seconds_ < 0) {
      // Initialize
      stopwatch_.Start();
      initial_wait_time_seconds_ = app_.rand().GetInRange(1, 3);

      ImGui::NewSdlFrame();
      app_.BeginFullscreenWindow();

      if (options_.is_audio) {
        ScreenInfo screen = app_.screen_info();
        auto bold = app_.font_manager().UseLargeBold();
        std::string message = "Click after sound";
        ImVec2 text_size = ImGui::CalcTextSize(message.c_str());
        ImGui::SetCursorPosX(app_.screen_info().center.x - text_size.x * 0.5);
        ImGui::SetCursorPosY(app_.screen_info().center.y - text_size.y * 0.5);
        ImGui::Text(message);
      } else {
        // Visual
        DrawSquare(IM_COL32(255, 0, 0, 255));
      }

      ImGui::End();
      app_.renderer().RenderImGui();
      return;
    }

    i64 now_micros = stopwatch_.GetElapsedMicros();
    if (MicrosToSeconds(now_micros) > 10) {
      // No reaction. Just return;
      PopSelf();
      return;
    }

    bool waiting_for_reaction = react_start_time_ > 0;
    if (!waiting_for_reaction) {
      // See if we should play audio/visual cue.
      bool show_cue = MicrosToSeconds(now_micros) >= initial_wait_time_seconds_;
      if (show_cue) {
        react_start_time_ = now_micros;

        if (options_.is_audio) {
          app_.sound_manager().PlayLoadedSound(settings_.sounds().click_kill());
        } else {
          react_start_time_ = stopwatch_.GetElapsedMicros();
          ImGui::NewSdlFrame();
          app_.BeginFullscreenWindow();
          DrawSquare(IM_COL32(0, 255, 0, 255));
          ImGui::End();
          app_.renderer().RenderImGui(ImColor(0.0f, 0.0f, 0.0f, 1.0f));
        }
      }
    }
  }

  Settings settings_;
  ReactionTimeResult* result_;
  Stopwatch stopwatch_;

  float initial_wait_time_seconds_ = -1;
  i64 react_start_time_ = -1;
  ReactionTimeOptions options_;
};

class ReactionTimeScreen : public UiScreen {
 public:
  explicit ReactionTimeScreen() : UiScreen() {
    settings_ = app_.settings_manager().GetCurrentSettings();
    app_.sound_manager().LoadSounds(settings_);
  }

 protected:
  void DrawScreen() override {
    if (app_.BeginFullscreenWindow()) {
      DrawScreenInternal();
    }
    ImGui::End();
  }

  void DrawScreenInternal() {
    using namespace ui::color;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    float font = ImGui::GetFontSize();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ui::DrawBackdrop(dl, ImVec2(0, 0), display);

    ImGui::SetCursorScreenPos(ImVec2(font, font * 0.8f));
    if (ImGui::Button(std::format("{}  Back", icons::kArrowBack).c_str())) {
      PopSelf();
    }

    float card_w = std::min(display.x - font * 4, font * 30);
    float x0 = std::round((display.x - card_w) * 0.5f);
    ImGui::SetCursorScreenPos(ImVec2(x0, std::round(display.y * 0.14f)));
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(x0 + card_w);
    ui::Caption("Reaction test", kAccentSoft);
    {
      auto f = app_.font_manager().UseDisplay(std::round(font * 1.7f));
      ImGui::TextUnformatted("How fast are you?");
    }
    ui::MutedText(options_.is_audio
                      ? "Wait for the sound, then click or press any key as fast as you can."
                      : "Wait for the red square to turn green, then click or press any key as "
                        "fast as you can.");
    ui::MutedText("Going early doesn't count. Esc leaves.");
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, font * 0.6f));

    int type = options_.is_audio ? 1 : 0;
    if (ui::SegmentedControl("Type", &type, {"Visual", "Audio"})) {
      options_.is_audio = type == 1;
    }
    ImGui::Dummy(ImVec2(0, font * 0.4f));
    std::string key = settings_.keybinds().restart_scenario().mapping1();
    std::string start = reaction_times_.empty() && !too_early_ ? "Start" : "Go again";
    if (!key.empty()) {
      start += std::format("   ({})", key);
    }
    if (ui::PrimaryButton(std::format("{}  {}", icons::kPlayArrow, start),
                          ImVec2(card_w, std::round(font * 2.6f)))) {
      StartRun();
    }
    ImGui::Dummy(ImVec2(0, font * 1.2f));

    if (too_early_) {
      auto f = app_.font_manager().UseSemiBold(std::round(font * 1.3f));
      ImGui::PushStyleColor(ImGuiCol_Text, kWarning);
      ImGui::TextUnformatted("Too soon. Wait for the cue.");
      ImGui::PopStyleColor();
      ImGui::Dummy(ImVec2(0, font * 0.4f));
    }

    if (!reaction_times_.empty()) {
      auto ms = [](i64 micros) { return std::format("{} ms", MaybeIntToString(micros / 1000.0f, 0)); };
      i64 last = reaction_times_.back();
      i64 best = *std::min_element(reaction_times_.begin(), reaction_times_.end());
      int n = std::min<int>(5, reaction_times_.size());
      i64 sum = 0;
      for (int i = 0; i < n; ++i) {
        sum += reaction_times_[reaction_times_.size() - 1 - i];
      }
      float col = std::floor(card_w / 3);
      float y = ImGui::GetCursorScreenPos().y;
      auto stat = [&](int i, const std::string& caption, const std::string& value,
                      const ImVec4& color) {
        ImGui::SetCursorScreenPos(ImVec2(x0 + col * i, y));
        ImGui::BeginGroup();
        ui::BigStat(caption, value, "", color);
        ImGui::EndGroup();
      };
      stat(0, "Last", ms(last), last == best ? kHighlight : kText);
      stat(1, "Best", ms(best), kHighlight);
      stat(2, std::format("Average of {}", n), ms(sum / n), kText);
      ImGui::SetCursorScreenPos(ImVec2(x0, ImGui::GetItemRectMax().y + font));

      ui::Caption(std::format("Tries  ·  {}", reaction_times_.size()));
      ImGui::Dummy(ImVec2(0, 2));
      float spacing = std::round(font * 0.45f);
      float cx = x0;
      float cy = ImGui::GetCursorScreenPos().y;
      int shown = 0;
      for (int i = (int)reaction_times_.size() - 1; i >= 0 && shown < 12; --i, ++shown) {
        std::string label = ms(reaction_times_[i]);
        float w = ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.1f;
        if (cx > x0 && cx + w > x0 + card_w) {
          cx = x0;
          cy += font * 1.9f;
        }
        ImGui::SetCursorScreenPos(ImVec2(cx, cy));
        ImGui::PushID(i);
        ui::Chip(label, reaction_times_[i] == best);
        ImGui::PopID();
        cx = ImGui::GetItemRectMax().x + spacing;
      }
    }
    ImGui::EndGroup();
  }

  void OnAttachUi() override {
    if (!waiting_for_result_) {
      return;
    }
    waiting_for_result_ = false;
    too_early_ = false;

    if (result_.click_too_early) {
      too_early_ = true;
      return;
    }

    i64 reaction_time = result_.reaction_micros;
    if (reaction_time > 0) {
      reaction_times_.push_back(reaction_time);
    }
  }

  void StartRun() {
    waiting_for_result_ = true;
    result_ = {};
    PushNextScreen(
        std::make_unique<SingleReactionTimeScreen>(&app_, settings_, options_, &result_));
  }

  void OnEvent(const SDL_Event& event, bool user_is_typing) override {
    if (IsMappableKeyDownEvent(event)) {
      std::string event_name = absl::AsciiStrToLower(GetKeyNameForEvent(event));
      if (KeyMappingMatchesEvent(event_name, settings_.keybinds().restart_scenario())) {
        StartRun();
      }
    }
    if (IsEscapeKeyDown(event)) {
      PopSelf();
    }
  }

 private:
  Settings settings_;
  ReactionTimeResult result_;
  bool waiting_for_result_ = false;
  std::vector<i64> reaction_times_;

  ReactionTimeOptions options_;

  bool too_early_ = false;
};

}  // namespace

std::unique_ptr<UiScreen> CreateReactionTimeScreen() {
  return std::make_unique<ReactionTimeScreen>();
}

}  // namespace aim
