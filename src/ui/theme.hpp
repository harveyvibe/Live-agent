#pragma once

#include "core/appearance.hpp"

#include "win32/win_utils.hpp"

#include <string>

namespace templlm::ui {

struct ResolvedTheme {
  bool is_dark = true;
  double scale_factor = 1.0;

  COLORREF background = RGB(20, 20, 22);
  COLORREF surface = RGB(22, 22, 25);
  COLORREF composer_bg = RGB(30, 30, 35);
  COLORREF border = RGB(45, 45, 52);
  COLORREF border_focus = RGB(82, 82, 96);
  COLORREF foreground = RGB(238, 238, 242);
  COLORREF muted_text = RGB(148, 148, 160);
  COLORREF accent = RGB(139, 92, 246);
  COLORREF accent_text = RGB(255, 255, 255);
  COLORREF link = RGB(96, 165, 250);
  COLORREF code_bg = RGB(40, 40, 46);
  COLORREF code_border = RGB(56, 56, 64);
  COLORREF code_block_bg = RGB(27, 27, 32);
  COLORREF button_bg = RGB(46, 46, 54);
  COLORREF button_hover = RGB(62, 62, 72);
  COLORREF selection_bg = RGB(62, 92, 152);
  COLORREF scrollbar_thumb = RGB(74, 74, 86);
  COLORREF error_text = RGB(248, 113, 113);

  std::wstring ui_font_name = L"Segoe UI";
  std::wstring response_font_name = L"Segoe UI";
  std::wstring code_font_name = L"Consolas";
  int ui_font_px = 13;
  int response_font_px = 14;
  int code_font_px = 12;

  HBRUSH bg_brush = nullptr;
  HBRUSH surface_brush = nullptr;
  HBRUSH composer_brush = nullptr;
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

// Applies DWM dark titlebar, subtle border color, and Windows 11 rounded corners.
void apply_window_dwm_style(HWND hwnd, bool is_dark, bool rounded = true,
                            COLORREF border_color = CLR_INVALID);

} // namespace templlm::ui
