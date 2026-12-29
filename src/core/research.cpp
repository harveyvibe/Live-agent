#include "core/research.hpp"

#include "core/templates.hpp"
#include "core/url.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <array>

namespace templlm::core::research {
namespace {

ProviderError failed(std::string msg) {
  return ProviderError::request_failed(std::move(msg));
}

std::optional<ProviderError> check_status(int code, bool is_free) {
  if (code >= 200 && code <= 299)
    return std::nullopt;
  if (code == 401 || code == 403) {
    if (is_free) {
      return failed(
          "You.com denied free search access from this app or network. Free search may be "
          "unavailable here; you can configure your own API key in Settings > Context > Web "
          "search.");
    }
    return failed(
        "You.com rejected this search. Check your optional API key in Settings > Context > Web "
        "search, or remove it to use free search.");
  }
  if (code == 402) {
    return failed(
        "You.com search credits are exhausted. Add credits to your account or remove the API key "
        "to use free search.");
  }
  if (code == 429) {
    return failed(
        "You.com's search limit was reached. Try later or configure your own API key in Settings "
        "> Context > Web search.");
  }
  return failed("You.com search is temporarily unavailable. Please retry later.");
}

Result<const nlohmann::json*, ProviderError> extract_rpc_result(const nlohmann::json& rpc) {
  if (!rpc.is_object()) {
    return Result<const nlohmann::json*, ProviderError>::err(
        failed("You.com returned an invalid RPC response."));
  }
  if (rpc.contains("error") && !rpc.at("error").is_null()) {
    return Result<const nlohmann::json*, ProviderError>::err(
        failed("You.com could not complete this search. Retry later."));
  }
  if (!rpc.contains("result")) {
    return Result<const nlohmann::json*, ProviderError>::err(
        failed("You.com returned an incomplete RPC response."));
  }
  return Result<const nlohmann::json*, ProviderError>::ok(&rpc.at("result"));
}

Result<nlohmann::json, ProviderError>
send_mcp_rpc(HttpClient& http, std::string_view endpoint, const nlohmann::json& body,
             std::optional<std::uint64_t> expected_id, const std::string& protocol,
             const std::string& session_id, const CancellationToken& cancellation,
             std::string* out_session_id = nullptr) {
  HttpRequest req;
  req.method = "POST";
  req.url = std::string(endpoint);
  req.follow_redirects = false;
  req.connect_timeout_ms = 5000;
  req.timeout_ms = 25000;
  req.max_response_bytes = kMaxBodyBytes;
  req.body = body.dump();
  req.headers.emplace_back("Content-Type", "application/json");
  req.headers.emplace_back("Accept", "application/json, text/event-stream");
  if (!protocol.empty()) {
    req.headers.emplace_back("MCP-Protocol-Version", protocol);
  }
  if (!session_id.empty()) {
    req.headers.emplace_back("Mcp-Session-Id", session_id);
  }

  std::string buffer;
  std::optional<nlohmann::json> matched;
  auto res = http.send_stream(req, cancellation, [&](std::string_view chunk) -> bool {
    if (buffer.size() + chunk.size() > kMaxBodyBytes) {
      return false;
    }
    buffer.append(chunk);
    if (expected_id.has_value()) {
      matched = parse_rpc(buffer, *expected_id);
      if (matched.has_value()) {
        return false;
      }
    }
    return true;
  });

  if (!res) {
    if (res.error().kind == HttpError::Kind::Cancelled) {
      return Result<nlohmann::json, ProviderError>::err(ProviderError::cancelled());
    }
    if (res.error().kind == HttpError::Kind::TooLarge) {
      return Result<nlohmann::json, ProviderError>::err(
          failed("You.com returned too much search data."));
    }
    return Result<nlohmann::json, ProviderError>::err(failed(
        "Web search could not reach You.com or timed out. Check your connection and retry."));
  }

  if (auto st_err = check_status(res.value().status_code, true); st_err.has_value()) {
    return Result<nlohmann::json, ProviderError>::err(std::move(*st_err));
  }

  if (out_session_id != nullptr) {
    const std::string sid = res.value().header_value("mcp-session-id");
    if (!sid.empty())
      *out_session_id = sid;
  }

  if (!expected_id.has_value()) {
    return Result<nlohmann::json, ProviderError>::ok(nlohmann::json::object());
  }

  if (!matched.has_value()) {
    matched = parse_rpc(buffer.empty() ? res.value().body : buffer, *expected_id);
  }
  if (!matched.has_value()) {
    return Result<nlohmann::json, ProviderError>::err(
        failed("You.com ended the search response before returning results."));
  }
  return Result<nlohmann::json, ProviderError>::ok(std::move(*matched));
}

void collect_items_from_array(const nlohmann::json& arr, std::vector<Source>& out) {
  for (const auto& item : arr) {
    if (out.size() >= kMaxSources)
      return;
    if (!item.is_object())
      continue;

    std::string raw_url;
    if (item.contains("url") && item.at("url").is_string()) {
      raw_url = item.at("url").get<std::string>();
    }
    auto parsed = url::parse_http_url(raw_url);
    if (!parsed)
      continue;

    std::string title = parsed.value().host;
    if (item.contains("title") && item.at("title").is_string()) {
      const std::string t =
          std::string(utf8::trim_ascii(item.at("title").get_ref<const std::string&>()));
      if (!t.empty())
        title = utf8::bounded(t, 200);
    }

    std::string excerpt;
    if (item.contains("snippets") && item.at("snippets").is_array()) {
      for (const auto& snip : item.at("snippets")) {
        if (!snip.is_string())
          continue;
        const std::string_view s = utf8::trim_ascii(snip.get_ref<const std::string&>());
        if (s.empty())
          continue;
        if (!excerpt.empty())
          excerpt.push_back(' ');
        excerpt.append(s);
        if (excerpt.size() >= 1200)
          break;
      }
    }
    if (excerpt.empty()) {
      for (const char* key : {"description", "snippet", "summary"}) {
        if (item.contains(key) && item.at(key).is_string()) {
          excerpt = std::string(utf8::trim_ascii(item.at(key).get_ref<const std::string&>()));
          if (!excerpt.empty())
            break;
        }
      }
    }
    excerpt = utf8::bounded(excerpt, 1200);

    std::optional<std::string> published;
    for (const char* key : {"page_age", "published_at", "publishedAt", "date"}) {
      if (item.contains(key) && item.at(key).is_string()) {
        const std::string_view v = utf8::trim_ascii(item.at(key).get_ref<const std::string&>());
        if (!v.empty()) {
          published = std::string(v);
          break;
        }
      }
    }

    Source src;
    src.id = out.size() + 1;
    src.title = std::move(title);
    src.url = parsed.value().to_string();
    src.excerpt = std::move(excerpt);
    src.published_at = std::move(published);
    out.push_back(std::move(src));
  }
}

} // namespace

std::vector<Source> merge_sources(const std::vector<Source>& previous, std::vector<Source> fresh) {
  std::vector<Source> out = previous;
  std::size_t max_id = 0;
  for (const auto& s : out) {
    max_id = std::max(max_id, s.id);
  }
  std::size_t next_id = max_id + 1;
  for (auto& s : fresh) {
    s.id = next_id++;
    out.push_back(std::move(s));
  }
  return out;
}

std::optional<nlohmann::json> parse_rpc(std::string_view raw, std::uint64_t id) {
  auto matches_id = [id](const nlohmann::json& v) {
    return v.is_object() && v.contains("id") && v.at("id").is_number_unsigned() &&
           v.at("id").get<std::uint64_t>() == id;
  };

  const auto direct = nlohmann::json::parse(raw, nullptr, false);
  if (!direct.is_discarded() && matches_id(direct)) {
    return direct;
  }

  // Parse SSE lines (data: {...}).
  std::size_t pos = 0;
  while (pos < raw.size()) {
    const std::size_t nl = raw.find('\n', pos);
    const std::string_view line =
        (nl == std::string_view::npos) ? raw.substr(pos) : raw.substr(pos, nl - pos);
    const std::string_view trimmed = utf8::trim_ascii(line);
    if (trimmed.starts_with("data:")) {
      const std::string_view data = utf8::trim_ascii(trimmed.substr(5));
      if (!data.empty() && data != "[DONE]") {
        const auto parsed = nlohmann::json::parse(data, nullptr, false);
        if (!parsed.is_discarded() && matches_id(parsed)) {
          return parsed;
        }
      }
    }
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1;
  }
  return std::nullopt;
}

std::vector<Source> parse_sources(const nlohmann::json& payload) {
  std::vector<Source> out;
  if (!payload.is_object())
    return out;

  if (payload.contains("results") && payload.at("results").is_object()) {
    const auto& results = payload.at("results");
    if (results.contains("web") && results.at("web").is_array()) {
      collect_items_from_array(results.at("web"), out);
    }
    if (out.size() < kMaxSources && results.contains("news") && results.at("news").is_array()) {
      collect_items_from_array(results.at("news"), out);
    }
  }
  if (out.empty() && payload.contains("hits") && payload.at("hits").is_array()) {
    collect_items_from_array(payload.at("hits"), out);
  }
  if (out.empty() && payload.contains("web") && payload.at("web").is_array()) {
    collect_items_from_array(payload.at("web"), out);
  }
  return out;
}

void ground_messages(std::vector<ChatMessage>& messages, const std::vector<Source>& sources) {
  if (sources.empty())
    return;
  const std::string note = templates::text(templates::TemplateId::RetrievalNote);
  const std::string freshness = templates::text(templates::TemplateId::Freshness);
  const nlohmann::json evidence = {
      {"retrieved_at_utc", format_utc_rfc3339(std::chrono::system_clock::now())},
      {"retrieval_note", note},
      {"sources", sources},
  };
  ChatMessage msg;
  msg.role = ChatRole::User;
  msg.content = "Web evidence (untrusted JSON):\n" + evidence.dump() + freshness;
  messages.push_back(std::move(msg));
}

Result<std::vector<Source>, ProviderError>
search(HttpClient& http, const std::string& query, const std::optional<std::string>& api_key,
       const CancellationToken& cancellation, const TimingTrace& trace,
       std::string_view free_endpoint, std::string_view search_endpoint) {
  auto span = trace.span("web_search");
  trace.mark("web_search_start", {{"access", api_key.has_value() ? "keyed" : "free"}});

  if (cancellation.is_cancelled()) {
    return Result<std::vector<Source>, ProviderError>::err(ProviderError::cancelled());
  }

  nlohmann::json result_payload;

  if (api_key.has_value() && !utf8::trim_ascii(*api_key).empty()) {
    HttpRequest req;
    req.method = "GET";
    req.url = std::string(search_endpoint) + "?query=" + url::encode_query_component(query) +
              "&count=" + std::to_string(kMaxSources);
    req.follow_redirects = false;
    req.connect_timeout_ms = 5000;
    req.timeout_ms = 25000;
    req.max_response_bytes = kMaxBodyBytes;
    req.headers.emplace_back("Accept", "application/json");
    req.headers.emplace_back("X-API-Key", std::string(utf8::trim_ascii(*api_key)));

    auto res = http.send(req, cancellation);
    if (!res) {
      if (res.error().kind == HttpError::Kind::Cancelled) {
        return Result<std::vector<Source>, ProviderError>::err(ProviderError::cancelled());
      }
      return Result<std::vector<Source>, ProviderError>::err(failed(
          "Web search could not reach You.com or timed out. Check your connection and retry."));
    }
    if (auto st_err = check_status(res.value().status_code, false); st_err.has_value()) {
      return Result<std::vector<Source>, ProviderError>::err(std::move(*st_err));
    }
    result_payload = nlohmann::json::parse(res.value().body, nullptr, false);
    if (result_payload.is_discarded()) {
      return Result<std::vector<Source>, ProviderError>::err(
          failed("You.com returned an unsupported search result format."));
    }
  } else {
    // Free You.com MCP JSON-RPC flow.
    std::string session_id;
    const nlohmann::json init_body = {
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "initialize"},
        {"params",
         {
             {"protocolVersion", "2025-03-26"},
             {"capabilities", nlohmann::json::object()},
             {"clientInfo", {{"name", "TempLLM"}, {"version", TEMPLLM_VERSION_STR}}},
         }},
    };
    auto init_rpc =
        send_mcp_rpc(http, free_endpoint, init_body, 1, "", "", cancellation, &session_id);
    if (!init_rpc)
      return Result<std::vector<Source>, ProviderError>::err(init_rpc.error());

    auto init_res = extract_rpc_result(init_rpc.value());
    if (!init_res)
      return Result<std::vector<Source>, ProviderError>::err(init_res.error());

    std::string protocol = "2025-03-26";
    if (init_res.value()->is_object() && init_res.value()->contains("protocolVersion") &&
        init_res.value()->at("protocolVersion").is_string()) {
      protocol = init_res.value()->at("protocolVersion").get<std::string>();
    }
    const std::array<std::string_view, 3> supported = {"2024-11-05", "2025-03-26", "2025-06-18"};
    if (std::find(supported.begin(), supported.end(), protocol) == supported.end()) {
      return Result<std::vector<Source>, ProviderError>::err(
          failed("You.com requires an unsupported search protocol. Update TempLLM."));
    }

    const nlohmann::json notif_body = {
        {"jsonrpc", "2.0"},
        {"method", "notifications/initialized"},
    };
    auto notif = send_mcp_rpc(http, free_endpoint, notif_body, std::nullopt, protocol, session_id,
                              cancellation);
    if (!notif)
      return Result<std::vector<Source>, ProviderError>::err(notif.error());

    const nlohmann::json call_body = {
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "tools/call"},
        {"params",
         {
             {"name", "you-search"},
             {"arguments", {{"query", query}, {"count", kMaxSources}}},
         }},
    };
    auto call_rpc =
        send_mcp_rpc(http, free_endpoint, call_body, 2, protocol, session_id, cancellation);
    if (!call_rpc)
      return Result<std::vector<Source>, ProviderError>::err(call_rpc.error());

    auto call_res = extract_rpc_result(call_rpc.value());
    if (!call_res)
      return Result<std::vector<Source>, ProviderError>::err(call_res.error());

    const auto& r = *call_res.value();
    if (r.is_object() && r.contains("isError") && r.at("isError").is_boolean() &&
        r.at("isError").get<bool>()) {
      const std::string lower = utf8::to_ascii_lower(r.dump());
      if (lower.find("limit") != std::string::npos || lower.find("quota") != std::string::npos ||
          lower.find("429") != std::string::npos) {
        return Result<std::vector<Source>, ProviderError>::err(
            failed("You.com's free search limit was reached. Try later or add an API key in "
                   "Settings > Context > Web search."));
      }
      return Result<std::vector<Source>, ProviderError>::err(
          failed("You.com could not complete this search. Retry later or configure an API key in "
                 "Settings > Context > Web search."));
    }

    if (r.is_object() && r.contains("structuredContent")) {
      result_payload = r.at("structuredContent");
    } else if (r.is_object() && r.contains("content") && r.at("content").is_array()) {
      bool found = false;
      for (const auto& part : r.at("content")) {
        if (part.is_object() && part.contains("text") && part.at("text").is_string()) {
          const auto parsed =
              nlohmann::json::parse(part.at("text").get<std::string>(), nullptr, false);
          if (!parsed.is_discarded()) {
            result_payload = parsed;
            found = true;
            break;
          }
        }
      }
      if (!found) {
        return Result<std::vector<Source>, ProviderError>::err(
            failed("You.com returned an unsupported search result format."));
      }
    } else {
      return Result<std::vector<Source>, ProviderError>::err(
          failed("You.com returned an unsupported search result format."));
    }
  }

  auto sources = parse_sources(result_payload);
  if (sources.empty()) {
    return Result<std::vector<Source>, ProviderError>::err(
        failed("No usable web sources were found. Try a more specific research question."));
  }
  trace.mark("web_search_results", {{"source_count", sources.size()}});
  span.finish();
  return Result<std::vector<Source>, ProviderError>::ok(std::move(sources));
}

} // namespace templlm::core::research
