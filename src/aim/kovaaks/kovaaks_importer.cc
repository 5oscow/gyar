#include "kovaaks_importer.h"

#include <algorithm>
#include <format>
#include <map>
#include <set>
#include <system_error>

#include "aim/common/files.h"
#include "aim/kovaaks/sce_converter.h"
#include "aim/kovaaks/sce_file.h"

namespace aim::kovaaks {
namespace {

std::vector<std::filesystem::path> FindSceFiles(const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> result;
  std::error_code ec;
  auto options = std::filesystem::directory_options::skip_permission_denied;
  for (auto it = std::filesystem::recursive_directory_iterator(dir, options, ec);
       !ec && it != std::filesystem::recursive_directory_iterator();
       it.increment(ec)) {
    if (it->is_regular_file(ec) && it->path().extension() == ".sce") {
      result.push_back(it->path());
    }
  }
  std::sort(result.begin(), result.end());
  return result;
}

std::string RelativeName(const std::filesystem::path& path, const std::filesystem::path& base) {
  std::error_code ec;
  auto relative = std::filesystem::relative(path, base, ec);
  return ec ? path.string() : relative.string();
}

// Bump when the conversion changes, so existing imports are redone.
constexpr int kImporterVersion = 12;

std::string ReportHeader() {
  return std::format("KovaaK's importer version {}\n", kImporterVersion);
}

std::filesystem::file_time_type LatestWriteTime(const std::vector<std::filesystem::path>& files) {
  std::filesystem::file_time_type latest{};
  std::error_code ec;
  for (const auto& path : files) {
    auto time = std::filesystem::last_write_time(path, ec);
    if (!ec && time > latest) {
      latest = time;
    }
  }
  return latest;
}

// True when the report was written by this importer version after every .sce file last changed.
bool IsImportUpToDate(const std::filesystem::path& import_dir,
                      const std::filesystem::path& report_path) {
  auto report = ReadFileContentAsString(report_path);
  if (!report || !report->starts_with(ReportHeader())) {
    return false;
  }
  std::error_code ec;
  auto report_time = std::filesystem::last_write_time(report_path, ec);
  if (ec) {
    return false;
  }
  return LatestWriteTime(FindSceFiles(import_dir)) < report_time;
}

}  // namespace

KovaaksImportResult ConvertKovaaksFolder(const std::filesystem::path& import_dir) {
  KovaaksImportResult result;
  std::vector<std::filesystem::path> files = FindSceFiles(import_dir);
  result.num_files = files.size();

  std::map<std::string, SceConversion> converted;
  std::map<std::string, SceConversion> refused;
  std::vector<std::string> failures;
  std::set<std::string> seen_names;
  std::vector<std::string> duplicates;

  for (const auto& path : files) {
    SceParseResult parsed = LoadSce(path);
    if (!parsed.file) {
      failures.push_back(std::format("{}: {}", RelativeName(path, import_dir), parsed.error));
      continue;
    }
    SceConversion conversion = ConvertSce(*parsed.file);
    if (!seen_names.insert(conversion.name).second) {
      duplicates.push_back(std::format("{} ({})", conversion.name, RelativeName(path, import_dir)));
      continue;
    }
    if (conversion.def) {
      converted[conversion.name] = std::move(conversion);
    } else {
      refused[conversion.name] = std::move(conversion);
    }
  }

  for (const auto& [name, conversion] : converted) {
    BundleScenario* scenario = result.bundle.add_scenarios();
    scenario->set_name(name);
    *scenario->mutable_def() = *conversion.def;
  }

  std::string& report = result.report;
  report = ReportHeader();
  report += std::format("KovaaK's import: {} files, {} converted, {} not supported yet",
                        files.size(),
                        converted.size(),
                        refused.size());
  if (!failures.empty()) {
    report += std::format(", {} unreadable", failures.size());
  }
  report += "\n\nConverted:\n";
  for (const auto& [name, conversion] : converted) {
    report += std::format("  {}\n", name);
    for (const std::string& note : conversion.notes) {
      report += std::format("      note: {}\n", note);
    }
  }
  report += "\nNot supported yet:\n";
  for (const auto& [name, conversion] : refused) {
    report += std::format("  {}\n", name);
    for (const std::string& reason : conversion.unsupported) {
      report += std::format("      - {}\n", reason);
    }
  }
  if (!failures.empty()) {
    report += "\nUnreadable:\n";
    for (const std::string& failure : failures) {
      report += std::format("  {}\n", failure);
    }
  }
  if (!duplicates.empty()) {
    report += "\nSkipped duplicate names:\n";
    for (const std::string& duplicate : duplicates) {
      report += std::format("  {}\n", duplicate);
    }
  }
  return result;
}

std::optional<std::string> ImportKovaaksFolder(const std::filesystem::path& import_dir,
                                               const std::filesystem::path& bundle_path,
                                               const std::filesystem::path& report_path) {
  if (std::filesystem::exists(bundle_path) && IsImportUpToDate(import_dir, report_path)) {
    return {};
  }
  KovaaksImportResult result = ConvertKovaaksFolder(import_dir);

  std::error_code ec;
  if (result.bundle.scenarios_size() == 0) {
    // Nothing playable: don't leave an old bundle around.
    std::filesystem::remove(bundle_path, ec);
  } else {
    std::string json = MessageToJson(result.bundle);
    auto existing = ReadFileContentAsString(bundle_path);
    bool unchanged = existing && (*existing == json || *existing == json + "\n");
    if (!unchanged) {
      std::filesystem::create_directories(bundle_path.parent_path(), ec);
      if (!WriteStringToFile(bundle_path, json)) {
        return std::format("Unable to write {}", bundle_path.string());
      }
    }
  }
  if (!WriteStringToFile(report_path, result.report)) {
    return std::format("Unable to write {}", report_path.string());
  }
  return {};
}

}  // namespace aim::kovaaks
