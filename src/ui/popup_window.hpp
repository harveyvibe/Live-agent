#pragma once

#include "core/conversation.hpp"
#include "core/http_client.hpp"
#include "core/prompt.hpp"
#include "core/settings.hpp"
#include "ui/rich_markdown.hpp"
#include "ui/theme.hpp"

#include "win32/screen_capture.hpp"
#include "win32/selection_capture.hpp"
#include "win32/settings_store.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace snippet::ui {

class PopupWindow {
public:
  struct Callbacks {
    std::function<void()> on_open_settings;
    std::function<void()> on_recapture;
    std::function<void()> on_capture_screen;
    std::function<void()> on_capture_region;
    std::function<void()> on_attach_window;
  };

  PopupWindow(win32::SettingsStore& store, Callbacks callbacks);
  ~PopupWindow();

  PopupWindow(const PopupWindow&) = delete;
  PopupWindow& operator=(const PopupWindow&) = delete;

  bool create(HICON app_icon);
  void destroy();

  [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
  void apply_settings(const core::SettingsSnapshot& snapshot);

  // Opens popup with optional selection context and optional immediate quick action.
  void open_with_selection(const std::optional<win32::CapturedSelection>& selection,
                           std::optional<core::QuickAction> auto_action = std::nullopt);

  // Attaches a captured image (screen, region, or window) to the current conversation.
  void attach_image(win32::CapturedImage image, const std::string& label,
                    const std::optional<core::ScreenPoint>& anchor_cursor = std::nullopt);

  void hide_and_cancel();
  void show_notice(const std::string& message);

private:
  static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  static LRESULT CALLBACK input_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                              UINT_PTR subclass_id, DWORD_PTR ref_data);

  LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);
  void create_controls();
  void layout_controls();
  void update_context_banner();
  void update_action_buttons();
  void update_sources_button();
  void start_new_conversation();
  void cancel_active_turn();
  void submit_prompt(const core::PromptIntent& intent);
  void retry_last_turn();
  void copy_current_reply();
  void replace_with_current_reply();
  void attach_file_dialog();
  void show_plus_menu();
  void show_sources_popup();
  void position_near(const std::optional<core::SelectionBounds>& bounds,
                     const std::optional<core::ScreenPoint>& cursor,
                     const core::ScreenRect& work_area, double scale);

  win32::SettingsStore& store_;
  Callbacks callbacks_;
  HWND hwnd_ = nullptr;
  HICON app_icon_ = nullptr;

  core::SettingsSnapshot settings_;
  ResolvedTheme theme_;
  double scale_factor_ = 1.0;

  // Controls
  HWND title_label_ = nullptr;
  HWND model_label_ = nullptr;
  HWND btn_new_ = nullptr;
  HWND btn_recapture_ = nullptr;
  HWND btn_settings_ = nullptr;
  HWND btn_close_ = nullptr;
  HWND context_label_ = nullptr;
  HWND btn_clear_img_ = nullptr;
  HWND btn_explain_ = nullptr;
  HWND btn_summarize_ = nullptr;
  HWND btn_refine_ = nullptr;
  HWND btn_research_ = nullptr;
  RichMarkdownView response_view_;
  HWND status_label_ = nullptr;
  HWND btn_sources_ = nullptr;
  HWND btn_copy_ = nullptr;
  HWND btn_replace_ = nullptr;
  HWND btn_retry_ = nullptr;
  HWND btn_plus_ = nullptr;
  HWND prompt_edit_ = nullptr;
  HWND btn_send_ = nullptr;

  // Conversation & streaming state
  core::Conversation conversation_;
  std::uint64_t next_conversation_id_ = 1;
  std::uint64_t next_turn_id_ = 1;
  std::optional<win32::CapturedSelection> selection_;
  std::optional<win32::CapturedImage> pending_image_;
  std::string pending_image_label_;
  std::string current_stream_text_;
  std::string last_completed_reply_;
  std::optional<core::PromptIntent> last_intent_;
  std::vector<core::Source> last_sources_;
  bool generating_ = false;
  bool has_initial_turn_ = false;
  bool drag_override_ = false;

  std::mutex stream_mutex_;
  std::string pending_status_;
  core::CancellationToken active_cancel_;
  std::thread worker_;
};

} // namespace snippet::ui
