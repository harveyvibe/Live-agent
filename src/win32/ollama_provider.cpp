#include "win32/ollama_provider.hpp"

#include "core/utf8.hpp"

#include "win32/winhttp_client.hpp"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <windows.h>

namespace templlm::win32 {
namespace {

// Ollama answers only after it has probed the GPUs, which took 12 to 40 s on a 4 GB laptop.
constexpr unsigned kServerStartMs = 90000;
// Model lists are read on the UI thread, so they give up sooner.
constexpr unsigned kListModelsStartMs = 10000;

// Probing Vulkan as well doubles Ollama's start time and finds nothing CUDA does not already offer.
void skip_vulkan_probe_on_nvidia() {
  if (GetEnvironmentVariableW(L"OLLAMA_VULKAN", nullptr, 0))
    return;
  wchar_t path[MAX_PATH];
  const auto size = GetSystemDirectoryW(path, MAX_PATH);
  if (!size || size >= MAX_PATH)
    return;
  const auto cuda = std::wstring(path) + L"\\nvcuda.dll";
  if (GetFileAttributesW(cuda.c_str()) != INVALID_FILE_ATTRIBUTES)
    SetEnvironmentVariableW(L"OLLAMA_VULKAN", L"0");
}

// Keep the original process handle so a separately started server is never stopped.
class LocalServer {
  using Clock = std::chrono::steady_clock;
  std::mutex mutex_;
  std::condition_variable changed_;
  HANDLE process_ = nullptr;
  bool ready_ = false; // process_ has answered a request
  unsigned active_ = 0;
  Clock::time_point deadline_{};
  bool exiting_ = false;
  std::thread worker_;

  static bool models_empty() {
    WinHttpClient http;
    core::HttpRequest request;
    request.url = "http://127.0.0.1:11434/api/ps";
    request.connect_timeout_ms = 500;
    request.timeout_ms = 1000;
    request.disable_proxy = true;
    auto response = http.send(request, {});
    if (!response || response.value().status_code != 200)
      return false;
    const auto doc = nlohmann::json::parse(response.value().body, nullptr, false);
    return doc.contains("models") && doc["models"].is_array() && doc["models"].empty();
  }

  void monitor() {
    std::unique_lock lock(mutex_);
    while (!exiting_) {
      if (!process_ || active_) {
        changed_.wait(lock);
        continue;
      }
      if (Clock::now() < deadline_) {
        const auto until = deadline_;
        changed_.wait_until(lock, until);
        continue;
      }
      // Ollama may still be unloading weights, or another client may be using it.
      if (WaitForSingleObject(process_, 0) == WAIT_TIMEOUT) {
        if (!models_empty() || !TerminateProcess(process_, 0)) {
          deadline_ = Clock::now() + std::chrono::seconds(2);
          continue;
        }
        WaitForSingleObject(process_, 2000);
      }
      CloseHandle(process_);
      process_ = nullptr;
    }
  }

public:
  ~LocalServer() {
    {
      std::lock_guard lock(mutex_);
      exiting_ = true;
      changed_.notify_one();
    }
    if (worker_.joinable())
      worker_.join();
    if (process_) {
      if (WaitForSingleObject(process_, 0) == WAIT_TIMEOUT && models_empty())
        TerminateProcess(process_, 0);
      CloseHandle(process_);
    }
  }

  void begin(core::HttpClient& http, const std::string& base, const core::CancellationToken& cancel,
             unsigned wait_ms);

  void finish() {
    std::lock_guard lock(mutex_);
    if (--active_ == 0) {
      deadline_ = Clock::now() + std::chrono::minutes(5);
      changed_.notify_one();
    }
  }
};

class LocalRequest {
  LocalServer* server_ = nullptr;

public:
  LocalRequest(core::HttpClient& http, const std::string& base,
               const core::CancellationToken& cancel, unsigned wait_ms = kServerStartMs) {
    if ((base != "http://localhost:11434" && base != "http://127.0.0.1:11434") ||
        !dynamic_cast<WinHttpClient*>(&http) || cancel.is_cancelled())
      return;
    static LocalServer server;
    server_ = &server;
    server_->begin(http, base, cancel, wait_ms);
  }
  LocalRequest(const LocalRequest&) = delete;
  LocalRequest& operator=(const LocalRequest&) = delete;
  ~LocalRequest() {
    if (server_)
      server_->finish();
  }
};

void LocalServer::begin(core::HttpClient& http, const std::string& base,
                        const core::CancellationToken& cancel, unsigned wait_ms) {
  core::HttpRequest probe;
  probe.method = "GET";
  probe.url = base + "/api/version";
  probe.connect_timeout_ms = 400;
  probe.timeout_ms = 1000;
  {
    std::lock_guard lock(mutex_);
    ++active_;
    if (process_ && WaitForSingleObject(process_, 0) != WAIT_TIMEOUT) {
      CloseHandle(process_);
      process_ = nullptr;
    }
    if (process_ && ready_)
      return;
    if (!process_) {
      auto response = http.send(probe, cancel);
      if (response ||
          (response.error().kind != core::HttpError::Kind::Unavailable &&
           response.error().kind != core::HttpError::Kind::Timeout) ||
          cancel.is_cancelled())
        return;

      wchar_t local[MAX_PATH];
      const auto size = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
      if (!size || size >= MAX_PATH)
        return;
      const auto exe = std::wstring(local) + L"\\Programs\\Ollama\\ollama.exe";
      auto command = L"\"" + exe + L"\" serve";
      STARTUPINFOW info{};
      info.cb = sizeof(info);
      PROCESS_INFORMATION process{};
      skip_vulkan_probe_on_nvidia();
      if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                          nullptr, local, &info, &process))
        return;
      CloseHandle(process.hThread);
      process_ = process.hProcess;
      ready_ = false;
      if (!worker_.joinable())
        worker_ = std::thread(&LocalServer::monitor, this);
    }
  }
  // Also reached when an earlier request started the server but gave up before it was ready.
  // The lock is not held here, so other requests can wait, or give up, on their own terms.
  const auto deadline = GetTickCount64() + wait_ms;
  while (!cancel.is_cancelled() && GetTickCount64() < deadline) {
    const bool answered = http.send(probe, cancel).is_ok();
    {
      std::lock_guard lock(mutex_);
      if (!process_ || WaitForSingleObject(process_, 0) != WAIT_TIMEOUT)
        return;
      if (answered) {
        ready_ = true;
        return;
      }
    }
    Sleep(150);
  }
}

core::ProviderError map_http_error(const core::HttpError& err) {
  if (err.kind == core::HttpError::Kind::Cancelled) {
    return core::ProviderError::cancelled();
  }
  if (err.kind == core::HttpError::Kind::Unavailable) {
    return core::ProviderError::unavailable(err.message);
  }
  return core::ProviderError::request_failed(err.message);
}

} // namespace

OllamaProvider::OllamaProvider(core::HttpClient& http, std::string base_url,
                               core::TimingTrace trace)
    : http_(http), base_url_(std::move(base_url)), trace_(std::move(trace)) {}

void OllamaProvider::start_local_server(const core::CancellationToken& cancellation) {
  LocalRequest activity(http_, base_url_, cancellation);
}

core::Result<OllamaProvider, core::ProviderError>
OllamaProvider::create(core::HttpClient& http, std::string_view base_url, core::TimingTrace trace) {
  auto norm = core::ollama::normalize_base_url(base_url);
  if (!norm) {
    return core::Result<OllamaProvider, core::ProviderError>::err(norm.error());
  }
  return core::Result<OllamaProvider, core::ProviderError>::ok(
      OllamaProvider(http, std::move(norm.value()), std::move(trace)));
}

std::string OllamaProvider::endpoint(std::string_view path) const {
  return base_url_ + "/api/" + std::string(path);
}

core::Result<nlohmann::json, core::ProviderError>
OllamaProvider::fetch_show_metadata(const std::string& model,
                                    const core::CancellationToken& cancellation) {
  core::HttpRequest req;
  req.method = "POST";
  req.url = endpoint("show");
  req.connect_timeout_ms = 2000;
  req.timeout_ms = 10000;
  req.body = nlohmann::json{{"model", model}}.dump();
  req.headers.emplace_back("Content-Type", "application/json");

  LocalRequest activity(http_, base_url_, cancellation);
  auto res = http_.send(req, cancellation);
  if (!res) {
    return core::Result<nlohmann::json, core::ProviderError>::err(map_http_error(res.error()));
  }
  if (res.value().status_code < 200 || res.value().status_code >= 300) {
    return core::Result<nlohmann::json, core::ProviderError>::err(
        core::ollama::map_http_status_error(res.value().status_code, res.value().body));
  }
  const auto doc = nlohmann::json::parse(res.value().body, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) {
    return core::Result<nlohmann::json, core::ProviderError>::err(
        core::ProviderError::invalid_response("Ollama returned unreadable model metadata."));
  }
  return core::Result<nlohmann::json, core::ProviderError>::ok(doc);
}

core::Result<std::vector<core::ModelInfo>, core::ProviderError> OllamaProvider::list_models() {
  core::HttpRequest req;
  req.method = "GET";
  req.url = endpoint("tags");
  req.connect_timeout_ms = 2000;
  req.timeout_ms = 5000;

  core::CancellationToken cancel;
  LocalRequest activity(http_, base_url_, cancel, kListModelsStartMs);
  auto res = http_.send(req, cancel);
  if (!res) {
    return core::Result<std::vector<core::ModelInfo>, core::ProviderError>::err(
        map_http_error(res.error()));
  }
  if (res.value().status_code < 200 || res.value().status_code >= 300) {
    return core::Result<std::vector<core::ModelInfo>, core::ProviderError>::err(
        core::ollama::map_http_status_error(res.value().status_code, res.value().body));
  }
  return core::ollama::parse_tags_response(res.value().body);
}

core::Result<std::optional<bool>, core::ProviderError>
OllamaProvider::supports_tools(const std::string& model,
                               const core::CancellationToken& cancellation) {
  auto meta = fetch_show_metadata(model, cancellation);
  if (!meta) {
    return core::Result<std::optional<bool>, core::ProviderError>::err(meta.error());
  }
  return core::Result<std::optional<bool>, core::ProviderError>::ok(
      core::ollama::detect_tool_support(meta.value()));
}

core::Result<bool, core::ProviderError>
OllamaProvider::supports_vision(const std::string& model,
                                const core::CancellationToken& cancellation) {
  auto meta = fetch_show_metadata(model, cancellation);
  if (!meta) {
    return core::Result<bool, core::ProviderError>::err(meta.error());
  }
  return core::Result<bool, core::ProviderError>::ok(
      core::ollama::detect_vision_support(meta.value()));
}

core::Result<void, core::ProviderError>
OllamaProvider::prepare_model(const std::string& model, const core::CancellationToken& cancellation,
                              const std::function<void(bool)>& on_loading) {
  if (cancellation.is_cancelled()) {
    return core::Result<void, core::ProviderError>::err(core::ProviderError::cancelled());
  }

  // Best-effort check against /api/ps.
  LocalRequest activity(http_, base_url_, cancellation);
  core::HttpRequest ps_req;
  ps_req.method = "GET";
  ps_req.url = endpoint("ps");
  ps_req.connect_timeout_ms = 1000;
  ps_req.timeout_ms = 1000;
  auto ps_res = http_.send(ps_req, cancellation);
  if (ps_res && ps_res.value().status_code >= 200 && ps_res.value().status_code < 300) {
    auto running = core::ollama::parse_tags_response(ps_res.value().body);
    if (running) {
      const std::string wanted = core::ollama::canonical_model_name(model);
      for (const auto& entry : running.value()) {
        if (core::ollama::canonical_model_name(entry.name) == wanted) {
          return core::Result<void, core::ProviderError>::ok();
        }
      }
    }
  } else if (!ps_res && ps_res.error().kind == core::HttpError::Kind::Cancelled) {
    return core::Result<void, core::ProviderError>::err(core::ProviderError::cancelled());
  } else {
    return core::Result<void, core::ProviderError>::ok();
  }

  if (on_loading)
    on_loading(true);
  core::HttpRequest load_req;
  load_req.method = "POST";
  load_req.url = endpoint("chat");
  load_req.connect_timeout_ms = 2000;
  load_req.timeout_ms = 300000;
  load_req.body = core::ollama::build_preload_request(model).dump();
  load_req.headers.emplace_back("Content-Type", "application/json");
  auto load_res = http_.send(load_req, cancellation);
  if (on_loading)
    on_loading(false);

  if (!load_res) {
    return core::Result<void, core::ProviderError>::err(map_http_error(load_res.error()));
  }
  if (load_res.value().status_code < 200 || load_res.value().status_code >= 300) {
    return core::Result<void, core::ProviderError>::err(
        core::ollama::map_http_status_error(load_res.value().status_code, load_res.value().body));
  }
  return core::Result<void, core::ProviderError>::ok();
}

core::Result<core::ChatMessage, core::ProviderError> OllamaProvider::stream_chat(
    const core::GenerationRequest& request, const core::CancellationToken& cancellation,
    const core::GenerationCallback& on_event, const std::vector<nlohmann::json>& tools) {
  auto span = trace_.span("answer_chat");
  LocalRequest activity(http_, base_url_, cancellation);
  core::HttpRequest req;
  req.method = "POST";
  req.url = endpoint("chat");
  req.connect_timeout_ms = 2000;
  req.timeout_ms = 300000;
  req.max_response_bytes = 32 * 1024 * 1024;
  req.body = core::ollama::build_chat_request(request, tools).dump();
  req.headers.emplace_back("Content-Type", "application/json");

  core::ChatMessage result_msg;
  result_msg.role = core::ChatRole::Assistant;
  std::string line_buf;
  std::optional<core::ProviderError> stream_error;
  std::string raw_err_body;
  bool saw_done = false;
  int http_status = 0;

  auto handle_line = [&](std::string_view line) -> bool {
    const std::string_view trimmed = core::utf8::trim_ascii(line);
    if (trimmed.empty())
      return true;

    auto chunk_res = core::ollama::parse_chat_chunk(trimmed);
    if (!chunk_res) {
      stream_error = chunk_res.error();
      return false;
    }
    const auto& ch = chunk_res.value();
    if (ch.error.has_value()) {
      stream_error = core::ProviderError::request_failed(*ch.error);
      return false;
    }
    if (!ch.thinking_delta.empty()) {
      if (!result_msg.thinking.has_value())
        result_msg.thinking = std::string{};
      result_msg.thinking->append(ch.thinking_delta);
    }
    if (!ch.content_delta.empty()) {
      result_msg.content.append(ch.content_delta);
      if (on_event) {
        on_event(core::GenerationEvent{core::GenerationEventKind::Delta, ch.content_delta});
      }
    }
    if (!ch.tool_calls.empty()) {
      for (const auto& tc : ch.tool_calls) {
        result_msg.tool_calls.push_back(tc);
      }
    }
    if (ch.done) {
      saw_done = true;
      trace_.ollama_metrics("answer", ch.raw);
      return false;
    }
    return true;
  };

  auto res = http_.send_stream(req, cancellation, [&](std::string_view chunk) -> bool {
    raw_err_body.append(chunk);
    if (raw_err_body.size() > 8192)
      raw_err_body.resize(8192);
    line_buf.append(chunk);
    while (true) {
      const std::size_t nl = line_buf.find('\n');
      if (nl == std::string::npos)
        break;
      const std::string line = line_buf.substr(0, nl);
      line_buf.erase(0, nl + 1);
      if (!handle_line(line))
        return false;
    }
    return true;
  });

  if (!res) {
    return core::Result<core::ChatMessage, core::ProviderError>::err(map_http_error(res.error()));
  }
  http_status = res.value().status_code;
  if (http_status < 200 || http_status >= 300) {
    return core::Result<core::ChatMessage, core::ProviderError>::err(
        core::ollama::map_http_status_error(http_status, raw_err_body));
  }
  if (!stream_error.has_value() && !saw_done && !core::utf8::trim_ascii(line_buf).empty()) {
    (void)handle_line(line_buf);
  }
  if (stream_error.has_value()) {
    return core::Result<core::ChatMessage, core::ProviderError>::err(*stream_error);
  }
  if (!saw_done) {
    return core::Result<core::ChatMessage, core::ProviderError>::err(
        core::ProviderError::invalid_response(
            "Ollama ended the response before marking it complete."));
  }

  span.finish();
  return core::Result<core::ChatMessage, core::ProviderError>::ok(std::move(result_msg));
}

core::Result<void, core::ProviderError>
OllamaProvider::stream_ocr(const std::string& model, const std::string& image_base64,
                           const core::OcrGenerationOptions& options,
                           const core::CancellationToken& cancellation,
                           const core::GenerationCallback& on_event) {
  auto span = trace_.span("ollama_ocr");
  LocalRequest activity(http_, base_url_, cancellation);
  core::HttpRequest req;
  req.method = "POST";
  req.url = endpoint("generate");
  req.connect_timeout_ms = 2000;
  req.timeout_ms = 300000;
  req.max_response_bytes = 16 * 1024 * 1024;
  req.body = core::ollama::build_generate_ocr_request(model, image_base64, options).dump();
  req.headers.emplace_back("Content-Type", "application/json");

  core::ollama::OcrOutputGuard guard;
  std::string line_buf;
  std::string raw_err_body;
  std::optional<core::ProviderError> stream_error;
  bool saw_done = false;
  bool emitted = false;

  auto handle_line = [&](std::string_view line) -> bool {
    const std::string_view trimmed = core::utf8::trim_ascii(line);
    if (trimmed.empty())
      return true;
    auto chunk_res = core::ollama::parse_generate_chunk(trimmed);
    if (!chunk_res) {
      stream_error = chunk_res.error();
      return false;
    }
    const auto& ch = chunk_res.value();
    if (ch.error.has_value()) {
      if (auto text = guard.finish(); text.has_value()) {
        if (on_event) {
          on_event(core::GenerationEvent{core::GenerationEventKind::Delta, *text});
        }
        emitted = true;
        saw_done = true;
        return false;
      }
      stream_error = core::ProviderError::request_failed(*ch.error);
      return false;
    }
    if (!ch.response_delta.empty()) {
      if (auto early = guard.push(ch.response_delta); early.has_value()) {
        if (on_event) {
          on_event(core::GenerationEvent{core::GenerationEventKind::Delta, *early});
        }
        emitted = true;
        saw_done = true;
        return false;
      }
    }
    if (ch.done) {
      saw_done = true;
      trace_.ollama_metrics("ocr", ch.raw);
      if (auto final_text = guard.finish(); final_text.has_value() && on_event) {
        on_event(core::GenerationEvent{core::GenerationEventKind::Delta, *final_text});
        emitted = true;
      }
      return false;
    }
    return true;
  };

  auto res = http_.send_stream(req, cancellation, [&](std::string_view chunk) -> bool {
    raw_err_body.append(chunk);
    if (raw_err_body.size() > 8192)
      raw_err_body.resize(8192);
    line_buf.append(chunk);
    while (true) {
      const std::size_t nl = line_buf.find('\n');
      if (nl == std::string::npos)
        break;
      const std::string line = line_buf.substr(0, nl);
      line_buf.erase(0, nl + 1);
      if (!handle_line(line))
        return false;
    }
    return true;
  });

  if (!res) {
    return core::Result<void, core::ProviderError>::err(map_http_error(res.error()));
  }
  if (res.value().status_code < 200 || res.value().status_code >= 300) {
    return core::Result<void, core::ProviderError>::err(
        core::ollama::map_http_status_error(res.value().status_code, raw_err_body));
  }
  if (!stream_error.has_value() && !saw_done && !core::utf8::trim_ascii(line_buf).empty()) {
    (void)handle_line(line_buf);
  }
  if (stream_error.has_value()) {
    return core::Result<void, core::ProviderError>::err(*stream_error);
  }
  if (!saw_done && !emitted) {
    return core::Result<void, core::ProviderError>::err(core::ProviderError::invalid_response(
        "Ollama ended the OCR response before marking it complete."));
  }
  span.finish();
  return core::Result<void, core::ProviderError>::ok();
}

} // namespace templlm::win32
