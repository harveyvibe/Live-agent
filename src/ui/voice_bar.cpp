#include "ui/voice_bar.hpp"

#include "core/skills.hpp"
#include "core/utf8.hpp"
#include "core/voice.hpp"

#include "win32/credentials.hpp"
#include "win32/ollama_provider.hpp"
#include "win32/openai_provider.hpp"
#include "win32/winhttp_client.hpp"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <objidl.h>
#include <windowsx.h>

// Must be included after <objidl.h> when WIN32_LEAN_AND_MEAN is defined.
#include <gdiplus.h>

namespace snippet::ui {
namespace {

constexpr const wchar_t* kVoiceBarClass = L"TempLLMVoiceBarClass";
constexpr UINT_PTR kAnimTimerId = 1;
constexpr UINT kAnimIntervalMs = 33;
constexpr int kBaseWidth = 340;
constexpr int kBaseHeight = 56;
constexpr std::size_t kMaxIncognitoMessages = 25; // system + 12 turns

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

template <typename T> class BoundedQueue {
public:
  explicit BoundedQueue(std::size_t capacity = 32) : capacity_(capacity) {}

  void push(T item) {
    std::unique_lock lock(mutex_);
    cv_not_full_.wait(lock, [&]() { return closed_ || items_.size() < capacity_; });
    if (closed_)
      return;
    items_.push_back(std::move(item));
    cv_not_empty_.notify_one();
  }

  bool pop(T& out) {
    std::unique_lock lock(mutex_);
    cv_not_empty_.wait(lock, [&]() { return closed_ || !items_.empty(); });
    if (items_.empty())
      return false;
    out = std::move(items_.front());
    items_.pop_front();
    cv_not_full_.notify_one();
    return true;
  }

  void close(bool clear_pending = false) {
    {
      std::lock_guard lock(mutex_);
      closed_ = true;
      if (clear_pending)
        items_.clear();
    }
    cv_not_empty_.notify_all();
    cv_not_full_.notify_all();
  }

private:
  std::size_t capacity_;
  std::mutex mutex_;
  std::condition_variable cv_not_empty_;
  std::condition_variable cv_not_full_;
  std::deque<T> items_;
  bool closed_ = false;
};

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
                          L"TempLLM Voice", WS_POPUP, 0, 0, w, h, nullptr, nullptr,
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

void VoiceBar::close_and_reset() {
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
  const auto& vcfg = cfg.voice;

  if (!snap.effective_model.has_value()) {
    update_ui_state(VoiceBarState::Error, "Chưa chọn model trong Settings");
    return;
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
      update_ui_state(VoiceBarState::Error, ready.error());
      return;
    }
  }

  // 2. Discover optional skills (0 tokens if folder is empty).
  const std::filesystem::path skills_root = resolve_skills_root(vcfg);
  const auto discovered_skills = core::skills::discover_skills(skills_root);
  const std::string skills_catalog = core::skills::format_skills_catalog(discovered_skills);

  // 3. Prepare voice LLM provider (dedicated incognito Antigravity voice instance or Ollama).
  std::shared_ptr<win32::AntigravityProvider> antigravity;
  if (cfg.backend == core::Backend::Antigravity) {
    std::lock_guard lock(backend_mutex_);
    if (!voice_antigravity_) {
      voice_antigravity_ =
          std::make_shared<win32::AntigravityProvider>(win32::discover_antigravity_voice(
              cfg.antigravity_dir, vcfg.voice_web_search, skills_root, vcfg.custom_system_prompt));
    }
    antigravity = voice_antigravity_;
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

  std::optional<std::string> voice_api_key;
  if (auto key_res = win32::read_voice_api_key(); key_res && key_res.value().has_value()) {
    voice_api_key = *key_res.value();
  }

  win32::WinHttpClient http;
  std::vector<core::ChatMessage> history;

  // 4. Hands-free continuous conversation loop (incognito RAM-only history).
  while (!session_cancel.is_cancelled()) {
    if (paused_.load(std::memory_order_acquire)) {
      audio_level_.store(0.0f, std::memory_order_relaxed);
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

    // --- Stage A: Listen with VAD ---
    update_ui_state(VoiceBarState::Listening, "Đang nghe...");
    win32::VadOptions vad;
    vad.sample_rate = 16000;
    vad.silence_ms = vcfg.vad_silence_ms;
    vad.energy_threshold = vcfg.vad_threshold;

    auto rec = recorder_.record_utterance(
        vad, turn_cancel, [&](float rms) { audio_level_.store(rms, std::memory_order_relaxed); },
        {});

    audio_level_.store(0.0f, std::memory_order_relaxed);
    if (session_cancel.is_cancelled())
      break;
    if (turn_cancel.is_cancelled())
      continue;
    if (!rec) {
      update_ui_state(VoiceBarState::Error, rec.error());
      paused_.store(true, std::memory_order_release);
      continue;
    }
    if (!rec.value().speech_detected || rec.value().samples.empty()) {
      continue;
    }

    // --- Stage B: Transcribe speech (STT) ---
    update_ui_state(VoiceBarState::Thinking, "Đang nghe hiểu...");
    const auto wav_bytes =
        core::voice::encode_wav_pcm16(rec.value().samples, rec.value().sample_rate, 1);
    auto stt = core::voice::transcribe_audio(http, vcfg, wav_bytes, voice_api_key, turn_cancel);
    if (session_cancel.is_cancelled())
      break;
    if (turn_cancel.is_cancelled())
      continue;
    if (!stt) {
      update_ui_state(VoiceBarState::Error, stt.error());
      paused_.store(true, std::memory_order_release);
      continue;
    }
    const std::string user_text = std::string(core::utf8::trim_ascii(stt.value()));
    if (user_text.empty()) {
      continue;
    }

    // --- Stage C: Build ultra-lean incognito prompt ---
    std::vector<core::ChatMessage> turn_messages;
    if (history.empty()) {
      auto built = core::build_voice_prompt(user_text, vcfg.custom_system_prompt, skills_catalog);
      if (!built)
        continue;
      turn_messages = std::move(built.value());
    } else {
      turn_messages = history;
      core::ChatMessage next_user;
      next_user.role = core::ChatRole::User;
      next_user.content = user_text;
      turn_messages.push_back(std::move(next_user));
    }

    // --- Stage D: Stream LLM + Pipelined sentence-by-sentence TTS ---
    update_ui_state(VoiceBarState::Thinking, "Đang nghĩ...");

    auto sentence_queue = std::make_shared<BoundedQueue<std::string>>(16);
    auto audio_queue = std::make_shared<BoundedQueue<std::vector<std::uint8_t>>>(3);
    std::mutex tts_err_mutex;
    std::string tts_error;
    std::atomic<bool> played_any_audio{false};

    turn_cancel.on_cancel([this, sentence_queue, audio_queue]() {
      sentence_queue->close(true);
      audio_queue->close(true);
      barge_monitor_.stop();
      player_.stop();
    });

    // TTS synthesis worker (synthesizes sentence N+1 while N plays).
    std::thread synth_thread([&]() {
      win32::WinHttpClient tts_http;
      std::string sentence;
      while (!turn_cancel.is_cancelled() && sentence_queue->pop(sentence)) {
        auto synth =
            core::voice::synthesize_speech(tts_http, vcfg, sentence, voice_api_key, turn_cancel);
        if (turn_cancel.is_cancelled())
          break;
        // If local sidecar exited mid-session, restart it once and retry this chunk transparently.
        if (!synth && vcfg.auto_start_sidecar && uses_local_tts && !session_cancel.is_cancelled()) {
          win32::VoiceSidecarOptions retry_opts;
          retry_opts.base_url = vcfg.tts_base_url;
          retry_opts.python_path = vcfg.python_path;
          if (uses_local_stt)
            retry_opts.preload_stt = vcfg.stt_model;
          if (sidecar_.ensure_running(retry_opts, turn_cancel, {})) {
            synth = core::voice::synthesize_speech(tts_http, vcfg, sentence, voice_api_key,
                                                   turn_cancel);
          }
        }
        if (turn_cancel.is_cancelled())
          break;
        if (!synth) {
          std::lock_guard lock(tts_err_mutex);
          if (tts_error.empty())
            tts_error = synth.error();
          continue;
        }
        if (!synth.value().empty()) {
          audio_queue->push(std::move(synth.value()));
        }
      }
      audio_queue->close(false);
    });

    // Audio playback worker.
    std::thread play_thread([&]() {
      std::vector<std::uint8_t> wav;
      bool barge_started = false;
      while (!turn_cancel.is_cancelled() && audio_queue->pop(wav)) {
        if (wav.size() <= 44) {
          continue; // Header-only silent WAV (e.g. skipped unpronounceable chunk).
        }
        played_any_audio.store(true, std::memory_order_release);
        update_ui_state(VoiceBarState::Speaking, "Đang nói...");
        if (vcfg.voice_barge_in && !barge_started) {
          barge_started = true;
          (void)barge_monitor_.start(std::max(vcfg.vad_threshold * 1.8, 0.03),
                                     [this]() { barge_in(); });
        }
        (void)player_.play_wav(wav, turn_cancel, [&](float rms) {
          audio_level_.store(rms, std::memory_order_relaxed);
        });
        audio_level_.store(0.0f, std::memory_order_relaxed);
      }
      barge_monitor_.stop();
    });

    core::voice::SentenceChunker chunker;
    auto on_llm_event = [&](const core::GenerationEvent& ev) {
      if (turn_cancel.is_cancelled())
        return;
      if (ev.kind == core::GenerationEventKind::Reset) {
        chunker.reset();
        return;
      }
      auto sentences = chunker.push(ev.text);
      for (auto& s : sentences) {
        sentence_queue->push(std::move(s));
      }
    };

    core::GenerationRequest gen_req;
    gen_req.model = *snap.effective_model;
    gen_req.messages = turn_messages;
    gen_req.thinking = false; // Fast natural voice response; no slow thinking blocks.

    core::Result<core::ChatMessage, core::ProviderError> llm_res =
        core::Result<core::ChatMessage, core::ProviderError>::err(
            core::ProviderError::request_failed("No LLM backend."));

    if (antigravity) {
      llm_res = antigravity->stream_chat(gen_req, turn_cancel, on_llm_event, {});
    } else {
      std::optional<win32::OllamaProvider> ollama_prov;
      std::optional<win32::OpenAiProvider> openai_prov;
      core::LlmProvider* http_prov = nullptr;
      if (cfg.backend == core::Backend::OpenAI) {
        std::optional<std::string> openai_key;
        if (auto k = win32::read_openai_api_key(); k && k.value().has_value()) {
          openai_key = *k.value();
        }
        auto prov = win32::OpenAiProvider::create(http, cfg.openai_base_url, openai_key);
        if (!prov) {
          llm_res = core::Result<core::ChatMessage, core::ProviderError>::err(prov.error());
        } else {
          openai_prov.emplace(std::move(prov.value()));
          http_prov = &*openai_prov;
        }
      } else {
        auto prov = win32::OllamaProvider::create(http, cfg.ollama_base_url);
        if (!prov) {
          llm_res = core::Result<core::ChatMessage, core::ProviderError>::err(prov.error());
        } else {
          ollama_prov.emplace(std::move(prov.value()));
          http_prov = &*ollama_prov;
        }
      }

      if (http_prov != nullptr) {
        std::vector<nlohmann::json> tools;
        if (!discovered_skills.empty()) {
          tools.push_back(read_skill_tool_definition());
        }
        llm_res = http_prov->stream_chat(gen_req, turn_cancel, on_llm_event, tools);
        // Handle on-demand read_skill tool call for HTTP backends (read-only, max 2 skill reads).
        for (int step = 0; step < 2 && llm_res && !llm_res.value().tool_calls.empty() &&
                           !turn_cancel.is_cancelled();
             ++step) {
          gen_req.messages.push_back(llm_res.value());
          for (const auto& call : llm_res.value().tool_calls) {
            core::ChatMessage tool_msg;
            tool_msg.role = core::ChatRole::Tool;
            tool_msg.tool_name = call.function.name;
            if (call.function.name == "read_skill" && call.function.arguments.is_object() &&
                call.function.arguments.contains("name") &&
                call.function.arguments.at("name").is_string()) {
              const std::string skill_name = call.function.arguments.at("name").get<std::string>();
              auto content = core::skills::read_skill_content(skills_root, skill_name);
              tool_msg.content = content ? content.value() : ("Error: " + content.error());
            } else {
              tool_msg.content = "Error: only read_skill is permitted in voice chat.";
            }
            gen_req.messages.push_back(std::move(tool_msg));
          }
          chunker.reset();
          llm_res = http_prov->stream_chat(gen_req, turn_cancel, on_llm_event, tools);
        }
      }
    }

    if (llm_res && !turn_cancel.is_cancelled()) {
      if (auto tail = chunker.flush(); tail.has_value()) {
        sentence_queue->push(std::move(*tail));
      }
    }
    sentence_queue->close(turn_cancel.is_cancelled());

    if (synth_thread.joinable())
      synth_thread.join();
    if (play_thread.joinable())
      play_thread.join();

    {
      std::lock_guard lock(turn_mutex_);
      turn_cancel_ = core::CancellationToken{};
    }

    audio_level_.store(0.0f, std::memory_order_relaxed);
    if (session_cancel.is_cancelled())
      break;
    if (turn_cancel.is_cancelled())
      continue;

    if (!llm_res) {
      update_ui_state(VoiceBarState::Error, llm_res.error().user_message());
      paused_.store(true, std::memory_order_release);
      continue;
    }

    std::string tts_err_copy;
    {
      std::lock_guard lock(tts_err_mutex);
      tts_err_copy = tts_error;
    }
    if (!tts_err_copy.empty() && !played_any_audio.load(std::memory_order_acquire)) {
      update_ui_state(VoiceBarState::Error, tts_err_copy);
      paused_.store(true, std::memory_order_release);
      continue;
    }

    // Brief cancellable cooldown after speaker playback so tail echo does not re-trigger VAD.
    if (played_any_audio.load(std::memory_order_acquire)) {
      for (int i = 0;
           i < 10 && !session_cancel.is_cancelled() && !paused_.load(std::memory_order_acquire);
           ++i) {
        Sleep(25);
      }
    }

    // Commit turn to bounded in-RAM incognito history.
    history = std::move(turn_messages);
    core::ChatMessage reply_msg;
    reply_msg.role = core::ChatRole::Assistant;
    reply_msg.content = llm_res.value().content;
    history.push_back(std::move(reply_msg));
    while (history.size() > kMaxIncognitoMessages && history.size() > 3) {
      history.erase(history.begin() + 1, history.begin() + 3);
    }
  }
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
  const RECT mic_rc = mic_button_rect();
  RECT text_rc{};
  text_rc.left = static_cast<LONG>(112 * scale_factor_);
  text_rc.top = 0;
  text_rc.right = mic_rc.left - static_cast<LONG>(8 * scale_factor_);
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
    if (hz == HitZone::MicButton) {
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

} // namespace snippet::ui
