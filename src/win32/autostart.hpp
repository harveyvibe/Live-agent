#pragma once

#include "core/result.hpp"

namespace templlm::win32 {

// Manages HKCU\Software\Microsoft\Windows\CurrentVersion\Run value "LiveAgent".
[[nodiscard]] bool is_autostart_enabled();
[[nodiscard]] core::Result<void> set_autostart_enabled(bool enabled);

} // namespace templlm::win32
