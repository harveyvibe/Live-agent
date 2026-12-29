#include "ui/reply_images.hpp"

#include "core/base64.hpp"
#include "core/markdown.hpp"
#include "core/webpage.hpp"

#include "win32/win_utils.hpp"

#include <cstring>
#include <fstream>
// clang-format off
#include <objidl.h>
#include <gdiplus.h>
// clang-format on
#include <shlwapi.h>

namespace templlm::ui {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t kMaxBytes = 12 * 1024 * 1024;
using Bytes = std::vector<std::uint8_t>;

Bytes download(std::string url, core::HttpClient& http, const core::CancellationToken& cancel) {
  for (int hop = 0; hop <= core::webpage::kMaxRedirects && !cancel.is_cancelled(); ++hop) {
    auto parsed = core::webpage::validate_url(url);
    if (!parsed || parsed.value().scheme != "https")
      break;
    const auto& target = parsed.value();
    auto ips = http.resolve_host_ips(target.host, target.effective_port());
    if (!ips || !core::webpage::validate_addresses(ips.value()))
      break;
    core::HttpRequest req;
    req.url = target.to_string();
    req.pinned_ip = ips.value().front();
    req.disable_proxy = true;
    req.follow_redirects = false;
    req.timeout_ms = 10000;
    req.max_response_bytes = kMaxBytes;
    auto res = http.send(req, cancel);
    if (!res)
      break;
    const auto& response = res.value();
    if (response.status_code == 200)
      return {response.body.begin(), response.body.end()};
    if (response.status_code < 300 || response.status_code >= 400)
      break;
    auto next = core::url::resolve_relative_url(target, response.header_value("location"));
    if (!next)
      break;
    url = std::move(*next);
  }
  return {};
}

Bytes read_image(std::string_view src, core::HttpClient& http,
                 const core::CancellationToken& cancel, const std::vector<fs::path>& roots) {
  if (src.starts_with("data:image/")) {
    const auto separator = src.find(";base64,");
    if (separator != src.npos && src.size() <= kMaxBytes * 4 / 3 + 128) {
      auto decoded = core::base64::decode(src.substr(separator + 8));
      if (decoded)
        return std::move(decoded.value());
    }
    return {};
  }
  if (src.starts_with("https://"))
    return download(std::string(src), http, cancel);
  if (roots.empty() || src.empty() || src.size() > 4096)
    return {};
  auto name = win32::utf8_to_wide(src);
  if (src.starts_with("file:///")) {
    wchar_t path[4096]{};
    DWORD count = 4096;
    if (FAILED(PathCreateFromUrlW(name.c_str(), path, &count, 0)))
      return {};
    name = path;
  }
  const fs::path path(name);
  if (name.starts_with(L"\\") || name.starts_with(L"/") || name.find(L':', 2) != name.npos)
    return {};
  for (const auto& root : roots) {
    if (root.empty())
      continue;
    const auto base = root.lexically_normal();
    const auto candidate = (base / path).lexically_normal();
    auto inside = [](const fs::path& file, const fs::path& dir) {
      const auto rel = file.lexically_relative(dir);
      return !rel.empty() && *rel.begin() != L"..";
    };
    if (!inside(candidate, base))
      continue;
    std::error_code ec;
    // MSVC can expand a short directory name (e.g. RUNNER~1) when resolving the file.
    // Compare both paths in the same form, including after resolving junctions.
    const auto resolved_root = fs::canonical(base, ec);
    if (ec)
      continue;
    const auto resolved = fs::canonical(candidate, ec);
    if (ec || !inside(resolved, resolved_root) || !fs::is_regular_file(resolved, ec))
      continue;
    const auto size = fs::file_size(resolved, ec);
    if (ec || !size || size > kMaxBytes)
      continue;
    Bytes bytes(size);
    std::ifstream file(resolved, std::ios::binary);
    if (file.read(reinterpret_cast<char*>(bytes.data()), size))
      return bytes;
  }
  return {};
}

std::shared_ptr<ReplyImage> decode(Bytes bytes, std::uint64_t& remaining_pixels) {
  if (bytes.empty() || bytes.size() > kMaxBytes)
    return {};
  std::shared_ptr<IStream> stream(SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size())),
                                  [](IStream* p) {
                                    if (p)
                                      p->Release();
                                  });
  if (!stream)
    return {};
  Gdiplus::Bitmap source(stream.get());
  if (source.GetLastStatus() != Gdiplus::Ok)
    return {};
  GUID format{};
  if (source.GetRawFormat(&format) != Gdiplus::Ok)
    return {};
  std::wstring extension;
  if (format == Gdiplus::ImageFormatPNG)
    extension = L".png";
  else if (format == Gdiplus::ImageFormatJPEG)
    extension = L".jpg";
  else if (format == Gdiplus::ImageFormatGIF)
    extension = L".gif";
  else if (format == Gdiplus::ImageFormatBMP)
    extension = L".bmp";
  else if (format == Gdiplus::ImageFormatTIFF)
    extension = L".tif";
  else if (format == Gdiplus::ImageFormatIcon)
    extension = L".ico";
  else
    return {};
  const UINT w = source.GetWidth(), h = source.GetHeight();
  const auto pixels = static_cast<std::uint64_t>(w) * h;
  if (!pixels || w > 8192 || h > 8192 || pixels > remaining_pixels)
    return {};
  // Detach the result from the source stream before handing it to the UI thread.
  auto bitmap = std::make_shared<Gdiplus::Bitmap>(w, h, PixelFormat32bppPARGB);
  Gdiplus::Graphics graphics(bitmap.get());
  if (graphics.DrawImage(&source, 0, 0, static_cast<int>(w), static_cast<int>(h)) != Gdiplus::Ok)
    return {};
  remaining_pixels -= pixels;
  return std::make_shared<ReplyImage>(std::move(bitmap), std::move(bytes), std::move(extension));
}
} // namespace

std::vector<std::uint8_t> ReplyImage::clipboard_dib() const {
  if (!bitmap)
    return {};
  const int width = static_cast<int>(bitmap->GetWidth());
  const int height = static_cast<int>(bitmap->GetHeight());
  BITMAPV5HEADER header{};
  header.bV5Size = sizeof(header);
  header.bV5Width = width;
  header.bV5Height = -height; // Top-down BGRA, independent of the current zoom.
  header.bV5Planes = 1;
  header.bV5BitCount = 32;
  header.bV5Compression = BI_BITFIELDS;
  header.bV5SizeImage = static_cast<DWORD>(width * height * 4);
  header.bV5RedMask = 0x00ff0000;
  header.bV5GreenMask = 0x0000ff00;
  header.bV5BlueMask = 0x000000ff;
  header.bV5AlphaMask = 0xff000000;
  header.bV5CSType = 0x73524742; // LCS_sRGB without MinGW's multicharacter literal.
  header.bV5Intent = LCS_GM_IMAGES;
  Bytes dib(sizeof(header) + header.bV5SizeImage);
  std::memcpy(dib.data(), &header, sizeof(header));
  Gdiplus::BitmapData data{};
  data.Scan0 = dib.data() + sizeof(header);
  data.Stride = width * 4;
  data.PixelFormat = PixelFormat32bppARGB;
  const Gdiplus::Rect rect(0, 0, width, height);
  if (bitmap->LockBits(&rect, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeUserInputBuf,
                       PixelFormat32bppARGB, &data) != Gdiplus::Ok)
    return {};
  bitmap->UnlockBits(&data);
  return dib;
}

bool ReplyImage::save(const fs::path& path) const {
  if (original.empty() || _wcsicmp(path.extension().c_str(), extension.c_str()) != 0)
    return false;
  std::ofstream file(path, std::ios::binary);
  file.write(reinterpret_cast<const char*>(original.data()),
             static_cast<std::streamsize>(original.size()));
  file.close();
  return file.good();
}

ReplyImages load_reply_images(std::string& markdown, core::HttpClient& http,
                              const core::CancellationToken& cancel,
                              const std::vector<fs::path>& roots) {
  ReplyImages images;
  std::uint64_t remaining = 24 * 1024 * 1024;
  auto load = [&](const std::vector<core::InlineSpan>& spans) {
    for (const auto& span : spans) {
      if (span.style != core::InlineStyle::Image || cancel.is_cancelled())
        continue;
      std::string key = span.url;
      if (key.starts_with("data:")) {
        const auto pos = markdown.find(key);
        key = "reply-image:" + std::to_string(images.size());
        if (pos != markdown.npos)
          markdown.replace(pos, span.url.size(), key);
      }
      if (images.size() < 8 && !images.contains(key))
        images.emplace(key, decode(read_image(span.url, http, cancel, roots), remaining));
    }
  };
  for (const auto& block : core::parse_markdown(markdown).blocks) {
    load(block.spans);
    for (const auto& row : block.rows)
      for (const auto& cell : row)
        load(cell);
  }
  return images;
}

} // namespace templlm::ui
