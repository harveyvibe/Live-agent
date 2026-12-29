#pragma once

#include "core/appearance.hpp"

#include "win32/win_utils.hpp"

#include <string>

namespace templlm::ui {

struct ResolvedTheme {
  bool is_dark = true;

  COLORREF background = RGB(20, 20, 22);
  COLORREF surface = RGB(22, 22, 25);
  COLORREF border = RGB(45, 45, 52);
  COLORREF foreground = RGB(238, 238, 242);
  COLORREF muted_text = RGB(148, 148, 160);
  COLORREF accent = RGB(139, 92, 246);
  COLORREF accent_text = RGB(255, 255, 255);
  COLORREF error_text = RGB(248, 113, 113);

  HBRUSH bg_brush = nullptr;
  HFONT ui_font = nullptr;

  ResolvedTheme() = default;
  ~ResolvedTheme();
  ResolvedTheme(const ResolvedTheme&) = delete;
  ResolvedTheme& operator=(const ResolvedTheme&) = delete;
  ResolvedTheme(ResolvedTheme&& other) noexcept;
  ResolvedTheme& operator=(ResolvedTheme&& other) noexcept;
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
