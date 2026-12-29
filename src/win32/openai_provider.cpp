#include "win32/openai_provider.hpp"

#include "core/utf8.hpp"

namespace snippet::win32 {
namespace {

core::ProviderError map_http_error(const core::HttpError& err) {
  if (err.kind == core::HttpError::Kind::Cancelled) {
    return core::ProviderError::cancelled();
  }
  if (err.kind == core::HttpError::Kind::Unavailable) {
    return core::ProviderError::request_failed(
        "Could not reach the OpenAI-compatible server. Check the Base URL and make sure the "
        "server is running.");
  }
  return core::ProviderError::request_failed(err.message);
}

} // namespace

OpenAiProvider::OpenAiProvider(core::HttpClient& http, std::string base_url,
                               std::optional<std::string> api_key, core::TimingTrace trace)
    : http_(http), base_url_(std::move(base_url)), api_key_(std::move(api_key)),
      trace_(std::move(trace)) {}

core::Result<OpenAiProvider, core::ProviderError>
OpenAiProvider::create(core::HttpClient& http, std::string_view base_url,
                       std::optional<std::string> api_key, core::TimingTrace trace) {
  auto norm = core::openai::normalize_base_url(base_url);
  if (!norm) {
    return core::Result<OpenAiProvider, core::ProviderError>::err(norm.error());
  }
  if (api_key.has_value()) {
    const std::string_view trimmed = core::utf8::trim_ascii(*api_key);
    if (trimmed.empty()) {
      api_key.reset();
    } else {
      api_key = std::string(trimmed);
    }
  }
  return core::Result<OpenAiProvider, core::ProviderError>::ok(
      OpenAiProvider(http, std::move(norm.value()), std::move(api_key), std::move(trace)));
}

std::string OpenAiProvider::endpoint(std::string_view path) const {
  return base_url_ + "/" + std::string(path);
}

void OpenAiProvider::attach_auth(core::HttpRequest& req) const {
  if (api_key_.has_value() && !api_key_->empty()) {
    req.headers.emplace_back("Authorization", "Bearer " + *api_key_);
  }
}

core::Result<std::vector<core::ModelInfo>, core::ProviderError> OpenAiProvider::list_models() {
  core::HttpRequest req;
  req.method = "GET";
  req.url = endpoint("models");
  req.connect_timeout_ms = 5000;
  req.timeout_ms = 10000;
  req.headers.emplace_back("Accept", "application/json");
  attach_auth(req);

  core::CancellationToken cancel;
  auto res = http_.send(req, cancel);
  if (!res) {
    return core::Result<std::vector<core::ModelInfo>, core::ProviderError>::err(
        map_http_error(res.error()));
  }
  if (res.value().status_code < 200 || res.value().status_code >= 300) {
    return core::Result<std::vector<core::ModelInfo>, core::ProviderError>::err(
        core::openai::map_http_status_error(res.value().status_code, res.value().body));
  }
  return core::openai::parse_models_response(res.value().body);
}

core::Result<std::optional<bool>, core::ProviderError>
OpenAiProvider::supports_tools(const std::string& /*model*/,
                               const core::CancellationToken& cancellation) {
  if (cancellation.is_cancelled()) {
    return core::Result<std::optional<bool>, core::ProviderError>::err(
        core::ProviderError::cancelled());
  }
  return core::Result<std::optional<bool>, core::ProviderError>::ok(true);
}

core::Result<bool, core::ProviderError>
OpenAiProvider::supports_vision(const std::string& /*model*/,
                                const core::CancellationToken& cancellation) {
  if (cancellation.is_cancelled()) {
    return core::Result<bool, core::ProviderError>::err(core::ProviderError::cancelled());
  }
  return core::Result<bool, core::ProviderError>::ok(true);
}

core::Result<void, core::ProviderError>
OpenAiProvider::prepare_model(const std::string& /*model*/,
                              const core::CancellationToken& cancellation,
                              const std::function<void(bool)>& /*on_loading*/) {
  if (cancellation.is_cancelled()) {
    return core::Result<void, core::ProviderError>::err(core::ProviderError::cancelled());
  }
  return core::Result<void, core::ProviderError>::ok();
}

core::Result<core::ChatMessage, core::ProviderError> OpenAiProvider::stream_chat(
    const core::GenerationRequest& request, const core::CancellationToken& cancellation,
    const core::GenerationCallback& on_event, const std::vector<nlohmann::json>& tools) {
  auto span = trace_.span("openai_chat");
  core::HttpRequest req;
  req.method = "POST";
  req.url = endpoint("chat/completions");
  req.connect_timeout_ms = 5000;
  req.timeout_ms = 300000;
  req.max_response_bytes = 32 * 1024 * 1024;
  req.body = core::openai::build_chat_request(request, tools, true).dump();
  req.headers.emplace_back("Content-Type", "application/json");
  req.headers.emplace_back("Accept", "text/event-stream, application/json");
  attach_auth(req);

  core::ChatMessage result_msg;
  result_msg.role = core::ChatRole::Assistant;
  core::openai::SseChatAccumulator acc;

  enum class StreamMode { Unknown, Sse, JsonBody };
  StreamMode mode = StreamMode::Unknown;
  std::string line_buf;
  std::string raw_body;
  std::optional<core::ProviderError> stream_error;

  auto handle_sse_line = [&](std::string_view line) -> bool {
    auto delta_res = acc.push_line(line);
    if (!delta_res) {
      stream_error = delta_res.error();
      return false;
    }
    const auto& d = delta_res.value();
    if (!d.thinking_delta.empty()) {
      if (!result_msg.thinking.has_value())
        result_msg.thinking = std::string{};
      result_msg.thinking->append(d.thinking_delta);
    }
    if (!d.content_delta.empty()) {
      result_msg.content.append(d.content_delta);
      if (on_event) {
        on_event(core::GenerationEvent{core::GenerationEventKind::Delta, d.content_delta});
      }
    }
    if (d.done) {
      return false;
    }
    return true;
  };

  auto res = http_.send_stream(req, cancellation, [&](std::string_view chunk) -> bool {
    if (mode == StreamMode::JsonBody) {
      raw_body.append(chunk);
      return true;
    }

    if (raw_body.size() < 8192) {
      const std::size_t rem = 8192 - raw_body.size();
      raw_body.append(chunk.substr(0, std::min(rem, chunk.size())));
    }

    line_buf.append(chunk);
    if (mode == StreamMode::Unknown) {
      const std::string_view trimmed = core::utf8::trim_ascii(line_buf);
      if (trimmed.empty())
        return true;
      if (trimmed.front() == '{') {
        mode = StreamMode::JsonBody;
        raw_body = std::move(line_buf);
        line_buf.clear();
        return true;
      }
      mode = StreamMode::Sse;
    }

    while (true) {
      const std::size_t nl = line_buf.find('\n');
      if (nl == std::string::npos)
        break;
      const std::string line = line_buf.substr(0, nl);
      line_buf.erase(0, nl + 1);
      if (!handle_sse_line(line))
        return false;
    }
    return true;
  });

  if (!res) {
    return core::Result<core::ChatMessage, core::ProviderError>::err(map_http_error(res.error()));
  }

  const int http_status = res.value().status_code;
  if (http_status < 200 || http_status >= 300) {
    return core::Result<core::ChatMessage, core::ProviderError>::err(
        core::openai::map_http_status_error(http_status, raw_body));
  }

  if (mode == StreamMode::JsonBody) {
    auto parsed = core::openai::parse_non_stream_response(raw_body);
    if (!parsed) {
      return core::Result<core::ChatMessage, core::ProviderError>::err(parsed.error());
    }
    if (!parsed.value().content.empty() && on_event) {
      on_event(core::GenerationEvent{core::GenerationEventKind::Delta, parsed.value().content});
    }
    return parsed;
  }

  if (!stream_error.has_value() && !acc.saw_done() && !core::utf8::trim_ascii(line_buf).empty()) {
    (void)handle_sse_line(line_buf);
  }
  if (stream_error.has_value()) {
    return core::Result<core::ChatMessage, core::ProviderError>::err(*stream_error);
  }
  if (!acc.saw_any_event() && !acc.saw_done()) {
    return core::Result<core::ChatMessage, core::ProviderError>::err(
        core::ProviderError::request_failed(
            "The OpenAI-compatible server returned an empty response."));
  }

  auto tcs = acc.finalize_tool_calls();
  if (!tcs) {
    return core::Result<core::ChatMessage, core::ProviderError>::err(tcs.error());
  }
  result_msg.tool_calls = std::move(tcs.value());
  return core::Result<core::ChatMessage, core::ProviderError>::ok(std::move(result_msg));
}

core::Result<void, core::ProviderError>
OpenAiProvider::stream_ocr(const std::string& /*model*/, const std::string& /*image_base64*/,
                           const core::OcrGenerationOptions& /*options*/,
                           const core::CancellationToken& /*cancellation*/,
                           const core::GenerationCallback& /*on_event*/) {
  return core::Result<void, core::ProviderError>::err(core::ProviderError::request_failed(
      "Ollama OCR needs the Ollama backend. Switch OCR Engine to Windows OCR in Settings."));
}

} // namespace snippet::win32
