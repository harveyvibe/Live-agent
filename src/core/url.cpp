#include "core/url.hpp"

#include "core/utf8.hpp"

#include <array>
#include <charconv>
#include <vector>

namespace snippet::core::url {
namespace {

bool parse_ipv4_octets(std::string_view ip, std::array<std::uint8_t, 4>& out) {
  std::size_t pos = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    const std::size_t dot = ip.find('.', pos);
    const std::string_view part =
        (dot == std::string_view::npos) ? ip.substr(pos) : ip.substr(pos, dot - pos);
    if (part.empty() || part.size() > 3)
      return false;
    if (part.size() > 1 && part[0] == '0')
      return false;
    for (char c : part) {
      if (c < '0' || c > '9')
        return false;
    }
    int val = 0;
    const auto [ptr, ec] = std::from_chars(part.data(), part.data() + part.size(), val);
    if (ec != std::errc{} || ptr != part.data() + part.size() || val < 0 || val > 255) {
      return false;
    }
    out[i] = static_cast<std::uint8_t>(val);
    if (i < 3) {
      if (dot == std::string_view::npos)
        return false;
      pos = dot + 1;
    } else if (dot != std::string_view::npos) {
      return false;
    }
  }
  return true;
}

bool is_public_v4_octets(const std::array<std::uint8_t, 4>& o) {
  const std::uint8_t a = o[0], b = o[1], c = o[2];
  if (a == 0)
    return false; // 0.0.0.0/8
  if (a == 10)
    return false; // 10.0.0.0/8
  if (a == 100 && b >= 64 && b <= 127)
    return false; // 100.64.0.0/10 CGNAT
  if (a == 127)
    return false; // 127.0.0.0/8 loopback
  if (a == 169 && b == 254)
    return false; // 169.254.0.0/16 link-local
  if (a == 172 && b >= 16 && b <= 31)
    return false; // 172.16.0.0/12
  if (a == 192 && b == 0 && c == 0)
    return false; // 192.0.0.0/24 IETF protocol
  if (a == 192 && b == 0 && c == 2)
    return false; // 192.0.2.0/24 TEST-NET-1
  if (a == 192 && b == 168)
    return false; // 192.168.0.0/16
  if (a == 198 && (b == 18 || b == 19))
    return false; // 198.18.0.0/15 benchmark
  if (a == 198 && b == 51 && c == 100)
    return false; // 198.51.100.0/24 TEST-NET-2
  if (a == 203 && b == 0 && c == 113)
    return false; // 203.0.113.0/24 TEST-NET-3
  if (a >= 224)
    return false; // multicast + reserved + broadcast
  return true;
}

bool parse_hex_group(std::string_view s, std::uint16_t& out) {
  if (s.empty() || s.size() > 4)
    return false;
  std::uint32_t val = 0;
  for (char ch : s) {
    val <<= 4;
    if (ch >= '0' && ch <= '9') {
      val |= static_cast<std::uint32_t>(ch - '0');
    } else if (ch >= 'a' && ch <= 'f') {
      val |= static_cast<std::uint32_t>(ch - 'a' + 10);
    } else if (ch >= 'A' && ch <= 'F') {
      val |= static_cast<std::uint32_t>(ch - 'A' + 10);
    } else {
      return false;
    }
  }
  out = static_cast<std::uint16_t>(val);
  return true;
}

bool parse_ipv6_bytes(std::string_view raw, std::array<std::uint8_t, 16>& out) {
  // Strip optional zone ID (%eth0).
  if (const std::size_t zone = raw.find('%'); zone != std::string_view::npos) {
    raw = raw.substr(0, zone);
  }
  if (raw.empty())
    return false;

  const std::size_t dbl = raw.find("::");
  if (dbl != std::string_view::npos && raw.find("::", dbl + 2) != std::string_view::npos) {
    return false;
  }

  auto parse_side = [](std::string_view side, std::vector<std::uint16_t>& groups,
                       bool allow_ipv4_tail) -> bool {
    if (side.empty())
      return true;
    std::size_t pos = 0;
    while (pos <= side.size()) {
      const std::size_t colon = side.find(':', pos);
      const std::string_view part =
          (colon == std::string_view::npos) ? side.substr(pos) : side.substr(pos, colon - pos);
      if (part.empty())
        return false;
      if (allow_ipv4_tail && colon == std::string_view::npos &&
          part.find('.') != std::string_view::npos) {
        std::array<std::uint8_t, 4> v4{};
        if (!parse_ipv4_octets(part, v4))
          return false;
        groups.push_back(static_cast<std::uint16_t>((v4[0] << 8) | v4[1]));
        groups.push_back(static_cast<std::uint16_t>((v4[2] << 8) | v4[3]));
        return true;
      }
      std::uint16_t g = 0;
      if (!parse_hex_group(part, g))
        return false;
      groups.push_back(g);
      if (colon == std::string_view::npos)
        break;
      pos = colon + 1;
    }
    return true;
  };

  std::vector<std::uint16_t> left;
  std::vector<std::uint16_t> right;
  if (dbl == std::string_view::npos) {
    if (!parse_side(raw, left, true) || left.size() != 8)
      return false;
  } else {
    if (!parse_side(raw.substr(0, dbl), left, false))
      return false;
    if (!parse_side(raw.substr(dbl + 2), right, true))
      return false;
    if (left.size() + right.size() >= 8)
      return false;
  }

  std::array<std::uint16_t, 8> words{};
  for (std::size_t i = 0; i < left.size(); ++i) {
    words[i] = left[i];
  }
  const std::size_t right_start = 8 - right.size();
  for (std::size_t i = 0; i < right.size(); ++i) {
    words[right_start + i] = right[i];
  }
  for (std::size_t i = 0; i < 8; ++i) {
    out[i * 2] = static_cast<std::uint8_t>(words[i] >> 8);
    out[i * 2 + 1] = static_cast<std::uint8_t>(words[i] & 0xFF);
  }
  return true;
}

std::string normalize_path(std::string_view raw_path) {
  std::string path(raw_path);
  std::vector<std::string> segments;
  const bool trailing_slash = !path.empty() && path.back() == '/';
  std::size_t pos = 0;
  while (pos < path.size()) {
    const std::size_t slash = path.find('/', pos);
    const std::string_view seg = (slash == std::string_view::npos)
                                     ? std::string_view(path).substr(pos)
                                     : std::string_view(path).substr(pos, slash - pos);
    if (seg == "..") {
      if (!segments.empty())
        segments.pop_back();
    } else if (!seg.empty() && seg != ".") {
      segments.emplace_back(seg);
    }
    if (slash == std::string_view::npos)
      break;
    pos = slash + 1;
  }

  std::string out = "/";
  for (std::size_t i = 0; i < segments.size(); ++i) {
    if (i > 0)
      out.push_back('/');
    out.append(segments[i]);
  }
  if (trailing_slash && out.size() > 1) {
    out.push_back('/');
  }
  return out;
}

} // namespace

std::string ParsedUrl::to_string() const {
  std::string out = scheme + "://" + format_host_header();
  if (explicit_port.has_value()) {
    const bool is_default =
        (scheme == "http" && *explicit_port == 80) || (scheme == "https" && *explicit_port == 443);
    if (!is_default) {
      out.push_back(':');
      out.append(std::to_string(*explicit_port));
    }
  }
  out.append(path_and_query.empty() ? "/" : path_and_query);
  return out;
}

std::string ParsedUrl::origin() const {
  std::string out = scheme + "://" + format_host_header();
  if (explicit_port.has_value()) {
    const bool is_default =
        (scheme == "http" && *explicit_port == 80) || (scheme == "https" && *explicit_port == 443);
    if (!is_default) {
      out.push_back(':');
      out.append(std::to_string(*explicit_port));
    }
  }
  return out;
}

Result<ParsedUrl> parse_http_url(std::string_view raw) {
  const std::string_view trimmed = utf8::trim_ascii(raw);
  if (trimmed.empty()) {
    return Result<ParsedUrl>::err("URL cannot be empty.");
  }
  for (char ch : trimmed) {
    if (static_cast<unsigned char>(ch) <= 0x1F || ch == 0x7F) {
      return Result<ParsedUrl>::err("URL contains control characters.");
    }
  }

  const std::size_t scheme_end = trimmed.find("://");
  if (scheme_end == std::string_view::npos) {
    return Result<ParsedUrl>::err("URL must start with http:// or https://.");
  }
  const std::string scheme = utf8::to_ascii_lower(trimmed.substr(0, scheme_end));
  if (scheme != "http" && scheme != "https") {
    return Result<ParsedUrl>::err("Only http:// and https:// URLs are supported.");
  }

  std::string_view rest = trimmed.substr(scheme_end + 3);
  // Strip fragment.
  if (const std::size_t hash = rest.find('#'); hash != std::string_view::npos) {
    rest = rest.substr(0, hash);
  }

  const std::size_t path_pos = rest.find_first_of("/?");
  std::string_view authority =
      (path_pos == std::string_view::npos) ? rest : rest.substr(0, path_pos);
  std::string_view path_and_query =
      (path_pos == std::string_view::npos) ? std::string_view("/") : rest.substr(path_pos);

  if (authority.empty()) {
    return Result<ParsedUrl>::err("URL is missing a host.");
  }

  ParsedUrl parsed;
  parsed.scheme = scheme;

  // Detect credentials (user:pass@host).
  if (const std::size_t at = authority.rfind('@'); at != std::string_view::npos) {
    parsed.has_userinfo = true;
    authority = authority.substr(at + 1);
  }
  if (authority.empty()) {
    return Result<ParsedUrl>::err("URL is missing a host.");
  }

  std::string_view host_part;
  std::string_view port_part;
  if (authority.front() == '[') {
    const std::size_t close = authority.find(']');
    if (close == std::string_view::npos) {
      return Result<ParsedUrl>::err("Malformed IPv6 literal in URL.");
    }
    parsed.is_ipv6 = true;
    host_part = authority.substr(1, close - 1);
    std::string_view after = authority.substr(close + 1);
    if (!after.empty()) {
      if (after.front() != ':') {
        return Result<ParsedUrl>::err("Malformed port after IPv6 literal.");
      }
      port_part = after.substr(1);
    }
    std::array<std::uint8_t, 16> dummy{};
    if (!parse_ipv6_bytes(host_part, dummy)) {
      return Result<ParsedUrl>::err("Invalid IPv6 address in URL.");
    }
  } else {
    const std::size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
      host_part = authority.substr(0, colon);
      port_part = authority.substr(colon + 1);
      if (host_part.find(':') != std::string_view::npos) {
        return Result<ParsedUrl>::err("IPv6 literals in URLs must be enclosed in brackets.");
      }
    } else {
      host_part = authority;
    }
  }

  if (host_part.empty()) {
    return Result<ParsedUrl>::err("URL is missing a host.");
  }
  for (char c : host_part) {
    if (utf8::is_ascii_whitespace(c) || c == '\\') {
      return Result<ParsedUrl>::err("URL host contains invalid characters.");
    }
  }
  parsed.host = utf8::to_ascii_lower(host_part);

  if (!port_part.empty()) {
    int port_val = 0;
    for (char c : port_part) {
      if (c < '0' || c > '9') {
        return Result<ParsedUrl>::err("URL port must be numeric.");
      }
    }
    const auto [ptr, ec] =
        std::from_chars(port_part.data(), port_part.data() + port_part.size(), port_val);
    if (ec != std::errc{} || ptr != port_part.data() + port_part.size() || port_val < 1 ||
        port_val > 65535) {
      return Result<ParsedUrl>::err("URL port is out of range (1-65535).");
    }
    parsed.explicit_port = static_cast<std::uint16_t>(port_val);
  }

  if (path_and_query.empty()) {
    parsed.path_and_query = "/";
  } else if (path_and_query.front() == '?') {
    parsed.path_and_query = "/" + std::string(path_and_query);
  } else {
    parsed.path_and_query = std::string(path_and_query);
  }

  return Result<ParsedUrl>::ok(std::move(parsed));
}

std::string encode_query_component(std::string_view raw) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(raw.size() * 2);
  for (unsigned char c : raw) {
    const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
    if (unreserved) {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[(c >> 4) & 0x0F]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

std::optional<std::string> resolve_relative_url(const ParsedUrl& base, std::string_view href) {
  const std::string_view trimmed = utf8::trim_ascii(href);
  if (trimmed.empty() || trimmed.front() == '#') {
    return std::nullopt;
  }

  // Protocol-relative URL.
  if (trimmed.size() >= 2 && trimmed[0] == '/' && trimmed[1] == '/') {
    auto resolved = parse_http_url(base.scheme + ":" + std::string(trimmed));
    if (!resolved)
      return std::nullopt;
    return resolved.value().to_string();
  }

  // Absolute URL with scheme.
  if (const std::size_t colon = trimmed.find(':'); colon != std::string_view::npos) {
    const std::size_t slash = trimmed.find_first_of("/?#");
    if (slash == std::string_view::npos || colon < slash) {
      const std::string scheme = utf8::to_ascii_lower(trimmed.substr(0, colon));
      if (scheme != "http" && scheme != "https") {
        return std::nullopt;
      }
      auto resolved = parse_http_url(trimmed);
      if (!resolved)
        return std::nullopt;
      return resolved.value().to_string();
    }
  }

  // Strip fragment from relative ref.
  std::string_view rel = trimmed;
  if (const std::size_t hash = rel.find('#'); hash != std::string_view::npos) {
    rel = rel.substr(0, hash);
  }
  if (rel.empty())
    return std::nullopt;

  // Absolute path on same origin.
  if (rel.front() == '/') {
    const std::size_t q = rel.find('?');
    const std::string_view path_part = (q == std::string_view::npos) ? rel : rel.substr(0, q);
    const std::string_view query_part =
        (q == std::string_view::npos) ? std::string_view{} : rel.substr(q);
    return base.origin() + normalize_path(path_part) + std::string(query_part);
  }

  // Query-only relative ref.
  if (rel.front() == '?') {
    const std::size_t base_q = base.path_and_query.find('?');
    const std::string_view base_path =
        (base_q == std::string_view::npos)
            ? std::string_view(base.path_and_query)
            : std::string_view(base.path_and_query).substr(0, base_q);
    return base.origin() + std::string(base_path) + std::string(rel);
  }

  // Relative path.
  const std::size_t base_q = base.path_and_query.find('?');
  const std::string_view base_path = (base_q == std::string_view::npos)
                                         ? std::string_view(base.path_and_query)
                                         : std::string_view(base.path_and_query).substr(0, base_q);
  const std::size_t last_slash = base_path.rfind('/');
  const std::string_view dir = (last_slash == std::string_view::npos)
                                   ? std::string_view("/")
                                   : base_path.substr(0, last_slash + 1);

  const std::size_t q = rel.find('?');
  const std::string_view rel_path = (q == std::string_view::npos) ? rel : rel.substr(0, q);
  const std::string_view rel_query =
      (q == std::string_view::npos) ? std::string_view{} : rel.substr(q);
  return base.origin() + normalize_path(std::string(dir) + std::string(rel_path)) +
         std::string(rel_query);
}

bool is_public_ipv4(std::string_view ip) {
  std::array<std::uint8_t, 4> o{};
  if (!parse_ipv4_octets(ip, o))
    return false;
  return is_public_v4_octets(o);
}

bool is_public_ipv6(std::string_view ip) {
  std::array<std::uint8_t, 16> b{};
  if (!parse_ipv6_bytes(ip, b))
    return false;

  // Unspecified (::) and loopback (::1).
  bool all_zero_prefix = true;
  for (std::size_t i = 0; i < 15; ++i) {
    if (b[i] != 0) {
      all_zero_prefix = false;
      break;
    }
  }
  if (all_zero_prefix && (b[15] == 0 || b[15] == 1))
    return false;

  // IPv4-mapped (::ffff:0:0/96) and IPv4-compatible (::/96).
  bool zero_10 = true;
  for (std::size_t i = 0; i < 10; ++i) {
    if (b[i] != 0) {
      zero_10 = false;
      break;
    }
  }
  if (zero_10 && ((b[10] == 0xFF && b[11] == 0xFF) || (b[10] == 0 && b[11] == 0))) {
    const std::array<std::uint8_t, 4> v4{b[12], b[13], b[14], b[15]};
    return is_public_v4_octets(v4);
  }

  // Unique local (fc00::/7).
  if ((b[0] & 0xFE) == 0xFC)
    return false;
  // Link-local (fe80::/10).
  if (b[0] == 0xFE && (b[1] & 0xC0) == 0x80)
    return false;
  // Multicast (ff00::/8).
  if (b[0] == 0xFF)
    return false;
  // Documentation (2001:db8::/32).
  if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0D && b[3] == 0xB8)
    return false;
  // Discard prefix (100::/64).
  if (b[0] == 0x01 && b[1] == 0x00 && b[2] == 0 && b[3] == 0 && b[4] == 0 && b[5] == 0 &&
      b[6] == 0 && b[7] == 0) {
    return false;
  }
  // Global unicast starts with 2000::/3.
  return (b[0] & 0xE0) == 0x20;
}

bool is_public_ip(std::string_view ip) {
  return is_public_ipv4(ip) || is_public_ipv6(ip);
}

bool is_ip_literal(std::string_view host) {
  std::array<std::uint8_t, 4> v4{};
  if (parse_ipv4_octets(host, v4))
    return true;
  std::array<std::uint8_t, 16> v6{};
  return parse_ipv6_bytes(host, v6);
}

} // namespace snippet::core::url
