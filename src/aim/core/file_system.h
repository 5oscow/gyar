#pragma once

#include <filesystem>
#include <string>

namespace aim {

class FileSystem {
 public:
  FileSystem();
  FileSystem(const std::filesystem::path& base_dir, const std::filesystem::path& pref_dir);

  std::filesystem::path GetUserDataPath(const std::filesystem::path& file_name);
  std::filesystem::path GetUserDataPath();
  std::filesystem::path GetBasePath(const std::filesystem::path& file_name);

 private:
  std::filesystem::path pref_dir_;
  std::filesystem::path base_dir_;
};

// The user folder's name before the app was renamed to gyar.
inline constexpr const char* kLegacyUserFolderName = "FpsAimForge";

// Copies the old FpsAimForge user folder (settings, stats, bundles, ...) into the new gyar folder
// the first time gyar runs, so nothing is lost by the rename. Does nothing unless new_dir is
// missing or empty and old_dir exists. The old folder is left as it was, as a backup. The copy goes
// to a temporary folder first, so a failed copy leaves new_dir empty and is tried again next launch.
// Returns true if it copied; *message says what happened either way.
bool CopyLegacyUserFolder(const std::filesystem::path& old_dir,
                          const std::filesystem::path& new_dir,
                          std::string* message);

}  // namespace aim
