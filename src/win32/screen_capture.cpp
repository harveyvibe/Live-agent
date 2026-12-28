#include "win32/screen_capture.hpp"

#include "core/base64.hpp"

#include "win32/win_utils.hpp"

// clang-format off
#include <objidl.h>
#include <gdiplus.h>
// clang-format on

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace snippet::win32 {
namespace {

std::mutex g_gdi_mutex;
int g_gdi_refs = 0;
ULONG_PTR g_gdi_token = 0;

bool find_png_encoder_clsid(CLSID& out_clsid) {
  UINT num = 0;
  UINT size = 0;
  if (Gdiplus::GetImageEncodersSize(&num, &size) != Gdiplus::Ok || size == 0) {
    return false;
  }
  std::vector<std::uint8_t> buf(size);
  auto* codecs = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
  if (Gdiplus::GetImageEncoders(num, size, codecs) != Gdiplus::Ok) {
    return false;
  }
  for (UINT i = 0; i < num; ++i) {
    if (codecs[i].MimeType != nullptr && std::wcscmp(codecs[i].MimeType, L"image/png") == 0) {
      out_clsid = codecs[i].Clsid;
      return true;
    }
  }
  return false;
}

} // namespace

GdiPlusSession::GdiPlusSession() {
  std::lock_guard<std::mutex> lock(g_gdi_mutex);
  if (g_gdi_refs == 0) {
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&g_gdi_token, &input, nullptr) == Gdiplus::Ok) {
      ++g_gdi_refs;
      ok_ = true;
    }
  } else {
    ++g_gdi_refs;
    ok_ = true;
  }
}

GdiPlusSession::~GdiPlusSession() {
  if (!ok_)
    return;
  std::lock_guard<std::mutex> lock(g_gdi_mutex);
  if (g_gdi_refs > 0) {
    --g_gdi_refs;
    if (g_gdi_refs == 0) {
      Gdiplus::GdiplusShutdown(g_gdi_token);
      g_gdi_token = 0;
    }
  }
}

std::pair<std::uint32_t, std::uint32_t>
compute_scaled_dimensions(std::uint32_t width, std::uint32_t height, std::uint32_t max_edge) {
  if (width == 0 || height == 0)
    return {0, 0};
  const std::uint32_t edge = std::max(width, height);
  if (edge <= max_edge)
    return {width, height};
  const double scale = static_cast<double>(max_edge) / static_cast<double>(edge);
  const auto new_w =
      std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::llround(width * scale)));
  const auto new_h =
      std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::llround(height * scale)));
  return {new_w, new_h};
}

core::Result<BgraImage> resize_bgra(const BgraImage& src, std::uint32_t dst_w,
                                    std::uint32_t dst_h) {
  if (src.width == 0 || src.height == 0 || dst_w == 0 || dst_h == 0 ||
      src.pixels.size() != static_cast<std::size_t>(src.width) * src.height * 4) {
    return core::Result<BgraImage>::err("Invalid image buffer for resizing.");
  }
  if (src.width == dst_w && src.height == dst_h) {
    return core::Result<BgraImage>::ok(src);
  }

  GdiPlusSession gdi;
  if (!gdi.ok()) {
    return core::Result<BgraImage>::err("Failed to initialize GDI+ for image resizing.");
  }

  Gdiplus::Bitmap src_bmp(static_cast<INT>(src.width), static_cast<INT>(src.height),
                          static_cast<INT>(src.width * 4), PixelFormat32bppARGB,
                          const_cast<BYTE*>(src.pixels.data()));
  if (src_bmp.GetLastStatus() != Gdiplus::Ok) {
    return core::Result<BgraImage>::err("Could not create source bitmap.");
  }

  Gdiplus::Bitmap dst_bmp(static_cast<INT>(dst_w), static_cast<INT>(dst_h), PixelFormat32bppARGB);
  if (dst_bmp.GetLastStatus() != Gdiplus::Ok) {
    return core::Result<BgraImage>::err("Could not create destination bitmap.");
  }

  {
    Gdiplus::Graphics graphics(&dst_bmp);
    graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    Gdiplus::Rect dst_rect(0, 0, static_cast<INT>(dst_w), static_cast<INT>(dst_h));
    if (graphics.DrawImage(&src_bmp, dst_rect, 0, 0, static_cast<INT>(src.width),
                           static_cast<INT>(src.height), Gdiplus::UnitPixel) != Gdiplus::Ok) {
      return core::Result<BgraImage>::err("Failed to resize captured image.");
    }
  }

  BgraImage out;
  out.width = dst_w;
  out.height = dst_h;
  out.pixels.resize(static_cast<std::size_t>(dst_w) * dst_h * 4);

  Gdiplus::Rect lock_rect(0, 0, static_cast<INT>(dst_w), static_cast<INT>(dst_h));
  Gdiplus::BitmapData data{};
  if (dst_bmp.LockBits(&lock_rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &data) !=
      Gdiplus::Ok) {
    return core::Result<BgraImage>::err("Failed to read resized bitmap pixels.");
  }

  const auto* src_row = static_cast<const std::uint8_t*>(data.Scan0);
  const std::size_t row_bytes = static_cast<std::size_t>(dst_w) * 4;
  for (std::uint32_t y = 0; y < dst_h; ++y) {
    std::memcpy(out.pixels.data() + static_cast<std::size_t>(y) * row_bytes,
                src_row + static_cast<std::ptrdiff_t>(y) * data.Stride, row_bytes);
  }
  dst_bmp.UnlockBits(&data);
  return core::Result<BgraImage>::ok(std::move(out));
}

core::Result<std::vector<std::uint8_t>> encode_png_bytes(const BgraImage& img) {
  if (img.width == 0 || img.height == 0 ||
      img.pixels.size() != static_cast<std::size_t>(img.width) * img.height * 4) {
    return core::Result<std::vector<std::uint8_t>>::err("Invalid image buffer for PNG encoding.");
  }

  GdiPlusSession gdi;
  if (!gdi.ok()) {
    return core::Result<std::vector<std::uint8_t>>::err("Failed to initialize GDI+.");
  }

  CLSID png_clsid{};
  if (!find_png_encoder_clsid(png_clsid)) {
    return core::Result<std::vector<std::uint8_t>>::err("Windows PNG encoder is unavailable.");
  }

  Gdiplus::Bitmap bmp(static_cast<INT>(img.width), static_cast<INT>(img.height),
                      static_cast<INT>(img.width * 4), PixelFormat32bppARGB,
                      const_cast<BYTE*>(img.pixels.data()));
  if (bmp.GetLastStatus() != Gdiplus::Ok) {
    return core::Result<std::vector<std::uint8_t>>::err("Could not construct PNG bitmap.");
  }

  IStream* stream = nullptr;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || stream == nullptr) {
    return core::Result<std::vector<std::uint8_t>>::err("Could not allocate memory stream.");
  }

  const Gdiplus::Status st = bmp.Save(stream, &png_clsid, nullptr);
  if (st != Gdiplus::Ok) {
    stream->Release();
    return core::Result<std::vector<std::uint8_t>>::err("Failed to encode screenshot as PNG.");
  }

  HGLOBAL hmem = nullptr;
  if (FAILED(GetHGlobalFromStream(stream, &hmem)) || hmem == nullptr) {
    stream->Release();
    return core::Result<std::vector<std::uint8_t>>::err("Could not extract encoded PNG stream.");
  }

  STATSTG stat{};
  std::size_t size = 0;
  if (SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME))) {
    size = static_cast<std::size_t>(stat.cbSize.QuadPart);
  }
  const void* ptr = GlobalLock(hmem);
  if (ptr == nullptr || size == 0) {
    if (ptr != nullptr)
      GlobalUnlock(hmem);
    stream->Release();
    return core::Result<std::vector<std::uint8_t>>::err("Encoded PNG buffer is empty.");
  }

  std::vector<std::uint8_t> bytes(size);
  std::memcpy(bytes.data(), ptr, size);
  GlobalUnlock(hmem);
  stream->Release();
  return core::Result<std::vector<std::uint8_t>>::ok(std::move(bytes));
}

core::Result<CapturedImage> finalize_captured_image(const BgraImage& original) {
  const auto [target_w, target_h] =
      compute_scaled_dimensions(original.width, original.height, kMaxImageEdge);
  auto scaled_res = resize_bgra(original, target_w, target_h);
  if (!scaled_res)
    return core::Result<CapturedImage>::err(scaled_res.error());

  auto png_res = encode_png_bytes(scaled_res.value());
  if (!png_res)
    return core::Result<CapturedImage>::err(png_res.error());

  CapturedImage out;
  out.original = original;
  out.encoded_width = target_w;
  out.encoded_height = target_h;
  out.png_base64 = core::base64::encode(png_res.value());
  out.png_bytes = std::move(png_res.value());
  return core::Result<CapturedImage>::ok(std::move(out));
}

core::Result<MonitorSnapshot> capture_current_monitor_snapshot() {
  POINT pt{};
  GetCursorPos(&pt);
  HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(mon, &mi)) {
    return core::Result<MonitorSnapshot>::err("Could not determine the active monitor.");
  }

  const int left = mi.rcMonitor.left;
  const int top = mi.rcMonitor.top;
  const int width = mi.rcMonitor.right - mi.rcMonitor.left;
  const int height = mi.rcMonitor.bottom - mi.rcMonitor.top;
  if (width <= 0 || height <= 0) {
    return core::Result<MonitorSnapshot>::err("Active monitor has invalid dimensions.");
  }

  HDC screen_dc = GetDC(nullptr);
  if (!screen_dc) {
    return core::Result<MonitorSnapshot>::err("Could not acquire screen device context.");
  }
  HDC mem_dc = CreateCompatibleDC(screen_dc);
  if (!mem_dc) {
    ReleaseDC(nullptr, screen_dc);
    return core::Result<MonitorSnapshot>::err("Could not create compatible memory DC.");
  }

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = width;
  bmi.bmiHeader.biHeight = -height; // top-down DIB
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  HBITMAP dib = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!dib || !bits) {
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);
    return core::Result<MonitorSnapshot>::err("Could not allocate screenshot bitmap.");
  }

  HGDIOBJ old_obj = SelectObject(mem_dc, dib);
  const BOOL copied = BitBlt(mem_dc, 0, 0, width, height, screen_dc, left, top, SRCCOPY);
  SelectObject(mem_dc, old_obj);

  MonitorSnapshot snap;
  snap.left = left;
  snap.top = top;
  snap.width = static_cast<std::uint32_t>(width);
  snap.height = static_cast<std::uint32_t>(height);
  snap.image.width = snap.width;
  snap.image.height = snap.height;
  const std::size_t byte_count =
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
  snap.image.pixels.resize(byte_count);
  if (copied) {
    std::memcpy(snap.image.pixels.data(), bits, byte_count);
    // Ensure alpha is opaque (255) for captured desktop pixels.
    for (std::size_t i = 3; i < byte_count; i += 4) {
      snap.image.pixels[i] = 255;
    }
  }

  DeleteObject(dib);
  DeleteDC(mem_dc);
  ReleaseDC(nullptr, screen_dc);

  if (!copied) {
    return core::Result<MonitorSnapshot>::err("Failed to capture monitor pixels.");
  }
  return core::Result<MonitorSnapshot>::ok(std::move(snap));
}

core::Result<CapturedImage> capture_current_monitor() {
  auto snap = capture_current_monitor_snapshot();
  if (!snap)
    return core::Result<CapturedImage>::err(snap.error());
  return finalize_captured_image(snap.value().image);
}

core::Result<CapturedImage> crop_region(const MonitorSnapshot& snapshot,
                                        const NormalizedRegion& region) {
  if (region.width <= 0.0 || region.height <= 0.0 || region.x < 0.0 || region.y < 0.0 ||
      region.x + region.width > 1.001 || region.y + region.height > 1.001) {
    return core::Result<CapturedImage>::err("Select a valid region on the monitor.");
  }

  const std::uint32_t x0 = static_cast<std::uint32_t>(std::llround(region.x * snapshot.width));
  const std::uint32_t y0 = static_cast<std::uint32_t>(std::llround(region.y * snapshot.height));
  const std::uint32_t cw = static_cast<std::uint32_t>(std::llround(region.width * snapshot.width));
  const std::uint32_t ch =
      static_cast<std::uint32_t>(std::llround(region.height * snapshot.height));

  if (cw < kMinRegionEdge || ch < kMinRegionEdge || x0 + cw > snapshot.width ||
      y0 + ch > snapshot.height) {
    return core::Result<CapturedImage>::err("Selected region is too small (minimum 24x24 pixels).");
  }

  BgraImage cropped;
  cropped.width = cw;
  cropped.height = ch;
  cropped.pixels.resize(static_cast<std::size_t>(cw) * ch * 4);

  const std::size_t src_stride = static_cast<std::size_t>(snapshot.width) * 4;
  const std::size_t dst_stride = static_cast<std::size_t>(cw) * 4;
  for (std::uint32_t y = 0; y < ch; ++y) {
    std::memcpy(cropped.pixels.data() + static_cast<std::size_t>(y) * dst_stride,
                snapshot.image.pixels.data() + static_cast<std::size_t>(y0 + y) * src_stride +
                    static_cast<std::size_t>(x0) * 4,
                dst_stride);
  }
  return finalize_captured_image(cropped);
}

} // namespace snippet::win32
