#include "file_system.h"

#include <filesystem>
#include <format>
#include <system_error>

#include "SDL3/SDL_filesystem.h"
#include "SDL3/SDL_log.h"
#include "absl/flags/flag.h"
#include "aim/common/files.h"

ABSL_FLAG(std::string, gyar_user_path, "", "An explicit path to use for the user folder.");
ABSL_FLAG(std::string, gyar_user_app_name, "gyar", "App name to use for the user folder.");

namespace aim {
namespace {

constexpr const char* kOrgName = "";

std::filesystem::path WithoutTrailingSlash(std::filesystem::path p) {
  return p.has_filename() ? p : p.parent_path();
}

bool IsMissingOrEmptyDir(const std::filesystem::path& p) {
  std::error_code ec;
  if (!std::filesystem::exists(p, ec)) {
    return true;
  }
  return std::filesystem::is_directory(p, ec) && std::filesystem::is_empty(p, ec) && !ec;
}

}  // namespace

bool CopyLegacyUserFolder(const std::filesystem::path& old_dir_in,
                          const std::filesystem::path& new_dir_in,
                          std::string* message) {
  namespace fs = std::filesystem;
  fs::path old_dir = WithoutTrailingSlash(old_dir_in);
  fs::path new_dir = WithoutTrailingSlash(new_dir_in);
  std::error_code ec;
  if (!IsMissingOrEmptyDir(new_dir)) {
    *message = std::format("\"{}\" already has data; nothing to copy.", new_dir.string());
    return false;
  }
  if (!fs::is_directory(old_dir, ec)) {
    *message = std::format("No old user folder at \"{}\".", old_dir.string());
    return false;
  }

  fs::path staging = new_dir;
  staging += ".copying";
  fs::remove_all(staging, ec);
  ec.clear();
  fs::copy(old_dir, staging, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
  if (!ec) {
    // The old app's instance lock means nothing to gyar.
    fs::remove(staging / "aimforge_pid_lock.txt", ec);
    ec.clear();
    fs::remove(new_dir, ec);  // Empty, or missing.
    ec.clear();
    fs::rename(staging, new_dir, ec);
  }
  if (ec) {
    std::error_code ignored;
    fs::remove_all(staging, ignored);
    fs::create_directories(new_dir, ignored);
    *message = std::format("Could not copy \"{}\" to \"{}\": {}", old_dir.string(),
                           new_dir.string(), ec.message());
    return false;
  }
  *message = std::format("Copied the FpsAimForge user folder \"{}\" to \"{}\". The old folder "
                         "was left as it was.",
                         old_dir.string(), new_dir.string());
  return true;
}

FileSystem::FileSystem() {
  std::string explicit_user_path = absl::GetFlag(FLAGS_gyar_user_path);
  std::string app_name = absl::GetFlag(FLAGS_gyar_user_app_name);

  if (!explicit_user_path.empty()) {
    pref_dir_ = explicit_user_path;
  } else {
    char* sdl_pref_path = SDL_GetPrefPath(kOrgName, app_name.c_str());
    pref_dir_ = sdl_pref_path;
    SDL_free(sdl_pref_path);
    if (app_name == "gyar") {
      std::filesystem::path new_dir = WithoutTrailingSlash(pref_dir_);
      std::string message;
      if (CopyLegacyUserFolder(new_dir.parent_path() / kLegacyUserFolderName, new_dir, &message)) {
        SDL_Log("%s", message.c_str());
      } else if (message.starts_with("Could not")) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "%s", message.c_str());
      }
    }
  }

  base_dir_ = SDL_GetBasePath();
  CreateDirectories(pref_dir_);
}

FileSystem::FileSystem(const std::filesystem::path& base_dir, const std::filesystem::path& pref_dir)
    : pref_dir_(pref_dir), base_dir_(base_dir) {
  CreateDirectories(pref_dir_);
}

std::filesystem::path FileSystem::GetUserDataPath(const std::filesystem::path& file_name) {
  return pref_dir_ / file_name;
}

std::filesystem::path FileSystem::GetUserDataPath() {
  return pref_dir_;
}

std::filesystem::path FileSystem::GetBasePath(const std::filesystem::path& file_name) {
  return base_dir_ / file_name;
}
}  // namespace aim
