#pragma once

#include "ui/theme.hpp"

#include "win32/window_capture.hpp"

#include <optional>

namespace snippet::ui {

// Shows a searchable modal window picker dialog and returns the selected window, if any.
[[nodiscard]] std::optional<win32::WindowChoice>
show_window_picker_modal(HWND owner, const ResolvedTheme& theme);

} // namespace snippet::ui
