#include "ui/app.hpp"

#include "ui/settings_dialog.hpp"
#include "ui/theme.hpp"

#include "win32/autostart.hpp"

#include <commctrl.h>
#include <thread>

#include "resource.h"

namespace templlm::ui {
namespace {

constexpr DWORD kQuitDeadlineMs = 3000;

} // namespace

LiveAgentApp::LiveAgentApp() = default;

LiveAgentApp::~LiveAgentApp() {
  hotkeys_.unregister_all();
  tray_.destroy();
  voice_bar_.reset();
  if (host_hwnd_) {
    DestroyWindow(host_hwnd_);
    host_hwnd_ = nullptr;
  }
}

LRESULT CALLBACK LiveAgentApp::host_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    return TRUE;
  }
  auto* self = reinterpret_cast<LiveAgentApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!self)
    return DefWindowProcW(hwnd, msg, wp, lp);
  return self->handle_host_message(msg, wp, lp);
}

LRESULT LiveAgentApp::handle_host_message(UINT msg, WPARAM wp, LPARAM lp) {
  if (focus_msg_ != 0 && msg == focus_msg_) {
    open_voice_chat_flow();
    return 0;
  }
  if (taskbar_created_msg_ != 0 && msg == taskbar_created_msg_) {
    tray_.create(host_hwnd_, app_icon_);
    return 0;
  }

  switch (msg) {
  case WM_HOTKEY:
    handle_hotkey(static_cast<int>(wp));
    return 0;
  case kTrayCallbackMessage:
    if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
      tray_.show_context_menu(win32::is_autostart_enabled());
    } else if (lp == WM_LBUTTONUP) {
      open_voice_chat_flow();
    }
    return 0;
  case WM_COMMAND:
    switch (LOWORD(wp)) {
    case kTrayVoiceChat:
      open_voice_chat_flow();
      return 0;
    case kTraySettings:
      open_settings();
      return 0;
    case kTrayToggleAutostart: {
      const bool next = !win32::is_autostart_enabled();
      (void)win32::set_autostart_enabled(next);
      return 0;
    }
    case kTrayQuit:
      PostQuitMessage(0);
      return 0;
    default:
      break;
    }
    break;
  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  default:
    break;
  }
  return DefWindowProcW(host_hwnd_, msg, wp, lp);
}

void LiveAgentApp::handle_hotkey(int hotkey_id) {
  switch (hotkey_id) {
  case win32::kHotkeyVoiceChat:
    open_voice_chat_flow();
    break;
  default:
    break;
  }
}

void LiveAgentApp::open_voice_chat_flow() {
  if (voice_bar_) {
    voice_bar_->open_or_barge_in();
  }
}

void LiveAgentApp::open_settings() {
  if (!store_ || !voice_bar_)
    return;
  const HWND owner = IsWindowVisible(voice_bar_->hwnd()) ? voice_bar_->hwnd() : nullptr;
  const auto theme =
      resolve_theme(settings_.config.appearance, win32::window_scale_factor(voice_bar_->hwnd()));
  show_settings_dialog_modal(owner, *store_, theme, [this](const core::SettingsSnapshot& updated) {
    settings_ = updated;
    if (voice_bar_) {
      voice_bar_->apply_settings(updated);
    }
    reload_hotkeys();
  });
}

void LiveAgentApp::reload_hotkeys() {
  auto res = hotkeys_.apply(host_hwnd_, settings_.config.shortcuts);
  if (res && !res.value().empty()) {
    MessageBoxW(host_hwnd_, win32::utf8_to_wide(res.value().front()).c_str(), L"Live Agent",
                MB_OK | MB_ICONWARNING);
  }
}

int LiveAgentApp::run(HINSTANCE instance, bool start_hidden) {
  switch (instance_guard_.claim()) {
  case win32::SingleInstanceGuard::Claim::Primary:
    break;
  case win32::SingleInstanceGuard::Claim::Existing:
    return 0;
  case win32::SingleInstanceGuard::Claim::Stuck:
    MessageBoxW(nullptr,
                L"Another copy of Live Agent is still running and could not be closed.\n"
                L"End LiveAgent.exe in Task Manager, then start it again.",
                L"Live Agent", MB_OK | MB_ICONWARNING);
    return 1;
  }

  INITCOMMONCONTROLSEX icc{};
  icc.dwSize = sizeof(icc);
  icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_STANDARD_CLASSES;
  InitCommonControlsEx(&icc);

  win32::GdiPlusSession gdi_session;

  auto store_res = win32::SettingsStore::load_default();
  if (store_res) {
    store_ = std::make_unique<win32::SettingsStore>(std::move(store_res.value()));
  } else {
    store_ = std::make_unique<win32::SettingsStore>(win32::app_config_dir() / L"settings.json");
  }
  if (auto snap = store_->snapshot()) {
    settings_ = snap.value();
  }

  focus_msg_ = win32::SingleInstanceGuard::focus_message_id();
  taskbar_created_msg_ = RegisterWindowMessageW(L"TaskbarCreated");

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = host_wnd_proc;
  wc.hInstance = instance;
  wc.lpszClassName = win32::SingleInstanceGuard::host_window_class();
  RegisterClassExW(&wc);

  // Use a hidden top-level tool window (not HWND_MESSAGE) so broadcast messages such as
  // SingleInstanceGuard focus notifications and TaskbarCreated are delivered reliably.
  host_hwnd_ =
      CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"LiveAgentHost",
                      WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, this);
  if (!host_hwnd_)
    return 1;

  app_icon_ = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                            GetSystemMetrics(SM_CXSMICON),
                                            GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
  if (!app_icon_) {
    app_icon_ = LoadIconW(nullptr, IDI_APPLICATION);
  }

  voice_bar_ = std::make_unique<VoiceBar>();
  if (!voice_bar_->create(app_icon_, settings_)) {
    return 1;
  }

  tray_.create(host_hwnd_, app_icon_);
  reload_hotkeys();

  if (!settings_.config.has_completed_onboarding) {
    open_settings();
  } else if (!start_hidden) {
    open_voice_chat_flow();
  }

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  // Cleaning up waits for network, audio and model threads. If one of them hangs, end the process
  // anyway: an invisible leftover would keep the microphone, the hotkeys and the instance lock.
  std::thread([] {
    Sleep(kQuitDeadlineMs);
    TerminateProcess(GetCurrentProcess(), 0);
  }).detach();
  return static_cast<int>(msg.wParam);
}

} // namespace templlm::ui
