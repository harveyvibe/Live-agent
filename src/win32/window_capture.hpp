#pragma once

#include "core/result.hpp"

#include "win32/screen_capture.hpp"
#include "win32/win_utils.hpp"

namespace templlm::win32 {

// The window's own pixels at full size, also where other windows cover it.
[[nodiscard]] core::Result<BgraImage> capture_window_pixels(HWND hwnd);

} // namespace templlm::win32
