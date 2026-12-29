#include "win32/window_capture.hpp"

#include <cstring>
#include <dwmapi.h>
#include <utility>

#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

namespace templlm::win32 {
namespace {

bool is_cloaked_window(HWND hwnd) {
  DWORD cloaked = 0;
  if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) {
    return cloaked != 0;
  }
  return false;
}

struct RestoreMinimizedGuard {
  HWND hwnd = nullptr;
  bool was_minimized = false;
  WINDOWPLACEMENT placement{};

  explicit RestoreMinimizedGuard(HWND target) : hwnd(target) {
    if (hwnd != nullptr && IsIconic(hwnd)) {
      was_minimized = true;
      placement.length = sizeof(WINDOWPLACEMENT);
      GetWindowPlacement(hwnd, &placement);
      ShowWindow(hwnd, SW_SHOWNOACTIVATE);
      Sleep(80);
    }
  }

  ~RestoreMinimizedGuard() {
    if (hwnd != nullptr && was_minimized && IsWindow(hwnd)) {
      ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
    }
  }

  RestoreMinimizedGuard(const RestoreMinimizedGuard&) = delete;
  RestoreMinimizedGuard& operator=(const RestoreMinimizedGuard&) = delete;
};

struct EnumCtx {
  DWORD self_pid = 0;
  std::vector<WindowChoice> list;
};

BOOL CALLBACK enum_windows_proc(HWND hwnd, LPARAM lparam) {
  auto* ctx = reinterpret_cast<EnumCtx*>(lparam);
  if (!IsWindowVisible(hwnd))
    return TRUE;

  const LONG ex_style = GetWindowLongW(hwnd, GWL_EXSTYLE);
  if ((ex_style & WS_EX_TOOLWINDOW) != 0)
    return TRUE;
  if (is_cloaked_window(hwnd))
    return TRUE;

  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid == 0 || pid == ctx->self_pid)
    return TRUE;

  const std::string title = window_title_utf8(hwnd);
  if (title.empty())
    return TRUE;

  const bool minimized = IsIconic(hwnd) != FALSE;
  if (!minimized) {
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc) || (rc.right - rc.left) < 40 || (rc.bottom - rc.top) < 40) {
      return TRUE;
    }
  }

  WindowChoice choice;
  choice.hwnd = hwnd;
  choice.process_id = pid;
  choice.title = title;
  choice.process_name = window_process_name_utf8(hwnd);
  choice.minimized = minimized;
  ctx->list.push_back(std::move(choice));
  return TRUE;
}

} // namespace

std::vector<WindowChoice> list_context_windows() {
  EnumCtx ctx;
  ctx.self_pid = GetCurrentProcessId();
  EnumWindows(enum_windows_proc, reinterpret_cast<LPARAM>(&ctx));
  return ctx.list;
}

core::Result<BgraImage> capture_window_pixels(HWND hwnd) {
  RECT rc{};
  if (!GetWindowRect(hwnd, &rc)) {
    return core::Result<BgraImage>::err("Could not read window bounds.");
  }
  const int width = rc.right - rc.left;
  const int height = rc.bottom - rc.top;
  if (width <= 0 || height <= 0) {
    return core::Result<BgraImage>::err("The selected window has empty dimensions.");
  }

  HDC win_dc = GetDC(nullptr);
  if (!win_dc) {
    return core::Result<BgraImage>::err("Could not acquire device context for window capture.");
  }
  HDC mem_dc = CreateCompatibleDC(win_dc);
  if (!mem_dc) {
    ReleaseDC(nullptr, win_dc);
    return core::Result<BgraImage>::err("Could not create memory DC for window capture.");
  }

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = width;
  bmi.bmiHeader.biHeight = -height;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  HBITMAP dib = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!dib || !bits) {
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, win_dc);
    return core::Result<BgraImage>::err("Could not allocate window capture bitmap.");
  }

  HGDIOBJ old_obj = SelectObject(mem_dc, dib);
  BOOL ok = PrintWindow(hwnd, mem_dc, PW_RENDERFULLCONTENT);
  if (!ok) {
    ok = PrintWindow(hwnd, mem_dc, 0);
  }
  if (!ok) {
    ok = BitBlt(mem_dc, 0, 0, width, height, win_dc, rc.left, rc.top, SRCCOPY);
  }
  SelectObject(mem_dc, old_obj);

  BgraImage img;
  img.width = static_cast<std::uint32_t>(width);
  img.height = static_cast<std::uint32_t>(height);
  const std::size_t bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
  img.pixels.resize(bytes);
  if (ok) {
    std::memcpy(img.pixels.data(), bits, bytes);
    for (std::size_t i = 3; i < bytes; i += 4) {
      img.pixels[i] = 255;
    }
  }

  DeleteObject(dib);
  DeleteDC(mem_dc);
  ReleaseDC(nullptr, win_dc);

  if (!ok) {
    return core::Result<BgraImage>::err(
        "Could not capture the selected window (it may be protected or unresponsive).");
  }
  return core::Result<BgraImage>::ok(std::move(img));
}

core::Result<CapturedImage> capture_context_window(HWND hwnd, DWORD expected_pid) {
  if (hwnd == nullptr || !IsWindow(hwnd)) {
    return core::Result<CapturedImage>::err("The selected window is no longer open.");
  }
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid == 0 || pid != expected_pid) {
    return core::Result<CapturedImage>::err(
        "The selected window changed. Refresh the window list.");
  }

  RestoreMinimizedGuard guard(hwnd);

  auto pixels = capture_window_pixels(hwnd);
  if (!pixels)
    return core::Result<CapturedImage>::err(pixels.error());
  return finalize_captured_image(pixels.value());
}

} // namespace templlm::win32
