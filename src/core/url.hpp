#pragma once

#include "core/result.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace snippet::core::url {

struct ParsedUrl {
  std::string scheme; // lowercase: "http" or "https"
  std::string host;   // lowercase; IPv6 literal without brackets
  bool is_ipv6 = false;
  std::optional<std::uint16_t> explicit_port;
  std::string path_and_query; // starts with '/', fragment stripped
  bool has_userinfo = false;

  [[nodiscard]] std::uint16_t effective_port() const noexcept {
    if (explicit_port.has_value())
      return *explicit_port;
    return scheme == "https" ? 443 : 80;
  }

  [[nodiscard]] std::string format_host_header() const {
    return is_ipv6 ? ("[" + host + "]") : host;
  }

  [[nodiscard]] std::string to_string() const;
  [[nodiscard]] std::string origin() const;
};

// Parses an HTTP/HTTPS URL, stripping fragments and lowercasing scheme/host.
[[nodiscard]] Result<ParsedUrl> parse_http_url(std::string_view raw);

// Percent-encodes a query parameter component.
[[nodiscard]] std::string encode_query_component(std::string_view raw);

// Resolves a relative href against an already-parsed HTTP/HTTPS base URL.
// Rejects non-HTTP(S) schemes (javascript:, data:, etc.).
[[nodiscard]] std::optional<std::string> resolve_relative_url(const ParsedUrl& base,
                                                              std::string_view href);

// Returns true if the string is a valid IPv4 literal and globally routable/public.
[[nodiscard]] bool is_public_ipv4(std::string_view ip);

// Returns true if the string is a valid IPv6 literal and globally routable/public.
[[nodiscard]] bool is_public_ipv6(std::string_view ip);

// Returns true if ip is a valid IPv4 or IPv6 literal that is publicly routable.
[[nodiscard]] bool is_public_ip(std::string_view ip);

// Returns true if input parses as an IPv4 or IPv6 literal.
[[nodiscard]] bool is_ip_literal(std::string_view host);

} // namespace snippet::core::url
