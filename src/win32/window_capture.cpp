#include "win32/window_capture.hpp"

#include <cstring>
#include <utility>
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

namespace templlm::win32 {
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

} // namespace templlm::win32
