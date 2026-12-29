#include "core/appearance.hpp"

#include "core/utf8.hpp"

#include <cctype>

namespace templlm::core {
namespace {

Result<std::string> normalize_hex_color(std::string_view raw) {
  std::string value = utf8::to_ascii_lower(utf8::trim_ascii(raw));
  if (value.size() != 7 || value.front() != '#') {
    return Result<std::string>::err("Use a color in #RRGGBB format.");
  }
  for (std::size_t i = 1; i < 7; ++i) {
    if (!std::isxdigit(static_cast<unsigned char>(value[i]))) {
      return Result<std::string>::err("Use a color in #RRGGBB format.");
    }
  }
  return Result<std::string>::ok(std::move(value));
}

ColorMode parse_color_mode(const std::string& s) {
  if (s == "light")
    return ColorMode::Light;
  if (s == "dark")
    return ColorMode::Dark;
  return ColorMode::System;
}

MotionPreference parse_motion(const std::string& s) {
  if (s == "on")
    return MotionPreference::On;
  if (s == "off")
    return MotionPreference::Off;
  return MotionPreference::System;
}

UiFont parse_ui_font(const std::string& s) {
  if (s == "segoe-ui")
    return UiFont::SegoeUi;
  if (s == "arial")
    return UiFont::Arial;
  if (s == "georgia")
    return UiFont::Georgia;
  return UiFont::System;
}

ResponseFont parse_response_font(const std::string& s) {
  if (s == "segoe-ui")
    return ResponseFont::SegoeUi;
  if (s == "arial")
    return ResponseFont::Arial;
  if (s == "georgia")
    return ResponseFont::Georgia;
  return ResponseFont::Same;
}

CodeFont parse_code_font(const std::string& s) {
  if (s == "consolas")
    return CodeFont::Consolas;
  if (s == "courier-new")
    return CodeFont::CourierNew;
  return CodeFont::CascadiaCode;
}

std::optional<std::string> read_optional_string(const nlohmann::json& j, const char* key) {
  if (!j.contains(key) || j.at(key).is_null())
    return std::nullopt;
  if (j.at(key).is_string())
    return j.at(key).get<std::string>();
  return std::nullopt;
}

} // namespace

std::string to_string(ColorMode mode) {
  switch (mode) {
  case ColorMode::Light:
    return "light";
  case ColorMode::Dark:
    return "dark";
  case ColorMode::System:
    return "system";
  }
  return "system";
}

std::string to_string(MotionPreference pref) {
  switch (pref) {
  case MotionPreference::On:
    return "on";
  case MotionPreference::Off:
    return "off";
  case MotionPreference::System:
    return "system";
  }
  return "system";
}

std::string to_string(UiFont font) {
  switch (font) {
  case UiFont::SegoeUi:
    return "segoe-ui";
  case UiFont::Arial:
    return "arial";
  case UiFont::Georgia:
    return "georgia";
  case UiFont::System:
    return "system";
  }
  return "system";
}

std::string to_string(ResponseFont font) {
  switch (font) {
  case ResponseFont::SegoeUi:
    return "segoe-ui";
  case ResponseFont::Arial:
    return "arial";
  case ResponseFont::Georgia:
    return "georgia";
  case ResponseFont::Same:
    return "same";
  }
  return "same";
}

std::string to_string(CodeFont font) {
  switch (font) {
  case CodeFont::Consolas:
    return "consolas";
  case CodeFont::CourierNew:
    return "courier-new";
  case CodeFont::CascadiaCode:
    return "cascadia-code";
  }
  return "cascadia-code";
}

Result<Appearance> Appearance::normalized() const {
  Appearance copy = *this;

  auto accent_res = normalize_hex_color(copy.accent);
  if (!accent_res)
    return Result<Appearance>::err(accent_res.error());
  copy.accent = std::move(accent_res.value());

  auto norm_opt = [](std::optional<std::string>& slot) -> Result<void> {
    if (!slot.has_value())
      return Result<void>::ok();
    if (utf8::trim_ascii(*slot).empty()) {
      slot.reset();
      return Result<void>::ok();
    }
    auto res = normalize_hex_color(*slot);
    if (!res)
      return Result<void>::err(res.error());
    slot = std::move(res.value());
    return Result<void>::ok();
  };

  for (auto* opt : {&copy.light_background, &copy.light_foreground, &copy.dark_background,
                    &copy.dark_foreground}) {
    auto res = norm_opt(*opt);
    if (!res)
      return Result<Appearance>::err(res.error());
  }

  if (copy.ui_font_size < 12 || copy.ui_font_size > 18) {
    return Result<Appearance>::err("Interface font size must be 12-18 px.");
  }
  if (copy.response_font_size < 12 || copy.response_font_size > 22) {
    return Result<Appearance>::err("Response font size must be 12-22 px.");
  }
  if (copy.code_font_size < 10 || copy.code_font_size > 20) {
    return Result<Appearance>::err("Code font size must be 10-20 px.");
  }
  if (copy.opacity < 40 || copy.opacity > 100) {
    return Result<Appearance>::err("Window opacity must be 40-100 percent.");
  }
  if (copy.window_width < 460 || copy.window_width > 1000) {
    return Result<Appearance>::err("Window width must be 460-1000 px.");
  }
  if (copy.chat_max_height < 480 || copy.chat_max_height > 1400) {
    return Result<Appearance>::err("Maximum chat height must be 480-1400 px.");
  }
  if (copy.settings_max_height < 480 || copy.settings_max_height > 1200) {
    return Result<Appearance>::err("Maximum settings height must be 480-1200 px.");
  }

  return Result<Appearance>::ok(std::move(copy));
}

void to_json(nlohmann::json& j, const Appearance& a) {
  j = nlohmann::json{
      {"mode", to_string(a.mode)},
      {"accent", a.accent},
      {"lightBackground", a.light_background.has_value() ? nlohmann::json(*a.light_background)
                                                         : nlohmann::json(nullptr)},
      {"lightForeground", a.light_foreground.has_value() ? nlohmann::json(*a.light_foreground)
                                                         : nlohmann::json(nullptr)},
      {"darkBackground", a.dark_background.has_value() ? nlohmann::json(*a.dark_background)
                                                       : nlohmann::json(nullptr)},
      {"darkForeground", a.dark_foreground.has_value() ? nlohmann::json(*a.dark_foreground)
                                                       : nlohmann::json(nullptr)},
      {"uiFont", to_string(a.ui_font)},
      {"responseFont", to_string(a.response_font)},
      {"codeFont", to_string(a.code_font)},
      {"uiFontSize", a.ui_font_size},
      {"responseFontSize", a.response_font_size},
      {"codeFontSize", a.code_font_size},
      {"windowWidth", a.window_width},
      {"chatMaxHeight", a.chat_max_height},
      {"settingsMaxHeight", a.settings_max_height},
      {"reduceMotion", to_string(a.reduce_motion)},
      {"opacity", a.opacity},
  };
}

void from_json(const nlohmann::json& j, Appearance& a) {
  a = Appearance{};
  if (!j.is_object())
    return;
  if (j.contains("mode") && j.at("mode").is_string()) {
    a.mode = parse_color_mode(j.at("mode").get<std::string>());
  }
  if (j.contains("accent") && j.at("accent").is_string()) {
    a.accent = j.at("accent").get<std::string>();
  }
  a.light_background = read_optional_string(j, "lightBackground");
  a.light_foreground = read_optional_string(j, "lightForeground");
  a.dark_background = read_optional_string(j, "darkBackground");
  a.dark_foreground = read_optional_string(j, "darkForeground");
  if (j.contains("uiFont") && j.at("uiFont").is_string()) {
    a.ui_font = parse_ui_font(j.at("uiFont").get<std::string>());
  }
  if (j.contains("responseFont") && j.at("responseFont").is_string()) {
    a.response_font = parse_response_font(j.at("responseFont").get<std::string>());
  }
  if (j.contains("codeFont") && j.at("codeFont").is_string()) {
    a.code_font = parse_code_font(j.at("codeFont").get<std::string>());
  }
  if (j.contains("uiFontSize") && j.at("uiFontSize").is_number_integer()) {
    const auto v = j.at("uiFontSize").get<std::int64_t>();
    a.ui_font_size = (v >= 0 && v <= 255) ? static_cast<std::uint8_t>(v) : 0;
  }
  if (j.contains("responseFontSize") && j.at("responseFontSize").is_number_integer()) {
    const auto v = j.at("responseFontSize").get<std::int64_t>();
    a.response_font_size = (v >= 0 && v <= 255) ? static_cast<std::uint8_t>(v) : 0;
  }
  if (j.contains("codeFontSize") && j.at("codeFontSize").is_number_integer()) {
    const auto v = j.at("codeFontSize").get<std::int64_t>();
    a.code_font_size = (v >= 0 && v <= 255) ? static_cast<std::uint8_t>(v) : 0;
  }
  if (j.contains("windowWidth") && j.at("windowWidth").is_number_integer()) {
    const auto v = j.at("windowWidth").get<std::int64_t>();
    a.window_width = (v >= 0 && v <= 65535) ? static_cast<std::uint16_t>(v) : 0;
  }
  if (j.contains("chatMaxHeight") && j.at("chatMaxHeight").is_number_integer()) {
    const auto v = j.at("chatMaxHeight").get<std::int64_t>();
    a.chat_max_height = (v >= 0 && v <= 65535) ? static_cast<std::uint16_t>(v) : 0;
  }
  if (j.contains("settingsMaxHeight") && j.at("settingsMaxHeight").is_number_integer()) {
    const auto v = j.at("settingsMaxHeight").get<std::int64_t>();
    a.settings_max_height = (v >= 0 && v <= 65535) ? static_cast<std::uint16_t>(v) : 0;
  }
  if (j.contains("opacity") && j.at("opacity").is_number_integer()) {
    const auto v = j.at("opacity").get<std::int64_t>();
    a.opacity = (v >= 0 && v <= 255) ? static_cast<std::uint8_t>(v) : 0;
  }
  if (j.contains("reduceMotion") && j.at("reduceMotion").is_string()) {
    a.reduce_motion = parse_motion(j.at("reduceMotion").get<std::string>());
  }
}

} // namespace templlm::core
