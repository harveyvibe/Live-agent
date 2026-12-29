#pragma once

#include "core/conversation.hpp"
#include "core/http_client.hpp"
#include "core/provider.hpp"
#include "core/result.hpp"
#include "core/timing.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace templlm::core::research {

inline constexpr std::string_view kFreeEndpoint = "https://api.you.com/mcp?profile=free";
inline constexpr std::string_view kSearchEndpoint = "https://ydc-index.io/v1/search";
inline constexpr std::size_t kMaxBodyBytes = 2 * 1024 * 1024;
inline constexpr std::size_t kMaxSources = 5;

// Merges freshly retrieved sources, assigning monotonically increasing stable IDs.
[[nodiscard]] std::vector<Source> merge_sources(const std::vector<Source>& previous,
                                                std::vector<Source> fresh);

// Parses either a direct JSON-RPC object or an SSE event stream for a matching RPC id.
[[nodiscard]] std::optional<nlohmann::json> parse_rpc(std::string_view raw, std::uint64_t id);

// Parses normalized You.com search sources from either MCP structuredContent or REST response.
[[nodiscard]] std::vector<Source> parse_sources(const nlohmann::json& payload);

// Appends untrusted web evidence JSON and freshness context to messages.
void ground_messages(std::vector<ChatMessage>& messages, const std::vector<Source>& sources);

// Executes search against You.com (free MCP when api_key is empty, keyed REST otherwise).
[[nodiscard]] Result<std::vector<Source>, ProviderError>
search(HttpClient& http, const std::string& query, const std::optional<std::string>& api_key,
       const CancellationToken& cancellation, const TimingTrace& trace = TimingTrace{},
       std::string_view free_endpoint = kFreeEndpoint,
       std::string_view search_endpoint = kSearchEndpoint);

} // namespace templlm::core::research
