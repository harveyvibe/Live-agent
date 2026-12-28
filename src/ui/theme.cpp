#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <dwmapi.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

namespace snippet::ui {
namespace {

std::wstring ui_font_face(core::UiFont font) {
  switch (font) {
  case core::UiFont::Arial:
    return L"Arial";
  case core::UiFont::Georgia:
    return L"Georgia";
  case core::UiFont::SegoeUi:
  case core::UiFont::System:
    return L"Segoe UI";
  }
  return L"Segoe UI";
}

std::wstring response_font_face(core::ResponseFont font, const std::wstring& ui_face) {
  switch (font) {
  case core::ResponseFont::Arial:
    return L"Arial";
  case core::ResponseFont::Georgia:
    return L"Georgia";
  case core::ResponseFont::SegoeUi:
    return L"Segoe UI";
  case core::ResponseFont::Same:
    return ui_face;
  }
  return ui_face;
}

std::wstring code_font_face(core::CodeFont font) {
  switch (font) {
  case core::CodeFont::CourierNew:
    return L"Courier New";
  case core::CodeFont::Consolas:
    return L"Consolas";
  case core::CodeFont::CascadiaCode:
    return L"Cascadia Code";
  }
  return L"Consolas";
}

HFONT create_scaled_font(const std::wstring& face, int px, int weight, double scale) {
  const int height = -std::max(10, static_cast<int>(std::llround(px * scale)));
  return CreateFontW(height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                     DEFAULT_PITCH | FF_DONTCARE, face.c_str());
}

} // namespace

ResolvedTheme::~ResolvedTheme() {
  release_gdi();
}

ResolvedTheme::ResolvedTheme(ResolvedTheme&& other) noexcept
    : is_dark(other.is_dark), background(other.background), surface(other.surface),
      border(other.border), foreground(other.foreground), muted_text(other.muted_text),
      accent(other.accent), accent_text(other.accent_text), code_bg(other.code_bg),
      error_text(other.error_text), ui_font_name(std::move(other.ui_font_name)),
      response_font_name(std::move(other.response_font_name)),
      code_font_name(std::move(other.code_font_name)), ui_font_px(other.ui_font_px),
      response_font_px(other.response_font_px), code_font_px(other.code_font_px),
      bg_brush(other.bg_brush), surface_brush(other.surface_brush), code_brush(other.code_brush),
      ui_font(other.ui_font), ui_bold_font(other.ui_bold_font), title_font(other.title_font),
      code_font(other.code_font) {
  other.bg_brush = nullptr;
  other.surface_brush = nullptr;
  other.code_brush = nullptr;
  other.ui_font = nullptr;
  other.ui_bold_font = nullptr;
  other.title_font = nullptr;
  other.code_font = nullptr;
}

ResolvedTheme& ResolvedTheme::operator=(ResolvedTheme&& other) noexcept {
  if (this == &other)
    return *this;
  release_gdi();
  is_dark = other.is_dark;
  background = other.background;
  surface = other.surface;
  border = other.border;
  foreground = other.foreground;
  muted_text = other.muted_text;
  accent = other.accent;
  accent_text = other.accent_text;
  code_bg = other.code_bg;
  error_text = other.error_text;
  ui_font_name = std::move(other.ui_font_name);
  response_font_name = std::move(other.response_font_name);
  code_font_name = std::move(other.code_font_name);
  ui_font_px = other.ui_font_px;
  response_font_px = other.response_font_px;
  code_font_px = other.code_font_px;
  bg_brush = other.bg_brush;
  surface_brush = other.surface_brush;
  code_brush = other.code_brush;
  ui_font = other.ui_font;
  ui_bold_font = other.ui_bold_font;
  title_font = other.title_font;
  code_font = other.code_font;
  other.bg_brush = nullptr;
  other.surface_brush = nullptr;
  other.code_brush = nullptr;
  other.ui_font = nullptr;
  other.ui_bold_font = nullptr;
  other.title_font = nullptr;
  other.code_font = nullptr;
  return *this;
}

void ResolvedTheme::release_gdi() {
  if (bg_brush)
    DeleteObject(bg_brush);
  if (surface_brush)
    DeleteObject(surface_brush);
  if (code_brush)
    DeleteObject(code_brush);
  if (ui_font)
    DeleteObject(ui_font);
  if (ui_bold_font)
    DeleteObject(ui_bold_font);
  if (title_font)
    DeleteObject(title_font);
  if (code_font)
    DeleteObject(code_font);
  bg_brush = nullptr;
  surface_brush = nullptr;
  code_brush = nullptr;
  ui_font = nullptr;
  ui_bold_font = nullptr;
  title_font = nullptr;
  code_font = nullptr;
}

bool is_system_dark_mode() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER,
                    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0,
                    KEY_READ, &key) != ERROR_SUCCESS) {
    return true;
  }
  DWORD value = 0;
  DWORD size = sizeof(value);
  const LONG rc = RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr,
                                   reinterpret_cast<LPBYTE>(&value), &size);
  RegCloseKey(key);
  if (rc != ERROR_SUCCESS)
    return true;
  return value == 0;
}

COLORREF parse_hex_colorref(const std::string& hex, COLORREF fallback) {
  if (hex.size() != 7 || hex[0] != '#')
    return fallback;
  auto digit = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
    return -1;
  };
  const int r1 = digit(hex[1]), r2 = digit(hex[2]);
  const int g1 = digit(hex[3]), g2 = digit(hex[4]);
  const int b1 = digit(hex[5]), b2 = digit(hex[6]);
  if (r1 < 0 || r2 < 0 || g1 < 0 || g2 < 0 || b1 < 0 || b2 < 0)
    return fallback;
  return RGB((r1 << 4) | r2, (g1 << 4) | g2, (b1 << 4) | b2);
}

ResolvedTheme resolve_theme(const core::Appearance& appearance, double scale_factor) {
  ResolvedTheme t;
  if (appearance.mode == core::ColorMode::Light) {
    t.is_dark = false;
  } else if (appearance.mode == core::ColorMode::Dark) {
    t.is_dark = true;
  } else {
    t.is_dark = is_system_dark_mode();
  }

  t.accent = parse_hex_colorref(appearance.accent, RGB(139, 92, 246));
  t.accent_text = RGB(255, 255, 255);

  if (t.is_dark) {
    t.background = appearance.dark_background.has_value()
                       ? parse_hex_colorref(*appearance.dark_background, RGB(24, 24, 27))
                       : RGB(24, 24, 27);
    t.foreground = appearance.dark_foreground.has_value()
                       ? parse_hex_colorref(*appearance.dark_foreground, RGB(244, 244, 245))
                       : RGB(244, 244, 245);
    t.surface = RGB(36, 36, 42);
    t.border = RGB(63, 63, 72);
    t.muted_text = RGB(161, 161, 170);
    t.code_bg = RGB(16, 16, 20);
    t.error_text = RGB(248, 113, 113);
  } else {
    t.background = appearance.light_background.has_value()
                       ? parse_hex_colorref(*appearance.light_background, RGB(250, 250, 252))
                       : RGB(250, 250, 252);
    t.foreground = appearance.light_foreground.has_value()
                       ? parse_hex_colorref(*appearance.light_foreground, RGB(24, 24, 27))
                       : RGB(24, 24, 27);
    t.surface = RGB(238, 238, 244);
    t.border = RGB(212, 212, 222);
    t.muted_text = RGB(100, 100, 112);
    t.code_bg = RGB(232, 232, 240);
    t.error_text = RGB(185, 28, 28);
  }

  t.ui_font_name = ui_font_face(appearance.ui_font);
  t.response_font_name = response_font_face(appearance.response_font, t.ui_font_name);
  t.code_font_name = code_font_face(appearance.code_font);
  t.ui_font_px = appearance.ui_font_size;
  t.response_font_px = appearance.response_font_size;
  t.code_font_px = appearance.code_font_size;

  t.bg_brush = CreateSolidBrush(t.background);
  t.surface_brush = CreateSolidBrush(t.surface);
  t.code_brush = CreateSolidBrush(t.code_bg);

  t.ui_font = create_scaled_font(t.ui_font_name, t.ui_font_px, FW_NORMAL, scale_factor);
  t.ui_bold_font = create_scaled_font(t.ui_font_name, t.ui_font_px, FW_SEMIBOLD, scale_factor);
  t.title_font = create_scaled_font(t.ui_font_name, t.ui_font_px + 2, FW_BOLD, scale_factor);
  t.code_font = create_scaled_font(t.code_font_name, t.code_font_px, FW_NORMAL, scale_factor);
  return t;
}

void apply_window_dwm_style(HWND hwnd, bool is_dark, bool rounded) {
  if (!hwnd)
    return;
  const BOOL dark_flag = is_dark ? TRUE : FALSE;
  DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_flag, sizeof(dark_flag));
  if (rounded) {
    const int corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
  }
}

} // namespace snippet::ui
