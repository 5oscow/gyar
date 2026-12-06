#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "SDL3/SDL.h"  // IWYU pragma: keep
#include "absl/status/status.h"
#include "aim/common/simple_types.h"
#include "aim/core/history_manager.h"
#include "aim/database/aim_db.h"
#include "aim/proto/crosshair.pb.h"
#include "aim/proto/settings.pb.h"
#include "aim/proto/theme.pb.h"

namespace aim {

inline constexpr std::array kDefaultCm360s = {
    10, 15, 20, 25, 30, 35, 40, 45, 50, 55, 60, 65, 70, 75, 80, 85, 90};

std::string GetMouseButtonName(u8 button);
std::string GetKeyNameForEvent(const SDL_Event& event);
bool KeyNameMatchesEvent(const SDL_Event& event, const std::string& name);
bool KeyMappingMatchesEvent(const std::string& event_name, const KeyMapping& mapping);
bool IsMappableKeyDownEvent(const SDL_Event& event);
bool IsMappableKeyUpEvent(const SDL_Event& event);
bool IsEscapeKeyDown(const SDL_Event& event);

// Returns false if the settings file was invalid. The settings will be empty if the file does
// not exist.
bool ReadSettingsFile(const std::filesystem::path& path, std::optional<Settings>* maybe_settings);

Theme GetDefaultTheme();
Crosshair GetDefaultCrosshair();
HealthBarAppearance GetDefaultHealthBarAppearance();

struct ThemeCacheEntry {
  Theme theme;
  std::filesystem::path file_path;
  std::filesystem::file_time_type last_modified_time;
};

class SettingsManager;

struct SettingsUpdater {
 public:
  explicit SettingsUpdater(SettingsManager* settings_manager, HistoryManager* history_manager);

  void SaveIfChangesMade(const std::string& scenario_name);

  Settings settings;

 private:
  SettingsManager* settings_manager_;
  HistoryManager* history_manager_;
};

class SettingsManager {
 public:
  virtual ~SettingsManager() {}

  virtual absl::Status Initialize() = 0;

  virtual float GetDpi() = 0;
  virtual Settings GetCurrentSettings() = 0;
  // The current settings without copying them, for code that runs every frame. Changes with them.
  virtual const Settings& GetCurrentSettingsRef() = 0;
  // Makes the scenario's saved settings (crosshair, theme, sensitivity, ...) the current ones and
  // returns them. Only for actually switching to the scenario (starting it, its settings screen).
  virtual Settings GetCurrentSettingsForScenario(const std::string& scenario_name) = 0;
  // The settings the scenario would play with, without changing the current settings. For
  // previews, replays and lookups.
  virtual Settings PeekSettingsForScenario(const std::string& scenario_name) = 0;
  virtual Settings* GetMutableCurrentSettings() = 0;

  virtual Theme GetTheme(const std::string& theme_name) = 0;
  virtual Theme GetThemeNoReferenceFollow(const std::string& theme_name) = 0;
  virtual Theme GetCurrentTheme() = 0;
  virtual bool ThemeExists(const std::string& name) = 0;
  virtual bool SaveTheme(const std::string& name, const Theme& crosshair) = 0;
  virtual bool DeleteTheme(const std::string& name) = 0;
  virtual void RenameTheme(const std::string& old_name, const std::string& new_name) = 0;

  virtual Crosshair GetCrosshair(const std::string& name) = 0;
  virtual bool CrosshairExists(const std::string& name) = 0;
  virtual bool SaveCrosshair(const std::string& name, const Crosshair& crosshair) = 0;
  virtual bool DeleteCrosshair(const std::string& name) = 0;
  virtual void RenameCrosshair(const std::string& old_name, const std::string& new_name) = 0;

  virtual std::vector<std::string> ListCrosshairs() = 0;
  virtual std::vector<std::string> ListThemes() = 0;
  virtual std::vector<std::string> ListTextures() = 0;

  virtual Crosshair GetCurrentCrosshair() = 0;

  virtual void MarkDirty() = 0;
  virtual void FlushToDisk(const std::string& scenario_name) = 0;
  // Only flush to disk if marked dirty.
  virtual bool MaybeFlushToDisk(const std::string& scenario_name) = 0;

  virtual void MaybeInvalidateThemeCache() = 0;

  virtual void RenameScenario(const std::string& old_name, const std::string& new_name) = 0;

  virtual SettingsUpdater CreateUpdater() = 0;
};

std::unique_ptr<SettingsManager> CreateSettingsManager(const std::filesystem::path& settings_path,
                                                       const std::filesystem::path& theme_dir,
                                                       const std::filesystem::path& texture_dir,
                                                       const std::filesystem::path& crosshair_dir,
                                                       AimDb* db,
                                                       HistoryManager* history_manager);

// Which settings a scenario keeps for itself (the rest are the same everywhere). Unless the user
// says otherwise in Settings, only the metronome is per scenario: sensitivity, crosshair and theme
// stay what the user last picked, whichever scenario is played.
struct PerScenarioFields {
  bool cm_per_360 = false;
  bool theme_name = false;
  bool metronome_bpm = false;
  bool enable_metronome = false;
  bool crosshair_size = false;
  bool crosshair_name = false;
  bool auto_hold_tracking = false;
  bool health_bar = false;
  bool tracking_shots_per_second = false;
  bool movement = false;
};
PerScenarioFields GetPerScenarioFields(const Settings& settings);
// Whether a field with this stored choice is kept per scenario (unset takes the default).
bool IsStoredPerScenario(ScenarioSettingsStoreType type, bool default_per_scenario);

// An updater over the settings for scenario_name (loading them first, so edits made from the
// menus apply to the selected scenario rather than the last one played).
SettingsUpdater UpdaterForScenario(SettingsManager& settings_manager,
                                   const std::string& scenario_name);

}  // namespace aim
