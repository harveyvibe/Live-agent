#pragma once

#include "core/result.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace templlm::core {

class CancellationToken {
public:
  CancellationToken() : state_(std::make_shared<State>()) {}

  void cancel() const {
    if (!state_)
      return;
    state_->cancelled.store(true, std::memory_order_release);
    std::vector<std::pair<std::uint64_t, std::function<void()>>> cbs;
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      cbs = std::move(state_->callbacks);
    }
    for (auto& [id, cb] : cbs) {
      if (cb)
        cb();
    }
  }

  [[nodiscard]] bool is_cancelled() const noexcept {
    return state_ && state_->cancelled.load(std::memory_order_acquire);
  }

  // Returns an id for forget(), which something shorter-lived than the token should call, or the
  // callback is kept as long as the token.
  std::uint64_t on_cancel(std::function<void()> callback) const {
    if (!state_ || !callback)
      return 0;
    std::uint64_t id = 0;
    bool run_now = false;
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      if (state_->cancelled.load(std::memory_order_acquire)) {
        run_now = true;
      } else {
        id = ++state_->last_id;
        state_->callbacks.emplace_back(id, std::move(callback));
      }
    }
    if (run_now)
      callback();
    return id;
  }

  void forget(std::uint64_t id) const {
    if (!state_)
      return;
    std::lock_guard<std::mutex> lock(state_->mutex);
    std::erase_if(state_->callbacks, [id](const auto& entry) { return entry.first == id; });
  }

private:
  struct State {
    std::atomic<bool> cancelled{false};
    std::mutex mutex;
    std::vector<std::pair<std::uint64_t, std::function<void()>>> callbacks;
    std::uint64_t last_id = 0;
  };

  std::shared_ptr<State> state_;
};

struct HttpRequest {
  std::string method = "GET";
  std::string url;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
  std::uint32_t connect_timeout_ms = 5000;
  std::uint32_t timeout_ms = 30000;
  bool follow_redirects = true;
  bool disable_proxy = false;
  std::string user_agent = "LiveAgent/" TEMPLLM_VERSION_STR;
  std::size_t max_response_bytes = 2 * 1024 * 1024;
  // Optional IP override for DNS-pinned SSRF-safe requests.
  std::string pinned_ip;
};

struct HttpResponse {
  int status_code = 0;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;

  [[nodiscard]] std::string header_value(std::string_view lower_name) const {
    for (const auto& [k, v] : headers) {
      if (k.size() != lower_name.size())
        continue;
      bool match = true;
      for (std::size_t i = 0; i < k.size(); ++i) {
        const char a = (k[i] >= 'A' && k[i] <= 'Z') ? static_cast<char>(k[i] + 32) : k[i];
        const char b = (lower_name[i] >= 'A' && lower_name[i] <= 'Z')
                           ? static_cast<char>(lower_name[i] + 32)
                           : lower_name[i];
        if (a != b) {
          match = false;
          break;
        }
      }
      if (match)
        return v;
    }
    return {};
  }
};

struct HttpError {
  enum class Kind { Unavailable, Timeout, Cancelled, TooLarge, Network };
  Kind kind = Kind::Network;
  std::string message;
};

class HttpClient {
public:
  virtual ~HttpClient() = default;

  // Return false from on_chunk to stop streaming early (e.g., after matching SSE RPC id).
  using ChunkCallback = std::function<bool(std::string_view chunk)>;

  [[nodiscard]] virtual Result<HttpResponse, HttpError>
  send(const HttpRequest& request, const CancellationToken& cancellation) = 0;

  [[nodiscard]] virtual Result<HttpResponse, HttpError>
  send_stream(const HttpRequest& request, const CancellationToken& cancellation,
              const ChunkCallback& on_chunk) = 0;

  [[nodiscard]] virtual Result<std::vector<std::string>, HttpError>
  resolve_host_ips(const std::string& host, std::uint16_t port) = 0;
};

} // namespace templlm::core
