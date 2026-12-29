#pragma once

#include "core/http_client.hpp"
#include "core/provider.hpp"
#include "core/result.hpp"
#include "core/url.hpp"

#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace templlm::core::webpage {

inline constexpr std::size_t kMaxBodyBytes = 2 * 1024 * 1024;
inline constexpr std::size_t kMaxContentBytes = 6000;
inline constexpr int kMaxRedirects = 4;

struct Webpage {
  std::string requested_url;
  std::string final_url;
  std::string title;
  std::string content;
  std::string retrieved_at_utc;
  bool truncated = false;
};

// Validates HTTP/HTTPS scheme, standard web ports (80/443), no credentials, and public IP literals.
[[nodiscard]] Result<url::ParsedUrl, ProviderError> validate_url(std::string_view raw_url);

// Ensures DNS resolution returned at least one IP and EVERY resolved IP is globally public.
[[nodiscard]] Result<void, ProviderError>
validate_addresses(const std::vector<std::string>& resolved_ips);

// Heuristic HTML-to-Markdown main-content extractor (strips boilerplate/hidden/script tags,
// resolves relative links, rejects JS shells and login/challenge pages).
[[nodiscard]] Result<Webpage, ProviderError> extract_html_markdown(std::string_view html,
                                                                   std::string_view requested_url,
                                                                   std::string_view final_url);

// Fetches and extracts a public HTML webpage with SSRF protections, DNS pinning, and <=4 redirects.
[[nodiscard]] Result<Webpage, ProviderError> read(HttpClient& http, std::string_view raw_url,
                                                  const CancellationToken& cancellation);

void to_json(nlohmann::json& j, const Webpage& page);

} // namespace templlm::core::webpage
