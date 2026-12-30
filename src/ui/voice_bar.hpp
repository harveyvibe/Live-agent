#pragma once

#include "core/prompt.hpp"
#include "core/settings.hpp"
#include "ui/theme.hpp"

#include "win32/antigravity_provider.hpp"
#include "win32/audio_io.hpp"
#include "win32/screen_capture.hpp"
#include "win32/screen_share.hpp"
#include "win32/voice_sidecar.hpp"
#include "win32/win_utils.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace templlm::ui {

enum class VoiceBarState {
  Hidden,
  Connecting,
  Listening,
  Thinking,
  Speaking,
  Paused,
  Error,
};

// Minimal, 100% voice-only translucent floating pill for hands-free incognito voice conversations.
class VoiceBar {
public:
  VoiceBar();
  ~VoiceBar();

  VoiceBar(const VoiceBar&) = delete;
  VoiceBar& operator=(const VoiceBar&) = delete;

  bool create(HICON app_icon, const core::SettingsSnapshot& initial_settings);
  void destroy();

  void apply_settings(const core::SettingsSnapshot& snapshot);

  // Triggered by Ctrl+Alt+V or tray menu: opens & starts listening, or triggers instant barge-in
  // if already speaking/thinking.
  void open_or_barge_in();

  // Interrupts active playback/thinking and jumps straight back to listening.
  void barge_in();

  // Stops all audio/LLM work, wipes incognito conversation state & ACP session, and hides the pill.
  void close_and_reset();

  [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
  [[nodiscard]] bool is_visible() const noexcept {
    return hwnd_ && IsWindowVisible(hwnd_) != FALSE;
  }

private:
  static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);

  void position_bottom_center();
  void apply_window_shape_and_opacity();
  void paint(HDC hdc);
  void update_ui_state(VoiceBarState state, const std::string& status_text);
  void start_session_loop();
  void stop_session_loop();
  void session_loop_main(core::SettingsSnapshot snap, core::CancellationToken session_cancel);
  void reset_voice_backend();
  void toggle_screen_share();

  enum class HitZone { None, Body, MicButton, ScreenButton, CloseButton };
  [[nodiscard]] HitZone hit_test_client(int x, int y) const;
  [[nodiscard]] RECT mic_button_rect() const;
  [[nodiscard]] RECT screen_button_rect() const;
  [[nodiscard]] RECT close_button_rect() const;

  win32::GdiPlusSession gdi_;
  HWND hwnd_ = nullptr;
  HICON app_icon_ = nullptr;
  double scale_factor_ = 1.0;
  core::SettingsSnapshot settings_;
  ResolvedTheme theme_;

  VoiceBarState state_ = VoiceBarState::Hidden;
  std::string status_text_;
  HitZone hovered_ = HitZone::None;
  bool drag_override_ = false;
  std::atomic<bool> mic_muted_{false};
  std::atomic<float> audio_level_{0.0f};
  std::atomic<std::uint64_t> barge_position_{0}; // where in the microphone stream the user cut in
  float bar_heights_[11]{};
  std::uint32_t anim_tick_ = 0;

  std::atomic<bool> paused_{false};
  std::mutex turn_mutex_;
  core::CancellationToken session_cancel_;
  core::CancellationToken turn_cancel_;
  std::thread session_thread_;

  win32::MicrophoneStream microphone_; // before the monitor, which reads from it
  win32::AudioRecorder recorder_;
  win32::AudioPlayer player_;
  win32::BargeInMonitor barge_monitor_;
  win32::VoiceSidecar sidecar_;
  win32::ScreenShare screen_;
  std::shared_ptr<win32::AntigravityProvider> voice_antigravity_;
  std::mutex backend_mutex_;
};

} // namespace templlm::ui
