#include "ui/popup_window.hpp"

#include "core/agent.hpp"
#include "core/markdown.hpp"
#include "core/popup_position.hpp"
#include "core/research.hpp"
#include "core/utf8.hpp"
#include "core/webpage.hpp"

#include "win32/capture_input.hpp"
#include "win32/credentials.hpp"
#include "win32/ollama_provider.hpp"
#include "win32/selection_replacement.hpp"
#include "win32/win_utils.hpp"
#include "win32/winhttp_client.hpp"

#include <algorithm>
#include <commctrl.h>
#include <commdlg.h>
#include <filesystem>
#include <fstream>
#include <shellapi.h>
#include <sstream>

namespace snippet::ui {
namespace {

constexpr const wchar_t* kPopupClass = L"SnippetPopupWindowClass";

enum PopupMsg : UINT {
  kMsgStreamDelta = WM_APP + 1,
  kMsgStreamReset = WM_APP + 2,
  kMsgStatus = WM_APP + 3,
  kMsgTurnDone = WM_APP + 4,
};

enum CtrlId : int {
  kIdNew = 101,
  kIdRecapture = 102,
  kIdSettings = 103,
  kIdClose = 104,
  kIdClearImg = 105,
  kIdExplain = 106,
  kIdSummarize = 107,
  kIdRefine = 108,
  kIdResearch = 109,
  kIdResponse = 110,
  kIdSources = 111,
  kIdCopy = 112,
  kIdReplace = 113,
  kIdRetry = 114,
  kIdPlus = 115,
  kIdPrompt = 116,
  kIdSend = 117,
};

enum PlusMenuId : UINT {
  kPlusAttachFile = 3001,
  kPlusAttachWindow = 3002,
  kPlusCaptureScreen = 3003,
  kPlusCaptureRegion = 3004,
};

struct TurnDonePayload {
  core::TurnIdentity identity;
  bool success = false;
  std::string final_text;
  std::string error_text;
  std::vector<core::ChatMessage> history_without_final;
  std::vector<core::Source> sources;
};

struct StatusPayload {
  std::string text;
  std::vector<core::Source> sources;
  bool has_sources = false;
};

std::string get_edit_utf8(HWND hwnd) {
  const int len = GetWindowTextLengthW(hwnd);
  if (len <= 0)
    return {};
  std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
  GetWindowTextW(hwnd, buf.data(), len + 1);
  buf.resize(static_cast<std::size_t>(len));
  return win32::wide_to_utf8(buf);
}

void set_ctrl_utf8(HWND hwnd, std::string_view utf8) {
  if (hwnd) {
    SetWindowTextW(hwnd, win32::utf8_to_wide(utf8).c_str());
  }
}

} // namespace

PopupWindow::PopupWindow(win32::SettingsStore& store, Callbacks callbacks)
    : store_(store), callbacks_(std::move(callbacks)) {
  if (auto snap = store_.snapshot()) {
    settings_ = snap.value();
  }
  conversation_.reset(next_conversation_id_++);
}

PopupWindow::~PopupWindow() {
  destroy();
}

bool PopupWindow::create(HICON app_icon) {
  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = PopupWindow::wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kPopupClass;
    RegisterClassExW(&wc);
    registered = true;
  }
  app_icon_ = app_icon;
  scale_factor_ = win32::monitor_scale_factor(nullptr);
  theme_ = resolve_theme(settings_.config.appearance, scale_factor_);

  const int width = static_cast<int>(settings_.config.appearance.window_width * scale_factor_);
  const int height = static_cast<int>(
      std::min<int>(470, settings_.config.appearance.chat_max_height) * scale_factor_);

  hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kPopupClass, L"Snippet",
                          WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN, 100, 100, width, height,
                          nullptr, nullptr, GetModuleHandleW(nullptr), this);
  if (!hwnd_)
    return false;

  if (app_icon_) {
    SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(app_icon_));
  }
  apply_window_dwm_style(hwnd_, theme_.is_dark, true);
  create_controls();
  layout_controls();
  update_context_banner();
  update_action_buttons();
  return true;
}

void PopupWindow::destroy() {
  cancel_active_turn();
  if (worker_.joinable()) {
    worker_.join();
  }
  if (hwnd_) {
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
}

void PopupWindow::apply_settings(const core::SettingsSnapshot& snapshot) {
  settings_ = snapshot;
  if (!hwnd_)
    return;
  scale_factor_ = win32::window_scale_factor(hwnd_);
  theme_ = resolve_theme(settings_.config.appearance, scale_factor_);
  apply_window_dwm_style(hwnd_, theme_.is_dark, true);

  const std::string model_txt =
      settings_.effective_model.has_value() ? *settings_.effective_model : "No model";
  set_ctrl_utf8(model_label_, model_txt);
  response_view_.apply_theme(theme_);

  const HFONT ui = theme_.ui_font;
  const HFONT bold = theme_.ui_bold_font;
  SendMessageW(title_label_, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.title_font), TRUE);
  SendMessageW(model_label_, WM_SETFONT, reinterpret_cast<WPARAM>(ui), TRUE);
  for (HWND h :
       {btn_new_, btn_recapture_, btn_settings_, btn_close_, context_label_, btn_clear_img_,
        btn_explain_, btn_summarize_, btn_refine_, btn_research_, status_label_, btn_sources_,
        btn_copy_, btn_replace_, btn_retry_, btn_plus_, prompt_edit_, btn_send_}) {
    if (h) {
      SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>((h == btn_send_) ? bold : ui), TRUE);
    }
  }

  ShowWindow(btn_research_, settings_.config.web_search_enabled ? SW_SHOW : SW_HIDE);
  RECT rc{};
  GetWindowRect(hwnd_, &rc);
  const int new_w = static_cast<int>(settings_.config.appearance.window_width * scale_factor_);
  SetWindowPos(hwnd_, nullptr, rc.left, rc.top, new_w, rc.bottom - rc.top,
               SWP_NOZORDER | SWP_NOACTIVATE);
  layout_controls();
  InvalidateRect(hwnd_, nullptr, TRUE);
}

void PopupWindow::create_controls() {
  HINSTANCE inst = GetModuleHandleW(nullptr);
  auto btn = [&](const wchar_t* label, int id, DWORD extra = 0) {
    HWND h = CreateWindowExW(
        0, L"BUTTON", label, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | extra, 0, 0, 10,
        10, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst, nullptr);
    SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.ui_font), TRUE);
    return h;
  };

  title_label_ = CreateWindowExW(0, L"STATIC", L"Snippet", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE,
                                 0, 0, 10, 10, hwnd_, nullptr, inst, nullptr);
  SendMessageW(title_label_, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.title_font), TRUE);

  const std::string model_txt =
      settings_.effective_model.has_value() ? *settings_.effective_model : "No model";
  model_label_ = CreateWindowExW(0, L"STATIC", win32::utf8_to_wide(model_txt).c_str(),
                                 WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0, 0, 10,
                                 10, hwnd_, nullptr, inst, nullptr);
  SendMessageW(model_label_, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.ui_font), TRUE);

  btn_new_ = btn(L"New", kIdNew);
  btn_recapture_ = btn(L"Capture", kIdRecapture);
  btn_settings_ = btn(L"Settings", kIdSettings);
  btn_close_ = btn(L"×", kIdClose);

  context_label_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 0, 0,
                                   10, 10, hwnd_, nullptr, inst, nullptr);
  SendMessageW(context_label_, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.ui_font), TRUE);
  btn_clear_img_ = btn(L"× img", kIdClearImg);

  btn_explain_ = btn(L"Explain", kIdExplain);
  btn_summarize_ = btn(L"Summarize", kIdSummarize);
  btn_refine_ = btn(L"Refine", kIdRefine);
  btn_research_ = btn(L"Research", kIdResearch);
  if (!settings_.config.web_search_enabled)
    ShowWindow(btn_research_, SW_HIDE);

  response_view_.create(hwnd_, kIdResponse, 0, 0, 100, 100);
  response_view_.apply_theme(theme_);

  status_label_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 0, 0,
                                  10, 10, hwnd_, nullptr, inst, nullptr);
  SendMessageW(status_label_, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.ui_font), TRUE);

  btn_sources_ = btn(L"Sources (0)", kIdSources);
  btn_copy_ = btn(L"Copy", kIdCopy);
  btn_replace_ = btn(L"Replace", kIdReplace);
  btn_retry_ = btn(L"Retry", kIdRetry);

  btn_plus_ = btn(L"+", kIdPlus);
  prompt_edit_ = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"EDIT", L"",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL |
          WS_VSCROLL,
      0, 0, 10, 10, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPrompt)), inst, nullptr);
  SendMessageW(prompt_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.ui_font), TRUE);
  SetWindowSubclass(prompt_edit_, input_subclass_proc, 1, reinterpret_cast<DWORD_PTR>(this));

  btn_send_ = btn(L"Send", kIdSend, BS_DEFPUSHBUTTON);
  SendMessageW(btn_send_, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.ui_bold_font), TRUE);
}

void PopupWindow::layout_controls() {
  if (!hwnd_)
    return;
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const int W = rc.right - rc.left;
  const int H = rc.bottom - rc.top;
  const int pad = static_cast<int>(10 * scale_factor_);
  const int gap = static_cast<int>(6 * scale_factor_);

  int y = pad;

  // Header row
  const int hdr_h = static_cast<int>(26 * scale_factor_);
  const int close_w = static_cast<int>(28 * scale_factor_);
  const int sett_w = static_cast<int>(66 * scale_factor_);
  const int cap_w = static_cast<int>(62 * scale_factor_);
  const int new_w = static_cast<int>(44 * scale_factor_);
  const int title_w = static_cast<int>(68 * scale_factor_);

  MoveWindow(title_label_, pad, y, title_w, hdr_h, TRUE);
  int rx = W - pad - close_w;
  MoveWindow(btn_close_, rx, y, close_w, hdr_h, TRUE);
  rx -= gap + sett_w;
  MoveWindow(btn_settings_, rx, y, sett_w, hdr_h, TRUE);
  rx -= gap + cap_w;
  MoveWindow(btn_recapture_, rx, y, cap_w, hdr_h, TRUE);
  rx -= gap + new_w;
  MoveWindow(btn_new_, rx, y, new_w, hdr_h, TRUE);
  MoveWindow(model_label_, pad + title_w + gap, y, std::max(40, rx - (pad + title_w + gap * 2)),
             hdr_h, TRUE);
  y += hdr_h + gap;

  // Context row
  const int ctx_h = static_cast<int>(22 * scale_factor_);
  const int clear_img_w = pending_image_.has_value() ? static_cast<int>(52 * scale_factor_) : 0;
  MoveWindow(context_label_, pad, y,
             std::max(60, W - pad * 2 - (clear_img_w > 0 ? clear_img_w + gap : 0)), ctx_h, TRUE);
  if (clear_img_w > 0) {
    MoveWindow(btn_clear_img_, W - pad - clear_img_w, y, clear_img_w, ctx_h, TRUE);
    ShowWindow(btn_clear_img_, SW_SHOW);
  } else {
    ShowWindow(btn_clear_img_, SW_HIDE);
  }
  y += ctx_h + gap;

  // Quick action row
  const int act_h = static_cast<int>(28 * scale_factor_);
  const int act_count = settings_.config.web_search_enabled ? 4 : 3;
  const int act_w = std::max(60, (W - pad * 2 - gap * (act_count - 1)) / act_count);
  int ax = pad;
  MoveWindow(btn_explain_, ax, y, act_w, act_h, TRUE);
  ax += act_w + gap;
  MoveWindow(btn_summarize_, ax, y, act_w, act_h, TRUE);
  ax += act_w + gap;
  MoveWindow(btn_refine_, ax, y, act_w, act_h, TRUE);
  if (settings_.config.web_search_enabled) {
    ax += act_w + gap;
    MoveWindow(btn_research_, ax, y, W - pad - ax, act_h, TRUE);
  }
  y += act_h + gap;

  // Bottom composer + action bar measurements
  const int comp_h = static_cast<int>(56 * scale_factor_);
  const int bar_h = static_cast<int>(26 * scale_factor_);
  const int bottom_reserved = pad + comp_h + gap + bar_h + gap;
  const int resp_h = std::max(80, H - y - bottom_reserved);

  response_view_.move(pad, y, W - pad * 2, resp_h);
  y += resp_h + gap;

  // Status + reply action row
  const int retry_w = static_cast<int>(52 * scale_factor_);
  const int rep_w = static_cast<int>(64 * scale_factor_);
  const int copy_w = static_cast<int>(52 * scale_factor_);
  const int src_w = last_sources_.empty() ? 0 : static_cast<int>(82 * scale_factor_);
  int bx = W - pad - retry_w;
  MoveWindow(btn_retry_, bx, y, retry_w, bar_h, TRUE);
  bx -= gap + rep_w;
  MoveWindow(btn_replace_, bx, y, rep_w, bar_h, TRUE);
  bx -= gap + copy_w;
  MoveWindow(btn_copy_, bx, y, copy_w, bar_h, TRUE);
  if (src_w > 0) {
    bx -= gap + src_w;
    MoveWindow(btn_sources_, bx, y, src_w, bar_h, TRUE);
    ShowWindow(btn_sources_, SW_SHOW);
  } else {
    ShowWindow(btn_sources_, SW_HIDE);
  }
  MoveWindow(status_label_, pad, y + 3, std::max(40, bx - pad - gap), bar_h, TRUE);
  y += bar_h + gap;

  // Composer row
  const int plus_w = static_cast<int>(32 * scale_factor_);
  const int send_w = static_cast<int>(64 * scale_factor_);
  MoveWindow(btn_plus_, pad, y, plus_w, comp_h, TRUE);
  MoveWindow(btn_send_, W - pad - send_w, y, send_w, comp_h, TRUE);
  MoveWindow(prompt_edit_, pad + plus_w + gap, y,
             std::max(80, W - pad * 2 - plus_w - send_w - gap * 2), comp_h, TRUE);
}

void PopupWindow::update_context_banner() {
  std::vector<std::string> parts;
  if (selection_.has_value()) {
    const std::size_t chars = core::utf8::codepoint_count(selection_->text);
    std::string s = "Text: " + std::to_string(chars) + " chars";
    if (selection_->editability == win32::Editability::Editable)
      s.append(" • Editable");
    if (selection_->truncated)
      s.append(" • Truncated");
    parts.push_back(std::move(s));
  }
  if (pending_image_.has_value()) {
    parts.push_back(pending_image_label_ + " (" + std::to_string(pending_image_->encoded_width) +
                    "x" + std::to_string(pending_image_->encoded_height) + ")");
  }
  const auto files = conversation_.attachments().infos();
  if (!files.empty()) {
    parts.push_back(std::to_string(files.size()) + " file(s)");
  }
  std::string banner;
  if (parts.empty()) {
    banner = "No context attached — type a prompt or press + to attach.";
  } else {
    for (std::size_t i = 0; i < parts.size(); ++i) {
      if (i > 0)
        banner.append("  |  ");
      banner.append(parts[i]);
    }
  }
  set_ctrl_utf8(context_label_, banner);
  layout_controls();
}

void PopupWindow::update_action_buttons() {
  const bool has_reply = !core::utf8::trim_ascii(last_completed_reply_).empty();
  EnableWindow(btn_copy_, has_reply ? TRUE : FALSE);
  const bool can_replace =
      has_reply && !generating_ && selection_.has_value() && selection_->replacement_token != 0;
  EnableWindow(btn_replace_, can_replace ? TRUE : FALSE);
  EnableWindow(btn_retry_, (!generating_ && last_intent_.has_value()) ? TRUE : FALSE);
  set_ctrl_utf8(btn_send_, generating_ ? "Stop" : "Send");
  update_sources_button();
}

void PopupWindow::update_sources_button() {
  if (!last_sources_.empty()) {
    set_ctrl_utf8(btn_sources_, "Sources (" + std::to_string(last_sources_.size()) + ")");
  }
}

void PopupWindow::position_near(const std::optional<core::SelectionBounds>& bounds,
                                const std::optional<core::ScreenPoint>& cursor,
                                const core::ScreenRect& work_area, double scale) {
  if (!hwnd_ || drag_override_)
    return;
  RECT rc{};
  GetWindowRect(hwnd_, &rc);
  core::PopupPositionInput input;
  input.bounds = bounds;
  input.cursor = cursor;
  input.work_area = work_area;
  input.size = core::PopupSize{rc.right - rc.left, rc.bottom - rc.top};
  input.scale_factor = scale;

  if (auto pt = core::compute_popup_position(input)) {
    SetWindowPos(hwnd_, HWND_TOPMOST, pt->x, pt->y, 0, 0, SWP_NOSIZE);
  }
}

void PopupWindow::start_new_conversation() {
  cancel_active_turn();
  conversation_.reset(next_conversation_id_++);
  win32::clear_replacement_target();
  current_stream_text_.clear();
  last_completed_reply_.clear();
  last_intent_.reset();
  last_sources_.clear();
  pending_image_.reset();
  pending_image_label_.clear();
  has_initial_turn_ = false;
  response_view_.clear();
  set_ctrl_utf8(status_label_, "");
  set_ctrl_utf8(prompt_edit_, "");
  update_context_banner();
  update_action_buttons();
}

void PopupWindow::open_with_selection(const std::optional<win32::CapturedSelection>& selection,
                                      std::optional<core::QuickAction> auto_action) {
  if (!hwnd_)
    return;
  start_new_conversation();
  selection_ = selection;
  drag_override_ = false;

  if (selection.has_value()) {
    scale_factor_ = selection->scale_factor;
    position_near(selection->bounds, selection->cursor_pos, selection->work_area, scale_factor_);
  } else {
    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const core::ScreenRect wa{mi.rcWork.left, mi.rcWork.top, mi.rcWork.right - mi.rcWork.left,
                              mi.rcWork.bottom - mi.rcWork.top};
    position_near(std::nullopt, core::ScreenPoint{pt.x, pt.y}, wa,
                  win32::monitor_scale_factor(mon));
  }

  update_context_banner();
  update_action_buttons();
  ShowWindow(hwnd_, SW_SHOW);
  SetForegroundWindow(hwnd_);
  SetFocus(prompt_edit_);

  if (auto_action.has_value() && selection_.has_value()) {
    submit_prompt(core::IntentQuickAction{*auto_action});
  }
}

void PopupWindow::attach_image(win32::CapturedImage image, const std::string& label,
                               const std::optional<core::ScreenPoint>& anchor_cursor) {
  if (!hwnd_)
    return;
  pending_image_ = std::move(image);
  pending_image_label_ = label;

  if (!IsWindowVisible(hwnd_)) {
    POINT pt{};
    if (anchor_cursor.has_value()) {
      pt.x = anchor_cursor->x;
      pt.y = anchor_cursor->y;
    } else {
      GetCursorPos(&pt);
    }
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const core::ScreenRect wa{mi.rcWork.left, mi.rcWork.top, mi.rcWork.right - mi.rcWork.left,
                              mi.rcWork.bottom - mi.rcWork.top};
    position_near(std::nullopt, core::ScreenPoint{pt.x, pt.y}, wa,
                  win32::monitor_scale_factor(mon));
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
  }

  update_context_banner();
  update_action_buttons();
  SetFocus(prompt_edit_);
}

void PopupWindow::hide_and_cancel() {
  cancel_active_turn();
  if (hwnd_)
    ShowWindow(hwnd_, SW_HIDE);
}

void PopupWindow::show_notice(const std::string& message) {
  set_ctrl_utf8(status_label_, message);
}

void PopupWindow::cancel_active_turn() {
  active_cancel_.cancel();
  if (worker_.joinable()) {
    worker_.join();
  }
  generating_ = false;
  update_action_buttons();
}

void PopupWindow::submit_prompt(const core::PromptIntent& intent) {
  if (generating_) {
    cancel_active_turn();
    return;
  }
  if (!settings_.effective_model.has_value()) {
    response_view_.set_plain_status(
        "No Ollama model selected. Open Settings to choose an installed model.", theme_.error_text,
        theme_);
    return;
  }

  const bool is_initial = !has_initial_turn_;
  const bool explicit_research = std::holds_alternative<core::IntentResearch>(intent);
  const bool is_quick_action = std::holds_alternative<core::IntentQuickAction>(intent);

  std::optional<std::string> pending_b64;
  std::optional<win32::CapturedImage> img_copy = pending_image_;
  if (img_copy.has_value()) {
    pending_b64 = img_copy->png_base64;
  }

  const core::TurnIdentity identity{conversation_.id(), next_turn_id_++};
  core::Result<std::vector<core::ChatMessage>> begin_res =
      core::Result<std::vector<core::ChatMessage>>::err("Invalid turn state.");

  if (is_initial) {
    core::PromptRequest req;
    if (selection_.has_value())
      req.selected_text = selection_->text;
    req.has_image = pending_image_.has_value();
    req.intent = intent;
    if (selection_.has_value()) {
      req.context = core::PromptContext{selection_->application_name, selection_->window_title};
    }
    auto built = core::build_prompt(req);
    if (!built) {
      response_view_.set_plain_status(built.error(), theme_.error_text, theme_);
      return;
    }
    begin_res = conversation_.begin(identity, built.value(), std::nullopt, pending_b64);
  } else {
    std::string followup;
    if (const auto* c = std::get_if<core::IntentCustom>(&intent)) {
      followup = c->instruction;
    } else if (const auto* r = std::get_if<core::IntentResearch>(&intent)) {
      followup = "Research and cite sources: " + r->instruction;
    } else if (const auto* qa = std::get_if<core::IntentQuickAction>(&intent)) {
      followup = (qa->action == core::QuickAction::Explain)     ? "Explain this clearly."
                 : (qa->action == core::QuickAction::Summarize) ? "Summarize concisely."
                                                                : "Refine for clarity and polish.";
    }
    begin_res = conversation_.begin(identity, std::nullopt, followup, pending_b64);
  }

  if (!begin_res) {
    response_view_.set_plain_status(begin_res.error(), theme_.error_text, theme_);
    return;
  }

  last_intent_ = intent;
  current_stream_text_.clear();
  generating_ = true;
  response_view_.set_plain_status("Preparing request...", theme_.muted_text, theme_);
  set_ctrl_utf8(status_label_, "Working...");
  if (!is_quick_action)
    set_ctrl_utf8(prompt_edit_, "");

  // Consume pending image preview upon send (retained in turn snapshot on success).
  pending_image_.reset();
  pending_image_label_.clear();
  update_context_banner();
  update_action_buttons();

  if (worker_.joinable())
    worker_.join();
  active_cancel_ = core::CancellationToken{};

  const core::AppConfig cfg = settings_.config;
  const std::string model = *settings_.effective_model;
  const auto messages_snapshot = begin_res.value();
  const auto attachments_snapshot = conversation_.attachments();
  const auto prev_sources = conversation_.sources();
  const auto cancel = active_cancel_;
  const HWND target_hwnd = hwnd_;

  worker_ = std::thread([=]() mutable {
    auto post_status = [&](const std::string& text,
                           const std::optional<std::vector<core::Source>>& srcs = std::nullopt) {
      auto* p = new StatusPayload{};
      p->text = text;
      if (srcs.has_value()) {
        p->sources = *srcs;
        p->has_sources = true;
      }
      if (!PostMessageW(target_hwnd, kMsgStatus, 0, reinterpret_cast<LPARAM>(p))) {
        delete p;
      }
    };

    auto finish_err = [&](const std::string& err_msg) {
      auto* done = new TurnDonePayload{};
      done->identity = identity;
      done->success = false;
      done->error_text = err_msg;
      if (!PostMessageW(target_hwnd, kMsgTurnDone, 0, reinterpret_cast<LPARAM>(done))) {
        delete done;
      }
    };

    win32::WinHttpClient http;
    auto prov_res = win32::OllamaProvider::create(http, cfg.ollama_base_url);
    if (!prov_res) {
      finish_err(prov_res.error().user_message());
      return;
    }
    auto& provider = prov_res.value();

    auto prep_res = provider.prepare_model(model, cancel, [&](bool loading) {
      if (loading)
        post_status("Loading model " + model + "...");
    });
    if (!prep_res) {
      finish_err(prep_res.error().user_message());
      return;
    }

    core::GenerationRequest gen_req;
    gen_req.model = model;
    gen_req.messages = messages_snapshot;
    gen_req.thinking = cfg.thinking;

    if (img_copy.has_value()) {
      post_status("Inspecting screenshot...");
      auto cap_res = win32::prepare_capture_input(provider, gen_req, *img_copy, cfg, cancel);
      if (!cap_res) {
        finish_err(cap_res.error().user_message());
        return;
      }
    }

    core::agent::ToolContext tool_ctx;
    tool_ctx.web_enabled = !is_quick_action && cfg.web_search_enabled;
    tool_ctx.attachments =
        is_quick_action ? std::vector<core::AttachmentInfo>{} : attachments_snapshot.infos();

    std::optional<std::string> api_key;
    if (auto k = win32::read_search_api_key(); k && k.value().has_value()) {
      api_key = *k.value();
    }

    auto stream_cb = [&](const core::GenerationEvent& ev) {
      if (ev.kind == core::GenerationEventKind::Reset) {
        PostMessageW(target_hwnd, kMsgStreamReset, 0, 0);
      } else if (!ev.text.empty()) {
        auto* str = new std::string(ev.text);
        if (!PostMessageW(target_hwnd, kMsgStreamDelta, 0, reinterpret_cast<LPARAM>(str))) {
          delete str;
        }
      }
    };

    auto exec_cb = [&](const core::agent::ToolRequest& treq)
        -> core::Result<core::agent::ToolOutput, core::ProviderError> {
      if (const auto* s = std::get_if<core::agent::ToolReqSearch>(&treq)) {
        auto res = core::research::search(http, s->query, api_key, cancel);
        if (!res)
          return core::Result<core::agent::ToolOutput, core::ProviderError>::err(res.error());
        return core::Result<core::agent::ToolOutput, core::ProviderError>::ok(
            core::agent::ToolOutputSearch{std::move(res.value())});
      }
      if (const auto* p = std::get_if<core::agent::ToolReqReadWebpage>(&treq)) {
        auto res = core::webpage::read(http, p->url, cancel);
        if (!res)
          return core::Result<core::agent::ToolOutput, core::ProviderError>::err(res.error());
        return core::Result<core::agent::ToolOutput, core::ProviderError>::ok(
            core::agent::ToolOutputWebpage{std::move(res.value())});
      }
      const auto& f = std::get<core::agent::ToolReqReadFile>(treq);
      auto res = attachments_snapshot.read(f.file_id, f.start_line, f.line_count);
      if (!res) {
        return core::Result<core::agent::ToolOutput, core::ProviderError>::err(
            core::ProviderError::request_failed(res.error()));
      }
      return core::Result<core::agent::ToolOutput, core::ProviderError>::ok(
          core::agent::ToolOutputFile{std::move(res.value())});
    };

    auto progress_cb = [&](const std::string& status, const std::optional<std::string>& detail,
                           const std::vector<core::Source>& srcs) {
      std::string msg = status;
      if (detail.has_value() && !detail->empty()) {
        msg.append(" ");
        msg.append(core::utf8::bounded(*detail, 48));
      }
      post_status(msg, srcs);
    };

    auto run_res = core::agent::run(provider, std::move(gen_req), tool_ctx, explicit_research,
                                    prev_sources, cancel, stream_cb, exec_cb, progress_cb);
    if (!run_res) {
      finish_err(run_res.error().user_message());
      return;
    }

    auto* done = new TurnDonePayload{};
    done->identity = identity;
    done->success = true;
    done->final_text = std::move(run_res.value().final_answer);
    done->history_without_final = std::move(run_res.value().history_without_final_answer);
    done->sources = std::move(run_res.value().sources);
    if (!PostMessageW(target_hwnd, kMsgTurnDone, 0, reinterpret_cast<LPARAM>(done))) {
      delete done;
    }
  });
}

void PopupWindow::retry_last_turn() {
  if (last_intent_.has_value()) {
    submit_prompt(*last_intent_);
  }
}

void PopupWindow::copy_current_reply() {
  if (last_completed_reply_.empty())
    return;
  const std::string formatted = core::format_reply_for_copy(last_completed_reply_, last_sources_);
  if (auto res = win32::write_clipboard_text(formatted)) {
    set_ctrl_utf8(status_label_, "Copied to clipboard.");
  } else {
    set_ctrl_utf8(status_label_, res.error());
  }
}

void PopupWindow::replace_with_current_reply() {
  if (!selection_.has_value() || selection_->replacement_token == 0 ||
      last_completed_reply_.empty()) {
    return;
  }
  const std::uint64_t tok = selection_->replacement_token;
  selection_->replacement_token = 0;
  update_action_buttons();

  auto res = win32::replace_selection(tok, last_completed_reply_);
  if (!res) {
    set_ctrl_utf8(status_label_, res.error());
  } else {
    set_ctrl_utf8(status_label_, "Selection replaced.");
    ShowWindow(hwnd_, SW_HIDE);
  }
}

void PopupWindow::attach_file_dialog() {
  wchar_t path_buf[MAX_PATH]{};
  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = hwnd_;
  ofn.lpstrFilter = L"Text & Source "
                    L"Files\0*.txt;*.md;*.cpp;*.hpp;*.c;*.h;*.py;*.js;*.ts;*.json;*.yaml;*.yml;*."
                    L"rs;*.go;*.java;*.cs;*.log;*.csv;*.html;*.css\0All Files\0*.*\0";
  ofn.lpstrFile = path_buf;
  ofn.nMaxFile = MAX_PATH;
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
  if (!GetOpenFileNameW(&ofn))
    return;

  std::filesystem::path fpath(path_buf);
  std::ifstream in(fpath, std::ios::in | std::ios::binary);
  if (!in) {
    set_ctrl_utf8(status_label_, "Could not open selected file.");
    return;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string raw = ss.str();
  const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(raw.data()),
                                            raw.size());
  auto res =
      conversation_.attachments().add(win32::wide_to_utf8(fpath.filename().wstring()), bytes);
  if (!res) {
    set_ctrl_utf8(status_label_, res.error());
  } else {
    set_ctrl_utf8(status_label_, "Attached " + win32::wide_to_utf8(fpath.filename().wstring()));
    update_context_banner();
  }
}

void PopupWindow::show_plus_menu() {
  HMENU menu = CreatePopupMenu();
  if (!menu)
    return;
  AppendMenuW(menu, MF_STRING, kPlusAttachFile, L"Add file...");
  AppendMenuW(menu, MF_STRING, kPlusAttachWindow, L"Add window...");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kPlusCaptureScreen, L"Capture screen");
  AppendMenuW(menu, MF_STRING, kPlusCaptureRegion, L"Capture region");

  RECT rc{};
  GetWindowRect(btn_plus_, &rc);
  const UINT cmd = static_cast<UINT>(TrackPopupMenu(
      menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, rc.left, rc.top, 0, hwnd_, nullptr));
  DestroyMenu(menu);

  switch (cmd) {
  case kPlusAttachFile:
    attach_file_dialog();
    break;
  case kPlusAttachWindow:
    if (callbacks_.on_attach_window)
      callbacks_.on_attach_window();
    break;
  case kPlusCaptureScreen:
    if (callbacks_.on_capture_screen)
      callbacks_.on_capture_screen();
    break;
  case kPlusCaptureRegion:
    if (callbacks_.on_capture_region)
      callbacks_.on_capture_region();
    break;
  default:
    break;
  }
}

void PopupWindow::show_sources_popup() {
  if (last_sources_.empty())
    return;
  HMENU menu = CreatePopupMenu();
  if (!menu)
    return;
  for (std::size_t i = 0; i < last_sources_.size(); ++i) {
    const auto& s = last_sources_[i];
    const std::wstring label =
        win32::utf8_to_wide("[" + std::to_string(s.id) + "] " + core::utf8::bounded(s.title, 60));
    AppendMenuW(menu, MF_STRING, 4000 + static_cast<UINT>(i), label.c_str());
  }
  RECT rc{};
  GetWindowRect(btn_sources_, &rc);
  const UINT cmd = static_cast<UINT>(TrackPopupMenu(
      menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_BOTTOMALIGN, rc.left, rc.top, 0, hwnd_, nullptr));
  DestroyMenu(menu);
  if (cmd >= 4000 && (cmd - 4000) < last_sources_.size()) {
    const auto& url = last_sources_[cmd - 4000].url;
    ShellExecuteW(nullptr, L"open", win32::utf8_to_wide(url).c_str(), nullptr, nullptr,
                  SW_SHOWNORMAL);
  }
}

LRESULT CALLBACK PopupWindow::input_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                                  UINT_PTR, DWORD_PTR ref_data) {
  auto* self = reinterpret_cast<PopupWindow*>(ref_data);
  if (msg == WM_KEYDOWN) {
    if (wp == VK_ESCAPE && self) {
      self->hide_and_cancel();
      return 0;
    }
    if (wp == VK_RETURN && !win32::is_key_down(VK_SHIFT) && self) {
      const std::string prompt = get_edit_utf8(hwnd);
      if (!core::utf8::trim_ascii(prompt).empty()) {
        self->submit_prompt(core::IntentCustom{prompt});
      }
      return 0;
    }
  }
  return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK PopupWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  PopupWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = static_cast<PopupWindow*>(cs->lpCreateParams);
    self->hwnd_ = hwnd;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    return TRUE;
  }
  self = reinterpret_cast<PopupWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!self)
    return DefWindowProcW(hwnd, msg, wp, lp);
  return self->handle_message(msg, wp, lp);
}

LRESULT PopupWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case WM_SIZE:
    layout_controls();
    return 0;
  case WM_NCHITTEST: {
    LRESULT hit = DefWindowProcW(hwnd_, msg, wp, lp);
    if (hit == HTCLIENT) {
      POINT pt{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
      ScreenToClient(hwnd_, &pt);
      if (pt.y < static_cast<int>(38 * scale_factor_)) {
        drag_override_ = true;
        return HTCAPTION;
      }
    }
    return hit;
  }
  case WM_KEYDOWN:
    if (wp == VK_ESCAPE) {
      hide_and_cancel();
      return 0;
    }
    break;
  case WM_CLOSE:
    hide_and_cancel();
    return 0;
  case WM_NOTIFY:
    response_view_.handle_notify_link(reinterpret_cast<NMHDR*>(lp));
    return 0;
  case WM_COMMAND:
    switch (LOWORD(wp)) {
    case kIdNew:
      start_new_conversation();
      return 0;
    case kIdRecapture:
      if (callbacks_.on_recapture)
        callbacks_.on_recapture();
      return 0;
    case kIdSettings:
      if (callbacks_.on_open_settings)
        callbacks_.on_open_settings();
      return 0;
    case kIdClose:
      hide_and_cancel();
      return 0;
    case kIdClearImg:
      pending_image_.reset();
      pending_image_label_.clear();
      update_context_banner();
      return 0;
    case kIdExplain:
      submit_prompt(core::IntentQuickAction{core::QuickAction::Explain});
      return 0;
    case kIdSummarize:
      submit_prompt(core::IntentQuickAction{core::QuickAction::Summarize});
      return 0;
    case kIdRefine:
      submit_prompt(core::IntentQuickAction{core::QuickAction::Refine});
      return 0;
    case kIdResearch: {
      std::string instr = get_edit_utf8(prompt_edit_);
      if (core::utf8::trim_ascii(instr).empty() && selection_.has_value()) {
        instr = "Research the selected text and verify key claims.";
      }
      submit_prompt(core::IntentResearch{instr});
      return 0;
    }
    case kIdCopy:
      copy_current_reply();
      return 0;
    case kIdReplace:
      replace_with_current_reply();
      return 0;
    case kIdRetry:
      retry_last_turn();
      return 0;
    case kIdPlus:
      show_plus_menu();
      return 0;
    case kIdSources:
      show_sources_popup();
      return 0;
    case kIdSend:
      if (generating_) {
        cancel_active_turn();
      } else {
        const std::string prompt = get_edit_utf8(prompt_edit_);
        if (!core::utf8::trim_ascii(prompt).empty()) {
          submit_prompt(core::IntentCustom{prompt});
        }
      }
      return 0;
    default:
      break;
    }
    break;
  case kMsgStreamDelta: {
    std::unique_ptr<std::string> chunk(reinterpret_cast<std::string*>(lp));
    if (chunk) {
      current_stream_text_.append(*chunk);
      response_view_.set_markdown(current_stream_text_, last_sources_, theme_);
    }
    return 0;
  }
  case kMsgStreamReset:
    current_stream_text_.clear();
    response_view_.set_plain_status("Working with tools...", theme_.muted_text, theme_);
    return 0;
  case kMsgStatus: {
    std::unique_ptr<StatusPayload> st(reinterpret_cast<StatusPayload*>(lp));
    if (st) {
      set_ctrl_utf8(status_label_, st->text);
      if (st->has_sources) {
        last_sources_ = std::move(st->sources);
        update_sources_button();
        layout_controls();
      }
    }
    return 0;
  }
  case kMsgTurnDone: {
    std::unique_ptr<TurnDonePayload> done(reinterpret_cast<TurnDonePayload*>(lp));
    generating_ = false;
    if (done) {
      if (done->success) {
        (void)conversation_.ground_pending(done->identity, std::move(done->history_without_final),
                                           done->sources);
        conversation_.finish(done->identity, done->final_text);
        has_initial_turn_ = true;
        last_completed_reply_ = done->final_text;
        last_sources_ = std::move(done->sources);
        response_view_.set_markdown(last_completed_reply_, last_sources_, theme_);
        set_ctrl_utf8(status_label_, "Done.");
      } else {
        conversation_.finish(done->identity, std::nullopt);
        response_view_.set_plain_status(done->error_text, theme_.error_text, theme_);
        set_ctrl_utf8(status_label_, "Stopped or failed.");
      }
    }
    update_action_buttons();
    layout_controls();
    return 0;
  }
  case WM_CTLCOLORSTATIC: {
    HDC hdc = reinterpret_cast<HDC>(wp);
    SetTextColor(hdc, (reinterpret_cast<HWND>(lp) == model_label_ ||
                       reinterpret_cast<HWND>(lp) == context_label_ ||
                       reinterpret_cast<HWND>(lp) == status_label_)
                          ? theme_.muted_text
                          : theme_.foreground);
    SetBkColor(hdc, theme_.background);
    return reinterpret_cast<LRESULT>(theme_.bg_brush);
  }
  case WM_CTLCOLOREDIT: {
    HDC hdc = reinterpret_cast<HDC>(wp);
    SetTextColor(hdc, theme_.foreground);
    SetBkColor(hdc, theme_.surface);
    return reinterpret_cast<LRESULT>(theme_.surface_brush);
  }
  case WM_ERASEBKGND: {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    FillRect(reinterpret_cast<HDC>(wp), &rc, theme_.bg_brush);
    return 1;
  }
  default:
    break;
  }
  return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace snippet::ui
