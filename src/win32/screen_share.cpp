#include "win32/screen_share.hpp"

#include "core/base64.hpp"

#include "win32/screen_capture.hpp"

#include <chrono>

namespace templlm::win32 {

ScreenShare::~ScreenShare() {
  stop();
}

void ScreenShare::start(std::uint32_t interval_ms, std::uint32_t max_edge) {
  stop();
  {
    std::lock_guard lock(mutex_);
    active_ = true;
  }
  worker_ = std::thread([this, interval_ms, max_edge] { run(interval_ms, max_edge); });
}

void ScreenShare::stop() {
  {
    std::lock_guard lock(mutex_);
    active_ = false;
    frame_.clear();
  }
  wake_.notify_all();
  if (worker_.joinable())
    worker_.join();
}

bool ScreenShare::active() const {
  std::lock_guard lock(mutex_);
  return active_;
}

std::string ScreenShare::latest() const {
  std::lock_guard lock(mutex_);
  return frame_;
}

void ScreenShare::run(std::uint32_t interval_ms, std::uint32_t max_edge) {
  const GdiPlusSession gdi;
  std::vector<std::uint8_t> previous;
  std::unique_lock lock(mutex_);
  while (active_) {
    lock.unlock();
    std::string encoded;
    if (auto shot = capture_current_monitor_snapshot()) {
      const auto& image = shot.value().image;
      const auto [w, h] = compute_scaled_dimensions(image.width, image.height, max_edge);
      auto small = resize_bgra(image, w, h);
      if (small && small.value().pixels != previous) {
        if (auto png = encode_png_bytes(small.value()))
          encoded = core::base64::encode(png.value());
        previous = std::move(small.value().pixels);
      }
    }
    lock.lock();
    if (active_ && !encoded.empty())
      frame_ = std::move(encoded);
    wake_.wait_for(lock, std::chrono::milliseconds(interval_ms), [this] { return !active_; });
  }
}

} // namespace templlm::win32
