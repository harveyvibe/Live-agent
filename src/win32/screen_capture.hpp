#pragma once

#include "core/result.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace templlm::win32 {

inline constexpr std::uint32_t kMaxImageEdge = 1920;
inline constexpr std::uint32_t kMinRegionEdge = 24;

// Raw BGRA (32-bit top-down, premultiplied/opaque) image buffer.
struct BgraImage {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> pixels; // size == width * height * 4 (B, G, R, A)
};

struct CapturedImage {
  BgraImage original;
  std::vector<std::uint8_t> png_bytes;
  std::string png_base64;
  std::uint32_t encoded_width = 0;
  std::uint32_t encoded_height = 0;
};

struct MonitorSnapshot {
  int left = 0;
  int top = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  BgraImage image;
};

struct NormalizedRegion {
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;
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

[[nodiscard]] core::Result<CapturedImage> finalize_captured_image(const BgraImage& original);

// Captures the monitor currently containing the cursor.
[[nodiscard]] core::Result<MonitorSnapshot> capture_current_monitor_snapshot();
[[nodiscard]] core::Result<CapturedImage> capture_current_monitor();

// Crops a normalized [0,1] region from a monitor snapshot and encodes for Ollama.
[[nodiscard]] core::Result<CapturedImage> crop_region(const MonitorSnapshot& snapshot,
                                                      const NormalizedRegion& region);

} // namespace templlm::win32
