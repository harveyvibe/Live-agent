#pragma once

#include "ui/tray_icon.hpp"
#include "ui/voice_bar.hpp"

#include "win32/hotkeys.hpp"
#include "win32/settings_store.hpp"
#include "win32/single_instance.hpp"

#include <memory>

namespace templlm::ui {

class LiveAgentApp {
public:
  LiveAgentApp();
  ~LiveAgentApp();

  LiveAgentApp(const LiveAgentApp&) = delete;
  LiveAgentApp& operator=(const LiveAgentApp&) = delete;

  int run(HINSTANCE instance, bool start_hidden = false);

private:
  static LRESULT CALLBACK host_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT handle_host_message(UINT msg, WPARAM wp, LPARAM lp);

  void handle_hotkey(int hotkey_id);
  void open_voice_chat_flow();
  void open_settings();
  void reload_hotkeys();

  HWND host_hwnd_ = nullptr;
  HICON app_icon_ = nullptr;
  UINT focus_msg_ = 0;
  UINT taskbar_created_msg_ = 0;

  win32::SingleInstanceGuard instance_guard_;
  std::unique_ptr<win32::SettingsStore> store_;
  std::unique_ptr<VoiceBar> voice_bar_;
  TrayIcon tray_;
  win32::HotkeyManager hotkeys_;
  core::SettingsSnapshot settings_;
};

} // namespace templlm::ui
