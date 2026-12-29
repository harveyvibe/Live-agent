#pragma once

#include "core/attachments.hpp"
#include "core/conversation.hpp"
#include "core/http_client.hpp"
#include "core/provider.hpp"
#include "core/result.hpp"
#include "core/webpage.hpp"

#include <cstddef>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace templlm::core::agent {

inline constexpr std::size_t kMaxSearches = 3;
inline constexpr std::size_t kMaxPageReads = 3;
inline constexpr std::size_t kMaxFileReads = 5;
inline constexpr std::size_t kMaxSteps = 12;
inline constexpr std::size_t kMaxContextBytes = 24000;

[[nodiscard]] nlohmann::json web_search_definition();
[[nodiscard]] nlohmann::json read_webpage_definition();
[[nodiscard]] nlohmann::json read_attached_file_definition();

struct ToolReqSearch {
  std::string query;
  bool operator==(const ToolReqSearch& other) const = default;
};

struct ToolReqReadWebpage {
  std::string url;
  bool operator==(const ToolReqReadWebpage& other) const = default;
};

struct ToolReqReadFile {
  std::string file_id;
  std::size_t start_line = 1;
  std::size_t line_count = 100;
  bool operator==(const ToolReqReadFile& other) const = default;
};

using ToolRequest = std::variant<ToolReqSearch, ToolReqReadWebpage, ToolReqReadFile>;

struct ToolOutputSearch {
  std::vector<Source> sources;
};
struct ToolOutputWebpage {
  webpage::Webpage page;
};
struct ToolOutputFile {
  FileExcerpt excerpt;
};

using ToolOutput = std::variant<ToolOutputSearch, ToolOutputWebpage, ToolOutputFile>;

struct ToolContext {
  bool web_enabled = false;
  std::vector<AttachmentInfo> attachments;
};

[[nodiscard]] Result<ToolRequest, ProviderError> parse_tool_request(const ToolCall& call);

using ToolExecutor = std::function<Result<ToolOutput, ProviderError>(const ToolRequest&)>;
using ProgressCallback =
    std::function<void(const std::string& status, const std::optional<std::string>& detail,
                       const std::vector<Source>& sources)>;

struct AgentRunResult {
  std::vector<ChatMessage> history_without_final_answer;
  std::vector<Source> sources;
  std::string final_answer;
};

[[nodiscard]] Result<AgentRunResult, ProviderError>
run(LlmProvider& provider, GenerationRequest request, const ToolContext& context,
    bool explicit_research, std::vector<Source> sources, const CancellationToken& cancellation,
    const GenerationCallback& on_event, const ToolExecutor& execute,
    const ProgressCallback& on_progress);

} // namespace templlm::core::agent
