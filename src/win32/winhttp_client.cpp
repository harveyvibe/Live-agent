#include "win32/winhttp_client.hpp"

#include "core/url.hpp"
#include "core/utf8.hpp"

#include "win32/win_utils.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <mutex>
#include <winhttp.h>

namespace templlm::win32 {
namespace {

struct HandleGuard {
  HINTERNET handle = nullptr;
  ~HandleGuard() {
    if (handle != nullptr)
      WinHttpCloseHandle(handle);
  }
  HandleGuard() = default;
  explicit HandleGuard(HINTERNET h) : handle(h) {}
  HandleGuard(const HandleGuard&) = delete;
  HandleGuard& operator=(const HandleGuard&) = delete;
};

struct ActiveRequestTracker {
  std::mutex mutex;
  HINTERNET request = nullptr;
  bool cancelled = false;

  void set(HINTERNET h) {
    std::lock_guard<std::mutex> lock(mutex);
    request = h;
    if (cancelled && request != nullptr) {
      WinHttpCloseHandle(request);
      request = nullptr;
    }
  }

  void clear(HINTERNET h) {
    std::lock_guard<std::mutex> lock(mutex);
    if (request == h) {
      request = nullptr;
    }
  }

  void cancel() {
    HINTERNET to_close = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex);
      cancelled = true;
      to_close = request;
      request = nullptr;
    }
    if (to_close != nullptr) {
      WinHttpCloseHandle(to_close);
    }
  }

  [[nodiscard]] bool is_cancelled() {
    std::lock_guard<std::mutex> lock(mutex);
    return cancelled;
  }
};

core::HttpError map_winhttp_error(DWORD err, bool cancelled) {
  if (cancelled) {
    return core::HttpError{core::HttpError::Kind::Cancelled, "Request cancelled."};
  }
  if (err == ERROR_WINHTTP_TIMEOUT) {
    return core::HttpError{core::HttpError::Kind::Timeout, "HTTP request timed out."};
  }
  if (err == ERROR_WINHTTP_CANNOT_CONNECT || err == ERROR_WINHTTP_NAME_NOT_RESOLVED) {
    return core::HttpError{core::HttpError::Kind::Unavailable, "Cannot connect to server."};
  }
  return core::HttpError{core::HttpError::Kind::Network,
                         "WinHTTP request failed (error " + std::to_string(err) + ")."};
}

std::vector<std::pair<std::string, std::string>> read_response_headers(HINTERNET req) {
  std::vector<std::pair<std::string, std::string>> headers;
  DWORD size = 0;
  WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, nullptr,
                      &size, WINHTTP_NO_HEADER_INDEX);
  if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) {
    return headers;
  }
  std::wstring raw(size / sizeof(wchar_t) + 1, L'\0');
  if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                           raw.data(), &size, WINHTTP_NO_HEADER_INDEX)) {
    return headers;
  }
  const std::string utf8 = wide_to_utf8(raw);
  std::size_t pos = 0;
  bool first_line = true;
  while (pos < utf8.size()) {
    const std::size_t nl = utf8.find('\n', pos);
    const std::string_view line = (nl == std::string_view::npos)
                                      ? std::string_view(utf8).substr(pos)
                                      : std::string_view(utf8).substr(pos, nl - pos);
    if (!first_line) {
      const std::size_t colon = line.find(':');
      if (colon != std::string_view::npos) {
        const std::string key =
            core::utf8::to_ascii_lower(core::utf8::trim_ascii(line.substr(0, colon)));
        const std::string val(core::utf8::trim_ascii(line.substr(colon + 1)));
        if (!key.empty()) {
          headers.emplace_back(key, val);
        }
      }
    }
    first_line = false;
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1;
  }
  return headers;
}

bool ensure_wsa() {
  static const bool initialized = []() {
    WSADATA wsa{};
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
  }();
  return initialized;
}

} // namespace

struct WinHttpClient::Impl {
  int placeholder = 0;
};

WinHttpClient::WinHttpClient() : impl_(std::make_unique<Impl>()) {}
WinHttpClient::~WinHttpClient() = default;

bool WinHttpClient::verify_session_available() {
  HandleGuard session(WinHttpOpen(L"LiveAgent/" TEMPLLM_VERSION_STR, WINHTTP_ACCESS_TYPE_NO_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
  return session.handle != nullptr;
}

core::Result<core::HttpResponse, core::HttpError>
WinHttpClient::send(const core::HttpRequest& request, const core::CancellationToken& cancellation) {
  return send_stream(request, cancellation, nullptr);
}

core::Result<core::HttpResponse, core::HttpError>
WinHttpClient::send_stream(const core::HttpRequest& request,
                           const core::CancellationToken& cancellation,
                           const ChunkCallback& on_chunk) {
  if (cancellation.is_cancelled()) {
    return core::Result<core::HttpResponse, core::HttpError>::err(
        core::HttpError{core::HttpError::Kind::Cancelled, "Request cancelled."});
  }

  auto parsed_res = core::url::parse_http_url(request.url);
  if (!parsed_res) {
    return core::Result<core::HttpResponse, core::HttpError>::err(
        core::HttpError{core::HttpError::Kind::Network, parsed_res.error()});
  }
  const auto& parsed = parsed_res.value();
  const bool is_https = (parsed.scheme == "https");

  const DWORD access_type =
      request.disable_proxy ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_DEFAULT_PROXY;
  const std::wstring w_ua = utf8_to_wide(request.user_agent);
  HandleGuard session(
      WinHttpOpen(w_ua.c_str(), access_type, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
  if (!session.handle) {
    return core::Result<core::HttpResponse, core::HttpError>::err(
        map_winhttp_error(GetLastError(), cancellation.is_cancelled()));
  }

  const int conn_to = static_cast<int>(request.connect_timeout_ms);
  const int rw_to = static_cast<int>(request.timeout_ms);
  WinHttpSetTimeouts(session.handle, conn_to, conn_to, rw_to, rw_to);

  // Connect to pinned IP only for plain HTTP; for HTTPS keep hostname so TLS SNI/cert verification
  // validates against the real host (after DNS validation in webpage.cpp).
  const std::string connect_host =
      (!is_https && !request.pinned_ip.empty()) ? request.pinned_ip : parsed.host;
  const std::wstring w_host = utf8_to_wide(connect_host);
  HandleGuard connect(WinHttpConnect(session.handle, w_host.c_str(), parsed.effective_port(), 0));
  if (!connect.handle) {
    return core::Result<core::HttpResponse, core::HttpError>::err(
        map_winhttp_error(GetLastError(), cancellation.is_cancelled()));
  }

  const std::wstring w_method = utf8_to_wide(request.method);
  const std::wstring w_path = utf8_to_wide(parsed.path_and_query);
  const DWORD flags = is_https ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET raw_req = WinHttpOpenRequest(connect.handle, w_method.c_str(), w_path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!raw_req) {
    return core::Result<core::HttpResponse, core::HttpError>::err(
        map_winhttp_error(GetLastError(), cancellation.is_cancelled()));
  }

  auto tracker = std::make_shared<ActiveRequestTracker>();
  tracker->set(raw_req);
  const struct Registration {
    const core::CancellationToken& token;
    std::uint64_t id;
    ~Registration() { token.forget(id); }
  } registration{cancellation, cancellation.on_cancel([tracker]() { tracker->cancel(); })};

  auto close_if_owned = [&]() {
    HINTERNET h = nullptr;
    {
      std::lock_guard<std::mutex> lock(tracker->mutex);
      h = tracker->request;
      tracker->request = nullptr;
    }
    if (h != nullptr)
      WinHttpCloseHandle(h);
  };

  if (!request.follow_redirects) {
    DWORD disable = WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(raw_req, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));
  }

  // Build request headers.
  std::wstring header_block;
  bool has_host_header = false;
  for (const auto& [k, v] : request.headers) {
    if (core::utf8::to_ascii_lower(k) == "host")
      has_host_header = true;
    header_block.append(utf8_to_wide(k));
    header_block.append(L": ");
    header_block.append(utf8_to_wide(v));
    header_block.append(L"\r\n");
  }
  if (!has_host_header && !is_https && !request.pinned_ip.empty()) {
    header_block.append(L"Host: ");
    header_block.append(utf8_to_wide(parsed.format_host_header()));
    header_block.append(L"\r\n");
  }
  if (!header_block.empty()) {
    WinHttpAddRequestHeaders(raw_req, header_block.c_str(), static_cast<DWORD>(header_block.size()),
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
  }

  const void* body_ptr = request.body.empty() ? WINHTTP_NO_REQUEST_DATA
                                              : static_cast<const void*>(request.body.data());
  const DWORD body_len = static_cast<DWORD>(request.body.size());

  if (!WinHttpSendRequest(raw_req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, const_cast<void*>(body_ptr),
                          body_len, body_len, 0)) {
    const DWORD err = GetLastError();
    const bool cancelled = tracker->is_cancelled() || cancellation.is_cancelled();
    close_if_owned();
    return core::Result<core::HttpResponse, core::HttpError>::err(
        map_winhttp_error(err, cancelled));
  }

  if (!WinHttpReceiveResponse(raw_req, nullptr)) {
    const DWORD err = GetLastError();
    const bool cancelled = tracker->is_cancelled() || cancellation.is_cancelled();
    close_if_owned();
    return core::Result<core::HttpResponse, core::HttpError>::err(
        map_winhttp_error(err, cancelled));
  }

  core::HttpResponse response;
  DWORD status_code = 0;
  DWORD status_size = sizeof(status_code);
  WinHttpQueryHeaders(raw_req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &status_size,
                      WINHTTP_NO_HEADER_INDEX);
  response.status_code = static_cast<int>(status_code);
  response.headers = read_response_headers(raw_req);

  std::array<char, 16384> chunk_buf{};
  std::size_t total_read = 0;
  while (true) {
    if (tracker->is_cancelled() || cancellation.is_cancelled()) {
      close_if_owned();
      return core::Result<core::HttpResponse, core::HttpError>::err(
          core::HttpError{core::HttpError::Kind::Cancelled, "Request cancelled."});
    }

    // A synchronous WinHttpReadData blocks until the whole buffer is full, which would hold back
    // streamed tokens until the reply ends. Ask for only what has already arrived.
    DWORD available = 0;
    DWORD bytes_read = 0;
    if (!WinHttpQueryDataAvailable(raw_req, &available) ||
        (available > 0 &&
         !WinHttpReadData(raw_req, chunk_buf.data(),
                          std::min(available, static_cast<DWORD>(chunk_buf.size())),
                          &bytes_read))) {
      const DWORD err = GetLastError();
      const bool cancelled = tracker->is_cancelled() || cancellation.is_cancelled();
      close_if_owned();
      return core::Result<core::HttpResponse, core::HttpError>::err(
          map_winhttp_error(err, cancelled));
    }
    if (bytes_read == 0) {
      break;
    }

    total_read += bytes_read;
    if (total_read > request.max_response_bytes) {
      close_if_owned();
      return core::Result<core::HttpResponse, core::HttpError>::err(
          core::HttpError{core::HttpError::Kind::TooLarge, "Response exceeded size limit."});
    }

    const std::string_view piece(chunk_buf.data(), bytes_read);
    if (on_chunk) {
      if (!on_chunk(piece)) {
        break;
      }
    } else {
      response.body.append(piece);
    }
  }

  close_if_owned();
  return core::Result<core::HttpResponse, core::HttpError>::ok(std::move(response));
}

core::Result<std::vector<std::string>, core::HttpError>
WinHttpClient::resolve_host_ips(const std::string& host, std::uint16_t port) {
  if (!ensure_wsa()) {
    return core::Result<std::vector<std::string>, core::HttpError>::err(
        core::HttpError{core::HttpError::Kind::Network, "Failed to initialize Winsock."});
  }

  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  const std::string port_str = std::to_string(port);
  addrinfo* result = nullptr;
  const int rc = getaddrinfo(host.c_str(), port_str.c_str(), &hints, &result);
  if (rc != 0 || result == nullptr) {
    return core::Result<std::vector<std::string>, core::HttpError>::err(
        core::HttpError{core::HttpError::Kind::Unavailable, "Failed to resolve host."});
  }

  std::vector<std::string> ips;
  char ip_buf[INET6_ADDRSTRLEN]{};
  for (addrinfo* p = result; p != nullptr; p = p->ai_next) {
    const void* addr_ptr = nullptr;
    if (p->ai_family == AF_INET) {
      addr_ptr = &reinterpret_cast<sockaddr_in*>(p->ai_addr)->sin_addr;
    } else if (p->ai_family == AF_INET6) {
      addr_ptr = &reinterpret_cast<sockaddr_in6*>(p->ai_addr)->sin6_addr;
    } else {
      continue;
    }
    if (inet_ntop(p->ai_family, addr_ptr, ip_buf, sizeof(ip_buf)) != nullptr) {
      ips.emplace_back(ip_buf);
    }
  }
  freeaddrinfo(result);

  if (ips.empty()) {
    return core::Result<std::vector<std::string>, core::HttpError>::err(
        core::HttpError{core::HttpError::Kind::Unavailable, "No IP addresses found for host."});
  }
  return core::Result<std::vector<std::string>, core::HttpError>::ok(std::move(ips));
}

} // namespace templlm::win32
