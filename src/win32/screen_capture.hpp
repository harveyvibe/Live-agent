#pragma once

#include "core/result.hpp"

#include <cstdint>
#include <utility>
#include <vector>

namespace templlm::win32 {

// Raw BGRA (32-bit top-down, premultiplied/opaque) image buffer.
struct BgraImage {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> pixels; // size == width * height * 4 (B, G, R, A)
};

struct MonitorSnapshot {
  int left = 0;
  int top = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  BgraImage image;
};

// Ensures GDI+ is initialized for the lifetime of the scope.
class GdiPlusSession {
public:
  GdiPlusSession();
  ~GdiPlusSession();
  GdiPlusSession(const GdiPlusSession&) = delete;
  GdiPlusSession& operator=(const GdiPlusSession&) = delete;
  [[nodiscard]] bool ok() const noexcept { return ok_; }

private:
  bool ok_ = false;
};

// Pure geometry + pixel helpers (also directly tested in templlm_win32_tests).
[[nodiscard]] std::pair<std::uint32_t, std::uint32_t>
compute_scaled_dimensions(std::uint32_t width, std::uint32_t height, std::uint32_t max_edge);

[[nodiscard]] core::Result<BgraImage> resize_bgra(const BgraImage& src, std::uint32_t dst_w,
                                                  std::uint32_t dst_h);

[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_png_bytes(const BgraImage& img);

// Captures the monitor currently containing the cursor.
[[nodiscard]] core::Result<MonitorSnapshot> capture_current_monitor_snapshot();
} // namespace templlm::win32
