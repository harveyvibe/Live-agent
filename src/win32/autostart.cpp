#include "win32/autostart.hpp"

#include "win32/win_utils.hpp"

#include <string>

namespace templlm::win32 {
namespace {

constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kValueName = L"LiveAgent";

} // namespace

bool is_autostart_enabled() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return false;
  }
  DWORD type = 0;
  DWORD size = 0;
  const LONG rc = RegQueryValueExW(key, kValueName, nullptr, &type, nullptr, &size);
  RegCloseKey(key);
  return rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > sizeof(wchar_t);
}

core::Result<void> set_autostart_enabled(bool enabled) {
  HKEY key = nullptr;
  const LONG open_rc =
      RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
  if (open_rc != ERROR_SUCCESS) {
    return core::Result<void>::err("Could not open Windows startup registry key.");
  }

  if (!enabled) {
    const LONG del_rc = RegDeleteValueW(key, kValueName);
    RegCloseKey(key);
    if (del_rc != ERROR_SUCCESS && del_rc != ERROR_FILE_NOT_FOUND) {
      return core::Result<void>::err("Could not disable launch at sign-in.");
    }
    return core::Result<void>::ok();
  }

  const auto exe = executable_path();
  if (exe.empty()) {
    RegCloseKey(key);
    return core::Result<void>::err("Could not determine LiveAgent executable path.");
  }

  const std::wstring cmd = L"\"" + exe.wstring() + L"\" --background";
  const DWORD byte_len = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
  const LONG set_rc = RegSetValueExW(key, kValueName, 0, REG_SZ,
                                     reinterpret_cast<const BYTE*>(cmd.c_str()), byte_len);
  RegCloseKey(key);
  if (set_rc != ERROR_SUCCESS) {
    return core::Result<void>::err("Could not enable launch at sign-in.");
  }
  return core::Result<void>::ok();
}

} // namespace templlm::win32
