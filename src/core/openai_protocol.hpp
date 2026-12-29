#pragma once

#include "core/prompt.hpp"
#include "core/provider.hpp"
#include "core/result.hpp"

#include <cstddef>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace snippet::core::openai {

inline constexpr std::size_t kMaxToolCallsPerResponse = 16;

// Normalizes an OpenAI-compatible API base URL (trims whitespace and trailing slashes)
// and validates http/https scheme.
[[nodiscard]] Result<std::string, ProviderError> normalize_base_url(std::string_view raw);

// Builds a standard POST /chat/completions JSON request body.
[[nodiscard]] nlohmann::json build_chat_request(const GenerationRequest& request,
                                                const std::vector<nlohmann::json>& tools,
                                                bool stream = true);

// Parses GET /models responses ({"data": [{"id": "..."}]}).
[[nodiscard]] Result<std::vector<ModelInfo>, ProviderError>
parse_models_response(std::string_view json_body);

// Incremental SSE delta returned by SseChatAccumulator::push_line.
struct SseChatDelta {
  std::string content_delta;
  std::string thinking_delta;
  bool done = false;
};

// Accumulates streaming OpenAI SSE lines (data: {...} / data: [DONE]) and merges fragmented
// tool_calls deltas across chunks.
class SseChatAccumulator {
public:
  [[nodiscard]] Result<SseChatDelta, ProviderError> push_line(std::string_view line);
  [[nodiscard]] Result<std::vector<ToolCall>, ProviderError> finalize_tool_calls() const;
  [[nodiscard]] bool saw_done() const noexcept { return saw_done_; }
  [[nodiscard]] bool saw_any_event() const noexcept { return saw_any_event_; }

private:
  struct PendingToolCall {
    std::string id;
    std::string name;
    std::string arguments;
  };

  std::map<std::size_t, PendingToolCall> tool_calls_;
  bool saw_done_ = false;
  bool saw_any_event_ = false;
};

// Parses a non-streaming POST /chat/completions JSON response body.
[[nodiscard]] Result<ChatMessage, ProviderError>
parse_non_stream_response(std::string_view json_body);

// Maps HTTP status codes and response bodies into user-friendly ProviderErrors.
[[nodiscard]] ProviderError map_http_status_error(int status_code, std::string_view body);

} // namespace snippet::core::openai
