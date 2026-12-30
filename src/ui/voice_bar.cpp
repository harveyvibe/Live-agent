#include "ui/voice_bar.hpp"

#include "core/skills.hpp"
#include "core/utf8.hpp"
#include "core/voice.hpp"

#include "win32/credentials.hpp"
#include "win32/ollama_provider.hpp"
#include "win32/openai_provider.hpp"
#include "win32/pointer_target.hpp"
#include "win32/screen_text.hpp"
#include "win32/voice_turn.hpp"
#include "win32/winhttp_client.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <future>
#include <objidl.h>
#include <windowsx.h>

// Must be included after <objidl.h> when WIN32_LEAN_AND_MEAN is defined.
#include <gdiplus.h>

namespace templlm::ui {
namespace {

constexpr const wchar_t* kVoiceBarClass = L"LiveAgentVoiceBarClass";
constexpr UINT_PTR kAnimTimerId = 1;
constexpr UINT kAnimIntervalMs = 33;
constexpr int kBaseWidth = 380;
constexpr int kBaseHeight = 56;
constexpr std::size_t kMaxIncognitoMessages = 25; // system + 12 turns
constexpr std::uint32_t kLiveContextTokens = 4096;
constexpr std::uint32_t kLiveReplyTokens = 220;
constexpr std::uint32_t kScreenIntervalMs = 2000;
constexpr std::uint32_t kScreenMaxEdge = 1024;
constexpr const char* kMicMutedText = "Mic tắt, bấm để bật";
constexpr std::size_t kEnoughScreenText = 300; // shorter means the window is mostly a picture
constexpr ULONGLONG kScreenTextFreshMs = 3000;
constexpr double kLiveTemperature = 0.3; // the small live model rambles at its default of 1.0
constexpr int kMaxFailuresInARow = 4;
constexpr ULONGLONG kMicMuteCheckMs = 1000;
constexpr ULONGLONG kMicStuckCheckMs = 250;
constexpr float kDigitalSilenceRms = 3e-5f; // WinMM's dither; the quietest real room is above it
constexpr float kAudiblePeak = 0.02f;
constexpr int kStuckSigns = 3;
// Speech is noticed only after it has gone on for a while, so listening resumes a little earlier.
constexpr std::uint64_t kBargeInLookback = win32::kMicrophoneRate * 7 / 10;
constexpr int kMaxStreamRestarts = 3; // it interrupts other recording apps, so do not insist

using ChatResult = core::Result<core::ChatMessage, core::ProviderError>;

core::ChatMessage user_message(std::string text, const std::string& frame) {
  core::ChatMessage message;
  message.role = core::ChatRole::User;
  message.content = std::move(text);
  if (!frame.empty())
    message.images = std::vector<std::string>{frame};
  return message;
}

// Timings and errors of the latest session, to tell a deaf microphone from a stuck model. It never
// contains what was said.
class SessionLog {
public:
  SessionLog() : out_(win32::app_config_dir() / L"voice-session.log", std::ios::trunc) {}
  void write(const std::string& line) {
    std::lock_guard lock(mutex_);
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char stamp[16];
    std::snprintf(stamp, sizeof(stamp), "%02u:%02u:%02u.%03u ", static_cast<unsigned>(t.wHour),
                  static_cast<unsigned>(t.wMinute), static_cast<unsigned>(t.wSecond),
                  static_cast<unsigned>(t.wMilliseconds));
    out_ << stamp << line << std::endl;
  }

private:
  std::mutex mutex_; // the barge-in monitor reports from its own thread
  std::ofstream out_;
};

enum VoiceBarMsg : UINT {
  kMsgVoiceState = WM_APP + 101,
  kMsgVoiceClose = WM_APP + 102,
};

struct StateUpdatePayload {
  VoiceBarState state = VoiceBarState::Listening;
  std::string text;
};

Gdiplus::Color to_gdip(COLORREF c, BYTE alpha = 255) {
  return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

void add_rounded_rect_path(Gdiplus::GraphicsPath& path, float x, float y, float w, float h,
                           float r) {
  const float d = std::min({r * 2.0f, w, h});
  path.AddArc(x, y, d, d, 180.0f, 90.0f);
  path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
  path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
  path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
  path.CloseFigure();
}

nlohmann::json read_skill_tool_definition() {
  return {
      {"type", "function"},
      {"function",
       {
           {"name", "read_skill"},
           {"description", "Read the SKILL.md instructions of an installed skill when relevant."},
           {"parameters",
            {
                {"type", "object"},
                {"properties",
                 {{"name", {{"type", "string"}, {"description", "Skill name from the catalog."}}}}},
                {"required", nlohmann::json::array({"name"})},
                {"additionalProperties", false},
            }},
       }},
  };
}

std::filesystem::path resolve_skills_root(const core::VoiceConfig& cfg) {
  if (!cfg.skills_dir.empty()) {
    return std::filesystem::path(win32::utf8_to_wide(cfg.skills_dir));
  }
  return win32::default_skills_dir();
}

} // namespace

VoiceBar::VoiceBar() = default;

VoiceBar::~VoiceBar() {
  destroy();
}

bool VoiceBar::create(HICON app_icon, const core::SettingsSnapshot& initial_settings) {
  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = VoiceBar::wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kVoiceBarClass;
    RegisterClassExW(&wc);
    registered = true;
  }

  app_icon_ = app_icon;
  settings_ = initial_settings;
  scale_factor_ = win32::monitor_scale_factor(nullptr);
  theme_ = resolve_theme(settings_.config.appearance, scale_factor_);

  const int w = static_cast<int>(kBaseWidth * scale_factor_);
  const int h = static_cast<int>(kBaseHeight * scale_factor_);

  hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, kVoiceBarClass,
                          L"Live Agent Voice", WS_POPUP, 0, 0, w, h, nullptr, nullptr,
                          GetModuleHandleW(nullptr), this);
  if (!hwnd_)
    return false;

  if (app_icon_) {
    SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(app_icon_));
  }
  apply_window_shape_and_opacity();
  return true;
}

void VoiceBar::destroy() {
  screen_.stop();
  stop_session_loop();
  sidecar_.stop();
  {
    std::lock_guard lock(backend_mutex_);
    voice_antigravity_.reset();
  }
  if (hwnd_) {
    KillTimer(hwnd_, kAnimTimerId);
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
}

void VoiceBar::apply_settings(const core::SettingsSnapshot& snapshot) {
  const bool backend_changed =
      settings_.config.backend != snapshot.config.backend ||
      settings_.config.antigravity_dir != snapshot.config.antigravity_dir ||
      settings_.config.voice.voice_web_search != snapshot.config.voice.voice_web_search ||
      settings_.config.voice.skills_dir != snapshot.config.voice.skills_dir ||
      settings_.config.voice.custom_system_prompt != snapshot.config.voice.custom_system_prompt;

  settings_ = snapshot;
  if (backend_changed) {
    reset_voice_backend();
  }
  if (!hwnd_)
    return;

  scale_factor_ = win32::window_scale_factor(hwnd_);
  theme_ = resolve_theme(settings_.config.appearance, scale_factor_);
  const int w = static_cast<int>(kBaseWidth * scale_factor_);
  const int h = static_cast<int>(kBaseHeight * scale_factor_);
  SetWindowPos(hwnd_, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  apply_window_shape_and_opacity();
  InvalidateRect(hwnd_, nullptr, FALSE);
}

void VoiceBar::reset_voice_backend() {
  std::lock_guard lock(backend_mutex_);
  voice_antigravity_.reset();
}

void VoiceBar::position_bottom_center() {
  if (!hwnd_ || drag_override_)
    return;

  POINT pt{};
  GetCursorPos(&pt);
  HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  GetMonitorInfoW(mon, &mi);

  scale_factor_ = win32::monitor_scale_factor(mon);
  theme_ = resolve_theme(settings_.config.appearance, scale_factor_);
  const int w = static_cast<int>(kBaseWidth * scale_factor_);
  const int h = static_cast<int>(kBaseHeight * scale_factor_);
  const int margin = static_cast<int>(24 * scale_factor_);

  const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
  const int y = mi.rcWork.bottom - h - margin;

  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
  apply_window_shape_and_opacity();
}

void VoiceBar::apply_window_shape_and_opacity() {
  if (!hwnd_)
    return;
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;
  HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, h, h);
  SetWindowRgn(hwnd_, rgn, TRUE);

  const int percent = std::clamp<int>(settings_.config.appearance.opacity + 7, 55, 98);
  SetLayeredWindowAttributes(hwnd_, 0, static_cast<BYTE>(percent * 255 / 100), LWA_ALPHA);
}

void VoiceBar::open_or_barge_in() {
  if (!hwnd_)
    return;

  if (is_visible()) {
    if (state_ == VoiceBarState::Speaking || state_ == VoiceBarState::Thinking ||
        state_ == VoiceBarState::Paused || state_ == VoiceBarState::Error) {
      // Startup errors exit the worker. Only a paused conversation can resume in place.
      if (state_ == VoiceBarState::Error && !paused_.load(std::memory_order_acquire)) {
        update_ui_state(VoiceBarState::Connecting, "Khởi động lại voice...");
        start_session_loop();
        return;
      }
      barge_in();
      return;
    }
    SetForegroundWindow(hwnd_);
    return;
  }

  drag_override_ = false;
  paused_.store(false, std::memory_order_release);
  position_bottom_center();
  update_ui_state(VoiceBarState::Connecting, "Khởi động voice...");
  ShowWindow(hwnd_, SW_SHOW);
  SetForegroundWindow(hwnd_);
  SetTimer(hwnd_, kAnimTimerId, kAnimIntervalMs, nullptr);
  start_session_loop();
}

void VoiceBar::barge_in() {
  paused_.store(false, std::memory_order_release);
  barge_monitor_.stop();
  player_.stop();
  core::CancellationToken tc;
  {
    std::lock_guard lock(turn_mutex_);
    tc = turn_cancel_;
  }
  tc.cancel();
  update_ui_state(VoiceBarState::Listening, "Đang nghe...");
}

void VoiceBar::toggle_screen_share() {
  if (screen_.active())
    screen_.stop();
  else
    screen_.start(kScreenIntervalMs, kScreenMaxEdge);
  // The pill itself is noise to the model, so keep it out of the shared frames.
  SetWindowDisplayAffinity(hwnd_, screen_.active() ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
  InvalidateRect(hwnd_, nullptr, FALSE);
}

void VoiceBar::close_and_reset() {
  if (screen_.active())
    toggle_screen_share();
  stop_session_loop();
  {
    std::lock_guard lock(backend_mutex_);
    if (voice_antigravity_) {
      voice_antigravity_->reset_session();
    }
  }
  state_ = VoiceBarState::Hidden;
  status_text_.clear();
  audio_level_.store(0.0f, std::memory_order_relaxed);
  if (hwnd_) {
    KillTimer(hwnd_, kAnimTimerId);
    ShowWindow(hwnd_, SW_HIDE);
  }
}

void VoiceBar::start_session_loop() {
  stop_session_loop();
  core::CancellationToken sc;
  {
    std::lock_guard lock(turn_mutex_);
    session_cancel_ = core::CancellationToken{};
    turn_cancel_ = core::CancellationToken{};
    sc = session_cancel_;
  }
  const core::SettingsSnapshot snap = settings_;
  session_thread_ = std::thread([this, snap, sc]() { session_loop_main(snap, sc); });
}

void VoiceBar::stop_session_loop() {
  core::CancellationToken sc;
  core::CancellationToken tc;
  {
    std::lock_guard lock(turn_mutex_);
    sc = session_cancel_;
    tc = turn_cancel_;
  }
  sc.cancel();
  // Re-read turn_cancel_ after session_cancel_ is marked cancelled so no newly started turn can
  // slip past without being cancelled.
  {
    std::lock_guard lock(turn_mutex_);
    tc = turn_cancel_;
  }
  tc.cancel();
  barge_monitor_.stop();
  player_.stop();
  if (session_thread_.joinable()) {
    session_thread_.join();
  }
}

void VoiceBar::update_ui_state(VoiceBarState state, const std::string& status_text) {
  if (!hwnd_)
    return;
  auto* payload = new StateUpdatePayload{state, status_text};
  if (!PostMessageW(hwnd_, kMsgVoiceState, 0, reinterpret_cast<LPARAM>(payload))) {
    delete payload;
  }
}

void VoiceBar::session_loop_main(core::SettingsSnapshot snap,
                                 core::CancellationToken session_cancel) {
  const auto& cfg = snap.config;
  const core::VoiceConfig vcfg =
      cfg.voice.live_mode ? core::voice::live_profile(cfg.voice) : cfg.voice;

  SessionLog log;
  // Ollama needs 12 s or more before it answers, so it starts while the sidecar does.
  std::future<void> ollama_start;
  if (vcfg.live_mode && !vcfg.live_model.empty()) {
    ollama_start = std::async(std::launch::async, [url = cfg.ollama_base_url, session_cancel] {
      win32::WinHttpClient http;
      if (auto provider = win32::OllamaProvider::create(http, url))
        provider.value().start_local_server(session_cancel);
    });
  }

  // 1. Lazily ensure local Python voice sidecar is running if local URLs are configured.
  const bool uses_local_stt = win32::VoiceSidecar::is_local_url(vcfg.stt_base_url);
  const bool uses_local_tts = win32::VoiceSidecar::is_local_url(vcfg.tts_base_url);
  if (vcfg.auto_start_sidecar && (uses_local_stt || uses_local_tts)) {
    win32::VoiceSidecarOptions sidecar_opts;
    sidecar_opts.base_url = uses_local_stt ? vcfg.stt_base_url : vcfg.tts_base_url;
    sidecar_opts.python_path = vcfg.python_path;
    if (uses_local_stt)
      sidecar_opts.preload_stt = vcfg.stt_model;
    auto ready = sidecar_.ensure_running(sidecar_opts, session_cancel, [&](const std::string& msg) {
      update_ui_state(VoiceBarState::Connecting, msg);
    });
    if (session_cancel.is_cancelled())
      return;
    if (!ready) {
      log.write("voice sidecar failed: " + ready.error());
      update_ui_state(VoiceBarState::Error, ready.error());
      return;
    }
  }

  // 2. Discover optional skills (0 tokens if folder is empty).
  const std::filesystem::path skills_root = resolve_skills_root(vcfg);
  const auto discovered_skills = core::skills::discover_skills(skills_root);
  const std::string skills_catalog = core::skills::format_skills_catalog(discovered_skills);

  // 3. Live mode answers from an on-device model, whose first word arrives in a fraction of the
  // time any CLI or cloud backend needs. The configured backend stays as the fallback.
  const std::string live_model = vcfg.live_mode ? vcfg.live_model : std::string();
  bool use_live_model = false;
  bool all_layers_on_gpu = true; // about twice as fast; settled before the first turn
  auto live_chat = [&](std::vector<core::ChatMessage> messages, std::uint32_t max_tokens,
                       const core::CancellationToken& cancel,
                       const core::GenerationCallback& on_event) -> ChatResult {
    win32::WinHttpClient live_http;
    auto provider = win32::OllamaProvider::create(live_http, cfg.ollama_base_url);
    if (!provider)
      return ChatResult::err(provider.error());
    core::GenerationRequest request;
    request.model = live_model;
    request.messages = std::move(messages);
    request.context_tokens = kLiveContextTokens;
    request.max_output_tokens = max_tokens;
    request.all_layers_on_gpu = all_layers_on_gpu;
    request.keep_alive = "5m"; // reloading takes about 20 s
    request.temperature = kLiveTemperature;
    return provider.value().stream_chat(request, cancel, on_event, {});
  };
  auto system_messages = [&]() {
    auto built = core::build_voice_prompt("-", vcfg.custom_system_prompt,
                                          live_model.empty() ? skills_catalog : std::string());
    std::vector<core::ChatMessage> out;
    if (built) {
      out = std::move(built.value());
      out.pop_back();
    }
    return out;
  };
  std::string live_error;
  if (!live_model.empty()) {
    update_ui_state(VoiceBarState::Connecting, "Khởi động Ollama...");
    ollama_start.wait();
    if (session_cancel.is_cancelled())
      return;
    update_ui_state(VoiceBarState::Connecting, "Nạp model live...");
    log.write("loading live model " + live_model);
    auto load = [&](std::vector<core::ChatMessage> messages) {
      auto loaded = live_chat(std::move(messages), 1, session_cancel, {});
      if (!loaded && !session_cancel.is_cancelled()) {
        live_error = loaded.error().user_message();
        log.write("live model failed to load: " + live_error);
      }
      return loaded.is_ok();
    };
    // Loads the weights and leaves the system prompt in the model's cache.
    auto warm = system_messages();
    warm.push_back(user_message("Xin chào", {}));
    use_live_model = load(warm);
    if (!use_live_model && !session_cancel.is_cancelled()) {
      all_layers_on_gpu = false; // not enough free VRAM: let Ollama decide what fits
      use_live_model = load(std::move(warm));
    }
    if (session_cancel.is_cancelled())
      return;
  }

  // 4. Prepare the configured backend (dedicated incognito Antigravity voice instance or HTTP).
  std::shared_ptr<win32::AntigravityProvider> antigravity;
  if (!use_live_model && cfg.backend == core::Backend::Antigravity) {
    std::lock_guard lock(backend_mutex_);
    if (!voice_antigravity_) {
      voice_antigravity_ =
          std::make_shared<win32::AntigravityProvider>(win32::discover_antigravity_voice(
              cfg.antigravity_dir, vcfg.voice_web_search, skills_root, vcfg.custom_system_prompt));
    }
    antigravity = voice_antigravity_;
  }
  if (!use_live_model && !snap.effective_model.has_value()) {
    update_ui_state(VoiceBarState::Error, live_model.empty()
                                              ? "Chưa chọn model trong Settings"
                                              : "Không nạp được model live: " + live_error);
    return;
  }
  if (antigravity) {
    antigravity->reset_session();
    auto prep =
        antigravity->prepare_model(*snap.effective_model, session_cancel, [&](bool loading) {
          if (loading)
            update_ui_state(VoiceBarState::Connecting, "Khởi động AI...");
        });
    if (session_cancel.is_cancelled())
      return;
    if (!prep) {
      update_ui_state(VoiceBarState::Error, prep.error().user_message());
      return;
    }
  }

  auto backend_chat = [&](std::vector<core::ChatMessage> messages,
                          const core::CancellationToken& cancel,
                          const core::GenerationCallback& on_event) -> ChatResult {
    core::GenerationRequest request;
    request.model = *snap.effective_model;
    request.messages = std::move(messages);
    if (antigravity)
      return antigravity->stream_chat(request, cancel, on_event, {});

    win32::WinHttpClient http;
    std::unique_ptr<core::LlmProvider> provider;
    if (cfg.backend == core::Backend::OpenAI) {
      std::optional<std::string> key;
      if (auto k = win32::read_openai_api_key(); k && k.value().has_value())
        key = *k.value();
      auto made = win32::OpenAiProvider::create(http, cfg.openai_base_url, key);
      if (!made)
        return ChatResult::err(made.error());
      provider = std::make_unique<win32::OpenAiProvider>(std::move(made.value()));
    } else {
      auto made = win32::OllamaProvider::create(http, cfg.ollama_base_url);
      if (!made)
        return ChatResult::err(made.error());
      provider = std::make_unique<win32::OllamaProvider>(std::move(made.value()));
    }

    std::vector<nlohmann::json> tools;
    if (!discovered_skills.empty())
      tools.push_back(read_skill_tool_definition());
    auto reply = provider->stream_chat(request, cancel, on_event, tools);
    // On-demand read_skill calls (read-only, at most two rounds).
    for (int step = 0;
         step < 2 && reply && !reply.value().tool_calls.empty() && !cancel.is_cancelled(); ++step) {
      request.messages.push_back(reply.value());
      for (const auto& call : reply.value().tool_calls) {
        core::ChatMessage tool_msg;
        tool_msg.role = core::ChatRole::Tool;
        tool_msg.tool_name = call.function.name;
        const auto& args = call.function.arguments;
        if (call.function.name == "read_skill" && args.is_object() && args.contains("name") &&
            args.at("name").is_string()) {
          auto content =
              core::skills::read_skill_content(skills_root, args.at("name").get<std::string>());
          tool_msg.content = content ? content.value() : ("Error: " + content.error());
        } else {
          tool_msg.content = "Error: only read_skill is permitted in voice chat.";
        }
        request.messages.push_back(std::move(tool_msg));
      }
      if (on_event)
        on_event({core::GenerationEventKind::Reset, {}});
      reply = provider->stream_chat(request, cancel, on_event, tools);
    }
    return reply;
  };

  std::optional<std::string> voice_api_key;
  if (auto key_res = win32::read_voice_api_key(); key_res && key_res.value().has_value()) {
    voice_api_key = *key_res.value();
  }

  std::vector<core::ChatMessage> history = system_messages();

  // The bundled speech server runs a voice activity model. Another server has none, and then
  // loudness decides, as it does while the model does not answer.
  std::atomic<int> streams{0};
  std::atomic<bool> detector_failed{false};
  auto speech_detector = [&]() -> win32::SpeechDetector {
    if (!uses_local_stt)
      return {};
    return [&, http = std::make_shared<win32::WinHttpClient>(),
            id = std::to_string(GetTickCount64()) + "-" + std::to_string(++streams)](
               std::span<const std::int16_t> samples) -> std::optional<std::vector<float>> {
      auto scores = core::voice::speech_probabilities(*http, vcfg, id, samples, session_cancel);
      if (scores)
        return std::move(scores.value());
      if (!session_cancel.is_cancelled() && !detector_failed.exchange(true))
        log.write("voice activity model failed: " + scores.error());
      return std::nullopt;
    };
  };

  // One attempt at answering. Live mode starts it during a short pause, before it is certain that
  // the user is done; the gate keeps it silent until then, and it is thrown away if they go on.
  struct Attempt {
    win32::PlaybackGate gate;
    core::CancellationToken cancel;
    win32::VoiceTurnResult result;
    std::string message; // the transcript plus its context, as the model received it
    std::thread worker;
    ~Attempt() {
      cancel.cancel();
      if (worker.joinable())
        worker.join();
    }
  };

  // Commits a turn to the bounded in-RAM history. Screen frames are never kept.
  auto remember = [&history](const Attempt& turn) {
    history.push_back(user_message(turn.message, {}));
    core::ChatMessage reply;
    reply.role = core::ChatRole::Assistant;
    reply.content = turn.result.reply;
    history.push_back(std::move(reply));
    while (history.size() > kMaxIncognitoMessages && history.size() > 3) {
      history.erase(history.begin() + 1, history.begin() + 3);
    }
  };

  log.write("session started, live model " + std::string(use_live_model ? "on" : "off"));
  // Another model answering in place of the live one must not go unnoticed.
  const std::string listening_text =
      live_model.empty() || use_live_model
          ? "Đang nghe..."
          : "Lỗi model live, đang dùng " + *snap.effective_model + "...";
  std::optional<core::SpeechLanguage> language;
  int failures = 0;
  mic_muted_.store(false);
  ULONGLONG mute_checked_at = 0;
  // Without this a muted microphone looks like an app that stopped listening.
  auto check_mute = [&] {
    if (mute_checked_at != 0 && GetTickCount64() - mute_checked_at < kMicMuteCheckMs)
      return;
    mute_checked_at = GetTickCount64();
    const bool muted = win32::is_default_microphone_muted();
    if (muted == mic_muted_.exchange(muted))
      return;
    log.write(muted ? "microphone muted in Windows" : "microphone unmuted");
    update_ui_state(VoiceBarState::Listening, muted ? kMicMutedText : listening_text);
  };
  // True when the microphone hears sound but Windows has handed over nothing but silence since the
  // session started or the microphone was unmuted. A noise-suppressing microphone also sends
  // silence at times, but it has let some sound through before.
  ULONGLONG stuck_checked_at = 0;
  bool mic_delivers = false;
  int stuck_signs = 0;
  int stream_restarts = 0;
  auto is_mic_stuck = [&](float rms) {
    if (mic_muted_.load()) {
      mic_delivers = false;
      stuck_signs = 0;
      return false;
    }
    mic_delivers = mic_delivers || rms > kDigitalSilenceRms;
    if (mic_delivers || stream_restarts >= kMaxStreamRestarts ||
        GetTickCount64() - stuck_checked_at < kMicStuckCheckMs)
      return false;
    stuck_checked_at = GetTickCount64();
    if (win32::default_microphone_peak() >= kAudiblePeak)
      ++stuck_signs;
    return stuck_signs >= kStuckSigns;
  };
  // Most failures pass (a headset reconnects, a server restarts), so the conversation goes on by
  // itself and only stops when they keep coming.
  auto recover_from = [&](const std::string& error) {
    log.write("error: " + error);
    update_ui_state(VoiceBarState::Error, error);
    if (++failures >= kMaxFailuresInARow) {
      failures = 0;
      paused_.store(true, std::memory_order_release);
      return;
    }
    for (int i = 0; i < 60 && !session_cancel.is_cancelled(); ++i)
      Sleep(25);
  };

  barge_position_.store(0);

  // 5. Hands-free continuous conversation loop (incognito RAM-only history).
  while (!session_cancel.is_cancelled()) {
    if (paused_.load(std::memory_order_acquire)) {
      audio_level_.store(0.0f, std::memory_order_relaxed);
      microphone_.stop(); // no recording indicator while the user expects none
      Sleep(40);
      continue;
    }

    core::CancellationToken turn_cancel;
    {
      std::lock_guard lock(turn_mutex_);
      if (session_cancel.is_cancelled())
        break;
      turn_cancel_ = turn_cancel;
    }

    std::string frame; // screen as it was when the user started talking
    struct ScreenView {
      std::string note;       // for the model
      std::string accessible; // see win32::ScreenText
      bool text_is_accessible = false;
    };
    std::shared_future<ScreenView> screen_view; // the same as text
    auto note_of = [](const std::shared_future<ScreenView>& view) {
      return view.valid() ? view.get().note : std::string();
    };
    ULONGLONG screen_read_at = 0;
    std::vector<std::shared_future<ScreenView>> outdated_views; // their destructors may wait
    // The live model shrinks a screenshot until no text is legible, and takes long to do so. It
    // gets the text instead, and the picture only when that is what the question needs.
    auto screen_message = [use_live_model](const std::string& note, const std::string& text,
                                           const std::string& picture) {
      const bool picture_needed = !use_live_model || note.size() < kEnoughScreenText ||
                                  core::voice::asks_about_picture(text);
      return user_message(note + text, picture_needed ? picture : std::string());
    };
    std::vector<std::unique_ptr<Attempt>> abandoned;
    std::unique_ptr<Attempt> attempt;
    std::unique_ptr<Attempt> prefill;

    auto begin_attempt = [&](std::vector<std::int16_t> samples) {
      attempt = std::make_unique<Attempt>();
      Attempt* self = attempt.get();
      turn_cancel.on_cancel([cancel = self->cancel] { cancel.cancel(); });

      win32::VoiceTurnOptions turn;
      turn.voice = vcfg;
      turn.api_key = voice_api_key;
      turn.eager_first_clause = vcfg.live_mode;
      turn.previous_language = language;
      // Read while the speech is being transcribed, so that it costs no extra time.
      std::shared_future<win32::PointerTarget> pointer;
      if (!frame.empty())
        pointer = std::async(std::launch::async, win32::read_pointer_target).share();
      turn.build_messages =
          [&history, &screen_message, &note_of, use_live_model, frame, view = screen_view, pointer,
           self, previous = language](
              const std::string& text,
              core::SpeechLanguage spoken) -> std::optional<std::vector<core::ChatMessage>> {
        if (text.empty())
          return std::nullopt;
        win32::PointerTarget target;
        if (pointer.valid())
          target = pointer.get();
        auto messages = history;
        const ScreenView seen = view.valid() ? view.get() : ScreenView{};
        const bool picture =
            use_live_model && !target.picture.empty() &&
            (core::voice::asks_about_pointer(text) || core::voice::asks_about_picture(text)) &&
            core::voice::points_at_picture(target.nearby, seen.accessible, seen.text_is_accessible,
                                           target.looks_like_image);
        if (picture) {
          self->message = core::voice::picture_note(target.nearby, target.window) +
                          core::voice::with_turn_context(text, spoken, previous, {}, {});
          messages.push_back(user_message(self->message, target.picture));
          return messages;
        }
        self->message =
            core::voice::with_turn_context(text, spoken, previous, target.text, target.window);
        messages.push_back(screen_message(note_of(view), self->message, frame));
        return messages;
      };
      if (use_live_model) {
        turn.warm_up = [&, frame, view = screen_view](const core::CancellationToken& cancel) {
          auto messages = history;
          messages.push_back(screen_message(note_of(view), {}, frame));
          (void)live_chat(std::move(messages), 1, cancel, {});
        };
      }
      turn.chat = [&](std::vector<core::ChatMessage> messages,
                      const core::CancellationToken& cancel,
                      const core::GenerationCallback& on_event) {
        return use_live_model ? live_chat(std::move(messages), kLiveReplyTokens, cancel, on_event)
                              : backend_chat(std::move(messages), cancel, on_event);
      };
      turn.play = [&](const std::vector<std::uint8_t>& wav, const core::CancellationToken& cancel) {
        if (vcfg.voice_barge_in && !barge_monitor_.is_running()) {
          (void)barge_monitor_.start(
              microphone_, speech_detector(), std::max(vcfg.vad_threshold * 1.8, 0.03),
              [this] { return audio_level_.load(std::memory_order_relaxed); },
              [this](std::uint64_t position) {
                barge_position_.store(position);
                barge_in();
              });
        }
        (void)player_.play_wav(
            wav, cancel, [&](float rms) { audio_level_.store(rms, std::memory_order_relaxed); });
      };
      if (vcfg.auto_start_sidecar && uses_local_tts) {
        turn.recover_speech = [&](const core::CancellationToken& cancel) {
          win32::VoiceSidecarOptions retry;
          retry.base_url = vcfg.tts_base_url;
          retry.python_path = vcfg.python_path;
          if (uses_local_stt)
            retry.preload_stt = vcfg.stt_model;
          return sidecar_.ensure_running(retry, cancel, {}).is_ok();
        };
      }
      turn.on_stage = [this, self](win32::VoiceTurnStage stage) {
        if (stage == win32::VoiceTurnStage::Speaking)
          update_ui_state(VoiceBarState::Speaking, "Đang nói...");
        else if (self->gate.is_open())
          update_ui_state(VoiceBarState::Thinking, "Đang nghĩ...");
      };
      self->worker = std::thread([self, turn = std::move(turn), samples = std::move(samples)] {
        self->result = win32::run_voice_turn(turn, samples, 16000, self->gate, self->cancel);
      });
    };

    // --- Listen ---
    update_ui_state(VoiceBarState::Listening, mic_muted_.load() ? kMicMutedText : listening_text);
    win32::VadOptions vad;
    vad.detector = speech_detector();
    if (const auto position = barge_position_.exchange(0); position > 0)
      vad.start_at = position - std::min(position, kBargeInLookback);
    vad.silence_ms = vcfg.vad_silence_ms;
    vad.energy_threshold = vcfg.vad_threshold;
    if (use_live_model) {
      vad.pause_ms = core::kLivePauseMs;
      vad.on_pause = [&](const std::vector<std::int16_t>& samples) { begin_attempt(samples); };
      vad.on_resume = [&] {
        if (attempt) {
          attempt->cancel.cancel();
          abandoned.push_back(std::move(attempt));
        }
      };
    }

    bool mic_stuck = false;
    auto rec = recorder_.record_utterance(
        microphone_, vad, turn_cancel,
        [&](float rms) {
          audio_level_.store(rms, std::memory_order_relaxed);
          check_mute();
          if (!mic_stuck && is_mic_stuck(rms)) {
            mic_stuck = true;
            turn_cancel.cancel(); // the recording has to be closed first
          }
        },
        [&] {
          frame = screen_.latest();
          if (screen_.active() &&
              (!screen_view.valid() || GetTickCount64() - screen_read_at > kScreenTextFreshMs)) {
            if (screen_view.valid())
              outdated_views.push_back(screen_view);
            screen_read_at = GetTickCount64();
            screen_view = std::async(std::launch::async, [] {
                            auto seen = win32::read_screen_text();
                            return ScreenView{core::voice::screen_note(seen.window, seen.text),
                                              std::move(seen.accessible), seen.text_is_accessible};
                          }).share();
          }
          if (!use_live_model)
            return;
          // While the user is still talking, wake the GPU and let the model take in the previous
          // turn and the screen, so that only the new words are left to read.
          prefill = std::make_unique<Attempt>();
          Attempt* self = prefill.get();
          turn_cancel.on_cancel([cancel = self->cancel] { cancel.cancel(); });
          self->worker = std::thread([&, self, view = screen_view] {
            auto messages = history;
            messages.push_back(screen_message(note_of(view), {}, frame));
            (void)live_chat(std::move(messages), 1, self->cancel, {});
          });
        });

    audio_level_.store(0.0f, std::memory_order_relaxed);
    if (session_cancel.is_cancelled())
      break;
    if (const auto holes = microphone_.take_dropouts(); holes > 0)
      log.write("the microphone lost audio " + std::to_string(holes) + " times");
    if (mic_stuck) {
      microphone_.stop();
      stuck_signs = 0;
      ++stream_restarts;
      log.write(win32::restart_microphone_stream() ? "restarted the stuck microphone stream"
                                                   : "the microphone stream is stuck");
      continue;
    }
    if (turn_cancel.is_cancelled())
      continue;
    if (!rec) {
      recover_from(rec.error());
      continue;
    }
    if (!rec.value().speech_detected || rec.value().samples.empty()) {
      if (mic_muted_.load())
        continue;
      log.write(rec.value().has_signal ? "no speech" : "no signal from the microphone");
      if (!rec.value().has_signal)
        recover_from("Mic không có tín hiệu");
      continue;
    }

    // --- Answer ---
    log.write("heard " + std::to_string(rec.value().samples.size() / 16) + " ms");
    if (!attempt)
      begin_attempt(std::move(rec.value().samples));
    update_ui_state(VoiceBarState::Thinking, "Đang nghĩ...");
    attempt->gate.open();
    attempt->worker.join();
    // Discarded work may still be reading `history`, which is about to change.
    abandoned.clear();
    prefill.reset();
    barge_monitor_.stop();
    audio_level_.store(0.0f, std::memory_order_relaxed);

    {
      std::lock_guard lock(turn_mutex_);
      turn_cancel_ = core::CancellationToken{};
    }
    if (session_cancel.is_cancelled())
      break;
    if (turn_cancel.is_cancelled()) {
      // Cut short while speaking: "no, I meant the other one" needs to know what was said.
      if (attempt->result.played_audio && !attempt->result.reply.empty())
        remember(*attempt);
      log.write("interrupted");
      continue;
    }

    const auto& result = attempt->result;
    if (!result.error.empty()) {
      recover_from(result.error);
      continue;
    }
    failures = 0;
    if (result.user_text.empty()) {
      log.write("nothing intelligible");
      continue;
    }
    language = result.language;
    log.write(std::string("answered in ") +
              (language == core::SpeechLanguage::English ? "English" : "Vietnamese"));

    // Brief cancellable cooldown so that the echo of the reply's tail does not trigger the VAD.
    for (int i = 0; result.played_audio && i < 10 && !session_cancel.is_cancelled() &&
                    !paused_.load(std::memory_order_acquire);
         ++i) {
      Sleep(25);
    }

    remember(*attempt);
  }
  barge_monitor_.stop(); // it uses what is about to go out of scope
  microphone_.stop();
}

RECT VoiceBar::mic_button_rect() const {
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const int h = rc.bottom - rc.top;
  const int btn = static_cast<int>(30 * scale_factor_);
  const int pad = static_cast<int>(12 * scale_factor_);
  const int gap = static_cast<int>(8 * scale_factor_);
  const int close_left = rc.right - pad - btn;
  const int left = close_left - gap - btn;
  const int top = (h - btn) / 2;
  return RECT{left, top, left + btn, top + btn};
}

RECT VoiceBar::screen_button_rect() const {
  RECT rc = mic_button_rect();
  const LONG step = (rc.right - rc.left) + static_cast<LONG>(8 * scale_factor_);
  OffsetRect(&rc, -step, 0);
  return rc;
}

RECT VoiceBar::close_button_rect() const {
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const int h = rc.bottom - rc.top;
  const int btn = static_cast<int>(30 * scale_factor_);
  const int pad = static_cast<int>(12 * scale_factor_);
  const int left = rc.right - pad - btn;
  const int top = (h - btn) / 2;
  return RECT{left, top, left + btn, top + btn};
}

VoiceBar::HitZone VoiceBar::hit_test_client(int x, int y) const {
  const POINT pt{x, y};
  const RECT close_rc = close_button_rect();
  if (PtInRect(&close_rc, pt))
    return HitZone::CloseButton;
  const RECT mic_rc = mic_button_rect();
  if (PtInRect(&mic_rc, pt))
    return HitZone::MicButton;
  const RECT screen_rc = screen_button_rect();
  if (PtInRect(&screen_rc, pt))
    return HitZone::ScreenButton;
  return HitZone::Body;
}

void VoiceBar::paint(HDC hdc) {
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;
  if (w <= 0 || h <= 0)
    return;

  HDC mem = CreateCompatibleDC(hdc);
  HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
  HGDIOBJ old_bmp = SelectObject(mem, bmp);

  {
    Gdiplus::Graphics g(mem);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

    // Background pill fill + subtle border.
    Gdiplus::SolidBrush bg_brush(to_gdip(theme_.background));
    g.FillRectangle(&bg_brush, 0, 0, w, h);

    Gdiplus::GraphicsPath border_path;
    add_rounded_rect_path(border_path, 1.0f, 1.0f, static_cast<float>(w - 2),
                          static_cast<float>(h - 2), static_cast<float>(h) / 2.0f - 1.0f);
    const COLORREF border_col =
        (state_ == VoiceBarState::Listening || state_ == VoiceBarState::Speaking)
            ? theme_.accent
            : (state_ == VoiceBarState::Error ? theme_.error_text : theme_.border);
    Gdiplus::Pen border_pen(to_gdip(border_col, 210), 1.5f);
    g.DrawPath(&border_pen, &border_path);

    // Live audio waveform bars (11 bars on the left).
    constexpr int kBars = 11;
    const float bar_w = static_cast<float>(3.2 * scale_factor_);
    const float bar_gap = static_cast<float>(4.5 * scale_factor_);
    const float wave_left = static_cast<float>(18.0 * scale_factor_);
    const float center_y = static_cast<float>(h) * 0.5f;
    const float max_bar_h = static_cast<float>(h) * 0.56f;
    const float min_bar_h = static_cast<float>(4.0 * scale_factor_);

    const COLORREF wave_col =
        (state_ == VoiceBarState::Error)    ? theme_.error_text
        : (state_ == VoiceBarState::Paused) ? theme_.muted_text
        : (state_ == VoiceBarState::Thinking || state_ == VoiceBarState::Connecting)
            ? theme_.muted_text
            : theme_.accent;
    Gdiplus::SolidBrush bar_brush(to_gdip(wave_col));

    for (int i = 0; i < kBars; ++i) {
      const float bh = std::clamp(bar_heights_[i], min_bar_h, max_bar_h);
      const float bx = wave_left + static_cast<float>(i) * (bar_w + bar_gap);
      const float by = center_y - bh * 0.5f;
      Gdiplus::GraphicsPath bp;
      add_rounded_rect_path(bp, bx, by, bar_w, bh, bar_w * 0.5f);
      g.FillPath(&bar_brush, &bp);
    }

    // Mic / Barge-in circular button.
    auto draw_circle_btn = [&](const RECT& brc, bool hover, bool active_accent) {
      const COLORREF fill =
          active_accent ? theme_.accent : (hover ? theme_.border : theme_.surface);
      Gdiplus::SolidBrush fill_brush(to_gdip(fill));
      g.FillEllipse(&fill_brush, static_cast<INT>(brc.left), static_cast<INT>(brc.top),
                    static_cast<INT>(brc.right - brc.left), static_cast<INT>(brc.bottom - brc.top));
    };

    const RECT mic_rc = mic_button_rect();
    const bool mic_accent =
        (state_ == VoiceBarState::Listening || state_ == VoiceBarState::Speaking);
    draw_circle_btn(mic_rc, hovered_ == HitZone::MicButton, mic_accent);
    {
      const COLORREF icon_col = mic_accent ? theme_.accent_text : theme_.foreground;
      Gdiplus::Pen pen(to_gdip(icon_col), static_cast<float>(1.6 * scale_factor_));
      const float cx = (mic_rc.left + mic_rc.right) * 0.5f;
      const float cy = (mic_rc.top + mic_rc.bottom) * 0.5f;
      const float s = static_cast<float>(scale_factor_);

      if (state_ == VoiceBarState::Speaking || state_ == VoiceBarState::Thinking) {
        // Stop / interrupt square icon.
        Gdiplus::SolidBrush sq(to_gdip(icon_col));
        const float sz = 9.0f * s;
        g.FillRectangle(&sq, cx - sz * 0.5f, cy - sz * 0.5f, sz, sz);
      } else {
        // Minimal mic capsule icon.
        Gdiplus::GraphicsPath cap;
        add_rounded_rect_path(cap, cx - 3.0f * s, cy - 6.5f * s, 6.0f * s, 9.0f * s, 3.0f * s);
        g.DrawPath(&pen, &cap);
        g.DrawArc(&pen, cx - 5.5f * s, cy - 3.5f * s, 11.0f * s, 8.5f * s, 0.0f, 180.0f);
        g.DrawLine(&pen, cx, cy + 5.0f * s, cx, cy + 7.5f * s);
        if (state_ == VoiceBarState::Paused) {
          g.DrawLine(&pen, cx - 6.0f * s, cy - 6.0f * s, cx + 6.0f * s, cy + 6.0f * s);
        }
      }
    }

    // Screen-share button: a small monitor, filled in the error colour while frames are being sent.
    const RECT screen_rc = screen_button_rect();
    {
      const bool sharing = screen_.active();
      const COLORREF fill =
          sharing ? theme_.error_text
                  : (hovered_ == HitZone::ScreenButton ? theme_.border : theme_.surface);
      Gdiplus::SolidBrush fill_brush(to_gdip(fill));
      g.FillEllipse(&fill_brush, static_cast<INT>(screen_rc.left), static_cast<INT>(screen_rc.top),
                    static_cast<INT>(screen_rc.right - screen_rc.left),
                    static_cast<INT>(screen_rc.bottom - screen_rc.top));
      Gdiplus::Pen pen(to_gdip(sharing ? theme_.background : theme_.foreground),
                       static_cast<float>(1.6 * scale_factor_));
      const float cx = (screen_rc.left + screen_rc.right) * 0.5f;
      const float cy = (screen_rc.top + screen_rc.bottom) * 0.5f;
      const float s = static_cast<float>(scale_factor_);
      g.DrawRectangle(&pen, cx - 6.5f * s, cy - 5.5f * s, 13.0f * s, 8.5f * s);
      g.DrawLine(&pen, cx - 3.5f * s, cy + 6.0f * s, cx + 3.5f * s, cy + 6.0f * s);
    }

    // Close (x) circular button.
    const RECT close_rc = close_button_rect();
    draw_circle_btn(close_rc, hovered_ == HitZone::CloseButton, false);
    {
      Gdiplus::Pen pen(to_gdip(theme_.foreground), static_cast<float>(1.6 * scale_factor_));
      const float cx = (close_rc.left + close_rc.right) * 0.5f;
      const float cy = (close_rc.top + close_rc.bottom) * 0.5f;
      const float d = static_cast<float>(4.5 * scale_factor_);
      g.DrawLine(&pen, cx - d, cy - d, cx + d, cy + d);
      g.DrawLine(&pen, cx + d, cy - d, cx - d, cy + d);
    }
  }

  // Draw crisp single-line status label using Win32 GDI font.
  const RECT leftmost_rc = screen_button_rect();
  RECT text_rc{};
  text_rc.left = static_cast<LONG>(112 * scale_factor_);
  text_rc.top = 0;
  text_rc.right = leftmost_rc.left - static_cast<LONG>(8 * scale_factor_);
  text_rc.bottom = h;

  SetBkMode(mem, TRANSPARENT);
  SetTextColor(mem, state_ == VoiceBarState::Error ? theme_.error_text : theme_.foreground);
  HGDIOBJ old_font = SelectObject(mem, theme_.ui_font);
  const std::wstring wstatus = win32::utf8_to_wide(status_text_);
  DrawTextW(mem, wstatus.c_str(), -1, &text_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  SelectObject(mem, old_font);

  BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
  SelectObject(mem, old_bmp);
  DeleteObject(bmp);
  DeleteDC(mem);
}

LRESULT CALLBACK VoiceBar::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    return TRUE;
  }
  auto* self = reinterpret_cast<VoiceBar*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!self)
    return DefWindowProcW(hwnd, msg, wp, lp);
  return self->handle_message(msg, wp, lp);
}

LRESULT VoiceBar::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case kMsgVoiceState: {
    auto* payload = reinterpret_cast<StateUpdatePayload*>(lp);
    if (payload) {
      state_ = payload->state;
      status_text_ = std::move(payload->text);
      delete payload;
      InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return 0;
  }
  case kMsgVoiceClose:
    close_and_reset();
    return 0;
  case WM_TIMER:
    if (wp == kAnimTimerId) {
      ++anim_tick_;
      const bool reduced =
          (settings_.config.appearance.reduce_motion == core::MotionPreference::On);
      const float lvl = std::clamp(audio_level_.load(std::memory_order_relaxed) * 6.5f, 0.0f, 1.0f);
      const float min_h = static_cast<float>(4.0 * scale_factor_);
      const float max_h = static_cast<float>(kBaseHeight * 0.56 * scale_factor_);

      for (int i = 0; i < 11; ++i) {
        const float dist = std::abs(static_cast<float>(i) - 5.0f) / 5.0f;
        const float envelope = 1.0f - 0.55f * dist * dist;
        float target = min_h;
        if (state_ == VoiceBarState::Listening || state_ == VoiceBarState::Speaking) {
          const float phase =
              reduced ? 0.85f
                      : (0.65f + 0.35f * std::sin(static_cast<float>(anim_tick_) * 0.28f +
                                                  static_cast<float>(i) * 0.7f));
          const float floor_v = (state_ == VoiceBarState::Listening) ? 0.14f : 0.18f;
          target = min_h + (max_h - min_h) * std::max(floor_v, lvl) * envelope * phase;
        } else if (state_ == VoiceBarState::Thinking || state_ == VoiceBarState::Connecting) {
          const float pulse =
              reduced
                  ? 0.3f
                  : (0.2f + 0.22f * (0.5f + 0.5f * std::sin(static_cast<float>(anim_tick_) * 0.16f -
                                                            static_cast<float>(i) * 0.45f)));
          target = min_h + (max_h - min_h) * pulse * envelope;
        }
        bar_heights_[i] = bar_heights_[i] * 0.62f + target * 0.38f;
      }
      InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    break;
  case WM_PAINT: {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd_, &ps);
    paint(hdc);
    EndPaint(hwnd_, &ps);
    return 0;
  }
  case WM_ERASEBKGND:
    return 1;
  case WM_MOUSEMOVE: {
    const HitZone hz = hit_test_client(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
    if (hz != hovered_) {
      hovered_ = hz;
      InvalidateRect(hwnd_, nullptr, FALSE);
    }
    TRACKMOUSEEVENT tme{};
    tme.cbSize = sizeof(tme);
    tme.dwFlags = TME_LEAVE;
    tme.hwndTrack = hwnd_;
    TrackMouseEvent(&tme);
    return 0;
  }
  case WM_MOUSELEAVE:
    if (hovered_ != HitZone::None) {
      hovered_ = HitZone::None;
      InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return 0;
  case WM_LBUTTONDOWN: {
    const HitZone hz = hit_test_client(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
    if (hz == HitZone::CloseButton) {
      close_and_reset();
      return 0;
    }
    if (hz == HitZone::ScreenButton) {
      toggle_screen_share();
      return 0;
    }
    if (hz == HitZone::MicButton) {
      if (state_ == VoiceBarState::Listening && mic_muted_.load()) {
        (void)win32::unmute_default_microphone();
        return 0;
      }
      if (state_ == VoiceBarState::Listening) {
        paused_.store(true, std::memory_order_release);
        core::CancellationToken tc;
        {
          std::lock_guard lock(turn_mutex_);
          tc = turn_cancel_;
        }
        tc.cancel();
        update_ui_state(VoiceBarState::Paused, "Tạm dừng");
      } else {
        open_or_barge_in();
      }
      return 0;
    }
    // Drag the floating pill anywhere along its body.
    drag_override_ = true;
    ReleaseCapture();
    SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    return 0;
  }
  case WM_KEYDOWN:
    if (wp == VK_ESCAPE) {
      close_and_reset();
      return 0;
    }
    if (wp == 'S') {
      toggle_screen_share();
      return 0;
    }
    if (wp == VK_SPACE) {
      open_or_barge_in();
      return 0;
    }
    break;
  case WM_CLOSE:
    close_and_reset();
    return 0;
  default:
    break;
  }
  return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace templlm::ui
