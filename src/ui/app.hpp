#pragma once

#include "ui/popup_window.hpp"
#include "ui/tray_icon.hpp"
#include "ui/voice_bar.hpp"

#include "win32/hotkeys.hpp"
#include "win32/settings_store.hpp"
#include "win32/single_instance.hpp"

#include <memory>

namespace snippet::ui {

class SnippetApp {
public:
  SnippetApp();
  ~SnippetApp();

  SnippetApp(const SnippetApp&) = delete;
  SnippetApp& operator=(const SnippetApp&) = delete;

  int run(HINSTANCE instance, bool start_hidden = false);

private:
  static LRESULT CALLBACK host_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT handle_host_message(UINT msg, WPARAM wp, LPARAM lp);

  void handle_hotkey(int hotkey_id);
  void open_popup_capture(std::optional<core::QuickAction> auto_action);
  void open_voice_chat_flow();
  void capture_screen_flow();
  void capture_region_flow();
  void attach_window_flow();
  void open_settings();
  void reload_hotkeys();

  HWND host_hwnd_ = nullptr;
  HICON app_icon_ = nullptr;
  UINT focus_msg_ = 0;
  UINT taskbar_created_msg_ = 0;

  win32::SingleInstanceGuard instance_guard_;
  std::unique_ptr<win32::SettingsStore> store_;
  std::unique_ptr<PopupWindow> popup_;
  std::unique_ptr<VoiceBar> voice_bar_;
  TrayIcon tray_;
  win32::HotkeyManager hotkeys_;
  core::SettingsSnapshot settings_;
};

} // namespace snippet::ui
