#pragma once

#include "core/result.hpp"

namespace snippet::win32 {

// Manages HKCU\Software\Microsoft\Windows\CurrentVersion\Run value "Snippet".
[[nodiscard]] bool is_autostart_enabled();
[[nodiscard]] core::Result<void> set_autostart_enabled(bool enabled);

} // namespace snippet::win32
