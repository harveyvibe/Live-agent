#include "win32/win_utils.hpp"

#include <cstdlib>
#include <cstring>
#include <psapi.h>
#include <shellscalingapi.h>
#include <shlobj.h>
#include <vector>

namespace templlm::win32 {

std::wstring utf8_to_wide(std::string_view utf8) {
  if (utf8.empty())
    return {};
  const int needed =
      MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0)
    return {};
  std::wstring out(static_cast<std::size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
  return out;
}

std::string wide_to_utf8(std::wstring_view wide) {
  if (wide.empty())
    return {};
  const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (needed <= 0)
    return {};
  std::string out(static_cast<std::size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed,
                      nullptr, nullptr);
  return out;
}

std::filesystem::path app_config_dir() {
  PWSTR raw = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &raw)) &&
      raw != nullptr) {
    std::filesystem::path dir(raw);
    CoTaskMemFree(raw);
    return dir / L"com.liveagent.app";
  }
  if (raw != nullptr)
    CoTaskMemFree(raw);
  const std::string fallback = get_env_utf8("APPDATA");
  if (!fallback.empty()) {
    return std::filesystem::path(utf8_to_wide(fallback)) / L"com.liveagent.app";
  }
  return std::filesystem::current_path();
}

std::filesystem::path executable_path() {
  std::wstring buf(MAX_PATH, L'\0');
  while (true) {
    const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0)
      return {};
    if (len < buf.size() - 1) {
      buf.resize(len);
      return std::filesystem::path(buf);
    }
    buf.resize(buf.size() * 2);
  }
}

std::string get_env_utf8(std::string_view name) {
  const std::wstring wname = utf8_to_wide(name);
  const DWORD needed = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
  if (needed == 0)
    return {};
  std::wstring buf(needed, L'\0');
  const DWORD written = GetEnvironmentVariableW(wname.c_str(), buf.data(), needed);
  if (written == 0)
    return {};
  buf.resize(written);
  return wide_to_utf8(buf);
}

double monitor_scale_factor(HMONITOR monitor) {
  if (monitor != nullptr) {
    // Load GetDpiForMonitor dynamically so binary runs on older Windows builds too.
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (HMODULE shcore = LoadLibraryW(L"shcore.dll")) {
      GetDpiForMonitorFn fn = nullptr;
      const FARPROC proc = GetProcAddress(shcore, "GetDpiForMonitor");
      static_assert(sizeof(fn) == sizeof(proc));
      std::memcpy(&fn, &proc, sizeof(fn));
      UINT dx = 96;
      UINT dy = 96;
      const HRESULT hr = fn ? fn(monitor, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy) : E_FAIL;
      FreeLibrary(shcore);
      if (SUCCEEDED(hr) && dx > 0) {
        return static_cast<double>(dx) / 96.0;
      }
    }
  }
  HDC hdc = GetDC(nullptr);
  if (hdc == nullptr)
    return 1.0;
  const int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
  ReleaseDC(nullptr, hdc);
  return dpi > 0 ? (static_cast<double>(dpi) / 96.0) : 1.0;
}

double window_scale_factor(HWND hwnd) {
  if (hwnd != nullptr) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
      GetDpiForWindowFn fn = nullptr;
      const FARPROC proc = GetProcAddress(user32, "GetDpiForWindow");
      static_assert(sizeof(fn) == sizeof(proc));
      std::memcpy(&fn, &proc, sizeof(fn));
      if (fn != nullptr) {
        const UINT dpi = fn(hwnd);
        if (dpi > 0)
          return static_cast<double>(dpi) / 96.0;
      }
    }
    return monitor_scale_factor(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
  }
  return monitor_scale_factor(nullptr);
}

std::string window_title_utf8(HWND hwnd) {
  if (hwnd == nullptr)
    return {};
  const int len = GetWindowTextLengthW(hwnd);
  if (len <= 0)
    return {};
  std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
  const int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
  if (copied <= 0)
    return {};
  buf.resize(static_cast<std::size_t>(copied));
  return wide_to_utf8(buf);
}

std::string window_process_name_utf8(HWND hwnd) {
  if (hwnd == nullptr)
    return {};
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid == 0)
    return {};
  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (proc == nullptr)
    return {};
  std::wstring path(512, L'\0');
  DWORD size = static_cast<DWORD>(path.size());
  const BOOL ok = QueryFullProcessImageNameW(proc, 0, path.data(), &size);
  CloseHandle(proc);
  if (!ok || size == 0)
    return {};
  path.resize(size);
  return wide_to_utf8(std::filesystem::path(path).filename().wstring());
}

bool is_key_down(int vk) {
  return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

} // namespace templlm::win32
