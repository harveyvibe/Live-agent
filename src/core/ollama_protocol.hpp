#pragma once

#include "core/prompt.hpp"
#include "core/provider.hpp"
#include "core/result.hpp"

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace snippet::core::ollama {

inline constexpr std::uint32_t kChatContextTokens = 16384;
inline constexpr std::size_t kMaxToolCallsPerResponse = 16;

// Appends ":latest" when the model name has no tag.
[[nodiscard]] std::string canonical_model_name(std::string_view name);

// Normalizes Ollama base URL and validates http/https scheme.
[[nodiscard]] Result<std::string, ProviderError> normalize_base_url(std::string_view raw);

// Builds JSON request bodies for Ollama HTTP endpoints.
[[nodiscard]] nlohmann::json build_chat_request(const GenerationRequest& request,
                                                const std::vector<nlohmann::json>& tools);
[[nodiscard]] nlohmann::json build_generate_ocr_request(const std::string& model,
                                                        const std::string& image_base64,
                                                        const OcrGenerationOptions& options);
[[nodiscard]] nlohmann::json build_preload_request(const std::string& model);

// Parses /api/tags and /api/ps responses.
[[nodiscard]] Result<std::vector<ModelInfo>, ProviderError>
parse_tags_response(std::string_view json_body);

// Reads capabilities from /api/show JSON metadata.
[[nodiscard]] std::optional<bool> detect_tool_support(const nlohmann::json& show_metadata);
[[nodiscard]] bool detect_vision_support(const nlohmann::json& show_metadata);

// Streaming NDJSON line accumulator for /api/chat and /api/generate.
struct ChatStreamChunk {
  std::string content_delta;
  std::string thinking_delta;
  std::vector<ToolCall> tool_calls;
  bool done = false;
  std::optional<std::string> error;
  nlohmann::json raw;
};

[[nodiscard]] Result<ChatStreamChunk, ProviderError> parse_chat_chunk(std::string_view line);

struct GenerateStreamChunk {
  std::string response_delta;
  bool done = false;
  std::optional<std::string> error;
  nlohmann::json raw;
};

[[nodiscard]] Result<GenerateStreamChunk, ProviderError>
parse_generate_chunk(std::string_view line);

// Deduplicates repetitive hallucinated OCR loops and strips empty code fences.
class OcrOutputGuard {
public:
  // Returns finalized text early if a repeated block is detected.
  [[nodiscard]] std::optional<std::string> push(std::string_view delta);
  [[nodiscard]] std::optional<std::string> finish();

private:
  std::string buffer_;
  bool stopped_ = false;
};

[[nodiscard]] std::string deduplicate_ocr_output(std::string_view text);

// Maps HTTP status codes and response bodies into user-friendly ProviderErrors.
[[nodiscard]] ProviderError map_http_status_error(int status_code, std::string_view body);

} // namespace snippet::core::ollama
