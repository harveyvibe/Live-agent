#include "core/ollama_protocol.hpp"

#include "core/templates.hpp"
#include "core/url.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <sstream>

namespace templlm::core::ollama {
namespace {
constexpr char kKeepAlive[] = "5m";

bool is_empty_fence_line(std::string_view line) {
  const std::string_view t = utf8::trim_ascii(line);
  return t.starts_with("```");
}

std::string normalize_ocr_line(std::string_view line) {
  std::string out;
  bool last_space = true;
  for (char ch : line) {
    if (utf8::is_ascii_whitespace(ch)) {
      if (!last_space) {
        out.push_back(' ');
        last_space = true;
      }
    } else {
      out.push_back(
          static_cast<char>((ch >= 'A' && ch <= 'Z') ? (ch + 32) : static_cast<unsigned char>(ch)));
      last_space = false;
    }
  }
  if (!out.empty() && out.back() == ' ')
    out.pop_back();
  return out;
}

std::optional<std::size_t> find_repeated_block_start(std::string_view text) {
  std::vector<std::pair<std::size_t, std::size_t>> lines;
  std::size_t pos = 0;
  while (pos < text.size()) {
    const std::size_t nl = text.find('\n', pos);
    const std::size_t end = (nl == std::string_view::npos) ? text.size() : nl;
    lines.emplace_back(pos, end - pos);
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1;
  }

  constexpr std::size_t kMinBlockLines = 3;
  constexpr std::size_t kMinNonEmptyChars = 80;
  if (lines.size() < kMinBlockLines * 2)
    return std::nullopt;

  for (std::size_t block = kMinBlockLines; block <= lines.size() / 2; ++block) {
    const std::size_t start_a = lines.size() - block * 2;
    const std::size_t start_b = lines.size() - block;
    bool all_match = true;
    std::size_t chars = 0;
    for (std::size_t i = 0; i < block; ++i) {
      const auto a =
          normalize_ocr_line(text.substr(lines[start_a + i].first, lines[start_a + i].second));
      const auto b =
          normalize_ocr_line(text.substr(lines[start_b + i].first, lines[start_b + i].second));
      if (a != b) {
        all_match = false;
        break;
      }
      chars += a.size();
    }
    if (all_match && chars >= kMinNonEmptyChars) {
      return lines[start_b].first;
    }
  }
  return std::nullopt;
}

} // namespace

std::string canonical_model_name(std::string_view name) {
  const std::string_view trimmed = utf8::trim_ascii(name);
  const std::size_t slash = trimmed.rfind('/');
  const std::string_view tail =
      (slash == std::string_view::npos) ? trimmed : trimmed.substr(slash + 1);
  if (tail.find(':') != std::string_view::npos) {
    return std::string(trimmed);
  }
  return std::string(trimmed) + ":latest";
}

Result<std::string, ProviderError> normalize_base_url(std::string_view raw) {
  std::string base = std::string(utf8::trim_ascii(raw));
  while (!base.empty() && base.back() == '/') {
    base.pop_back();
  }
  auto parsed = url::parse_http_url(base);
  if (!parsed) {
    return Result<std::string, ProviderError>::err(
        ProviderError::request_failed("Invalid Ollama address: " + parsed.error()));
  }
  return Result<std::string, ProviderError>::ok(std::move(base));
}

nlohmann::json build_chat_request(const GenerationRequest& request,
                                  const std::vector<nlohmann::json>& tools) {
  nlohmann::json msgs = nlohmann::json::array();
  for (const auto& m : request.messages) {
    msgs.push_back(m);
  }
  nlohmann::json body = {
      {"model", request.model},
      {"messages", std::move(msgs)},
      {"stream", true},
      {"think", request.thinking},
      {"options",
       {{"num_ctx", request.context_tokens ? request.context_tokens : kChatContextTokens}}},
  };
  if (request.max_output_tokens)
    body["options"]["num_predict"] = request.max_output_tokens;
  if (request.temperature)
    body["options"]["temperature"] = *request.temperature;
  if (request.all_layers_on_gpu)
    body["options"]["num_gpu"] = 99; // more than any model has
  body["keep_alive"] = request.keep_alive.empty() ? kKeepAlive : request.keep_alive;
  if (!tools.empty()) {
    body["tools"] = tools;
  }
  return body;
}

nlohmann::json build_generate_ocr_request(const std::string& model, const std::string& image_base64,
                                          const OcrGenerationOptions& options) {
  return nlohmann::json{
      {"model", model},
      {"keep_alive", kKeepAlive},
      {"prompt", templates::text(templates::TemplateId::Ocr)},
      {"images", nlohmann::json::array({image_base64})},
      {"stream", true},
      {"options",
       {
           {"temperature", 0.0},
           {"num_predict", options.num_predict},
           {"num_ctx", options.num_ctx},
       }},
  };
}

nlohmann::json build_preload_request(const std::string& model) {
  return nlohmann::json{
      {"model", model},
      {"keep_alive", kKeepAlive},
      {"messages", nlohmann::json::array()},
      {"stream", false},
      {"options", {{"num_ctx", kChatContextTokens}}},
  };
}

Result<std::vector<ModelInfo>, ProviderError> parse_tags_response(std::string_view json_body) {
  const auto doc = nlohmann::json::parse(json_body, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) {
    return Result<std::vector<ModelInfo>, ProviderError>::err(
        ProviderError::invalid_response("Ollama returned malformed model list JSON."));
  }
  std::vector<ModelInfo> models;
  if (doc.contains("models") && doc.at("models").is_array()) {
    for (const auto& item : doc.at("models")) {
      if (item.is_object() && item.contains("name") && item.at("name").is_string()) {
        models.push_back(ModelInfo{item.at("name").get<std::string>()});
      }
    }
  }
  return Result<std::vector<ModelInfo>, ProviderError>::ok(std::move(models));
}

std::optional<bool> detect_tool_support(const nlohmann::json& show_metadata) {
  if (!show_metadata.is_object())
    return std::nullopt;
  if (!show_metadata.contains("capabilities") || !show_metadata.at("capabilities").is_array()) {
    return std::nullopt;
  }
  for (const auto& cap : show_metadata.at("capabilities")) {
    if (cap.is_string() && utf8::to_ascii_lower(cap.get<std::string>()) == "tools") {
      return true;
    }
  }
  return false;
}

bool detect_vision_support(const nlohmann::json& show_metadata) {
  if (!show_metadata.is_object())
    return false;
  if (show_metadata.contains("capabilities") && show_metadata.at("capabilities").is_array()) {
    for (const auto& cap : show_metadata.at("capabilities")) {
      if (cap.is_string() && utf8::to_ascii_lower(cap.get<std::string>()) == "vision") {
        return true;
      }
    }
  }
  // Legacy projector metadata fallback.
  if (show_metadata.contains("projector_info") && show_metadata.at("projector_info").is_object() &&
      !show_metadata.at("projector_info").empty()) {
    return true;
  }
  if (show_metadata.contains("model_info") && show_metadata.at("model_info").is_object()) {
    for (const auto& [key, val] : show_metadata.at("model_info").items()) {
      (void)val;
      const std::string lower = utf8::to_ascii_lower(key);
      if (lower.find("vision") != std::string::npos || lower.find("mmproj") != std::string::npos) {
        return true;
      }
    }
  }
  return false;
}

Result<ChatStreamChunk, ProviderError> parse_chat_chunk(std::string_view line) {
  const auto doc = nlohmann::json::parse(line, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) {
    return Result<ChatStreamChunk, ProviderError>::err(
        ProviderError::invalid_response("Ollama returned an unreadable chat stream chunk."));
  }
  ChatStreamChunk out;
  out.raw = doc;
  if (doc.contains("error") && doc.at("error").is_string()) {
    out.error = doc.at("error").get<std::string>();
  }
  if (doc.contains("done") && doc.at("done").is_boolean()) {
    out.done = doc.at("done").get<bool>();
  }
  if (doc.contains("message") && doc.at("message").is_object()) {
    const auto& msg = doc.at("message");
    if (msg.contains("content") && msg.at("content").is_string()) {
      out.content_delta = msg.at("content").get<std::string>();
    }
    if (msg.contains("thinking") && msg.at("thinking").is_string()) {
      out.thinking_delta = msg.at("thinking").get<std::string>();
    }
    if (msg.contains("tool_calls") && msg.at("tool_calls").is_array()) {
      for (const auto& tc_json : msg.at("tool_calls")) {
        if (out.tool_calls.size() >= kMaxToolCallsPerResponse) {
          return Result<ChatStreamChunk, ProviderError>::err(
              ProviderError::request_failed("The model emitted too many tool calls in one step."));
        }
        if (!tc_json.is_object() || !tc_json.contains("function") ||
            !tc_json.at("function").is_object()) {
          continue;
        }
        const auto& fn = tc_json.at("function");
        ToolCall tc;
        if (fn.contains("name") && fn.at("name").is_string()) {
          tc.function.name = fn.at("name").get<std::string>();
        }
        if (fn.contains("arguments")) {
          if (fn.at("arguments").is_string()) {
            const auto parsed_args =
                nlohmann::json::parse(fn.at("arguments").get<std::string>(), nullptr, false);
            tc.function.arguments =
                parsed_args.is_discarded() ? nlohmann::json::object() : parsed_args;
          } else {
            tc.function.arguments = fn.at("arguments");
          }
        }
        out.tool_calls.push_back(std::move(tc));
      }
    }
  }
  return Result<ChatStreamChunk, ProviderError>::ok(std::move(out));
}

Result<GenerateStreamChunk, ProviderError> parse_generate_chunk(std::string_view line) {
  const auto doc = nlohmann::json::parse(line, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) {
    return Result<GenerateStreamChunk, ProviderError>::err(
        ProviderError::invalid_response("Ollama returned an unreadable OCR stream chunk."));
  }
  GenerateStreamChunk out;
  out.raw = doc;
  if (doc.contains("error") && doc.at("error").is_string()) {
    out.error = doc.at("error").get<std::string>();
  }
  if (doc.contains("done") && doc.at("done").is_boolean()) {
    out.done = doc.at("done").get<bool>();
  }
  if (doc.contains("response") && doc.at("response").is_string()) {
    out.response_delta = doc.at("response").get<std::string>();
  }
  return Result<GenerateStreamChunk, ProviderError>::ok(std::move(out));
}

std::optional<std::string> OcrOutputGuard::push(std::string_view delta) {
  if (stopped_)
    return std::nullopt;
  buffer_.append(delta);
  if (const auto repeat = find_repeated_block_start(buffer_); repeat.has_value()) {
    stopped_ = true;
    return deduplicate_ocr_output(std::string_view(buffer_).substr(0, *repeat));
  }
  return std::nullopt;
}

std::optional<std::string> OcrOutputGuard::finish() {
  if (stopped_)
    return std::nullopt;
  stopped_ = true;
  if (utf8::trim_ascii(buffer_).empty())
    return std::nullopt;
  return deduplicate_ocr_output(buffer_);
}

std::string deduplicate_ocr_output(std::string_view text) {
  std::string working = utf8::normalize_lf(text);
  while (const auto repeat = find_repeated_block_start(working)) {
    working.resize(*repeat);
  }

  // Split into lines and drop empty code fences.
  std::vector<std::string> lines;
  std::size_t pos = 0;
  while (pos <= working.size()) {
    const std::size_t nl = working.find('\n', pos);
    const std::size_t end = (nl == std::string_view::npos) ? working.size() : nl;
    lines.emplace_back(working.substr(pos, end - pos));
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1;
  }

  std::vector<std::string> cleaned;
  cleaned.reserve(lines.size());
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (is_empty_fence_line(lines[i])) {
      std::size_t j = i + 1;
      while (j < lines.size() && utf8::trim_ascii(lines[j]).empty()) {
        ++j;
      }
      if (j < lines.size() && utf8::trim_ascii(lines[j]) == "```") {
        i = j;
        continue;
      }
    }
    cleaned.push_back(lines[i]);
  }

  std::string out;
  for (std::size_t i = 0; i < cleaned.size(); ++i) {
    if (i > 0)
      out.push_back('\n');
    out.append(cleaned[i]);
  }
  return std::string(utf8::trim_ascii(out));
}

ProviderError map_http_status_error(int status_code, std::string_view body) {
  std::string server_msg;
  const auto doc = nlohmann::json::parse(body, nullptr, false);
  if (!doc.is_discarded() && doc.is_object() && doc.contains("error") &&
      doc.at("error").is_string()) {
    server_msg = doc.at("error").get<std::string>();
  }

  if (status_code == 404 &&
      utf8::to_ascii_lower(server_msg).find("not found") != std::string::npos) {
    return ProviderError::request_failed("The selected Ollama model is not installed.");
  }
  if (!server_msg.empty()) {
    return ProviderError::request_failed(server_msg);
  }
  return ProviderError::request_failed("Ollama request failed (HTTP " +
                                       std::to_string(status_code) + ").");
}

} // namespace templlm::core::ollama
