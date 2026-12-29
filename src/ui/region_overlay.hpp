#pragma once

#include "win32/screen_capture.hpp"
#include "win32/win_utils.hpp"

#include <optional>

namespace templlm::ui {

// Shows a fullscreen borderless dimming overlay over the captured monitor snapshot.
// Returns the selected normalized region [0,1], or std::nullopt if cancelled (Esc / right-click).
[[nodiscard]] std::optional<win32::NormalizedRegion>
select_screen_region_modal(HWND owner, const win32::MonitorSnapshot& snapshot,
                           COLORREF accent_color);

} // namespace templlm::ui
