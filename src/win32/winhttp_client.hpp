#pragma once

#include "core/http_client.hpp"

#include <memory>

namespace snippet::win32 {

// Concrete WinHTTP implementation of core::HttpClient with cancellation,
// streaming callbacks, optional redirect/proxy disabling, and Winsock2 DNS lookup.
class WinHttpClient final : public core::HttpClient {
public:
  WinHttpClient();
  ~WinHttpClient() override;

  WinHttpClient(const WinHttpClient&) = delete;
  WinHttpClient& operator=(const WinHttpClient&) = delete;

  [[nodiscard]] core::Result<core::HttpResponse, core::HttpError>
  send(const core::HttpRequest& request, const core::CancellationToken& cancellation) override;

  [[nodiscard]] core::Result<core::HttpResponse, core::HttpError>
  send_stream(const core::HttpRequest& request, const core::CancellationToken& cancellation,
              const ChunkCallback& on_chunk) override;

  [[nodiscard]] core::Result<std::vector<std::string>, core::HttpError>
  resolve_host_ips(const std::string& host, std::uint16_t port) override;

  // Smoke-test helper to confirm WinHTTP can open and close a session handle.
  [[nodiscard]] static bool verify_session_available();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace snippet::win32
