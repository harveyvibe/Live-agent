#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
// clang-format on

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace templlm::win32 {

// Strict UTF-8 <-> UTF-16 conversion using Win32 MultiByteToWideChar / WideCharToMultiByte.
[[nodiscard]] std::wstring utf8_to_wide(std::string_view utf8);
[[nodiscard]] std::string wide_to_utf8(std::wstring_view wide);

// Returns %APPDATA%\com.liveagent.app (creates parent directory on save, not on query).
[[nodiscard]] std::filesystem::path app_config_dir();

// Returns full path to the running executable.
[[nodiscard]] std::filesystem::path executable_path();

// Reads optional environment variable as UTF-8.
[[nodiscard]] std::string get_env_utf8(std::string_view name);

// Returns DPI scale factor (e.g., 1.0, 1.25, 1.5, 2.0) for the given monitor or window.
[[nodiscard]] double monitor_scale_factor(HMONITOR monitor);
[[nodiscard]] double window_scale_factor(HWND hwnd);

// Reads foreground window title and process executable basename (UTF-8).
[[nodiscard]] std::string window_title_utf8(HWND hwnd);
[[nodiscard]] std::string window_process_name_utf8(HWND hwnd);

// Checks if any modifier key is currently held down.
[[nodiscard]] bool is_key_down(int vk);

} // namespace templlm::win32
