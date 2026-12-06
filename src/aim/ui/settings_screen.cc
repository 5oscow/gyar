#include "settings_screen.h"

#include <format>
#include <functional>

#include "SDL3/SDL.h"  // IWYU pragma: keep
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "aim/audio/sound_manager.h"
#include "aim/common/field.h"
#include "aim/common/files.h"
#include "aim/common/imgui_ext.h"
#include "aim/common/mat_icons.h"
#include "aim/common/proto_util.h"
#include "aim/common/search.h"
#include "aim/common/system.h"
#include "aim/common/util.h"
#include "aim/core/application.h"
#include "aim/core/displays.h"
#include "aim/core/local_store.h"
#include "aim/core/sensitivity.h"
#include "aim/core/settings_manager.h"
#include "aim/proto/common.pb.h"
#include "aim/ui/crosshair_editor_screen.h"
#include "aim/ui/theme_editor_screen.h"
#include "aim/ui/ui_style.h"
#include "google/protobuf/util/message_differencer.h"
#include "imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"

namespace aim {
namespace {

constexpr const char* kPresentModeHelpText = R"AIMS(
PACED VSYNC never tears. SCANLINE SYNC keeps its tear line near the top or bottom edge of the screen, with much less latency. IMMEDIATE has the least latency, but tears all over the picture.

PACED VSYNC:
  Shows one complete frame per monitor refresh, rendered just before the refresh so it carries the newest aim. Input, game logic and motion blur keep running at full speed in between. The screen never tears. On macOS, vsync adds about one refresh of delay before each frame reaches the screen.

SCANLINE SYNC:
  Shows one frame per refresh, sent straight to the display (no vsync wait) just as the refresh starts, so its tear line falls near the top or bottom edge of the screen instead of across the middle. Input, game logic and motion blur keep running in between. With motion blur on, the finished frame is turned to the newest mouse movement just before it is sent (about 1 ms less latency; past a few pixels of turn, the screen's edge would show undrawn area, so fast flicks are turned only part of the way). Works best fullscreen, with a frame cap well above your refresh rate.

IMMEDIATE:
  Shows every frame the moment it is done. The lowest possible latency, but the picture tears (visible during fast flicks).

MAILBOX:
  Renders without waiting and lets the system compositor show the latest frame each refresh. Usually tear-free, but adds the compositor's frame of delay.

VSYNC:
  Plain vsync: frames queue up behind the refresh. Never tears, but adds input lag.
)AIMS";

inline const std::vector<std::pair<ScenarioSettingsStoreType, std::string>>
    kScenarioSettingsStoreTypes{
        {ScenarioSettingsStoreType::STORE_GLOBALLY, "Global"},
        {ScenarioSettingsStoreType::STORE_PER_SCENARIO, "Scenario"},
    };

class SoundInputDialog {
 public:
  void NotifyOpen(std::string* sound_name_out, Application& app) {
    sound_name_out_ = sound_name_out;
    sound_names_ = app.sound_manager().ListSounds();
    popup_.Open();
    search_text_ = "";
  }

  bool Draw(Application& app) {
    if (sound_name_out_ == nullptr) {
      return false;
    }
    ImGui::IdGuard cid("SoundInputDialogContent");
    bool selected = false;
    if (popup_.Begin()) {
      float char_x = ImGui::GetDefaultCharSizeX();
      ImGui::SetNextItemWidth(char_x * 40);
      ImGui::InputTextWithHint("##SearchInput", icons::kSearch, &search_text_);

      ImGui::SpacedSeparator();
      float max_height = ImGui::GetIO().DisplaySize.y * 0.4f;
      ImGui::BeginChild("SoundsContent", ImVec2(0, max_height));

      // auto search_words = GetSearchWords(search_text_);

      ImGui::LoopId loop_id;
      for (const std::string& sound_name : sound_names_) {
        if (FuzzyMatch(sound_name, search_text_)) {
          auto lid = loop_id.Get();

          if (ImGui::Button(icons::kPlayArrow)) {
            SoundItem item;
            item.set_name(sound_name);
            app.sound_manager().LoadAndPlaySound(item);
          }
          ImGui::SameLine();
          if (ImGui::Button(sound_name)) {
            *sound_name_out_ = sound_name;
            selected = true;
            popup_.Close();
          }
        }
      }

      ImGui::EndChild();
      ImGui::SpacedSeparator();

      if (ImGui::Button("Cancel")) {
        popup_.Close();
      }

      popup_.End();
    }
    return selected;
  }

 private:
  ImGui::Popup popup_{"SoundInputDialog"};
  std::string* sound_name_out_ = nullptr;
  std::vector<std::string> sound_names_;
  std::string search_text_;
};

struct KeybindItem {
  std::string label;
  std::string help_text;
  KeyMapping* mapping;
  int is_capturing_index = 0;
};

const std::vector<std::pair<PresentMode, std::string>> kPresentModes{
    {PresentMode::PRESENT_MODE_PACED_VSYNC, "Paced vsync (no tearing)"},
    {PresentMode::PRESENT_MODE_SCANLINE_SYNC, "Scanline sync (tear at the edge)"},
    {PresentMode::PRESENT_MODE_IMMEDIATE, "Immediate"},
    {PresentMode::PRESENT_MODE_VSYNC, "Vsync"},
    {PresentMode::PRESENT_MODE_MAILBOX, "Mailbox"},
};

const std::vector<std::pair<MsaaLevel, std::string>> kMsaaLevels{
    {MsaaLevel::MSAA_LEVEL_2X, "2x"},
    {MsaaLevel::MSAA_LEVEL_4X, "4x"},
    {MsaaLevel::MSAA_LEVEL_8X, "8x"},
    {MsaaLevel::MSAA_LEVEL_OFF, "Disabled"},
};

const char* kQuickSettingsHelpText =
    "Hold the key to bring up a settings menu which will close when the key is released. Scroll "
    "wheel can be used to adjust mouse sensitivity.";
const char* kAdjustCrosshairSizeHelpText =
    "Hold the key to enable using the scroll wheel to adjust crosshair size.";
const char* kAdjustHealthBarSizeHelpText =
    "Hold the key to enable using the scroll wheel to adjust health bar size.";

enum class SettingsSection : int {
  MOUSE = 0,
  VIDEO = 1,
  VISUALS = 2,
  GAMEPLAY = 3,
  KEYBINDS = 4,
  SOUNDS = 5,
  SCENARIO_SETTINGS = 6,
  DYNAMIC_ITEMS = 7,
  BACKUPS = 8,
  ABOUT = 9,
};

struct SettingsSectionInfo {
  SettingsSection section;
  const char* icon;
  const char* title;
  const char* subtitle;
};

const SettingsSectionInfo kSettingsSections[] = {
    {SettingsSection::MOUSE, icons::kMouse, "Mouse", "Sensitivity, DPI and field of view"},
    {SettingsSection::VIDEO,
     icons::kMonitor,
     "Video",
     "Frame rate, presentation, anti-aliasing and motion blur"},
    {SettingsSection::VISUALS,
     icons::kMyLocation,
     "Visuals",
     "The room theme, the crosshair and health bars"},
    {SettingsSection::GAMEPLAY,
     icons::kSportsEsports,
     "Gameplay",
     "How runs start, timing aids, replays and movement"},
    {SettingsSection::KEYBINDS,
     icons::kKeyboard,
     "Keybinds",
     "Click a binding, then press a key or mouse button"},
    {SettingsSection::SOUNDS, icons::kVolumeUp, "Sounds", "Feedback sounds during a run"},
    {SettingsSection::SCENARIO_SETTINGS,
     icons::kTune,
     "Per scenario",
     "Which settings are remembered separately for each scenario"},
    {SettingsSection::DYNAMIC_ITEMS,
     icons::kAutoAwesome,
     "Dynamic items",
     "cm/360 variations used by generated playlists and guides"},
    {SettingsSection::BACKUPS,
     icons::kBackup,
     "Backups",
     "Automatic copies of your stats database"},
    {SettingsSection::ABOUT,
     icons::kInfo,
     "About",
     "Data folder, diagnostics and community links"},
};

const char* kSettingsSectionKey = "SettingsSection";

class SettingsScreen : public UiScreen {
 public:
  explicit SettingsScreen(const std::string& scenario_id)
      : UiScreen(),
        updater_(UpdaterForScenario(app_.settings_manager(), scenario_id)),
        scenario_id_(scenario_id) {
    original_settings_ = updater_.settings;
    auto saved_section = app_.local_store().GetInt(kSettingsSectionKey);
    if (saved_section && *saved_section >= 0 && *saved_section <= (int)SettingsSection::ABOUT) {
      section_ = static_cast<SettingsSection>(*saved_section);
    }
    theme_names_ = app_.settings_manager().ListThemes();
    crosshair_names_ = app_.settings_manager().ListCrosshairs();
    Settings settings = app_.settings_manager().GetCurrentSettings();

    keybind_items_ = {
        {"Fire", "", updater_.settings.mutable_keybinds()->mutable_fire()},
        {"Restart Scenario", "", updater_.settings.mutable_keybinds()->mutable_restart_scenario()},
        {"Next Scenario", "", updater_.settings.mutable_keybinds()->mutable_next_scenario()},
        {"Edit Scenario", "", updater_.settings.mutable_keybinds()->mutable_edit_scenario()},
        {"Quick Settings",
         kQuickSettingsHelpText,
         updater_.settings.mutable_keybinds()->mutable_quick_settings()},
        {"Quick Metronome", "", updater_.settings.mutable_keybinds()->mutable_quick_metronome()},
        {"Adjust Crosshair Size",
         kAdjustCrosshairSizeHelpText,
         updater_.settings.mutable_keybinds()->mutable_adjust_crosshair_size()},
        {"Adjust Health Bar Size",
         kAdjustHealthBarSizeHelpText,
         updater_.settings.mutable_keybinds()->mutable_adjust_health_bar_size()},
        {"Strafe Left", "", updater_.settings.mutable_keybinds()->mutable_left()},
        {"Strafe Right", "", updater_.settings.mutable_keybinds()->mutable_right()},
        {"Move Forward", "", updater_.settings.mutable_keybinds()->mutable_forward()},
        {"Move Back", "", updater_.settings.mutable_keybinds()->mutable_back()},
    };
  }

 protected:
  float CurrentDpi() const {
    float dpi = updater_.settings.dpi();
    return dpi > 0 ? dpi : 800;
  }

  float CurrentCmPer360() const {
    float cm = updater_.settings.cm_per_360();
    return cm > 0 ? cm : 45;
  }

  // The turn rate in force (from the precise typed sensitivity when it still matches cm/360).
  double CurrentDegreesPerCount() const {
    return GetDegreesPerCount(updater_.settings, CurrentCmPer360(), CurrentDpi());
  }

  // Makes `value` in `scale` (the active scale) the sensitivity: cm/360 is saved from it and the
  // number itself is kept in full precision.
  void SetSens(const SensScale& scale, double value) {
    std::optional<double> dpc =
        scale.DegreesPerCount(value, GetSensContext(updater_.settings, CurrentDpi()));
    if (!dpc.has_value()) {
      return;
    }
    float cm = CmPer360ToSave(*dpc, CurrentDpi());
    if (std::isfinite(cm) && cm > 0) {
      updater_.settings.set_cm_per_360(cm);
      updater_.settings.mutable_sensitivity()->set_value(value);
    }
  }

  // The current turn rate in `scale`'s numbers: the typed number itself when it is still in
  // force.
  std::optional<double> CurrentSens(const SensScale& scale) const {
    const SensitivitySettings& sens = updater_.settings.sensitivity();
    SensContext context = GetSensContext(updater_.settings, CurrentDpi());
    if (&scale == &GetSensScales().SensScaleFor(sens) && sens.has_value()) {
      std::optional<double> typed = scale.DegreesPerCount(sens.value(), context);
      if (typed.has_value() && CmPer360ToSave(*typed, CurrentDpi()) == CurrentCmPer360()) {
        return sens.value();
      }
    }
    return scale.SensForDegreesPerCount(CurrentDegreesPerCount(), context);
  }

  // A searchable dropdown of scales. Returns true when the selection changed.
  bool ScaleDropdown(const char* id, bool fov_scales, std::string* name, float width) {
    const SensScales& scales = GetSensScales();
    const SensScale* current =
        fov_scales ? &scales.FovScaleFor(*name) : &scales.SensScaleFor([&] {
          SensitivitySettings s;
          s.set_scale(*name);
          return s;
        }());
    bool changed = false;
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo(id, current->name.c_str(), ImGuiComboFlags_HeightLarge)) {
      if (ImGui::IsWindowAppearing()) {
        scale_filter_.clear();
        ImGui::SetKeyboardFocusHere();
      }
      ImGui::SetNextItemWidth(-1);
      ImGui::InputTextWithHint("##Filter", "Search", &scale_filter_);
      std::string filter = absl::AsciiStrToLower(scale_filter_);
      for (const SensScale& scale : scales.all()) {
        if (fov_scales ? !scale.has_fov() : !scale.has_sens()) {
          continue;
        }
        if (!filter.empty() &&
            absl::AsciiStrToLower(scale.name).find(filter) == std::string::npos) {
          continue;
        }
        std::string label = scale.name;
        if (scale.from_user_file) {
          label += "  (your file)";
        }
        bool selected = &scale == current;
        if (ImGui::Selectable(std::format("{}##{}", label, scale.name).c_str(), selected)) {
          *name = scale.name;
          changed = true;
        }
        if (selected && ImGui::IsWindowAppearing()) {
          ImGui::SetItemDefaultFocus();
        }
      }
      ImGui::EndCombo();
    }
    return changed;
  }

  // A number input in double precision. Returns the new value when the user changed it.
  std::optional<double> InputSens(const char* id, double value, float width, double step) {
    double edited = value;
    ImGui::SetNextItemWidth(width);
    if (ImGui::InputDouble(id, &edited, step, step * 10, "%.6g") && edited != value &&
        std::isfinite(edited) && edited > 0) {
      return edited;
    }
    return {};
  }

  void DrawMouseSection() {
    Settings& settings = updater_.settings;
    // Read through `sens`; written only on a change (an empty message would count as an edit).
    const SensitivitySettings& sens = settings.sensitivity();
    const SensScales& scales = GetSensScales();
    const SensScale& scale = scales.SensScaleFor(sens);
    bool distance_scale = scale.name == kCmPer360ScaleName;
    // Numbers that stay put when DPI, FOV or the custom yaw change, the way they would in game.
    std::optional<double> sens_before = CurrentSens(scale);
    std::optional<double> vertical_before;
    if (sens.vertical_ratio() > 0) {
      vertical_before = scale.SensForDegreesPerCount(
          CurrentDegreesPerCount() * GetVerticalRatio(sens),
          GetSensContext(settings, CurrentDpi()));
    }
    auto keep_sens = [&]() {
      const SensScale& now = GetSensScales().SensScaleFor(settings.sensitivity());
      SensContext context = GetSensContext(settings, CurrentDpi());
      if (sens_before.has_value()) {
        SetSens(now, *sens_before);
      }
      if (vertical_before.has_value()) {
        if (auto dpc = now.DegreesPerCount(*vertical_before, context)) {
          settings.mutable_sensitivity()->set_vertical_ratio(*dpc / CurrentDegreesPerCount());
        }
      }
    };

    ui::SectionLabel("Sensitivity");
    ImGui::Dummy(ImVec2(0, 2));

    ImGui::FormLabel("Scale");
    std::string scale_name = scale.name;
    if (ScaleDropdown("##SensScale", /*fov_scales=*/false, &scale_name, control_width_ * 1.6f)) {
      // Switching scales keeps how far the mouse turns and shows it in the new scale's numbers.
      double dpc = CurrentDegreesPerCount();
      settings.mutable_sensitivity()->set_scale(scale_name == kCmPer360ScaleName ? "" : scale_name);
      const SensScale& now = GetSensScales().SensScaleFor(settings.sensitivity());
      std::optional<double> converted =
          now.SensForDegreesPerCount(dpc, GetSensContext(settings, CurrentDpi()));
      if (converted.has_value()) {
        SetSens(now, *converted);
      } else {
        settings.mutable_sensitivity()->clear_value();
      }
    }
    ImGui::SameLine();
    ImGui::HelpMarker(
        "The game whose sensitivity numbers you want to use, with the same scales and formulas "
        "as KovaaK's. Switching keeps how far your mouse turns and shows it in the new game's "
        "numbers, so it also works as a converter.");

    const SensScale& active = scales.SensScaleFor(sens);
    if (active.name == kCustomYawScaleName) {
      ImGui::FormLabel("Yaw");
      double yaw = sens.custom_yaw();
      ImGui::SetNextItemWidth(control_width_);
      if (ImGui::InputDouble("##CustomYaw", &yaw, 0, 0, "%.10g") && std::isfinite(yaw) &&
          yaw >= 0 && yaw != sens.custom_yaw()) {
        settings.mutable_sensitivity()->set_custom_yaw(yaw);
        keep_sens();
      }
      ImGui::SameLine();
      ImGui::HelpMarker(
          "Degrees the game turns per mouse count at sensitivity 1 (0.022 for Source games, "
          "0.07 for Valorant, 0.0066 for Overwatch).");
    }

    if (active.name != kCmPer360ScaleName) {
      ImGui::FormLabel(active.name == kCustomYawScaleName ? "Sensitivity" : active.name);
      std::optional<double> current = CurrentSens(active);
      if (current.has_value()) {
        double step = *current >= 100 ? 1 : *current >= 10 ? 0.1 : *current >= 1 ? 0.01 : 0.001;
        if (auto edited = InputSens("##SensValue", *current, control_width_, step)) {
          SetSens(active, *edited);
        }
      } else {
        ImGui::TextDisabled(active.name == kCustomYawScaleName ? "Set the yaw first"
                                                                : "Out of this game's range");
      }
      ImGui::SameLine();
      ImGui::HelpMarker("Type the sensitivity from the game's settings.");
    }

    // Written only when edited (a rounding write every frame would change the saved value).
    ImGui::FormLabel("cm/360");
    {
      const SensScale& cm_scale = *GetSensScales().Find(kCmPer360ScaleName);
      std::optional<double> cm = &active == &cm_scale ? CurrentSens(cm_scale)
                                                      : std::optional<double>(CurrentCmPer360());
      if (auto edited = InputSens("##CmPer360", cm.value_or(CurrentCmPer360()), control_width_, 1)) {
        if (&active == &cm_scale) {
          SetSens(cm_scale, *edited);
        } else {
          settings.set_cm_per_360((float)*edited);
        }
      }
    }
    ImGui::SameLine();
    ImGui::HelpMarker(
        "Mouse movement for a full turn. This is what's saved (per scenario too), whatever scale "
        "you use. Adjust within a run by holding \"s\" and using the scroll wheel.");

    float dpi_before = CurrentDpi();
    ImGui::FormLabel("DPI");
    if (auto edited = InputSens("##Dpi", dpi_before, control_width_, 100)) {
      settings.set_dpi((float)*edited);
    }
    ImGui::SameLine();
    ImGui::HelpMarker(
        "Your mouse DPI (CPI). Changing it keeps your game sensitivity, so cm/360 changes, the "
        "same as changing DPI does in a game.");
    if (CurrentDpi() != dpi_before && !distance_scale) {
      keep_sens();
    }

    ImGui::FormLabel("Separate vertical");
    bool separate = sens.vertical_ratio() > 0;
    if (aim::ui::Toggle("##SeparateVertical", &separate)) {
      if (separate) {
        settings.mutable_sensitivity()->set_vertical_ratio(1);
      } else {
        settings.mutable_sensitivity()->clear_vertical_ratio();
      }
    }
    ImGui::SameLine();
    ImGui::HelpMarker(
        "A different sensitivity for up and down, like KovaaK's vertical sensitivity or a game's "
        "Y multiplier.");
    if (sens.vertical_ratio() > 0) {
      ImGui::FormLabel("Vertical");
      SensContext context = GetSensContext(settings, CurrentDpi());
      double ratio = GetVerticalRatio(sens);
      std::optional<double> vertical =
          active.SensForDegreesPerCount(CurrentDegreesPerCount() * ratio, context);
      if (vertical.has_value()) {
        double step = *vertical >= 100 ? 1 : *vertical >= 10 ? 0.1 : *vertical >= 1 ? 0.01 : 0.001;
        if (auto edited = InputSens("##VerticalSens", *vertical, control_width_, step)) {
          if (auto dpc = active.DegreesPerCount(*edited, context)) {
            settings.mutable_sensitivity()->set_vertical_ratio(*dpc / CurrentDegreesPerCount());
          }
        }
      } else {
        ImGui::TextDisabled("Out of range");
      }
      ImGui::SameLine();
      ImGui::TextDisabled("%s", std::format("{} x horizontal, {} cm/360",
                                            FormatSens(GetVerticalRatio(sens), 4),
                                            FormatSens(settings.cm_per_360() /
                                                           GetVerticalRatio(sens),
                                                       2))
                                    .c_str());
    }

    ImGui::FormLabel("Invert vertical");
    bool invert = sens.invert_y();
    if (aim::ui::Toggle("##InvertY", &invert)) {
      settings.mutable_sensitivity()->set_invert_y(invert);
    }

    {
      double dpc = CurrentDegreesPerCount();
      double counts = 360.0 / dpc;
      ImGui::Dummy(ImVec2(0, 2));
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextFaint);
      ImGui::TextUnformatted(std::format("{} in/360  ·  {} counts/360  ·  {} degrees per count",
                                         FormatSens(settings.cm_per_360() / kCmPerInch, 3),
                                         FormatSens(counts, 1),
                                         FormatSens(dpc, 8))
                                 .c_str());
      ImGui::PopStyleColor();
    }

    GroupGap();
    DrawFovSettings(keep_sens);

    GroupGap();
    DrawSensitivityEquivalents();

    GroupGap();
    DrawCustomScales();
  }

  void DrawFovSettings(const std::function<void()>& keep_sens) {
    Settings& settings = updater_.settings;
    const FovSettings& fov = settings.fov();
    const SensScales& scales = GetSensScales();
    bool sens_uses_fov = scales.SensScaleFor(settings.sensitivity()).sens_depends_on_fov();
    float value_before = fov.value() > 0 ? fov.value() : (float)kDefaultFov;

    ui::SectionLabel("Field of view");
    ImGui::Dummy(ImVec2(0, 2));

    ImGui::FormLabel("Use my FOV");
    bool use_custom = fov.use_custom();
    if (aim::ui::Toggle("##UseCustomFov", &use_custom)) {
      settings.mutable_fov()->set_use_custom(use_custom);
    }
    ImGui::SameLine();
    ImGui::HelpMarker(
        "Off: each scenario uses its own field of view. On: every scenario uses yours, except "
        "scenarios that lock theirs (those with a FOV in the name, and KovaaK's scenarios with "
        "a locked range, which clamp yours to it).");

    ImGui::FormLabel("FOV scale");
    std::string fov_scale = scales.FovScaleFor(fov.scale()).name;
    if (ScaleDropdown("##FovScale", /*fov_scales=*/true, &fov_scale, control_width_ * 1.6f)) {
      settings.mutable_fov()->set_scale(fov_scale == kDefaultFovScaleName ? "" : fov_scale);
    }
    ImGui::SameLine();
    ImGui::HelpMarker(
        "How the number is measured, the way the game you copy it from measures it. "
        "Clamped Horizontal: degrees across the screen. Vertical: degrees top to bottom. "
        "Horizontal (4:3) and (16:9): degrees across a 4:3 or 16:9 screen, so wider screens "
        "see more. Game names use that game's own rule.");

    const SensScale& fov_entry = scales.FovScaleFor(fov.scale());
    ImGui::FormLabel("FOV");
    {
      float value = value_before;
      ImGui::SetNextItemWidth(control_width_);
      if (ImGui::InputFloat("##FovValue", &value, 1, 5, "%.6g") && std::isfinite(value) &&
          value != value_before) {
        settings.mutable_fov()->set_value(std::clamp(value, 1.0f, 179.0f));
      }
    }
    ImGui::SameLine();
    {
      const ScreenInfo& screen = app_.screen_info();
      double aspect = screen.height > 0 ? (double)screen.width / screen.height : 16.0 / 9.0;
      double value = fov.value() > 0 ? fov.value() : kDefaultFov;
      std::optional<FovView> view = ViewForFov(fov_entry.films, value, aspect);
      std::string range;
      if (fov_entry.fov_slider_min > 0 && fov_entry.fov_slider_max > 0) {
        range = fov_entry.fov_slider_min == fov_entry.fov_slider_max
                    ? std::format("  ·  the game uses {}", FormatSens(fov_entry.fov_slider_min))
                    : std::format("  ·  the game allows {}-{}",
                                  FormatSens(fov_entry.fov_slider_min),
                                  FormatSens(fov_entry.fov_slider_max));
      }
      if (view.has_value()) {
        ImGui::TextDisabled("%s",
                            std::format("{}° x {}° on this screen{}",
                                        FormatSens(view->horizontal, 2),
                                        FormatSens(view->vertical, 2),
                                        range)
                                .c_str());
      }
    }
    float value_after = fov.value() > 0 ? fov.value() : (float)kDefaultFov;
    if (sens_uses_fov && value_after != value_before) {
      // Games like Splitgate and PUBG turn faster at a wider FOV for the same number.
      keep_sens();
    }
  }

  void DrawSensitivityEquivalents() {
    float cm_per_360 = updater_.settings.cm_per_360();
    float dpi = CurrentDpi();
    if (cm_per_360 <= 0 || dpi <= 0) {
      return;
    }
    ui::SectionLabel("Same feel in other games");
    ImGui::SameLine();
    ImGui::HelpMarker(
        "The sensitivity that turns the same distance on your mouse pad into a full 360 at your "
        "DPI, and the FOV number that shows the same view on this screen. Click a number to copy "
        "it. Scales that depend on FOV use your FOV number.");
    ImGui::Dummy(ImVec2(0, 2));

    ImGui::SetNextItemWidth(control_width_ * 1.6f);
    ImGui::InputTextWithHint("##EquivalentFilter", "Search games", &equivalent_filter_);
    std::string filter = absl::AsciiStrToLower(equivalent_filter_);

    const ScreenInfo& screen = app_.screen_info();
    double aspect = screen.height > 0 ? (double)screen.width / screen.height : 16.0 / 9.0;
    std::optional<FovView> my_view;
    if (updater_.settings.fov().use_custom()) {
      const FovSettings& fov = updater_.settings.fov();
      my_view = ViewForFov(GetSensScales().FovScaleFor(fov.scale()).films,
                           fov.value() > 0 ? fov.value() : kDefaultFov,
                           aspect);
    }

    SensContext context = GetSensContext(updater_.settings, dpi);
    double dpc = CurrentDegreesPerCount();
    ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                            ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    float height = ImGui::GetTextLineHeightWithSpacing() * 12;
    if (ImGui::BeginTable("##Equivalents", my_view.has_value() ? 3 : 2, flags,
                          ImVec2(control_width_ * 3.4f, height))) {
      ImGui::TableSetupScrollFreeze(0, 1);
      ImGui::TableSetupColumn("Game", ImGuiTableColumnFlags_WidthStretch, 2);
      ImGui::TableSetupColumn("Sensitivity", ImGuiTableColumnFlags_WidthStretch, 1.2f);
      if (my_view.has_value()) {
        ImGui::TableSetupColumn("FOV", ImGuiTableColumnFlags_WidthStretch, 1);
      }
      ImGui::TableHeadersRow();
      for (const SensScale& scale : GetSensScales().all()) {
        if (!scale.has_sens() || scale.name == kCustomYawScaleName) {
          continue;
        }
        if (!filter.empty() &&
            absl::AsciiStrToLower(scale.name).find(filter) == std::string::npos) {
          continue;
        }
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(scale.name.c_str());
        ImGui::TableNextColumn();
        std::optional<double> value = scale.SensForDegreesPerCount(dpc, context);
        if (value.has_value()) {
          std::string text = FormatSens(*value, *value >= 1000 ? 1 : 4);
          if (ImGui::Selectable(std::format("{}##sens{}", text, scale.name).c_str())) {
            ImGui::SetClipboardText(text.c_str());
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Click to copy %s", text.c_str());
          }
        } else {
          ImGui::TextDisabled("out of range");
        }
        if (my_view.has_value()) {
          ImGui::TableNextColumn();
          if (scale.has_fov()) {
            std::optional<double> fov = FovForHorizontal(scale.films, my_view->horizontal, aspect);
            if (fov.has_value()) {
              std::string text = FormatSens(*fov, 2);
              if (ImGui::Selectable(std::format("{}##fov{}", text, scale.name).c_str())) {
                ImGui::SetClipboardText(text.c_str());
              }
            }
          }
        }
      }
      ImGui::EndTable();
    }
  }

  void DrawCustomScales() {
    ui::SectionLabel("Your own scales");
    ImGui::SameLine();
    ImGui::HelpMarker(
        "Add games to the scale lists with a sens_scales.json file in the data folder. It uses "
        "KovaaK's format, so the contents of KovaaK's FovSensConfigPersonal.json work as is:\n\n"
        "[{\"ScaleName\": \"My Game\",\n"
        "  \"Sens\": {\"IncrementFormula\": \"Sens * 0.022\"},\n"
        "  \"FOV\": {\"FILMS\": \"16ML9\", \"SliderMin\": 60, \"SliderMax\": 120}}]\n\n"
        "IncrementFormula gives degrees turned per mouse count and can use Sens, FOV, DPI and "
        "_pi. An InchesFormula (the inverse, from Inches per 360) is optional. FILMS is the FOV "
        "notation: hML, vML, 4ML3, 16ML9, 16MF9, 16MI9 or 16MS9.");
    ImGui::Dummy(ImVec2(0, 2));
    std::filesystem::path path = app_.file_system().GetUserDataPath("sens_scales.json");
    if (ImGui::Button(std::format("{}  Open folder", icons::kOpenInNew))) {
      OpenFolderInExplorer(app_.file_system().GetUserDataPath());
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload")) {
      custom_scale_problems_ = LoadUserSensScales(path);
      custom_scales_loaded_ = true;
    }
    ImGui::SameLine();
    int user_count = 0;
    for (const SensScale& scale : GetSensScales().all()) {
      user_count += scale.from_user_file ? 1 : 0;
    }
    ImGui::TextDisabled(
        "%s", (std::filesystem::exists(path)
                   ? std::format("{} scale{} from sens_scales.json", user_count,
                                 user_count == 1 ? "" : "s")
                   : std::string("No sens_scales.json yet"))
                  .c_str());
    if (custom_scales_loaded_) {
      for (const std::string& problem : custom_scale_problems_) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextFaint);
        ImGui::TextWrapped("Skipped: %s", problem.c_str());
        ImGui::PopStyleColor();
      }
    }
  }

  void DrawVideoSection() {
    ImGui::InputFloat(ImGui::InputFloatParams("Fps")
                          .set_label("Max render fps")
                          .set_default(1200)
                          .set_step(10, 100)
                          .set_width(control_width_)
                          .set_min(10),
                      PROTO_FLOAT_FIELD(Settings, &updater_.settings, max_render_fps));
    ImGui::SameLine();
    ImGui::HelpMarker(
        "State updates and event polling are not tied to fps. A good target can be 2x monitor "
        "refresh rate to reduce tearing. On macOS, Immediate and Mailbox make frames at most as "
        "fast as the display takes them: more would only wait in a queue and add input lag.");

    ImGui::FormLabel("Present mode");
    PresentMode present_mode = updater_.settings.present_mode();
    ImGui::SimpleTypeDropdown("GpuPresentModes", &present_mode, kPresentModes, control_width_);
    updater_.settings.set_present_mode(present_mode);
    ImGui::SameLine();
    ImGui::HelpMarker(kPresentModeHelpText);

    ImGui::FormLabel("MSAA");
    MsaaLevel msaa_level = updater_.settings.msaa_level();
    if (msaa_level == MsaaLevel::MSAA_LEVEL_UNKNOWN) {
      msaa_level = app_.GetCurrentMsaaLevel();
    }
    ImGui::SimpleTypeDropdown("MsaaLevels", &msaa_level, kMsaaLevels, control_width_);
    updater_.settings.set_msaa_level(msaa_level);
    ImGui::SameLine();
    ImGui::HelpMarker("Multisample anti-aliasing sample count");
    ImGui::SameLine();
    ImGui::TextDisabled("requires restart");

    ImGui::InputFloat(ImGui::InputFloatParams("MotionBlur")
                          .set_label("Motion blur")
                          .set_default(0)
                          .set_step(0.1, 0.5)
                          .set_width(control_width_)
                          .set_min(0)
                          .set_max(3),
                      PROTO_FLOAT_FIELD(Settings, &updater_.settings, motion_blur));
    ImGui::SameLine();
    ImGui::HelpMarker(
        "Camera-accurate motion blur for the 3D scene: every image shows the motion that "
        "happened while it was on screen, like a film camera, so fast turns read as smooth "
        "streaks instead of stepping copies.\n\n"
        "The value is the shutter length in display refreshes. 1 is a natural 360-degree "
        "shutter, lower is crisper, higher is softer. 0 disables it. Still images are never "
        "changed, and the crosshair and UI are never blurred.");

    ImGui::FormLabel("Choose display");
    bool has_explicit_display = !updater_.settings.explicit_display_name().empty();
    aim::ui::Toggle("##DisplayCheck", &has_explicit_display);
    if (has_explicit_display) {
      if (!read_display_names_) {
        read_display_names_ = true;
        auto displays = ListDisplays();
        for (const auto& display : displays) {
          display_names_.push_back(display.name);
        }
      }
      if (!display_names_.empty()) {
        std::string& display_name = *updater_.settings.mutable_explicit_display_name();
        if (display_name.empty()) {
          display_name = display_names_[0];
        }
        ImGui::SameLine();
        ImGui::SimpleDropdown("##DisplayNameDropdown", &display_name, display_names_, char_x_ * 30);
        ImGui::SameLine();
        ImGui::TextDisabled("requires restart");
      }
    } else {
      updater_.settings.clear_explicit_display_name();
      ImGui::SameLine();
      ImGui::HelpMarker("By default the monitor with the highest refresh rate is used");
    }
  }

  void DrawVisualsSection() {
    ImGui::FormLabel("Theme");
    ImGui::SimpleDropdown(
        "ThemeDropdown", updater_.settings.mutable_theme_name(), theme_names_, control_width_ * 1.6f);
    ImGui::SameLine();
    if (ImGui::Button(std::format("{}##EditThemes", icons::kEdit))) {
      ThemeEditorOptions theme_options;
      theme_options.selected_theme = updater_.settings.theme_name();
      PushNextScreen(CreateThemeEditorScreen(theme_options));
    }
    ImGui::HelpTooltip("Open theme editor");

    ImGui::FormLabel("Crosshair");
    bool crosshair_opened = false;
    ImGui::SimpleDropdown("CrosshairDropdown",
                          updater_.settings.mutable_current_crosshair_name(),
                          crosshair_names_,
                          control_width_ * 1.6f,
                          nullptr,
                          &crosshair_opened);
    if (crosshair_opened) {
      crosshair_names_ = app_.settings_manager().ListCrosshairs();
    }
    ImGui::SameLine();
    if (ImGui::Button(std::format("{}##EditCrosshairs", icons::kEdit))) {
      CrosshairEditorOptions options;
      options.selected_crosshair = updater_.settings.current_crosshair_name();
      PushNextScreen(CreateCrosshairEditorScreen(options));
    }
    ImGui::HelpTooltip("Open crosshair editor");
    ImGui::SameLine();
    if (ImGui::Button(std::format("{}##EditCrosshairColor", icons::kPalette))) {
      ThemeEditorOptions opts;
      opts.selected_theme = updater_.settings.theme_name();
      PushNextScreen(CreateThemeEditorScreen(opts));
    }
    ImGui::HelpTooltip(
        "Edit the color of the crosshair in the current theme. Crosshair colors are stored with "
        "the theme.");

    ImGui::InputFloat(ImGui::InputFloatParams("CrosshairSize")
                          .set_label("Crosshair size")
                          .set_min(0.1)
                          .set_step(0.1, 1)
                          .set_default(15)
                          .set_width(control_width_),
                      PROTO_FLOAT_FIELD(Settings, &updater_.settings, crosshair_size));
    ImGui::SameLine();
    ImGui::HelpMarker("Adjust within a run by holding \"c\" and using the scroll wheel");

    GroupGap();

    ImGui::InputBool(
        ImGui::InputBoolParams("ShowHealthBars").set_label("Show health bars"),
        PROTO_BOOL_FIELD(HealthBarSettings, updater_.settings.mutable_health_bar(), show));
    if (updater_.settings.health_bar().show()) {
      ImGui::InputBool(
          ImGui::InputBoolParams("OnlyDamaged").set_label("Only when damaged"),
          PROTO_BOOL_FIELD(HealthBarSettings, updater_.settings.mutable_health_bar(), only_damaged));

      ImGui::InputFloat(
          ImGui::InputFloatParams("HealthBarSize")
              .set_label("Health bar size")
              .set_min(0.1)
              .set_max(3.0)
              .set_step(0.1, 1)
              .set_default(1)
              .set_width(control_width_),
          PROTO_FLOAT_FIELD(HealthBarSettings, updater_.settings.mutable_health_bar(), size));
      ImGui::SameLine();
      ImGui::HelpMarker("Adjust within a run by holding \"h\" and using the scroll wheel");
    }
  }

  void DrawGameplaySection() {
    ImGui::InputBool(
        "Use \"Click to Start\"",
        InvertBoolField(PROTO_BOOL_FIELD(Settings, &updater_.settings, disable_click_to_start)));

    ImGui::InputFloat(ImGui::InputFloatParams::WithLabelAsId("Start countdown time")
                          .set_min(0.01)
                          .set_is_optional()
                          .set_default(0.4)
                          .set_step(0.01, 0.1)
                          .set_width(control_width_),
                      PROTO_FLOAT_FIELD(Settings, &updater_.settings, start_countdown_time));
    ImGui::SameLine();
    ImGui::HelpMarker("A countdown will be shown whenever a scenario is about to start");

    ImGui::InputBool("Auto hold tracking",
                     PROTO_BOOL_FIELD(Settings, &updater_.settings, auto_hold_tracking));
    ImGui::SameLine();
    ImGui::HelpMarker("Tracking scenarios count the fire button as held for the whole run.");

    GroupGap();

    ImGui::InputBool(ImGui::InputBoolParams("EnableMetronome").set_label("Metronome"),
                     PROTO_BOOL_FIELD(Settings, &updater_.settings, enable_metronome));
    ImGui::InputFloat(ImGui::InputFloatParams("MetronomeBpm")
                          .set_label("Metronome BPM")
                          .set_min(0)
                          .set_zero_is_unset()
                          .set_step(1, 5)
                          .set_width(control_width_),
                      PROTO_FLOAT_FIELD(Settings, &updater_.settings, metronome_bpm));
    ImGui::SameLine();
    ImGui::HelpMarker("Adjust within a run by holding \"b\" and using the scroll wheel");

    GroupGap();

    auto* movement = updater_.settings.mutable_movement();
    ImGui::InputBool(ImGui::InputBoolParams("EnableMovement").set_label("Movement"),
                     PROTO_BOOL_FIELD(MovementSettings, movement, enable_movement));
    ImGui::SameLine();
    ImGui::HelpMarker("Enables WASD like movement of camera. Movement does not change scoring.");

    ImGui::InputFloat(ImGui::InputFloatParams::WithLabelAsId("Movement speed")
                          .set_step(0.01, .1)
                          .set_width(control_width_)
                          .set_is_optional()
                          .set_min(0.01)
                          .set_default(1),
                      PROTO_FLOAT_FIELD(MovementSettings, movement, speed_multiplier));
    ImGui::SameLine();
    ImGui::HelpMarker("Multiplier on the default movement speed.");

    if (IsDefaultInstance(*movement)) {
      updater_.settings.clear_movement();
    }

    GroupGap();

    ImGui::InputBool(ImGui::InputBoolParams("DisableReplays").set_label("Disable replays"),
                     PROTO_BOOL_FIELD(Settings, &updater_.settings, disable_replays));
  }

  void DrawAboutSection() {
    ImGui::FormLabel("Data folder");
    if (ImGui::Button(std::format("{}  Open folder", icons::kOpenInNew))) {
      OpenFolderInExplorer(app_.file_system().GetUserDataPath());
    }
    ImGui::HelpTooltip(std::format("Open \"{}\"", app_.file_system().GetUserDataPath().string()));

    ImGui::FormLabel("Diagnostics");
    if (ImGui::Button(std::format("{}  System info", icons::kSmartToy))) {
      debug_info_dialog_.NotifyOpen(app_.GetDebugInfoString());
    }
    ImGui::HelpTooltip("Display, GPU and settings details for bug reports");

    GroupGap();
    ui::SectionLabel("Project");
    ImGui::Dummy(ImVec2(0, 2));
    DrawContactSettings();
  }

  void GroupGap() {
    ImGui::Dummy(ImVec2(0, 4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 4));
  }

  const SettingsSectionInfo& CurrentSectionInfo() {
    for (const SettingsSectionInfo& info : kSettingsSections) {
      if (info.section == section_) {
        return info;
      }
    }
    return kSettingsSections[0];
  }

  void DrawSection() {
    switch (section_) {
      case SettingsSection::MOUSE:
        DrawMouseSection();
        break;
      case SettingsSection::VIDEO:
        DrawVideoSection();
        break;
      case SettingsSection::VISUALS:
        DrawVisualsSection();
        break;
      case SettingsSection::GAMEPLAY:
        DrawGameplaySection();
        break;
      case SettingsSection::KEYBINDS:
        DrawKeybinds();
        break;
      case SettingsSection::SOUNDS:
        DrawSounds();
        break;
      case SettingsSection::SCENARIO_SETTINGS:
        DrawScenarioSettingsConfig();
        break;
      case SettingsSection::DYNAMIC_ITEMS:
        DrawDynamicItemsSettings();
        break;
      case SettingsSection::BACKUPS:
        DrawBackupSettings();
        break;
      case SettingsSection::ABOUT:
        DrawAboutSection();
        break;
    }
  }

  std::string FloatsToCommaSeparatedList(const google::protobuf::RepeatedField<float>& list) {
    return absl::StrJoin(list, ", ", [](std::string* out, float val) {
      absl::StrAppendFormat(out, "%s", MaybeIntToString(val, 1));
    });
  }

  std::vector<float> ParseCommaSeparatedFloats(absl::string_view input) {
    std::vector<float> numbers;

    for (absl::string_view token : absl::StrSplit(input, ',', absl::SkipEmpty())) {
      float val;
      if (absl::SimpleAtof(absl::StripAsciiWhitespace(token), &val)) {
        numbers.push_back(val);
      }
    }

    return numbers;
  }

  void DrawDynamicItemsSettings() {
    ImGui::IdGuard cid("DynamicItemsSettings");

    // Dynamic cm360s settings

    ImGui::AlignTextToFramePadding();
    ImGui::TextWrapped(
        "Specify the cm/360 variations that appear in automatically generated cm360 playlists and "
        "guides.");

    ImGui::Indent();
    Settings& s = updater_.settings;
    ImGui::AlignTextToFramePadding();
    ImGui::Text("Override defaults");
    ImGui::SameLine();
    bool has_override = !cm360s_text_.empty();
    aim::ui::Toggle("##InputCheck", &has_override);
    if (has_override) {
      if (cm360s_text_.empty()) {
        if (s.default_cm_per_360s().empty()) {
          for (int cm : kDefaultCm360s) {
            s.add_default_cm_per_360s(cm);
          }
        }
        cm360s_text_ = FloatsToCommaSeparatedList(s.default_cm_per_360s());
      }

      ImGui::InputText("##InputText", &cm360s_text_);

      s.clear_default_cm_per_360s();
      ImGui::Indent();
      for (float val : ParseCommaSeparatedFloats(cm360s_text_)) {
        s.add_default_cm_per_360s(val);
        ImGui::TextFmt("AF Example Scenario {}cm", MaybeIntToString(val, 1));
      }
      ImGui::Unindent();

    } else {
      s.clear_default_cm_per_360s();
      cm360s_text_ = "";
    }
    ImGui::Unindent();
  }

  void DrawBackupSettings() {
    ImGui::IdGuard cid("BackupSettings");
    BackupSettings& s = *updater_.settings.mutable_db_backups();

    ImGui::InputBool("Enable database backups",
                     InvertBoolField(PROTO_BOOL_FIELD(BackupSettings, &s, disable_backups)));

    if (!s.disable_backups()) {
      ImGui::Indent();
      ImGui::InputInt(ImGui::InputIntParams::WithLabelAsId("Backup every n days")
                          .set_step(1, 1)
                          .set_min(1)
                          .set_default(1)
                          .set_width(char_x_ * 10),
                      PROTO_INT_FIELD(BackupSettings, &s, backup_every_n_days));
      ImGui::SameLine();
      ImGui::HelpMarker("1 means backup every day. 2 means backup every other day.");

      ImGui::InputInt(ImGui::InputIntParams::WithLabelAsId("Max backups to keep")
                          .set_step(1, 1)
                          .set_min(1)
                          .set_default(12)
                          .set_width(char_x_ * 10),
                      PROTO_INT_FIELD(BackupSettings, &s, max_backups_to_keep));

      ImGui::Unindent();
    }

    ImGui::SpacedSeparator();

    auto folder = app_.file_system().GetUserDataPath("db/backups");
    if (ImGui::Button(std::format("{} Backups folder", icons::kOpenInNew))) {
      OpenFolderInExplorer(folder);
    }
    ImGui::HelpTooltip(std::format("Open \"{}\"", folder.string()));
  }

  void DrawContactSettings() {
    ImGui::IdGuard cid("ContactSettings");
    struct CommunityLink {
      const char* icon;
      const char* name;
      const char* detail;
      const char* url;
    };
    const CommunityLink links[] = {
        {icons::kCode,
         "GitHub",
         "Source code and the issue tracker",
         "https://github.com/5oscow/gyar"},
        {icons::kForum,
         "FpsAimForge",
         "The original project gyar was forked from, by mjohns",
         "https://github.com/mjohns/FpsAimForge"},
    };

    float font_size = ImGui::GetFontSize();
    float small_size = app_.font_manager().small_font_size();
    float width = std::min(ImGui::GetContentRegionAvail().x, std::round(font_size * 26));
    float height = std::round(font_size * 2.7f);
    float pad = 14;
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    for (const CommunityLink& link : links) {
      ImGui::PushID(link.name);
      ImVec2 pos = ImGui::GetCursorScreenPos();
      if (ImGui::InvisibleButton("##Link", ImVec2(width, height))) {
        OpenUrlInBrowser(link.url);
      }
      bool hovered = ImGui::IsItemHovered();
      if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        ImGui::SetClipboardText(link.url);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s\nClick to open in your browser. Right click to copy the link.",
                          link.url);
      }
      ImVec2 max(pos.x + width, pos.y + height);
      draw_list->AddRectFilled(pos, max, ui::ToU32(ui::color::kWhite, hovered ? 0.075f : 0.04f), 10);
      draw_list->AddRect(pos, max, ui::ToU32(ui::color::kWhite, hovered ? 0.12f : 0.06f), 10);

      float icon_x = pos.x + pad;
      draw_list->AddText(ImVec2(icon_x, pos.y + (height - font_size) * 0.5f),
                         ui::ToU32(ui::color::kAccentSoft),
                         link.icon);
      float text_x = icon_x + font_size * 1.8f;
      float text_block = font_size + 2 + small_size;
      float text_y = pos.y + (height - text_block) * 0.5f;
      draw_list->AddText(app_.font_manager().semibold_font(),
                         font_size,
                         ImVec2(text_x, text_y),
                         ui::ToU32(ui::color::kText),
                         link.name);
      draw_list->AddText(nullptr,
                         small_size,
                         ImVec2(text_x, text_y + font_size + 2),
                         ui::ToU32(ui::color::kTextMuted),
                         link.detail);
      draw_list->AddText(ImVec2(max.x - pad - font_size, pos.y + (height - font_size) * 0.5f),
                         ui::ToU32(hovered ? ui::color::kText : ui::color::kTextFaint),
                         icons::kOpenInNew);
      ImGui::PopID();
    }
  }

  void DrawKeybinds() {
    if (ImGui::BeginTable("KeybindsColumns", 2)) {
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, char_x_ * 20);
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);

      ImGui::LoopId loop_id;
      for (KeybindItem& item : keybind_items_) {
        auto lid = loop_id.Get("KeyMapItem");

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::Text(item.label);

        if (item.help_text.size() > 0) {
          ImGui::SameLine();
          ImGui::HelpMarker(item.help_text);
        }

        ImGui::TableNextColumn();
        float entry_width = char_x_ * 10;
        ImGui::SameLine();
        KeyMappingEntry(&item, 1, entry_width);
        ImGui::SameLine();
        ImGui::Text("  ");
        ImGui::SameLine();
        KeyMappingEntry(&item, 2, entry_width);
        ImGui::SameLine();
        ImGui::Text("  ");
        ImGui::SameLine();
        KeyMappingEntry(&item, 3, entry_width);
        ImGui::SameLine();
        ImGui::Text("  ");
        ImGui::SameLine();
        KeyMappingEntry(&item, 4, entry_width);
      }
      ImGui::EndTable();
    }
  }

  void DrawScenarioSettingsConfig() {
    ImGui::InputBool("Allow per-scenario settings",
                     InvertBoolField(PROTO_BOOL_FIELD(
                         Settings, &updater_.settings, disable_per_scenario_settings)));
    ImGui::SameLine();
    ImGui::HelpMarker(
        "Lets a scenario keep its own value for the settings marked \"Per scenario\" below. "
        "Everything else is shared by every scenario. If off, the list below is ignored and "
        "every scenario uses the same settings.");
    ImGui::SpacedSeparator();

    ScenarioSettingsConfig& config = *updater_.settings.mutable_scenario_settings_config();

    float char_x = ImGui::GetDefaultCharSizeX();
    auto draw_item = [&](const std::string& name,
                         Field<ScenarioSettingsStoreType> type_field,
                         bool default_per_scenario = false) {
      ImGui::IdGuard cid(name);
      ImGui::AlignTextToFramePadding();
      ImGui::Text(name);
      ImGui::SameLine(char_x * 26);
      auto type = type_field.get();
      if (!type_field.has() || type == ScenarioSettingsStoreType::SCENARIO_SETTINGS_STORE_TYPE_UNKNOWN) {
        type = default_per_scenario ? ScenarioSettingsStoreType::STORE_PER_SCENARIO
                                    : ScenarioSettingsStoreType::STORE_GLOBALLY;
      }
      // Only a pick is stored, so just looking at this tab never pins the defaults.
      if (ImGui::SimpleTypeDropdown("##TypeSelector", &type, kScenarioSettingsStoreTypes,
                                    char_x * 12)) {
        type_field.set(type);
      }
    };

    ImGui::Text("Choose which settings each scenario remembers for itself");
    ImGui::SameLine();
    ImGui::HelpMarker(
        "\"Scenario\" means the setting is saved per scenario. \"Global\" means every scenario "
        "shares the same value.");

    ImGui::Indent();
    draw_item("cm/360",
              PROTO_FIELD(ScenarioSettingsStoreType, ScenarioSettingsConfig, &config, cm_per_360));
    draw_item("Theme",
              PROTO_FIELD(ScenarioSettingsStoreType, ScenarioSettingsConfig, &config, theme_name));
    draw_item(
        "Crosshair",
        PROTO_FIELD(ScenarioSettingsStoreType, ScenarioSettingsConfig, &config, crosshair_name));
    draw_item(
        "Crosshair size",
        PROTO_FIELD(ScenarioSettingsStoreType, ScenarioSettingsConfig, &config, crosshair_size));
    draw_item(
        "Auto hold tracking",
        PROTO_FIELD(ScenarioSettingsStoreType, ScenarioSettingsConfig, &config, auto_hold_tracking));
    draw_item("Health bar",
              PROTO_FIELD(ScenarioSettingsStoreType, ScenarioSettingsConfig, &config, health_bar));
    draw_item(
        "Enable metronome",
        PROTO_FIELD(ScenarioSettingsStoreType, ScenarioSettingsConfig, &config, enable_metronome),
        /*default_per_scenario=*/true);
    draw_item(
        "Metronome BPM",
        PROTO_FIELD(ScenarioSettingsStoreType, ScenarioSettingsConfig, &config, metronome_bpm),
        /*default_per_scenario=*/true);
    draw_item(
        "Tracking shots per second",
        PROTO_FIELD(
            ScenarioSettingsStoreType, ScenarioSettingsConfig, &config, tracking_shots_per_second));
    draw_item("Movement",
              PROTO_FIELD(ScenarioSettingsStoreType, ScenarioSettingsConfig, &config, movement));
    ImGui::Unindent();
  }

  void DrawSounds() {
    SoundSettings& s = *updater_.settings.mutable_sounds();

    sound_input_dialog_.Draw(app_);

    ImGui::InputFloat(ImGui::InputFloatParams::WithLabelAsId("Tracking shots per second")
                          .set_step(0.5, 5)
                          .set_width(char_x_ * 9)
                          .set_is_optional()
                          .set_min(0.1)
                          .set_default(9),
                      PROTO_FLOAT_FIELD(Settings, &updater_.settings, tracking_shots_per_second));

    ImGui::AlignTextToFramePadding();
    ImGui::Text("Proximity tracking shots per second");
    bool has_proximity_sounds = updater_.settings.has_proximity_max_shots_per_second() ||
                                updater_.settings.has_proximity_min_shots_per_second();
    ImGui::SameLine();
    aim::ui::Toggle("##HasProximitySounds", &has_proximity_sounds);

    if (has_proximity_sounds) {
      ImGui::Indent();
      ImGui::InputFloat(
          ImGui::InputFloatParams::WithLabelAsId("Slow")
              .set_step(0.5, 5)
              .set_width(char_x_ * 9)
              .set_min(0.1)
              .set_default(4),
          PROTO_FLOAT_FIELD(Settings, &updater_.settings, proximity_min_shots_per_second));
      ImGui::InputFloat(
          ImGui::InputFloatParams::WithLabelAsId("Fast")
              .set_step(0.5, 5)
              .set_width(char_x_ * 9)
              .set_min(0.1)
              .set_default(10),
          PROTO_FLOAT_FIELD(Settings, &updater_.settings, proximity_max_shots_per_second));
      ImGui::Unindent();
    } else {
      updater_.settings.clear_proximity_min_shots_per_second();
      updater_.settings.clear_proximity_max_shots_per_second();
    }

    ImGui::SpacedSeparator();

    float char_x = ImGui::GetDefaultCharSizeX();
    {
      ImGui::AlignTextToFramePadding();
      ImGui::Text("Master volume");
      ImGui::SameLine();
      float volume_level = 1;
      if (s.has_master_volume_level()) {
        volume_level = s.master_volume_level();
      }
      // Only stored once it is moved, so just opening this tab is not an unsaved change.
      if (ui::Slider("##VolumeLevel", &volume_level, 0, 2, "%.2f", 35 * char_x)) {
        s.set_master_volume_level(volume_level);
      }
      // The play buttons below are heard at the volume shown here, saved or not.
      app_.sound_manager().SetMasterVolume(s);
    }

    ImGui::SpacedSeparator();

    ImGuiTableFlags flags =
        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersV | ImGuiTableFlags_Borders;
    if (ImGui::BeginTable("SoundsColumns", 4, flags)) {
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, char_x_ * 16);
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);

      auto sound_input = [this, char_x](
                             const std::string& label, const std::string& help, SoundItem* item) {
        ImGui::IdGuard cid(label);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();

        ImGui::AlignTextToFramePadding();
        ImGui::Text(label);
        if (!help.empty()) {
          ImGui::SameLine();
          ImGui::HelpMarker(help);
        }

        std::string* sound_name = item->mutable_name();

        ImGui::TableNextColumn();
        if (ImGui::Button(icons::kPlayArrow)) {
          app_.sound_manager().LoadAndPlaySound(*item);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(25 * char_x);
        ImGui::InputText("##SoundNameInput", sound_name);

        ImGui::SameLine();
        if (ImGui::Button(icons::kEdit)) {
          sound_input_dialog_.NotifyOpen(sound_name, app_);
        }

        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Volume level");
        ImGui::SameLine();

        bool has_volume_level = item->has_volume_level();
        aim::ui::Toggle("##VolumLevel", &has_volume_level);
        if (has_volume_level) {
          float volume_level = item->has_volume_level() ? item->volume_level() : 1.0f;
          ImGui::SameLine();
          ui::Slider("##VolumeLevel", &volume_level, 0, 2, "%.2f", char_x * 20);
          item->set_volume_level(volume_level);
        } else {
          item->clear_volume_level();
        }

        ImGui::TableNextColumn();
        ImGui::InputFloat(ImGui::InputFloatParams::WithLabelAsId("Pitch modifier")
                              .set_is_optional()
                              .set_range(0.01, 100)
                              .set_step(0.02, 0.2)
                              .set_width(char_x * 12)
                              .set_default(1),
                          PROTO_FLOAT_FIELD(SoundItem, item, pitch_modifier));
      };

      // The same order as Customize > Sounds.
      sound_input("Click hit", "", s.mutable_click_hit());
      sound_input("Click kill", "", s.mutable_click_kill());
      sound_input("Click miss", "", s.mutable_click_miss());

      sound_input("Tracking hit", "", s.mutable_tracking_hit());
      sound_input("Tracking kill", "", s.mutable_tracking_kill());
      sound_input("Tracking miss", "", s.mutable_tracking_miss());

      sound_input(
          "Target expired",
          "Sound played when a target is removed due to time expiring. (Pulse, Reflex scenarios)",
          s.mutable_target_expired());
      sound_input("Reload", "", s.mutable_reload());
      sound_input("Metronome", "", s.mutable_metronome());

      ImGui::EndTable();
    }

    ImGui::SpacedSeparator();

    auto sounds_folder = app_.file_system().GetUserDataPath("resources/sounds");
    if (ImGui::Button(std::format("{} Sounds folder", icons::kOpenInNew))) {
      OpenFolderInExplorer(sounds_folder);
    }
    ImGui::HelpTooltip(std::format("Open \"{}\"", sounds_folder.string()));
  }

  // The content is on glass panels of its own.
  bool WantsFocusScrim() override {
    return false;
  }

  void DrawScreen() override {
    ImGui::IdGuard cid("SettingsScreen");
    char_x_ = ImGui::CalcTextSize("A").x;
    control_width_ = std::round(char_x_ * 12.5f);

    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S, ImGuiInputFlags_RouteGlobal)) {
      Save();
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    bool visible = app_.BeginFullscreenWindow("SettingsWindow");
    ImGui::PopStyleVar();
    if (visible) {
      DrawLayout();
    }
    ImGui::End();
  }

  void Save() {
    app_.settings_manager().MarkDirty();
    updater_.SaveIfChangesMade(scenario_id_);
    Close();
  }

  // Leaves the screen with the sounds and volume of the settings that are actually in effect (the
  // Sounds tab previews its unsaved ones).
  void Close() {
    app_.sound_manager().LoadSounds(app_.settings_manager().GetCurrentSettings());
    PopSelf();
  }

  bool HasUnsavedChanges() {
    return !google::protobuf::util::MessageDifferencer::Equivalent(original_settings_,
                                                               updater_.settings);
  }

  // Closes without saving, asking first if there are changes to lose.
  void RequestClose() {
    if (HasUnsavedChanges()) {
      discard_dialog_.NotifyOpen("Discard your unsaved settings changes?", true);
    } else {
      Close();
    }
  }

  void DrawLayout() {
    debug_info_dialog_.Draw(/* can_set= */ false);
    if (discard_dialog_.Draw("Discard")) {
      Close();
      return;
    }

    // The same frame as the main menus: a glass rail on the left (here with the way back and the
    // sections), the heading with Save beside it, and the section on a sheet of glass.
    ImVec2 window_pos = ImGui::GetWindowPos();
    ImVec2 window_size = ImGui::GetWindowSize();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float font = ImGui::GetFontSize();
    float gap = std::round(font * 0.75f);
    bool collapsed = window_size.x < font * 58;
    float rail_w = std::round(collapsed ? font * 3.5f : font * 11.5f);
    ImVec2 rail_min(window_pos.x + gap, window_pos.y + gap);
    ImVec2 rail_max(rail_min.x + rail_w, window_pos.y + window_size.y - gap);
    ui::GlassPanel(dl, rail_min, rail_max, 1.15f, ui::kCutPanel);

    ImGui::SetCursorScreenPos(rail_min);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4, 2));
    ImGui::BeginChild("SettingsNav",
                      ImVec2(rail_w, rail_max.y - rail_min.y),
                      0,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::Dummy(ImVec2(0, std::round(font * 0.7f)));
    if (ui::RailNavItem(icons::kArrowBack, "Back", false, collapsed,
                        HasUnsavedChanges() ? "Leave settings (asks before losing changes)   Esc"
                                            : "Leave settings   Esc")) {
      RequestClose();
    }
    {
      float pad = std::round(font * (collapsed ? 0.5f : 0.95f));
      ImVec2 p = ImGui::GetCursorScreenPos();
      ui::BrandTick(ImGui::GetWindowDrawList(), ImVec2(rail_min.x + pad, p.y + std::round(font * 0.5f)),
                    rail_w - pad * 2, 2);
      ImGui::Dummy(ImVec2(0, std::round(font * 1.3f)));
      if (!collapsed) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad);
        ui::Caption("Settings", ui::color::kTextFaint);
        ImGui::Dummy(ImVec2(0, std::round(font * 0.2f)));
      }
    }
    for (const SettingsSectionInfo& info : kSettingsSections) {
      if (ui::RailNavItem(info.icon, info.title, section_ == info.section, collapsed,
                          collapsed ? info.title : "")) {
        section_ = info.section;
        app_.local_store().PutInt(kSettingsSectionKey, (int)section_);
      }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);

    float column_x = rail_max.x + gap;
    float column_right = window_pos.x + window_size.x - gap;
    ImGui::SetCursorScreenPos(ImVec2(column_x, rail_min.y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("SettingsMain",
                      ImVec2(column_right - column_x, rail_max.y - rail_min.y),
                      0,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::round(font * 0.3f));
    DrawHeader();
    ImGui::Dummy(ImVec2(0, std::round(font * 0.5f)));

    ImVec2 sheet_min(column_x, ImGui::GetCursorScreenPos().y);
    ImVec2 sheet_max(column_right, rail_max.y);
    ui::GlassPanel(ImGui::GetWindowDrawList(), sheet_min, sheet_max, 0.72f, ui::kCutPanel);
    ImGui::SetCursorScreenPos(sheet_min);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(std::round(font * 1.3f), std::round(font * 1.0f)));
    ImGui::BeginChild("SettingsContent",
                      ImVec2(0, 0),
                      ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    {
      ImGui::FormLayout form(std::round(ImGui::CalcTextSize("Start countdown time").x + char_x_ * 3));
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10, 10));
      DrawSection();
      ImGui::PopStyleVar();
    }
    ImGui::Dummy(ImVec2(0, font));
    ImGui::EndChild();

    ImGui::EndChild();
  }

  void DrawHeader() {
    const SettingsSectionInfo& info = CurrentSectionInfo();
    const ImGuiStyle& style = ImGui::GetStyle();
    ImVec2 start = ImGui::GetCursorPos();
    float right_edge = start.x + ImGui::GetContentRegionAvail().x;

    ImGui::BeginGroup();
    ui::PageTitle(info.title, info.subtitle);
    ImGui::EndGroup();
    float header_height = ImGui::GetItemRectSize().y;
    ImVec2 after_title = ImGui::GetCursorPos();
    float center_y = start.y + header_height * 0.5f;

    // With nothing changed there is nothing to save or discard: just the way out.
    bool unsaved = HasUnsavedChanges();
    std::string save_label = unsaved ? std::format("{}  Save", icons::kCheck) : "Done";
    float save_width;
    {
      auto font = app_.font_manager().UseSemiBold();
      save_width = std::round(ImGui::CalcTextSize(save_label.c_str()).x + style.FramePadding.x * 2 + 20);
    }
    float cancel_width = ImGui::CalcTextSize("Discard").x + style.FramePadding.x * 2 + 8;
    float button_height = std::round(ImGui::GetFrameHeight() + 6);

    float x = right_edge - save_width;
    ImGui::SetCursorPos(ImVec2(x, center_y - button_height * 0.5f));
    {
      auto font = app_.font_manager().UseSemiBold();
      if (ui::PrimaryButton(save_label, ImVec2(save_width, button_height))) {
        Save();
      }
    }
    if (unsaved && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      ImGui::SetTooltip("Save and close   %s+S", ui::PrimaryModifierName());
    }

    if (unsaved) {
      x -= cancel_width + 12;
      ImGui::SetCursorPos(ImVec2(x, center_y - button_height * 0.5f));
      if (ui::GhostButton("Discard", ImVec2(cancel_width, button_height))) {
        RequestClose();
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Leave without saving (asks first)");
      }
    }

    if (unsaved) {
      std::string text = "Unsaved changes";
      float text_width = ImGui::CalcTextSize(text.c_str()).x;
      float dot = 7;
      x -= text_width + dot + 8 + 18;
      ImGui::SetCursorPos(ImVec2(x, center_y - ImGui::GetFontSize() * 0.5f));
      ImVec2 pos = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddCircleFilled(
          ImVec2(pos.x + dot * 0.5f, pos.y + ImGui::GetFontSize() * 0.5f + 1),
          dot * 0.5f,
          ui::ToU32(ui::color::kWarning));
      ImGui::SetCursorPos(ImVec2(x + dot + 8, center_y - ImGui::GetFontSize() * 0.5f));
      ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextMuted);
      ImGui::TextUnformatted(text.c_str());
      ImGui::PopStyleColor();
    }

    ImGui::SetCursorPos(after_title);
  }

  void KeyMappingEntry(KeybindItem* item, int i, float width) {
    ImGui::IdGuard cid(std::format("KeymapEntry{}", i));
    std::string value;
    if (item->is_capturing_index == i) {
      value = "...";
    } else if (i == 1) {
      value = item->mapping->mapping1();
    } else if (i == 2) {
      value = item->mapping->mapping2();
    } else if (i == 3) {
      value = item->mapping->mapping3();
    } else if (i == 4) {
      value = item->mapping->mapping4();
    }

    if (ImGui::Button(value, ImVec2(width, 0))) {
      for (KeybindItem& other_item : keybind_items_) {
        other_item.is_capturing_index = 0;
      }

      item->is_capturing_index = i;
      capture_key_fn_ = [item, i](const SDL_Event& event) {
        std::string key_value = SDL_GetKeyName(event.key.key);
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
          key_value = GetMouseButtonName(event.button.button);
        }
        if (i == 1) {
          item->mapping->set_mapping1(key_value);
        } else if (i == 2) {
          item->mapping->set_mapping2(key_value);
        } else if (i == 3) {
          item->mapping->set_mapping3(key_value);
        } else if (i == 4) {
          item->mapping->set_mapping4(key_value);
        }
        item->is_capturing_index = 0;
      };
    }
    ImGui::SameLine();
    if (ImGui::IconButton(icons::kClear)) {
      if (i == 1) {
        item->mapping->set_mapping1("");
      } else if (i == 2) {
        item->mapping->set_mapping2("");
      } else if (i == 3) {
        item->mapping->set_mapping3("");
      } else if (i == 4) {
        item->mapping->set_mapping4("");
      }
    }
  }

  void OnEvent(const SDL_Event& event, bool user_is_typing) override {
    bool is_capturable =
        event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
    if (capture_key_fn_ && is_capturable) {
      auto capture = capture_key_fn_;
      capture_key_fn_ = {};
      capture(event);
      return;
    }
    if (IsEscapeKeyDown(event) && !user_is_typing &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
      RequestClose();
    }
  }

 private:
  ImGui::ConfirmationDialog<bool> discard_dialog_{"DiscardSettingsDialog"};
  void Line() {
    ImGui::Spacing();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::Spacing();
  }

  SettingsUpdater updater_;
  std::vector<std::string> theme_names_;
  std::vector<std::string> crosshair_names_;
  const std::string scenario_id_;

  std::function<void(const SDL_Event&)> capture_key_fn_;
  std::vector<KeybindItem> keybind_items_;
  float char_x_ = 0;
  float control_width_ = 0;
  std::string scale_filter_;
  std::string equivalent_filter_;
  std::vector<std::string> custom_scale_problems_;
  bool custom_scales_loaded_ = false;
  SettingsSection section_ = SettingsSection::MOUSE;
  Settings original_settings_;

  SoundInputDialog sound_input_dialog_;

  bool read_display_names_ = false;
  std::vector<std::string> display_names_;

  ImGui::MultilineTextEntryDialog debug_info_dialog_{"DebugInfoDialog"};

  std::string cm360s_text_;
};

}  // namespace

std::unique_ptr<UiScreen> CreateSettingsScreen(const std::string& current_scenario_id) {
  return std::make_unique<SettingsScreen>(current_scenario_id);
}

}  // namespace aim
