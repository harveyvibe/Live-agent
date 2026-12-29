#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <dwmapi.h>
#include <utility>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

namespace templlm::ui {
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

HFONT create_scaled_font(const std::wstring& face, int px, int weight, double scale) {
  const int height = -std::max(10, static_cast<int>(std::llround(px * scale)));
  return CreateFontW(height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                     DEFAULT_PITCH | FF_DONTCARE, face.c_str());
}

} // namespace

ResolvedTheme::~ResolvedTheme() {
  if (bg_brush)
    DeleteObject(bg_brush);
  if (ui_font)
    DeleteObject(ui_font);
}

ResolvedTheme::ResolvedTheme(ResolvedTheme&& other) noexcept {
  *this = std::move(other);
}

ResolvedTheme& ResolvedTheme::operator=(ResolvedTheme&& other) noexcept {
  if (this == &other)
    return *this;
  std::swap(bg_brush, other.bg_brush);
  std::swap(ui_font, other.ui_font);
  is_dark = other.is_dark;
  background = other.background;
  surface = other.surface;
  border = other.border;
  foreground = other.foreground;
  muted_text = other.muted_text;
  accent = other.accent;
  accent_text = other.accent_text;
  error_text = other.error_text;
  return *this;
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
                       ? parse_hex_colorref(*appearance.dark_background, RGB(20, 20, 22))
                       : RGB(20, 20, 22);
    t.foreground = appearance.dark_foreground.has_value()
                       ? parse_hex_colorref(*appearance.dark_foreground, RGB(238, 238, 242))
                       : RGB(238, 238, 242);
    t.surface = t.background;
    t.border = RGB(45, 45, 52);
    t.muted_text = RGB(148, 148, 160);
    t.error_text = RGB(248, 113, 113);
  } else {
    t.background = appearance.light_background.has_value()
                       ? parse_hex_colorref(*appearance.light_background, RGB(250, 250, 252))
                       : RGB(250, 250, 252);
    t.foreground = appearance.light_foreground.has_value()
                       ? parse_hex_colorref(*appearance.light_foreground, RGB(24, 24, 27))
                       : RGB(24, 24, 27);
    t.surface = t.background;
    t.border = RGB(220, 220, 228);
    t.muted_text = RGB(104, 104, 118);
    t.error_text = RGB(185, 28, 28);
  }

  t.bg_brush = CreateSolidBrush(t.background);
  t.ui_font = create_scaled_font(ui_font_face(appearance.ui_font), appearance.ui_font_size,
                                 FW_NORMAL, scale_factor);
  return t;
}

void apply_window_dwm_style(HWND hwnd, bool is_dark, bool rounded, COLORREF border_color) {
  if (!hwnd)
    return;
  const BOOL dark_flag = is_dark ? TRUE : FALSE;
  DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_flag, sizeof(dark_flag));
  if (rounded) {
    const int corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
  }
  if (border_color != CLR_INVALID) {
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border_color, sizeof(border_color));
  }
}

} // namespace templlm::ui
