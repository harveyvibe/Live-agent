#include "ui/image_viewer.hpp"

#include "win32/win_utils.hpp"

// clang-format off
#include <objidl.h>
#include <gdiplus.h>
// clang-format on
#include <algorithm>
#include <cmath>
#include <commdlg.h>
#include <cstring>
#include <windowsx.h>

namespace templlm::ui {
namespace {
constexpr wchar_t kClass[] = L"TempLLMImageViewer";
enum Command { ZoomOut = 101, ZoomIn, Fit, Save, Copy };

bool copy_image(HWND owner, const ReplyImage& image) {
  const auto dib = image.clipboard_dib();
  if (dib.empty())
    return false;
  HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, dib.size());
  if (!memory)
    return false;
  void* data = GlobalLock(memory);
  if (!data) {
    GlobalFree(memory);
    return false;
  }
  std::memcpy(data, dib.data(), dib.size());
  GlobalUnlock(memory);
  bool copied = false;
  if (OpenClipboard(owner)) {
    copied = EmptyClipboard() && SetClipboardData(CF_DIBV5, memory) != nullptr;
    CloseClipboard();
  }
  if (!copied)
    GlobalFree(memory); // Windows owns the allocation after SetClipboardData succeeds.
  return copied;
}

void save_image(HWND owner, std::shared_ptr<ReplyImage> image) {
  const auto& ext = image->extension;
  const auto filename = L"TempLLM" + ext;
  wchar_t path[32768]{};
  std::copy(filename.begin(), filename.end(), path);
  std::wstring filter = L"Ảnh (*" + ext + L")";
  filter.push_back(0);
  filter += L"*" + ext;
  filter.push_back(0);
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = owner;
  dialog.lpstrFilter = filter.c_str();
  dialog.lpstrFile = path;
  dialog.nMaxFile = static_cast<DWORD>(std::size(path));
  dialog.lpstrDefExt = ext.c_str() + 1;
  dialog.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
  if (!GetSaveFileNameW(&dialog))
    return;
  if (!image->save(path)) {
    const auto error =
        L"Không lưu được ảnh. Hãy chọn thư mục có quyền ghi và giữ đuôi " + ext + L".";
    MessageBoxW(owner, error.c_str(), L"TempLLM", MB_ICONERROR);
  }
}

struct Viewer {
  std::shared_ptr<ReplyImage> image;
  double dpi = 1;
  double zoom = 1;
  double dx = 0, dy = 0;
  int width = 1, height = 1;
  POINT last{};

  int px(int value) const { return static_cast<int>(std::lround(value * dpi)); }

  void layout(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    width = std::max(1, static_cast<int>(rc.right));
    height = std::max(1, static_cast<int>(rc.bottom) - px(52));
    const int y = height + px(9);
    MoveWindow(GetDlgItem(hwnd, ZoomOut), px(12), y, px(38), px(34), TRUE);
    MoveWindow(GetDlgItem(hwnd, ZoomIn), px(56), y, px(38), px(34), TRUE);
    MoveWindow(GetDlgItem(hwnd, Fit), px(100), y, px(100), px(34), TRUE);
    MoveWindow(GetDlgItem(hwnd, Save), width - px(124), y, px(112), px(34), TRUE);
    update(hwnd);
  }

  double scale() const {
    return zoom * std::min(double(width) / image->bitmap->GetWidth(),
                           double(height) / image->bitmap->GetHeight());
  }

  void update(HWND hwnd) {
    const auto& bitmap = image->bitmap;
    const double x_limit = std::max(0.0, (bitmap->GetWidth() * scale() - width) / 2);
    const double y_limit = std::max(0.0, (bitmap->GetHeight() * scale() - height) / 2);
    dx = std::clamp(dx, -x_limit, x_limit);
    dy = std::clamp(dy, -y_limit, y_limit);
    const auto title = L"TempLLM  ·  " + std::to_wstring(bitmap->GetWidth()) + L" × " +
                       std::to_wstring(bitmap->GetHeight()) + L"  ·  " +
                       std::to_wstring(std::lround(scale() * 100)) + L"%";
    SetWindowTextW(hwnd, title.c_str());
    EnableWindow(GetDlgItem(hwnd, ZoomOut), zoom > 1);
    EnableWindow(GetDlgItem(hwnd, ZoomIn), zoom < 16);
    InvalidateRect(hwnd, nullptr, FALSE);
  }

  void magnify(HWND hwnd, double factor, double x, double y) {
    const double next = std::clamp(zoom * factor, 1.0, 16.0);
    dx = x + (dx - x) * next / zoom;
    dy = y + (dy - y) * next / zoom;
    zoom = next;
    update(hwnd);
  }

  void paint(HWND hwnd) const {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd, &ps);
    {
      Gdiplus::Graphics g(dc);
      g.Clear(Gdiplus::Color(25, 26, 30));
      g.SetClip(Gdiplus::Rect(0, 0, width, height));
      g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
      g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
      const auto& bitmap = image->bitmap;
      const double s = scale();
      const double w = bitmap->GetWidth() * s, h = bitmap->GetHeight() * s;
      const double x = (width - w) / 2 + dx, y = (height - h) / 2 + dy;
      const Gdiplus::RectF dest(static_cast<float>(std::max(0.0, x)),
                                static_cast<float>(std::max(0.0, y)),
                                static_cast<float>(std::min<double>(width, w)),
                                static_cast<float>(std::min<double>(height, h)));
      g.DrawImage(bitmap.get(), dest, static_cast<float>((dest.X - x) / s),
                  static_cast<float>((dest.Y - y) / s), static_cast<float>(dest.Width / s),
                  static_cast<float>(dest.Height / s), Gdiplus::UnitPixel);
    }
    EndPaint(hwnd, &ps);
  }
};

LRESULT CALLBACK viewer_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* view = reinterpret_cast<Viewer*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_CREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    view = new Viewer{};
    view->image = *static_cast<std::shared_ptr<ReplyImage>*>(cs->lpCreateParams);
    view->dpi = win32::window_scale_factor(hwnd);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(view));
    auto button = [&](Command id, const wchar_t* label) {
      HWND control = CreateWindowExW(
          0, L"BUTTON", label, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
          reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), cs->hInstance, nullptr);
      SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),
                   TRUE);
    };
    button(ZoomOut, L"−");
    button(ZoomIn, L"+");
    button(Fit, L"Vừa cửa sổ");
    button(Save, L"Tải ảnh về…");
    return 0;
  }
  if (!view)
    return DefWindowProcW(hwnd, msg, wp, lp);
  switch (msg) {
  case WM_NCDESTROY:
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    delete view;
    break;
  case WM_GETMINMAXINFO:
    reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {view->px(360), view->px(220)};
    return 0;
  case WM_SIZE:
    if (wp != SIZE_MINIMIZED)
      view->layout(hwnd);
    return 0;
  case WM_DPICHANGED: {
    view->dpi = HIWORD(wp) / 96.0;
    const auto* rc = reinterpret_cast<RECT*>(lp);
    SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    return 0;
  }
  case WM_PAINT:
    view->paint(hwnd);
    return 0;
  case WM_RBUTTONUP: {
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    const double x = pt.x - view->width / 2.0 - view->dx;
    const double y = pt.y - view->height / 2.0 - view->dy;
    if (pt.y < view->height && std::abs(x) <= view->image->bitmap->GetWidth() * view->scale() / 2 &&
        std::abs(y) <= view->image->bitmap->GetHeight() * view->scale() / 2) {
      ClientToScreen(hwnd, &pt);
      show_image_menu(hwnd, pt, view->image);
    }
    return 0;
  }
  case WM_COMMAND:
    SetFocus(hwnd);
    switch (LOWORD(wp)) {
    case Save:
      save_image(hwnd, view->image);
      break;
    case Fit:
      view->magnify(hwnd, 0, 0, 0);
      break;
    case ZoomIn:
      view->magnify(hwnd, 1.25, 0, 0);
      break;
    case ZoomOut:
      view->magnify(hwnd, 0.8, 0, 0);
      break;
    }
    return 0;
  case WM_KEYDOWN:
    if (wp == VK_ESCAPE)
      DestroyWindow(hwnd);
    else if (wp == 'S' && (GetKeyState(VK_CONTROL) & 0x8000))
      save_image(hwnd, view->image);
    else if (wp == VK_ADD || wp == VK_OEM_PLUS)
      view->magnify(hwnd, 1.25, 0, 0);
    else if (wp == VK_SUBTRACT || wp == VK_OEM_MINUS)
      view->magnify(hwnd, 0.8, 0, 0);
    else if (wp == '0')
      view->magnify(hwnd, 0, 0, 0);
    return 0;
  case WM_MOUSEWHEEL: {
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    ScreenToClient(hwnd, &pt);
    view->magnify(hwnd, std::pow(1.25, GET_WHEEL_DELTA_WPARAM(wp) / double(WHEEL_DELTA)),
                  pt.x - view->width / 2.0, pt.y - view->height / 2.0);
    return 0;
  }
  case WM_LBUTTONDOWN:
    SetFocus(hwnd);
    if (view->zoom > 1 && GET_Y_LPARAM(lp) < view->height) {
      view->last = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      SetCapture(hwnd);
    }
    return 0;
  case WM_MOUSEMOVE:
    if (GetCapture() == hwnd) {
      POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      view->dx += pt.x - view->last.x;
      view->dy += pt.y - view->last.y;
      view->last = pt;
      view->update(hwnd);
    }
    return 0;
  case WM_LBUTTONUP:
    if (GetCapture() == hwnd)
      ReleaseCapture();
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

void show_image_menu(HWND owner, POINT screen, std::shared_ptr<ReplyImage> image) {
  HMENU menu = CreatePopupMenu();
  if (!menu)
    return;
  AppendMenuW(menu, MF_STRING, Copy, L"Sao chép ảnh");
  AppendMenuW(menu, MF_STRING, Save, L"Tải ảnh về…");
  const auto command =
      TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, owner, nullptr);
  DestroyMenu(menu);
  if (command == Save)
    save_image(owner, image);
  else if (command == Copy && !copy_image(owner, *image))
    MessageBoxW(owner, L"Không thể sao chép ảnh. Vui lòng thử lại.", L"TempLLM", MB_ICONERROR);
}

void show_image_viewer(HWND owner, std::shared_ptr<ReplyImage> image) {
  WNDCLASSW wc{};
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpfnWndProc = viewer_proc;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kClass;
  RegisterClassW(&wc);
  MONITORINFO monitor{};
  monitor.cbSize = sizeof(monitor);
  GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor);
  const auto& rc = monitor.rcWork;
  const int pad_x = (rc.right - rc.left) / 16;
  const int pad_y = (rc.bottom - rc.top) / 16;
  CreateWindowExW(0, kClass, L"TempLLM", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_VISIBLE,
                  rc.left + pad_x, rc.top + pad_y, rc.right - rc.left - 2 * pad_x,
                  rc.bottom - rc.top - 2 * pad_y, owner, nullptr, wc.hInstance, &image);
}

} // namespace templlm::ui
