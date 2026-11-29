#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "aim/proto/bundle.pb.h"

// Turns a folder of KovaaK's scenario files into an FpsAimForge bundle.
namespace aim::kovaaks {

inline constexpr const char* kKovaaksBundleName = "KovaaKs";

struct KovaaksImportResult {
  // The converted scenarios, sorted by name.
  BundleFile bundle;
  int num_files = 0;
  // Human readable summary: what converted, and why everything else was refused.
  std::string report;
};

// Converts every .sce file under import_dir (searched recursively). When two files have the same
// scenario name, the first path in sorted order is used.
KovaaksImportResult ConvertKovaaksFolder(const std::filesystem::path& import_dir);

// Converts import_dir and writes the bundle to bundle_path (only when its content changed) and the
// report to report_path. Returns an error message on failure.
std::optional<std::string> ImportKovaaksFolder(const std::filesystem::path& import_dir,
                                               const std::filesystem::path& bundle_path,
                                               const std::filesystem::path& report_path);

}  // namespace aim::kovaaks
