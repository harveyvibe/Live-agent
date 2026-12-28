#pragma once

#include "core/result.hpp"

#include "win32/screen_capture.hpp"
#include "win32/win_utils.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace snippet::win32 {

struct WindowChoice {
  HWND hwnd = nullptr;
  DWORD process_id = 0;
  std::string title;
  std::string process_name;
  bool minimized = false;
};

// Enumerates titled top-level application windows, excluding Snippet itself and cloaked windows.
[[nodiscard]] std::vector<WindowChoice> list_context_windows();

// Captures one snapshot of the chosen window (rechecking HWND and PID).
// Minimized windows briefly restore without activation and return to minimized via an RAII guard.
[[nodiscard]] core::Result<CapturedImage> capture_context_window(HWND hwnd, DWORD expected_pid);

} // namespace snippet::win32
