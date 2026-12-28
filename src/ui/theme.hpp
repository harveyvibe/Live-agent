#pragma once

#include "core/appearance.hpp"

#include "win32/win_utils.hpp"

#include <string>

namespace snippet::ui {

struct ResolvedTheme {
  bool is_dark = true;
  COLORREF background = RGB(24, 24, 27);
  COLORREF surface = RGB(36, 36, 41);
  COLORREF border = RGB(63, 63, 70);
  COLORREF foreground = RGB(244, 244, 245);
  COLORREF muted_text = RGB(161, 161, 170);
  COLORREF accent = RGB(139, 92, 246);
  COLORREF accent_text = RGB(255, 255, 255);
  COLORREF code_bg = RGB(18, 18, 22);
  COLORREF error_text = RGB(248, 113, 113);

  std::wstring ui_font_name = L"Segoe UI";
  std::wstring response_font_name = L"Segoe UI";
  std::wstring code_font_name = L"Consolas";
  int ui_font_px = 13;
  int response_font_px = 14;
  int code_font_px = 12;

  HBRUSH bg_brush = nullptr;
  HBRUSH surface_brush = nullptr;
  HBRUSH code_brush = nullptr;
  HFONT ui_font = nullptr;
  HFONT ui_bold_font = nullptr;
  HFONT title_font = nullptr;
  HFONT code_font = nullptr;

  ResolvedTheme() = default;
  ~ResolvedTheme();
  ResolvedTheme(const ResolvedTheme&) = delete;
  ResolvedTheme& operator=(const ResolvedTheme&) = delete;
  ResolvedTheme(ResolvedTheme&& other) noexcept;
  ResolvedTheme& operator=(ResolvedTheme&& other) noexcept;

  void release_gdi();
};

// Queries Windows Personalize registry key for system dark mode preference.
[[nodiscard]] bool is_system_dark_mode();

// Parses "#RRGGBB" to COLORREF. Returns fallback on parse error.
[[nodiscard]] COLORREF parse_hex_colorref(const std::string& hex, COLORREF fallback);

// Resolves Appearance settings into concrete colors and GDI fonts/brushes scaled by DPI.
[[nodiscard]] ResolvedTheme resolve_theme(const core::Appearance& appearance,
                                          double scale_factor = 1.0);

// Applies DWM dark titlebar & Windows 11 rounded corners to a top-level window.
void apply_window_dwm_style(HWND hwnd, bool is_dark, bool rounded = true);

} // namespace snippet::ui
