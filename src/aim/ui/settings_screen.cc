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
PACED VSYNC is the best choice for most players: no tearing at all, with latency close to IMMEDIATE.

PACED VSYNC:
  Shows one complete frame per monitor refresh, rendered just before the refresh so it carries the newest aim. Input, game logic and motion blur keep running at full speed in between. The screen never tears.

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
    {SettingsSection::MOUSE, icons::kMouse, "Mouse", "Sensitivity and mouse DPI"},
    {SettingsSection::VIDEO,
     icons::kMonitor,
     "Video",
     "Frame rate, presentation, anti-aliasing and motion blur"},
    {SettingsSection::VISUALS,
     icons::kMyLocation,
     "Crosshair & theme",
     "How the room, targets, crosshair and health bars look"},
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
  void DrawMouseSection() {
    ImGui::InputFloat(ImGui::InputFloatParams("CmPer360")
                          .set_label("cm/360")
                          .set_step(1, 5)
                          .set_width(control_width_)
                          .set_min(1)
                          .set_default(35),
                      PROTO_FLOAT_FIELD(Settings, &updater_.settings, cm_per_360));
    ImGui::SameLine();
    ImGui::HelpMarker("Adjust within a run by holding \"s\" and using the scroll wheel");

    ImGui::InputFloat(ImGui::InputFloatParams("Dpi")
                          .set_label("DPI")
                          .set_step(100, 200)
                          .set_width(control_width_)
                          .set_min(100)
                          .set_default(800),
                      PROTO_FLOAT_FIELD(Settings, &updater_.settings, dpi));
    ImGui::SameLine();
    ImGui::HelpMarker("Your mouse DPI. Used to turn cm/360 into the in game sensitivity.");

    DrawSensitivityEquivalents();
  }

  void DrawSensitivityEquivalents() {
    float cm_per_360 = updater_.settings.cm_per_360();
    float dpi = updater_.settings.dpi();
    if (cm_per_360 <= 0 || dpi <= 0) {
      return;
    }
    GroupGap();
    ui::SectionLabel("Same feel in other games");
    ImGui::SameLine();
    ImGui::HelpMarker(
        "The in game sensitivity that turns the same distance on your mouse pad into a full "
        "360 at your DPI. Uses each game's default yaw and assumes no acceleration.");
    ImGui::Dummy(ImVec2(0, 2));

    struct GameYaw {
      const char* id;
      const char* name;
      double degrees_per_count;
    };
    const GameYaw games[] = {
        {"Cs2", "CS2 / Apex", 0.022},
        {"Valorant", "Valorant", 0.07},
        {"Overwatch", "Overwatch 2", 0.0066},
    };
    // One full turn is cm_per_360 / 2.54 inches of mouse movement, which is that many inches
    // times the DPI in counts. Each count turns degrees_per_count * sensitivity degrees.
    double counts_per_360 = cm_per_360 / 2.54 * dpi;
    for (int i = 0; i < (int)std::size(games); ++i) {
      if (i > 0) {
        ImGui::SameLine(0, 8);
      }
      double sensitivity = 360.0 / (counts_per_360 * games[i].degrees_per_count);
      std::string value = std::format("{:.3f}", sensitivity);
      if (ui::StatTile(games[i].id, games[i].name, value, "", /*clickable=*/true)) {
        ImGui::SetClipboardText(value.c_str());
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Click to copy %s", value.c_str());
      }
    }
    ImGui::Dummy(ImVec2(0, 2));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextFaint);
    ImGui::Text("%.0f counts per 360, %.2f degrees per cm",
                counts_per_360,
                360.0 / cm_per_360);
    ImGui::PopStyleColor();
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
        "refresh rate to reduce tearing.");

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
    ui::SectionLabel("Community");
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
         "Source code, releases and the issue tracker",
         "https://github.com/mjohns/FpsAimForge"},
        {icons::kForum,
         "Reddit",
         "Share scenarios, playlists and scores",
         "https://www.reddit.com/r/FpsAimForge/"},
        {icons::kSmartDisplay,
         "YouTube",
         "Walkthroughs and update videos",
         "https://www.youtube.com/@FpsAimForge"},
        {icons::kChat, "Discord", "Chat with other players", "https://discord.gg/R8Bsf8y8T"},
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

    // Section navigation.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::color::kSidebarBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 16));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    ImGui::BeginChild("SettingsNav",
                      ImVec2(ui::SidebarWidth(false), 0),
                      ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 3));
    if (ui::NavItem(icons::kArrowBack, "Back", false, false, "Leave without saving")) {
      RequestClose();
    }
    ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.6f));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10);
    ui::SectionLabel("Settings");
    ImGui::Dummy(ImVec2(0, 2));
    for (const SettingsSectionInfo& info : kSettingsSections) {
      if (ui::NavItem(info.icon, info.title, section_ == info.section, false)) {
        section_ = info.section;
        app_.local_store().PutInt(kSettingsSectionKey, (int)section_);
      }
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();
    {
      ImVec2 min = ImGui::GetItemRectMin();
      ImVec2 max = ImGui::GetItemRectMax();
      ImGui::GetWindowDrawList()->AddLine(ImVec2(max.x - 0.5f, min.y),
                                          ImVec2(max.x - 0.5f, max.y),
                                          ui::ToU32(ui::color::kWhite, 0.06f));
    }

    ImGui::SameLine(0, 0);
    float gutter = ui::PageGutter();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(gutter * 1.3f, gutter * 0.85f));
    ImGui::BeginChild("SettingsMain",
                      ImVec2(0, 0),
                      ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    DrawHeader();
    ImGui::Dummy(ImVec2(0, gutter * 0.6f));

    ImGui::BeginChild("SettingsContent", ImVec2(0, 0));
    {
      ImGui::FormLayout form(std::round(ImGui::CalcTextSize("Start countdown time").x + char_x_ * 3));
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10, 10));
      DrawSection();
      ImGui::PopStyleVar();
    }
    ImGui::Dummy(ImVec2(0, gutter));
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

    std::string save_label = std::format("{}  Save", icons::kCheck);
    float save_width;
    {
      auto font = app_.font_manager().UseSemiBold();
      save_width = std::round(ImGui::CalcTextSize(save_label.c_str()).x + style.FramePadding.x * 2 + 20);
    }
    float cancel_width = ImGui::CalcTextSize("Cancel").x + style.FramePadding.x * 2 + 8;
    float button_height = std::round(ImGui::GetFrameHeight() + 6);

    float x = right_edge - save_width;
    ImGui::SetCursorPos(ImVec2(x, center_y - button_height * 0.5f));
    {
      auto font = app_.font_manager().UseSemiBold();
      if (ui::PrimaryButton(save_label, ImVec2(save_width, button_height))) {
        Save();
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      ImGui::SetTooltip("Save and close   %s+S", ui::PrimaryModifierName());
    }

    x -= cancel_width + 8;
    ImGui::SetCursorPos(ImVec2(x, center_y - button_height * 0.5f));
    if (ui::GhostButton("Cancel", ImVec2(cancel_width, button_height))) {
      RequestClose();
    }

    if (HasUnsavedChanges()) {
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
