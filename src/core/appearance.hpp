#pragma once

#include "core/result.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace snippet::core {

enum class ColorMode { System, Light, Dark };
enum class MotionPreference { System, On, Off };
enum class UiFont { System, SegoeUi, Arial, Georgia };
enum class ResponseFont { Same, SegoeUi, Arial, Georgia };
enum class CodeFont { CascadiaCode, Consolas, CourierNew };

struct Appearance {
  ColorMode mode = ColorMode::System;
  std::string accent = "#8b5cf6";
  std::optional<std::string> light_background;
  std::optional<std::string> light_foreground;
  std::optional<std::string> dark_background;
  std::optional<std::string> dark_foreground;
  UiFont ui_font = UiFont::System;
  ResponseFont response_font = ResponseFont::Same;
  CodeFont code_font = CodeFont::CascadiaCode;
  std::uint8_t ui_font_size = 13;
  std::uint8_t response_font_size = 14;
  std::uint8_t code_font_size = 12;
  std::uint16_t window_width = 510;
  std::uint16_t chat_max_height = 900;
  std::uint16_t settings_max_height = 680;
  std::uint8_t opacity = 85; // popup window, percent
  MotionPreference reduce_motion = MotionPreference::System;

  [[nodiscard]] Result<Appearance> normalized() const;
  bool operator==(const Appearance& other) const = default;
};

[[nodiscard]] std::string to_string(ColorMode mode);
[[nodiscard]] std::string to_string(MotionPreference pref);
[[nodiscard]] std::string to_string(UiFont font);
[[nodiscard]] std::string to_string(ResponseFont font);
[[nodiscard]] std::string to_string(CodeFont font);

void to_json(nlohmann::json& j, const Appearance& a);
void from_json(const nlohmann::json& j, Appearance& a);

} // namespace snippet::core
