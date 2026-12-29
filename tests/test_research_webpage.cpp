#include "core/research.hpp"
#include "core/utf8.hpp"
#include "core/webpage.hpp"

#include <doctest/doctest.h>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

using namespace templlm::core;

namespace {

class MockHttpClient final : public HttpClient {
public:
  std::function<Result<HttpResponse, HttpError>(const HttpRequest&, const CancellationToken&)>
      on_send;
  std::function<Result<HttpResponse, HttpError>(const HttpRequest&, const CancellationToken&,
                                                const ChunkCallback&)>
      on_stream;
  std::function<Result<std::vector<std::string>, HttpError>(const std::string&, std::uint16_t)>
      on_resolve;

  std::vector<HttpRequest> recorded;

  Result<HttpResponse, HttpError> send(const HttpRequest& request,
                                       const CancellationToken& cancellation) override {
    recorded.push_back(request);
    if (on_send)
      return on_send(request, cancellation);
    return Result<HttpResponse, HttpError>::err(HttpError{HttpError::Kind::Network, "unmocked"});
  }

  Result<HttpResponse, HttpError> send_stream(const HttpRequest& request,
                                              const CancellationToken& cancellation,
                                              const ChunkCallback& on_chunk) override {
    recorded.push_back(request);
    if (on_stream)
      return on_stream(request, cancellation, on_chunk);
    return Result<HttpResponse, HttpError>::err(HttpError{HttpError::Kind::Network, "unmocked"});
  }

  Result<std::vector<std::string>, HttpError> resolve_host_ips(const std::string& host,
                                                               std::uint16_t port) override {
    if (on_resolve)
      return on_resolve(host, port);
    return Result<std::vector<std::string>, HttpError>::ok({"93.184.216.34"});
  }
};

} // namespace

TEST_CASE("research::parse_rpc handles direct JSON and SSE streams") {
  const std::string direct = R"({"jsonrpc":"2.0","id":7,"result":{"ok":true}})";
  const auto direct_ok = research::parse_rpc(direct, 7);
  REQUIRE(direct_ok.has_value());
  CHECK(direct_ok->at("result").at("ok").get<bool>() == true);
  CHECK(!research::parse_rpc(direct, 8).has_value());

  const std::string sse = "event: message\n"
                          "data: {\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"wrong\":true}}\n\n"
                          "data: [DONE]\n\n"
                          "data: {\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"match\":true}}\n\n";
  const auto sse_ok = research::parse_rpc(sse, 2);
  REQUIRE(sse_ok.has_value());
  CHECK(sse_ok->at("result").at("match").get<bool>() == true);
  CHECK(!research::parse_rpc(sse, 99).has_value());
}

TEST_CASE("research::parse_sources and merge_sources handle MCP, REST, and stable IDs") {
  const nlohmann::json mcp = {
      {"results",
       {
           {"web", nlohmann::json::array({
                       {{"url", "https://example.com/a"},
                        {"title", "Article A"},
                        {"snippets", nlohmann::json::array({"First snippet.", "Second snippet."})},
                        {"page_age", "2026-01-01"}},
                       {{"url", "javascript:alert(1)"}, {"title", "Bad URL"}},
                   })},
           {"news", nlohmann::json::array({
                        {{"url", "https://news.example.com/b"},
                         {"title", "News B"},
                         {"description", "News desc"}},
                    })},
       }},
  };
  const auto mcp_sources = research::parse_sources(mcp);
  REQUIRE(mcp_sources.size() == 2u);
  CHECK(mcp_sources[0].id == 1u);
  CHECK(mcp_sources[0].title == "Article A");
  CHECK(mcp_sources[0].excerpt == "First snippet. Second snippet.");
  REQUIRE(mcp_sources[0].published_at.has_value());
  CHECK(*mcp_sources[0].published_at == "2026-01-01");
  CHECK(mcp_sources[1].id == 2u);
  CHECK(mcp_sources[1].url == "https://news.example.com/b");

  const nlohmann::json rest = {
      {"hits", nlohmann::json::array({
                   {{"url", "https://example.com/1"}, {"title", "H1"}, {"snippet", "S1"}},
                   {{"url", "https://example.com/2"}, {"title", "H2"}, {"snippet", "S2"}},
                   {{"url", "https://example.com/3"}, {"title", "H3"}, {"snippet", "S3"}},
                   {{"url", "https://example.com/4"}, {"title", "H4"}, {"snippet", "S4"}},
                   {{"url", "https://example.com/5"}, {"title", "H5"}, {"snippet", "S5"}},
                   {{"url", "https://example.com/6"}, {"title", "H6"}, {"snippet", "S6"}},
               })},
  };
  const auto rest_sources = research::parse_sources(rest);
  CHECK(rest_sources.size() == research::kMaxSources);

  const auto merged = research::merge_sources(mcp_sources, rest_sources);
  REQUIRE(merged.size() == 7u);
  CHECK(merged[0].id == 1u);
  CHECK(merged[1].id == 2u);
  CHECK(merged[2].id == 3u);
  CHECK(merged[6].id == 7u);
}

TEST_CASE("research::search performs free MCP 3-step handshake and keyed REST") {
  SUBCASE("Free MCP handshake with session header") {
    MockHttpClient http;
    int step = 0;
    http.on_stream =
        [&](const HttpRequest& req, const CancellationToken&,
            const HttpClient::ChunkCallback& on_chunk) -> Result<HttpResponse, HttpError> {
      ++step;
      if (step == 1) {
        const std::string body =
            R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-03-26"}})";
        (void)on_chunk(body);
        return Result<HttpResponse, HttpError>::ok(
            HttpResponse{200, {{"Mcp-Session-Id", "sess-123"}}, body});
      }
      if (step == 2) {
        HttpResponse ok{202, {}, ""};
        bool has_session = false;
        bool has_proto = false;
        for (const auto& [k, v] : req.headers) {
          if (k == "Mcp-Session-Id" && v == "sess-123")
            has_session = true;
          if (k == "MCP-Protocol-Version" && v == "2025-03-26")
            has_proto = true;
        }
        CHECK(has_session);
        CHECK(has_proto);
        return Result<HttpResponse, HttpError>::ok(ok);
      }
      const std::string sse =
          "data: {\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"structuredContent\":"
          "{\"results\":{\"web\":[{\"url\":\"https://example.org/doc\",\"title\":\"Doc\","
          "\"snippets\":[\"Helpful text\"]}]}}}}\n\n";
      (void)on_chunk(sse);
      return Result<HttpResponse, HttpError>::ok(HttpResponse{200, {}, sse});
    };

    CancellationToken cancel;
    const auto res = research::search(http, "cpp20 ranges", std::nullopt, cancel);
    REQUIRE(res.is_ok());
    CHECK(http.recorded.size() == 3u);
    REQUIRE(res.value().size() == 1u);
    CHECK(res.value()[0].url == "https://example.org/doc");
  }

  SUBCASE("Keyed REST request with X-API-Key header") {
    MockHttpClient http;
    http.on_send = [&](const HttpRequest& req,
                       const CancellationToken&) -> Result<HttpResponse, HttpError> {
      CHECK(req.method == "GET");
      CHECK(req.url.find("count=5") != std::string::npos);
      bool found_key = false;
      for (const auto& [k, v] : req.headers) {
        if (k == "X-API-Key" && v == "ydc-secret")
          found_key = true;
      }
      CHECK(found_key);
      return Result<HttpResponse, HttpError>::ok(HttpResponse{
          200,
          {},
          R"({"hits":[{"url":"https://example.com/rest","title":"Rest Hit","description":"D"}]})",
      });
    };

    CancellationToken cancel;
    const auto res = research::search(http, "hello world", std::string("ydc-secret"), cancel);
    REQUIRE(res.is_ok());
    REQUIRE(res.value().size() == 1u);
    CHECK(res.value()[0].title == "Rest Hit");
  }

  SUBCASE("Status error mapping for 401, 402, 429") {
    auto check_status = [](int status, std::optional<std::string> key, std::string_view expected) {
      MockHttpClient http;
      auto handler = [status](const HttpRequest&, const CancellationToken&) {
        return Result<HttpResponse, HttpError>::ok(HttpResponse{status, {}, ""});
      };
      http.on_send = handler;
      http.on_stream = [status](const HttpRequest&, const CancellationToken&,
                                const HttpClient::ChunkCallback&) {
        return Result<HttpResponse, HttpError>::ok(HttpResponse{status, {}, ""});
      };
      CancellationToken cancel;
      const auto res = research::search(http, "query", key, cancel);
      REQUIRE(res.is_err());
      CHECK(res.error().message.find(expected) != std::string::npos);
    };

    check_status(401, std::nullopt, "denied free search");
    check_status(401, std::string("k"), "rejected this search");
    check_status(402, std::string("k"), "credits are exhausted");
    check_status(429, std::nullopt, "limit was reached");
  }
}

TEST_CASE("webpage::validate_url and validate_addresses enforce SSRF rules") {
  CHECK(webpage::validate_url("ftp://example.com/file").is_err());
  CHECK(webpage::validate_url("https://user:pass@example.com/").is_err());
  CHECK(webpage::validate_url("http://example.com:8080/").is_err());
  CHECK(webpage::validate_url("https://example.com:8443/").is_err());
  CHECK(webpage::validate_url("http://127.0.0.1/").is_err());
  CHECK(webpage::validate_url("http://10.0.0.1/").is_err());
  CHECK(webpage::validate_url("http://192.168.1.1/").is_err());
  CHECK(webpage::validate_url("http://172.16.0.1/").is_err());
  CHECK(webpage::validate_url("http://169.254.169.254/latest/meta-data/").is_err());
  CHECK(webpage::validate_url("http://[::1]/").is_err());
  CHECK(webpage::validate_url("http://[fc00::1]/").is_err());
  CHECK(webpage::validate_url("http://[fe80::1]/").is_err());
  CHECK(webpage::validate_url("http://[::ffff:127.0.0.1]/").is_err());

  CHECK(webpage::validate_url("http://93.184.216.34/page").is_ok());
  CHECK(webpage::validate_url("https://1.1.1.1:443/").is_ok());
  CHECK(webpage::validate_url("https://[2606:2800:220:1:248:1893:25c8:1946]/").is_ok());

  CHECK(webpage::validate_addresses({}).is_err());
  CHECK(webpage::validate_addresses({"93.184.216.34", "10.0.0.1"}).is_err());
  CHECK(
      webpage::validate_addresses({"93.184.216.34", "2606:2800:220:1:248:1893:25c8:1946"}).is_ok());
}

TEST_CASE("webpage::extract_html_markdown extracts clean bounded Markdown") {
  SUBCASE("Prefers article, strips boilerplate, resolves links, decodes entities") {
    const std::string html =
        "<html><head><title>Guide &amp; Tips</title>"
        "<style>.x{color:red}</style><script>window.evil=1;</script></head>"
        "<body>"
        "<nav><a href=\"/home\">Home Nav</a></nav>"
        "<aside>Sidebar noise here</aside>"
        "<div class=\"wrapper\"><p>Outer wrapper noise text should not beat article.</p></div>"
        "<article>"
        "<h1>Welcome &mdash; Reader</h1>"
        "<p>Read our <a href=\"/docs/start\">getting started</a> guide &lt;now&gt; or "
        "<a href=\"javascript:alert(1)\">click safe</a>. Quoted: &quot;ok&quot; &#39;yes&#39;.</p>"
        "<div hidden>Hidden secret line</div>"
        "<div style=\"display:none\">CSS hidden line</div>"
        "<div aria-hidden=\"true\">Aria hidden line</div>"
        "</article>"
        "<footer>Footer legal text</footer>"
        "</body></html>";

    const auto res = webpage::extract_html_markdown(html, "https://example.com/old",
                                                    "https://example.com/guide/intro");
    REQUIRE(res.is_ok());
    CHECK(res.value().title == "Guide & Tips");
    CHECK(res.value().content.find("Welcome \xE2\x80\x94 Reader") != std::string::npos);
    CHECK(res.value().content.find("[getting started](https://example.com/docs/start)") !=
          std::string::npos);
    CHECK(res.value().content.find("javascript:") == std::string::npos);
    CHECK(res.value().content.find("click safe") != std::string::npos);
    CHECK(res.value().content.find("<now>") != std::string::npos);
    CHECK(res.value().content.find("\"ok\" 'yes'") != std::string::npos);
    CHECK(res.value().content.find("window.evil") == std::string::npos);
    CHECK(res.value().content.find("Home Nav") == std::string::npos);
    CHECK(res.value().content.find("Sidebar noise") == std::string::npos);
    CHECK(res.value().content.find("Footer legal") == std::string::npos);
    CHECK(res.value().content.find("Hidden secret") == std::string::npos);
    CHECK(res.value().content.find("CSS hidden") == std::string::npos);
    CHECK(res.value().content.find("Aria hidden") == std::string::npos);
    CHECK(res.value().truncated == false);
  }

  SUBCASE("Rejects JS shell, login page, and Cloudflare challenge") {
    const std::string js_shell = "<html><body><div id=\"root\"></div></body></html>";
    CHECK(webpage::extract_html_markdown(js_shell, "https://example.com", "https://example.com")
              .is_err());

    const std::string login = "<html><head><title>Sign in</title></head><body>"
                              "<form><input type=\"password\" name=\"pw\"></form></body></html>";
    const auto login_res =
        webpage::extract_html_markdown(login, "https://example.com", "https://example.com");
    REQUIRE(login_res.is_err());
    CHECK(login_res.error().message.find("login") != std::string::npos);

    const std::string challenge =
        "<html><head><title>Just a moment...</title></head><body><p>"
        "Please enable JavaScript and wait while we verify your browser request.</p></body></html>";
    const auto ch_res =
        webpage::extract_html_markdown(challenge, "https://example.com", "https://example.com");
    REQUIRE(ch_res.is_err());
    CHECK(ch_res.error().message.find("challenge") != std::string::npos);
  }

  SUBCASE("Bounds UTF-8 content to 6000 bytes with truncated flag") {
    std::string body = "<html><body><main><p>";
    for (int i = 0; i < 2000; ++i) {
      body.append("\xC3\xA9"); // 2-byte e-acute (2000 * 2 = 4000 bytes)
    }
    for (int i = 0; i < 1500; ++i) {
      body.append("\xC3\xA8"); // +3000 bytes => ~7000 bytes total
    }
    body.append("</p></main></body></html>");

    const auto res =
        webpage::extract_html_markdown(body, "https://example.com", "https://example.com");
    REQUIRE(res.is_ok());
    CHECK(res.value().truncated == true);
    CHECK(res.value().content.size() <= webpage::kMaxContentBytes);
    CHECK(utf8::is_valid(res.value().content));
  }
}

TEST_CASE("webpage::read handles redirects, SSRF blocking, and cancellation") {
  const std::string good_html =
      "<html><head><title>OK</title></head><body><article><p>"
      "This article has plenty of readable text for extraction tests.</p></article></body></html>";

  SUBCASE("Follows public redirect with DNS pinning") {
    MockHttpClient http;
    http.on_resolve = [](const std::string& host, std::uint16_t) {
      if (host == "start.example")
        return Result<std::vector<std::string>, HttpError>::ok({"93.184.216.34"});
      return Result<std::vector<std::string>, HttpError>::ok({"1.1.1.1"});
    };
    http.on_send = [&](const HttpRequest& req, const CancellationToken&) {
      CHECK(req.follow_redirects == false);
      CHECK(req.disable_proxy == true);
      if (req.url == "https://start.example/") {
        CHECK(req.pinned_ip == "93.184.216.34");
        return Result<HttpResponse, HttpError>::ok(
            HttpResponse{302, {{"Location", "https://dest.example/post"}}, ""});
      }
      CHECK(req.pinned_ip == "1.1.1.1");
      return Result<HttpResponse, HttpError>::ok(
          HttpResponse{200, {{"Content-Type", "text/html; charset=utf-8"}}, good_html});
    };

    CancellationToken cancel;
    const auto res = webpage::read(http, "https://start.example/", cancel);
    REQUIRE(res.is_ok());
    CHECK(res.value().final_url == "https://dest.example/post");
  }

  SUBCASE("Blocks redirect to private IP and private DNS resolution") {
    MockHttpClient http;
    http.on_send = [](const HttpRequest&, const CancellationToken&) {
      return Result<HttpResponse, HttpError>::ok(
          HttpResponse{302, {{"Location", "http://127.0.0.1/secret"}}, ""});
    };
    CancellationToken cancel;
    CHECK(webpage::read(http, "https://public.example/", cancel).is_err());

    MockHttpClient bad_dns;
    bad_dns.on_resolve = [](const std::string&, std::uint16_t) {
      return Result<std::vector<std::string>, HttpError>::ok({"93.184.216.34", "10.0.0.5"});
    };
    CHECK(webpage::read(bad_dns, "https://mixed.example/", cancel).is_err());
    CHECK(bad_dns.recorded.empty());
  }

  SUBCASE("Rejects more than 4 redirects") {
    MockHttpClient http;
    http.on_send = [](const HttpRequest&, const CancellationToken&) {
      return Result<HttpResponse, HttpError>::ok(
          HttpResponse{302, {{"Location", "https://loop.example/next"}}, ""});
    };
    CancellationToken cancel;
    const auto res = webpage::read(http, "https://loop.example/start", cancel);
    REQUIRE(res.is_err());
    CHECK(res.error().message.find("too many times") != std::string::npos);
  }

  SUBCASE("Respects cancellation token") {
    MockHttpClient http;
    CancellationToken cancel;
    cancel.cancel();
    const auto res = webpage::read(http, "https://example.com/", cancel);
    REQUIRE(res.is_err());
    CHECK(res.error().kind == ProviderError::Kind::Cancelled);
    CHECK(http.recorded.empty());
  }
}
