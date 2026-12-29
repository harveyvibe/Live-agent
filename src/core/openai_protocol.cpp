#include "core/openai_protocol.hpp"

#include "core/url.hpp"
#include "core/utf8.hpp"

#include <deque>
#include <unordered_set>

namespace templlm::core::openai {
namespace {

std::string extract_error_message(const nlohmann::json& doc) {
  if (!doc.is_object())
    return {};
  if (doc.contains("error")) {
    const auto& err = doc.at("error");
    if (err.is_string()) {
      return std::string(utf8::trim_ascii(err.get<std::string>()));
    }
    if (err.is_object() && err.contains("message") && err.at("message").is_string()) {
      return std::string(utf8::trim_ascii(err.at("message").get<std::string>()));
    }
  }
  if (doc.contains("detail") && doc.at("detail").is_string()) {
    return std::string(utf8::trim_ascii(doc.at("detail").get<std::string>()));
  }
  if (doc.contains("message") && doc.at("message").is_string()) {
    return std::string(utf8::trim_ascii(doc.at("message").get<std::string>()));
  }
  return {};
}

std::string extract_text_content(const nlohmann::json& content_field) {
  if (content_field.is_string()) {
    return content_field.get<std::string>();
  }
  if (content_field.is_array()) {
    std::string out;
    for (const auto& part : content_field) {
      if (part.is_object() && part.contains("text") && part.at("text").is_string()) {
        out.append(part.at("text").get<std::string>());
      } else if (part.is_object() && part.contains("image_url")) {
        const auto& image = part.at("image_url");
        const auto& url = image.is_object() && image.contains("url") ? image.at("url") : image;
        if (url.is_string()) {
          const auto& src = url.get_ref<const std::string&>();
          if (src.starts_with("https://") || src.starts_with("data:image/"))
            out += "\n![Image](" + src + ")\n";
        }
      } else if (part.is_string()) {
        out.append(part.get<std::string>());
      }
    }
    return out;
  }
  return {};
}

std::string format_image_url(std::string_view raw) {
  const std::string_view trimmed = utf8::trim_ascii(raw);
  if (trimmed.starts_with("data:") || trimmed.starts_with("http://") ||
      trimmed.starts_with("https://")) {
    return std::string(trimmed);
  }
  return "data:image/png;base64," + std::string(trimmed);
}

Result<nlohmann::json, ProviderError> parse_tool_arguments(std::string_view raw_args) {
  const std::string_view trimmed = utf8::trim_ascii(raw_args);
  if (trimmed.empty()) {
    return Result<nlohmann::json, ProviderError>::ok(nlohmann::json::object());
  }
  const auto parsed = nlohmann::json::parse(trimmed, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    return Result<nlohmann::json, ProviderError>::err(
        ProviderError::request_failed("Model returned invalid JSON tool arguments."));
  }
  return Result<nlohmann::json, ProviderError>::ok(parsed);
}

} // namespace

Result<std::string, ProviderError> normalize_base_url(std::string_view raw) {
  std::string base = std::string(utf8::trim_ascii(raw));
  while (!base.empty() && base.back() == '/') {
    base.pop_back();
  }
  auto parsed = url::parse_http_url(base);
  if (!parsed) {
    return Result<std::string, ProviderError>::err(
        ProviderError::request_failed("Invalid OpenAI-compatible API URL: " + parsed.error()));
  }
  return Result<std::string, ProviderError>::ok(std::move(base));
}

nlohmann::json build_chat_request(const GenerationRequest& request,
                                  const std::vector<nlohmann::json>& tools, bool stream) {
  nlohmann::json msgs = nlohmann::json::array();
  std::deque<std::pair<std::string, std::string>> pending_tool_ids;
  std::size_t next_call_seq = 1;

  for (const auto& m : request.messages) {
    nlohmann::json obj = nlohmann::json::object();
    obj["role"] = to_string(m.role);

    if (m.role == ChatRole::User && m.images.has_value() && !m.images->empty()) {
      nlohmann::json parts = nlohmann::json::array();
      if (!m.content.empty()) {
        parts.push_back({{"type", "text"}, {"text", m.content}});
      }
      for (const auto& img : *m.images) {
        parts.push_back({{"type", "image_url"}, {"image_url", {{"url", format_image_url(img)}}}});
      }
      obj["content"] = std::move(parts);
    } else if (m.role == ChatRole::Assistant && !m.tool_calls.empty()) {
      if (m.content.empty()) {
        obj["content"] = nullptr;
      } else {
        obj["content"] = m.content;
      }
      nlohmann::json tcs = nlohmann::json::array();
      for (const auto& tc : m.tool_calls) {
        const std::string call_id = "call_" + std::to_string(next_call_seq++);
        pending_tool_ids.emplace_back(call_id, tc.function.name);
        tcs.push_back({
            {"id", call_id},
            {"type", "function"},
            {"function",
             {
                 {"name", tc.function.name},
                 {"arguments", tc.function.arguments.is_string()
                                   ? tc.function.arguments.get<std::string>()
                                   : tc.function.arguments.dump()},
             }},
        });
      }
      obj["tool_calls"] = std::move(tcs);
    } else if (m.role == ChatRole::Tool) {
      obj["content"] = m.content;
      std::string call_id;
      if (!pending_tool_ids.empty()) {
        if (m.tool_name.has_value()) {
          for (auto it = pending_tool_ids.begin(); it != pending_tool_ids.end(); ++it) {
            if (it->second == *m.tool_name) {
              call_id = it->first;
              pending_tool_ids.erase(it);
              break;
            }
          }
        }
        if (call_id.empty()) {
          call_id = pending_tool_ids.front().first;
          pending_tool_ids.pop_front();
        }
      } else {
        call_id = "call_" + std::to_string(next_call_seq++);
      }
      obj["tool_call_id"] = call_id;
      if (m.tool_name.has_value() && !m.tool_name->empty()) {
        obj["name"] = *m.tool_name;
      }
    } else {
      obj["content"] = m.content;
    }

    msgs.push_back(std::move(obj));
  }

  nlohmann::json body = {
      {"model", request.model},
      {"messages", std::move(msgs)},
      {"stream", stream},
  };
  if (!tools.empty()) {
    body["tools"] = tools;
  }
  return body;
}

Result<std::vector<ModelInfo>, ProviderError> parse_models_response(std::string_view json_body) {
  const auto doc = nlohmann::json::parse(json_body, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) {
    return Result<std::vector<ModelInfo>, ProviderError>::err(ProviderError::request_failed(
        "The OpenAI-compatible server returned an unreadable model list."));
  }

  const nlohmann::json* arr = nullptr;
  if (doc.contains("data") && doc.at("data").is_array()) {
    arr = &doc.at("data");
  } else if (doc.contains("models") && doc.at("models").is_array()) {
    arr = &doc.at("models");
  } else {
    return Result<std::vector<ModelInfo>, ProviderError>::err(ProviderError::request_failed(
        "The OpenAI-compatible server returned a model list without a data array."));
  }

  std::vector<ModelInfo> models;
  std::unordered_set<std::string> seen;
  for (const auto& item : *arr) {
    if (!item.is_object())
      continue;
    std::string id;
    if (item.contains("id") && item.at("id").is_string()) {
      id = std::string(utf8::trim_ascii(item.at("id").get<std::string>()));
    } else if (item.contains("name") && item.at("name").is_string()) {
      id = std::string(utf8::trim_ascii(item.at("name").get<std::string>()));
    }
    if (!id.empty() && seen.insert(id).second) {
      models.push_back(ModelInfo{std::move(id)});
    }
  }
  return Result<std::vector<ModelInfo>, ProviderError>::ok(std::move(models));
}

Result<SseChatDelta, ProviderError> SseChatAccumulator::push_line(std::string_view line) {
  const std::string_view trimmed = utf8::trim_ascii(line);
  if (trimmed.empty() || trimmed.starts_with(':') || trimmed.starts_with("event:") ||
      trimmed.starts_with("id:") || trimmed.starts_with("retry:")) {
    return Result<SseChatDelta, ProviderError>::ok(SseChatDelta{});
  }

  if (!trimmed.starts_with("data:")) {
    return Result<SseChatDelta, ProviderError>::ok(SseChatDelta{});
  }

  const std::string_view payload = utf8::trim_ascii(trimmed.substr(5));
  if (payload.empty()) {
    return Result<SseChatDelta, ProviderError>::ok(SseChatDelta{});
  }
  if (payload == "[DONE]") {
    saw_done_ = true;
    SseChatDelta out;
    out.done = true;
    return Result<SseChatDelta, ProviderError>::ok(std::move(out));
  }

  const auto doc = nlohmann::json::parse(payload, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) {
    return Result<SseChatDelta, ProviderError>::err(ProviderError::request_failed(
        "The OpenAI-compatible server returned an unreadable stream chunk."));
  }
  saw_any_event_ = true;

  if (doc.contains("error") && !doc.at("error").is_null()) {
    const std::string err_msg = extract_error_message(doc);
    return Result<SseChatDelta, ProviderError>::err(
        ProviderError::request_failed(err_msg.empty() ? "Stream returned an error." : err_msg));
  }

  SseChatDelta out;
  if (!doc.contains("choices") || !doc.at("choices").is_array() || doc.at("choices").empty()) {
    return Result<SseChatDelta, ProviderError>::ok(std::move(out));
  }

  const auto& choice = doc.at("choices").at(0);
  if (!choice.is_object()) {
    return Result<SseChatDelta, ProviderError>::ok(std::move(out));
  }

  const nlohmann::json* delta = nullptr;
  if (choice.contains("delta") && choice.at("delta").is_object()) {
    delta = &choice.at("delta");
  } else if (choice.contains("message") && choice.at("message").is_object()) {
    delta = &choice.at("message");
  }

  if (delta != nullptr) {
    if (delta->contains("content") && !delta->at("content").is_null()) {
      out.content_delta = extract_text_content(delta->at("content"));
    }
    if (delta->contains("images") && delta->at("images").is_array())
      out.content_delta += extract_text_content(delta->at("images"));
    if (delta->contains("reasoning_content") && delta->at("reasoning_content").is_string()) {
      out.thinking_delta = delta->at("reasoning_content").get<std::string>();
    } else if (delta->contains("reasoning") && delta->at("reasoning").is_string()) {
      out.thinking_delta = delta->at("reasoning").get<std::string>();
    }

    if (delta->contains("tool_calls") && delta->at("tool_calls").is_array()) {
      std::size_t fallback_index = tool_calls_.size();
      for (const auto& tc : delta->at("tool_calls")) {
        if (!tc.is_object())
          continue;
        const std::size_t idx = (tc.contains("index") && tc.at("index").is_number_unsigned())
                                    ? tc.at("index").get<std::size_t>()
                                    : fallback_index++;
        if (tool_calls_.find(idx) == tool_calls_.end() &&
            tool_calls_.size() >= kMaxToolCallsPerResponse) {
          return Result<SseChatDelta, ProviderError>::err(ProviderError::request_failed(
              "Model requested too many tool calls in one response."));
        }
        auto& entry = tool_calls_[idx];
        if (tc.contains("id") && tc.at("id").is_string() &&
            !tc.at("id").get<std::string>().empty()) {
          entry.id = tc.at("id").get<std::string>();
        }
        if (tc.contains("function") && tc.at("function").is_object()) {
          const auto& fn = tc.at("function");
          if (fn.contains("name") && fn.at("name").is_string()) {
            entry.name.append(fn.at("name").get<std::string>());
          }
          if (fn.contains("arguments")) {
            if (fn.at("arguments").is_string()) {
              entry.arguments.append(fn.at("arguments").get<std::string>());
            } else if (fn.at("arguments").is_object()) {
              entry.arguments = fn.at("arguments").dump();
            }
          }
        }
      }
    }
  }

  return Result<SseChatDelta, ProviderError>::ok(std::move(out));
}

Result<std::vector<ToolCall>, ProviderError> SseChatAccumulator::finalize_tool_calls() const {
  std::vector<ToolCall> out;
  out.reserve(tool_calls_.size());
  for (const auto& [idx, pending] : tool_calls_) {
    (void)idx;
    if (pending.name.empty()) {
      return Result<std::vector<ToolCall>, ProviderError>::err(
          ProviderError::request_failed("Model returned a tool call without a function name."));
    }
    auto args = parse_tool_arguments(pending.arguments);
    if (!args) {
      return Result<std::vector<ToolCall>, ProviderError>::err(args.error());
    }
    ToolCall tc;
    tc.function.name = pending.name;
    tc.function.arguments = std::move(args.value());
    out.push_back(std::move(tc));
  }
  return Result<std::vector<ToolCall>, ProviderError>::ok(std::move(out));
}

Result<ChatMessage, ProviderError> parse_non_stream_response(std::string_view json_body) {
  const auto doc = nlohmann::json::parse(json_body, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) {
    return Result<ChatMessage, ProviderError>::err(ProviderError::request_failed(
        "The OpenAI-compatible server returned an unreadable chat response."));
  }
  if (doc.contains("error") && !doc.at("error").is_null()) {
    const std::string err_msg = extract_error_message(doc);
    return Result<ChatMessage, ProviderError>::err(
        ProviderError::request_failed(err_msg.empty() ? "API returned an error." : err_msg));
  }
  if (!doc.contains("choices") || !doc.at("choices").is_array() || doc.at("choices").empty() ||
      !doc.at("choices").at(0).is_object()) {
    return Result<ChatMessage, ProviderError>::err(ProviderError::request_failed(
        "The OpenAI-compatible server returned a response without choices."));
  }
  const auto& choice = doc.at("choices").at(0);
  if (!choice.contains("message") || !choice.at("message").is_object()) {
    return Result<ChatMessage, ProviderError>::err(ProviderError::request_failed(
        "The OpenAI-compatible server returned a choice without a message."));
  }
  const auto& msg = choice.at("message");

  ChatMessage out;
  out.role = ChatRole::Assistant;
  if (msg.contains("content") && !msg.at("content").is_null()) {
    out.content = extract_text_content(msg.at("content"));
  }
  if (msg.contains("images") && msg.at("images").is_array())
    out.content += extract_text_content(msg.at("images"));
  if (msg.contains("reasoning_content") && msg.at("reasoning_content").is_string()) {
    out.thinking = msg.at("reasoning_content").get<std::string>();
  } else if (msg.contains("reasoning") && msg.at("reasoning").is_string()) {
    out.thinking = msg.at("reasoning").get<std::string>();
  }

  if (msg.contains("tool_calls") && msg.at("tool_calls").is_array()) {
    const auto& tcs = msg.at("tool_calls");
    if (tcs.size() > kMaxToolCallsPerResponse) {
      return Result<ChatMessage, ProviderError>::err(
          ProviderError::request_failed("Model requested too many tool calls in one response."));
    }
    for (const auto& tc : tcs) {
      if (!tc.is_object() || !tc.contains("function") || !tc.at("function").is_object()) {
        continue;
      }
      const auto& fn = tc.at("function");
      if (!fn.contains("name") || !fn.at("name").is_string() ||
          fn.at("name").get<std::string>().empty()) {
        return Result<ChatMessage, ProviderError>::err(
            ProviderError::request_failed("Model returned a tool call without a function name."));
      }
      ToolCall parsed;
      parsed.function.name = fn.at("name").get<std::string>();
      if (fn.contains("arguments")) {
        if (fn.at("arguments").is_object()) {
          parsed.function.arguments = fn.at("arguments");
        } else if (fn.at("arguments").is_string()) {
          auto args = parse_tool_arguments(fn.at("arguments").get<std::string>());
          if (!args) {
            return Result<ChatMessage, ProviderError>::err(args.error());
          }
          parsed.function.arguments = std::move(args.value());
        }
      }
      out.tool_calls.push_back(std::move(parsed));
    }
  }

  return Result<ChatMessage, ProviderError>::ok(std::move(out));
}

ProviderError map_http_status_error(int status_code, std::string_view body) {
  std::string server_msg;
  const auto doc = nlohmann::json::parse(body, nullptr, false);
  if (!doc.is_discarded()) {
    server_msg = extract_error_message(doc);
  }
  if (!server_msg.empty()) {
    if (status_code == 401 || status_code == 403) {
      return ProviderError::request_failed("Authentication failed (HTTP " +
                                           std::to_string(status_code) + "): " + server_msg);
    }
    return ProviderError::request_failed(server_msg);
  }
  if (status_code == 401 || status_code == 403) {
    return ProviderError::request_failed("Authentication failed (HTTP " +
                                         std::to_string(status_code) +
                                         "). Check your API key in Settings.");
  }
  if (status_code == 404) {
    return ProviderError::request_failed(
        "Endpoint or model not found (HTTP 404). Check the API Base URL and model name.");
  }
  if (status_code == 429) {
    return ProviderError::request_failed("Rate limit exceeded (HTTP 429). Try again shortly.");
  }
  return ProviderError::request_failed("API request failed (HTTP " + std::to_string(status_code) +
                                       ").");
}

} // namespace templlm::core::openai
