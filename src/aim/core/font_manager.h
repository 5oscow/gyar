#pragma once

#include <filesystem>

#include "imgui.h"

namespace aim {

class ScopedFont {
 public:
  explicit ScopedFont(ImFont* font) : font_(font) {
    if (font_ != nullptr) {
      ImGui::PushFont(font_);
    }
  }

  // Pushes the font at an explicit size. A null font keeps the current font and only changes size.
  ScopedFont(ImFont* font, float size) : always_pop_(true), font_(font) {
    ImGui::PushFont(font_, size);
  }

  ~ScopedFont() {
    Pop();
  }

  void Pop() {
    if (!popped_) {
      popped_ = true;
      if (font_ != nullptr || always_pop_) {
        ImGui::PopFont();
      }
    }
  }

  ScopedFont(ScopedFont&& other) {
    font_ = other.font_;
    popped_ = other.popped_;
    always_pop_ = other.always_pop_;

    other.font_ = nullptr;
    other.popped_ = true;
    other.always_pop_ = false;
  }

  ScopedFont(const ScopedFont&) = delete;
  ScopedFont& operator=(ScopedFont other) = delete;
  ScopedFont& operator=(ScopedFont&& other) = delete;

 private:
  bool popped_ = false;
  bool always_pop_ = false;
  ImFont* font_ = nullptr;
};

class FontManager {
 public:
  explicit FontManager(const std::filesystem::path& fonts_path) : fonts_path_(fonts_path) {}

  bool LoadFonts();

  int large_font_size();
  int medium_font_size();
  int default_font_size();
  int small_font_size();

  ScopedFont UseDefault() {
    return ScopedFont(default_font_);
  }

  ScopedFont UseDefaultBold() {
    return ScopedFont(default_bold_font_);
  }

  ScopedFont UseLarge() {
    return ScopedFont(large_font_);
  }

  ScopedFont UseLargeBold() {
    return ScopedFont(large_bold_font_);
  }

  ScopedFont UseMedium() {
    return ScopedFont(medium_font_);
  }

  ScopedFont UseMediumBold() {
    return ScopedFont(medium_bold_font_);
  }

  // Emphasis weight (Chakra Petch Bold), for navigation, headings and emphasis.
  ScopedFont UseSemiBold() {
    return ScopedFont(semibold_font_);
  }
  ScopedFont UseSemiBold(float size) {
    return ScopedFont(semibold_font_, size);
  }
  // Keeps the current font and changes its size.
  ScopedFont UseSize(float size) {
    return ScopedFont(nullptr, size);
  }
  ScopedFont UseSmall() {
    return ScopedFont(nullptr, (float)small_font_size());
  }
  ImFont* semibold_font() {
    return semibold_font_;
  }
  // Chakra Petch SemiBold for titles, captions, big numbers and the HUD.
  ScopedFont UseDisplay(float size) {
    return ScopedFont(display_font_, size);
  }
  ImFont* display_font() {
    return display_font_;
  }

  FontManager(const FontManager&) = delete;
  FontManager(FontManager&&) = default;
  FontManager& operator=(FontManager other) = delete;
  FontManager& operator=(FontManager&& other) = delete;

 private:
  std::filesystem::path fonts_path_;

  ImFont* default_font_ = nullptr;
  ImFont* default_bold_font_ = nullptr;
  ImFont* large_font_ = nullptr;
  ImFont* large_bold_font_ = nullptr;
  ImFont* medium_font_ = nullptr;
  ImFont* medium_bold_font_ = nullptr;
  ImFont* semibold_font_ = nullptr;
  ImFont* display_font_ = nullptr;
  ImFont* material_icons_font_ = nullptr;
};

}  // namespace aim
