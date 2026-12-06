#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>

#include "imgui.h"

namespace aim {
namespace {

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

// The app ships only the Material Icons its code uses (tools/icons/subset_icons.py writes that
// font). An icon used without running the script again would draw as nothing.
TEST(IconFontTest, HasEveryIconTheCodeUses) {
  const std::filesystem::path src = GYAR_SOURCE_DIR;
  std::map<std::string, int> code_points;
  const std::string table = ReadFile(src / "aim/common/mat_icons.h");
  const std::regex entry(R"re(inline const char\* (k\w+) = "\\u([0-9a-fA-F]{4})";)re");
  for (std::sregex_iterator it(table.begin(), table.end(), entry), end; it != end; ++it) {
    code_points[(*it)[1]] = std::stoi((*it)[2], nullptr, 16);
  }
  ASSERT_GT(code_points.size(), 2000u);

  std::set<std::string> used;
  const std::regex use(R"(icons::(k\w+))");
  for (const auto& file : std::filesystem::recursive_directory_iterator(src)) {
    const std::filesystem::path ext = file.path().extension();
    if (!file.is_regular_file() || (ext != ".cc" && ext != ".h" && ext != ".mm") ||
        file.path().filename() == "mat_icons.h") {
      continue;
    }
    const std::string text = ReadFile(file.path());
    for (std::sregex_iterator it(text.begin(), text.end(), use), end; it != end; ++it) {
      used.insert((*it)[1]);
    }
  }
  ASSERT_GT(used.size(), 50u);

  ImGuiContext* context = ImGui::CreateContext();
  ImFont* font = ImGui::GetIO().Fonts->AddFontFromFileTTF(
      (src / "resources/fonts/MaterialIcons-Regular.ttf").string().c_str(), 18.0f);
  ASSERT_NE(font, nullptr);
  for (const std::string& name : used) {
    auto it = code_points.find(name);
    ASSERT_NE(it, code_points.end()) << name << " is not in mat_icons.h";
    EXPECT_TRUE(font->IsGlyphInFont((ImWchar)it->second))
        << "icons::" << name << " is not in the shipped font: run tools/icons/subset_icons.py";
  }
  ImGui::DestroyContext(context);
}

}  // namespace
}  // namespace aim
