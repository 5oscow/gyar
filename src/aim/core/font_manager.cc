#include "font_manager.h"

#include "aim/common/log.h"

namespace aim {
namespace {}  // namespace

int FontManager::large_font_size() {
  return 38;
}

int FontManager::default_font_size() {
  return 22;
}

int FontManager::small_font_size() {
  return 18;
}

int FontManager::medium_font_size() {
  return 30;
}

bool FontManager::LoadFonts() {
  // gyar uses one typeface everywhere: Barlow (SIL OFL). Medium is the text weight, SemiBold is for
  // navigation and emphasis, Bold for bold text and ExtraBold for titles and big numbers. Material
  // Icons is merged in for the symbols only.
  auto font_path = fonts_path_ / "Barlow-Medium.ttf";
  auto bold_font_path = fonts_path_ / "Barlow-Bold.ttf";
  auto material_icons_path = fonts_path_ / "MaterialIcons-Regular.ttf";
  // auto material_icons_path = fonts_path_ / "MaterialSymbolsOutlined.ttf";

  ImGuiIO& io = ImGui::GetIO();
  // Text is placed on whole device pixels (ImGui::SnapTextToDevicePixels), so glyphs are rendered
  // 1:1. ImGui's default for text under 36 device pixels is 2x horizontal oversampling for sub-pixel
  // placement, which squeezes each glyph back down and blurs it, most visibly in smaller windows.
  ImFontConfig text_config;
  text_config.OversampleH = 1;
  text_config.OversampleV = 1;
  default_font_ = io.Fonts->AddFontFromFileTTF(font_path.string().c_str(), default_font_size(), &text_config);
  if (default_font_ == nullptr) {
    Logger::get()->error("Unable to load default font from: {}", font_path.string());
    return false;
  }

  // See https://github.com/ocornut/imgui/issues/3247
  static const ImWchar icons_ranges[] = {0xE000, 0xFFFF, 0};
  ImFontConfig icons_config;
  icons_config.MergeMode = true;
  icons_config.PixelSnapH = true;
  icons_config.GlyphOffset.y = 4;

  material_icons_font_ = io.Fonts->AddFontFromFileTTF(
      material_icons_path.string().c_str(), default_font_size(), &icons_config, icons_ranges);
  if (material_icons_font_ == nullptr) {
    Logger::get()->error("Unable to load material icons font from: {}",
                         material_icons_path.string());
    return false;
  }

  large_font_ = io.Fonts->AddFontFromFileTTF(font_path.string().c_str(), large_font_size(), &text_config);
  if (large_font_ == nullptr) {
    Logger::get()->error("Unable to load large font from: {}", font_path.string());
    return false;
  }
  icons_config.GlyphOffset.y = 8;
  io.Fonts->AddFontFromFileTTF(
      material_icons_path.string().c_str(), large_font_size(), &icons_config, icons_ranges);

  medium_font_ = io.Fonts->AddFontFromFileTTF(font_path.string().c_str(), medium_font_size(), &text_config);
  if (medium_font_ == nullptr) {
    Logger::get()->error("Unable to load medium font from: {}", font_path.string());
    return false;
  }
  icons_config.GlyphOffset.y = 6;
  io.Fonts->AddFontFromFileTTF(
      material_icons_path.string().c_str(), medium_font_size(), &icons_config, icons_ranges);

  default_bold_font_ =
      io.Fonts->AddFontFromFileTTF(bold_font_path.string().c_str(), default_font_size(), &text_config);
  if (default_bold_font_ == nullptr) {
    Logger::get()->error("Unable to load default bold font from: {}", bold_font_path.string());
    return false;
  }

  large_bold_font_ =
      io.Fonts->AddFontFromFileTTF(bold_font_path.string().c_str(), large_font_size(), &text_config);
  if (large_bold_font_ == nullptr) {
    Logger::get()->error("Unable to load large bold font from: {}", bold_font_path.string());
    return false;
  }
  icons_config.GlyphOffset.y = 8;
  io.Fonts->AddFontFromFileTTF(
      material_icons_path.string().c_str(), large_font_size(), &icons_config, icons_ranges);

  medium_bold_font_ =
      io.Fonts->AddFontFromFileTTF(bold_font_path.string().c_str(), medium_font_size(), &text_config);
  if (medium_bold_font_ == nullptr) {
    Logger::get()->error("Unable to load medium bold font from: {}", bold_font_path.string());
    return false;
  }

  auto semibold_font_path = fonts_path_ / "Barlow-SemiBold.ttf";
  semibold_font_ =
      io.Fonts->AddFontFromFileTTF(semibold_font_path.string().c_str(), default_font_size(), &text_config);
  if (semibold_font_ == nullptr) {
    Logger::get()->error("Unable to load semi bold font from: {}", semibold_font_path.string());
    return false;
  }
  icons_config.GlyphOffset.y = 4;
  io.Fonts->AddFontFromFileTTF(
      material_icons_path.string().c_str(), default_font_size(), &icons_config, icons_ranges);

  auto display_font_path = fonts_path_ / "Barlow-ExtraBold.ttf";
  display_font_ = io.Fonts->AddFontFromFileTTF(display_font_path.string().c_str(),
                                               default_font_size(), &text_config);
  if (display_font_ == nullptr) {
    Logger::get()->error("Unable to load display font from: {}", display_font_path.string());
    return false;
  }
  io.Fonts->AddFontFromFileTTF(
      material_icons_path.string().c_str(), default_font_size(), &icons_config, icons_ranges);

  return true;
}

}  // namespace aim
