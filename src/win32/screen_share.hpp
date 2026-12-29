#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace templlm::win32 {

// Periodically captures the monitor under the cursor and keeps only the newest frame in memory.
// A low rate and small frames are deliberate: every frame costs the vision model prefill time.
class ScreenShare {
public:
  ScreenShare() = default;
  ~ScreenShare();
  ScreenShare(const ScreenShare&) = delete;
  ScreenShare& operator=(const ScreenShare&) = delete;

  void start(std::uint32_t interval_ms, std::uint32_t max_edge);
  void stop();
  [[nodiscard]] bool active() const;
  // Newest frame as base64 PNG; empty when not sharing or before the first capture.
  [[nodiscard]] std::string latest() const;

private:
  void run(std::uint32_t interval_ms, std::uint32_t max_edge);

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::string frame_;
  bool active_ = false;
  std::thread worker_;
};

} // namespace templlm::win32
