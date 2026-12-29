#include "ui/region_overlay.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace templlm::ui {
namespace {

constexpr const wchar_t* kOverlayClass = L"TempLlmRegionOverlayClass";

struct OverlayState {
  const win32::MonitorSnapshot* snapshot = nullptr;
  COLORREF accent = RGB(139, 92, 246);
  HBITMAP bmp = nullptr;
  bool dragging = false;
  bool finished = false;
  bool accepted = false;
  POINT start{};
  POINT current{};
  win32::NormalizedRegion result;
};

HBITMAP create_dib_from_bgra(HDC hdc, const win32::BgraImage& img) {
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = static_cast<LONG>(img.width);
  bmi.bmiHeader.biHeight = -static_cast<LONG>(img.height);
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (bmp && bits) {
    std::memcpy(bits, img.pixels.data(), img.pixels.size());
  }
  return bmp;
}

RECT normalized_drag_rect(POINT a, POINT b) {
  return RECT{
      std::min(a.x, b.x),
      std::min(a.y, b.y),
      std::max(a.x, b.x),
      std::max(a.y, b.y),
  };
}

LRESULT CALLBACK overlay_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* st = reinterpret_cast<OverlayState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
  case WM_NCCREATE: {
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    return TRUE;
  }
  case WM_KEYDOWN:
    if (wp == VK_ESCAPE && st) {
      st->accepted = false;
      st->finished = true;
      DestroyWindow(hwnd);
      return 0;
    }
    break;
  case WM_RBUTTONUP:
    if (st) {
      st->accepted = false;
      st->finished = true;
      DestroyWindow(hwnd);
      return 0;
    }
    break;
  case WM_LBUTTONDOWN:
    if (st) {
      st->dragging = true;
      st->start.x = static_cast<short>(LOWORD(lp));
      st->start.y = static_cast<short>(HIWORD(lp));
      st->current = st->start;
      SetCapture(hwnd);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    break;
  case WM_MOUSEMOVE:
    if (st && st->dragging) {
      st->current.x = static_cast<short>(LOWORD(lp));
      st->current.y = static_cast<short>(HIWORD(lp));
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    break;
  case WM_LBUTTONUP:
    if (st && st->dragging) {
      st->dragging = false;
      ReleaseCapture();
      const RECT sel = normalized_drag_rect(st->start, st->current);
      const int w = sel.right - sel.left;
      const int h = sel.bottom - sel.top;
      if (w >= static_cast<int>(win32::kMinRegionEdge) &&
          h >= static_cast<int>(win32::kMinRegionEdge) && st->snapshot->width > 0 &&
          st->snapshot->height > 0) {
        st->result.x = static_cast<double>(sel.left) / st->snapshot->width;
        st->result.y = static_cast<double>(sel.top) / st->snapshot->height;
        st->result.width = static_cast<double>(w) / st->snapshot->width;
        st->result.height = static_cast<double>(h) / st->snapshot->height;
        st->accepted = true;
      } else {
        st->accepted = false;
      }
      st->finished = true;
      DestroyWindow(hwnd);
      return 0;
    }
    break;
  case WM_PAINT: {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd, &ps);
    if (st && st->bmp && st->snapshot) {
      const int w = static_cast<int>(st->snapshot->width);
      const int h = static_cast<int>(st->snapshot->height);

      HDC back_dc = CreateCompatibleDC(hdc);
      HBITMAP back_bmp = CreateCompatibleBitmap(hdc, w, h);
      HGDIOBJ old_back = SelectObject(back_dc, back_bmp);

      // Draw screenshot.
      HDC src_dc = CreateCompatibleDC(hdc);
      HGDIOBJ old_src = SelectObject(src_dc, st->bmp);
      BitBlt(back_dc, 0, 0, w, h, src_dc, 0, 0, SRCCOPY);

      // Draw subtle dark scrim over the entire screen.
      HDC dim_dc = CreateCompatibleDC(hdc);
      HBITMAP dim_bmp = CreateCompatibleBitmap(hdc, w, h);
      HGDIOBJ old_dim = SelectObject(dim_dc, dim_bmp);
      HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
      RECT full{0, 0, w, h};
      FillRect(dim_dc, &full, black);
      DeleteObject(black);

      BLENDFUNCTION bf{};
      bf.BlendOp = AC_SRC_OVER;
      bf.SourceConstantAlpha = 110;
      AlphaBlend(back_dc, 0, 0, w, h, dim_dc, 0, 0, w, h, bf);

      // Punch out clear selected region and draw crisp accent border + dimension label.
      if (st->dragging) {
        const RECT sel = normalized_drag_rect(st->start, st->current);
        const int sw = sel.right - sel.left;
        const int sh = sel.bottom - sel.top;
        if (sw > 0 && sh > 0) {
          BitBlt(back_dc, sel.left, sel.top, sw, sh, src_dc, sel.left, sel.top, SRCCOPY);
          HPEN pen = CreatePen(PS_SOLID, 2, st->accent);
          HGDIOBJ old_pen = SelectObject(back_dc, pen);
          HGDIOBJ old_brush = SelectObject(back_dc, GetStockObject(NULL_BRUSH));
          Rectangle(back_dc, sel.left, sel.top, sel.right, sel.bottom);
          SelectObject(back_dc, old_brush);
          SelectObject(back_dc, old_pen);
          DeleteObject(pen);

          const std::wstring label = std::to_wstring(sw) + L" × " + std::to_wstring(sh);
          SetBkMode(back_dc, OPAQUE);
          SetBkColor(back_dc, st->accent);
          SetTextColor(back_dc, RGB(255, 255, 255));
          const int ty = sel.top >= 24 ? (sel.top - 22) : (sel.bottom + 4);
          TextOutW(back_dc, sel.left, ty, label.c_str(), static_cast<int>(label.size()));
        }
      }

      BitBlt(hdc, 0, 0, w, h, back_dc, 0, 0, SRCCOPY);

      SelectObject(dim_dc, old_dim);
      DeleteObject(dim_bmp);
      DeleteDC(dim_dc);
      SelectObject(src_dc, old_src);
      DeleteDC(src_dc);
      SelectObject(back_dc, old_back);
      DeleteObject(back_bmp);
      DeleteDC(back_dc);
    }
    EndPaint(hwnd, &ps);
    return 0;
  }
  case WM_DESTROY:
    if (st)
      st->finished = true;
    return 0;
  default:
    break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void ensure_overlay_class() {
  static bool registered = false;
  if (registered)
    return;
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = overlay_wnd_proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
  wc.lpszClassName = kOverlayClass;
  RegisterClassExW(&wc);
  registered = true;
}

} // namespace

std::optional<win32::NormalizedRegion>
select_screen_region_modal(HWND owner, const win32::MonitorSnapshot& snapshot,
                           COLORREF accent_color) {
  ensure_overlay_class();

  OverlayState st;
  st.snapshot = &snapshot;
  st.accent = accent_color;

  HDC screen_dc = GetDC(nullptr);
  st.bmp = create_dib_from_bgra(screen_dc, snapshot.image);
  ReleaseDC(nullptr, screen_dc);
  if (!st.bmp)
    return std::nullopt;

  HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kOverlayClass, L"Select Region",
                              WS_POPUP, snapshot.left, snapshot.top,
                              static_cast<int>(snapshot.width), static_cast<int>(snapshot.height),
                              owner, nullptr, GetModuleHandleW(nullptr), &st);
  if (!hwnd) {
    DeleteObject(st.bmp);
    return std::nullopt;
  }

  ShowWindow(hwnd, SW_SHOW);
  SetForegroundWindow(hwnd);
  SetFocus(hwnd);

  MSG msg{};
  while (!st.finished && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (!st.finished) { // the app is quitting: pass WM_QUIT on to the main loop
    DestroyWindow(hwnd);
    PostQuitMessage(0);
  }

  DeleteObject(st.bmp);
  if (st.accepted) {
    return st.result;
  }
  return std::nullopt;
}

} // namespace templlm::ui
