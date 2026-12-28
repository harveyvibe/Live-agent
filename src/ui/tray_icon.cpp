#include "ui/tray_icon.hpp"

#include <cwchar>

namespace snippet::ui {

TrayIcon::~TrayIcon() {
  destroy();
}

bool TrayIcon::create(HWND owner_hwnd, HICON icon) {
  destroy();
  nid_ = NOTIFYICONDATAW{};
  nid_.cbSize = sizeof(nid_);
  nid_.hWnd = owner_hwnd;
  nid_.uID = 1;
  nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  nid_.uCallbackMessage = kTrayCallbackMessage;
  nid_.hIcon = icon;
  std::wcsncpy(nid_.szTip, L"Snippet — Local AI Assistant", 127);

  created_ = Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE;
  return created_;
}

void TrayIcon::destroy() {
  if (created_) {
    Shell_NotifyIconW(NIM_DELETE, &nid_);
    created_ = false;
  }
}

void TrayIcon::show_context_menu(bool autostart_enabled) const {
  if (!created_)
    return;
  HMENU menu = CreatePopupMenu();
  if (!menu)
    return;

  AppendMenuW(menu, MF_STRING, kTrayOpenPopup, L"Open Popup\tCtrl+Shift+Space");
  AppendMenuW(menu, MF_STRING, kTrayCaptureScreen, L"Capture Screen\tCtrl+Shift+I");
  AppendMenuW(menu, MF_STRING, kTrayCaptureRegion, L"Capture Region\tCtrl+Shift+G");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kTraySettings, L"Settings...");
  AppendMenuW(menu, MF_STRING | (autostart_enabled ? MF_CHECKED : MF_UNCHECKED),
              kTrayToggleAutostart, L"Launch at Sign-in");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kTrayQuit, L"Quit Snippet");

  POINT pt{};
  GetCursorPos(&pt);
  SetForegroundWindow(nid_.hWnd);
  TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, nid_.hWnd, nullptr);
  PostMessageW(nid_.hWnd, WM_NULL, 0, 0);
  DestroyMenu(menu);
}

} // namespace snippet::ui
