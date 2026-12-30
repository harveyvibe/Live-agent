#include "win32/pointer_target.hpp"

#include "core/base64.hpp"

#include "win32/win_utils.hpp"

#include <algorithm>
#include <asyncinfo.h>
#include <cmath>
#include <cstring>
#include <inspectable.h>
#include <roapi.h>
#include <robuffer.h>
#include <winstring.h>

// MinGW-w64 has no windows.media.ocr.h, so the few WinRT interfaces needed are declared here, in
// vtable order. Methods that are not called only hold their place. The namespace must have a name:
// in an anonymous one GCC sees that nothing implements these and compiles the calls away.
namespace templlm::win32::ocr_abi {

struct WinRtRect {
  float x, y, width, height;
};
struct IBufferAbi : IInspectable {
  virtual HRESULT STDMETHODCALLTYPE get_Capacity(UINT32*) = 0;
  virtual HRESULT STDMETHODCALLTYPE get_Length(UINT32*) = 0;
  virtual HRESULT STDMETHODCALLTYPE put_Length(UINT32) = 0;
};
struct IBufferFactoryAbi : IInspectable {
  virtual HRESULT STDMETHODCALLTYPE Create(UINT32 capacity, IBufferAbi** out) = 0;
};
struct IByteAccessAbi : IUnknown {
  virtual HRESULT STDMETHODCALLTYPE Buffer(BYTE** out) = 0;
};
struct ISoftwareBitmapStaticsAbi : IInspectable {
  virtual HRESULT STDMETHODCALLTYPE Copy(void*, void**) = 0;
  virtual HRESULT STDMETHODCALLTYPE Convert(void*, int, void**) = 0;
  virtual HRESULT STDMETHODCALLTYPE ConvertWithAlpha(void*, int, int, void**) = 0;
  virtual HRESULT STDMETHODCALLTYPE CreateCopyFromBuffer(IBufferAbi* source, int format,
                                                         INT32 width, INT32 height,
                                                         IInspectable** out) = 0;
};
template <typename T> struct IVectorViewAbi : IInspectable {
  virtual HRESULT STDMETHODCALLTYPE GetAt(UINT32 index, T** out) = 0;
  virtual HRESULT STDMETHODCALLTYPE get_Size(UINT32* out) = 0;
};
struct IOcrWordAbi : IInspectable {
  virtual HRESULT STDMETHODCALLTYPE get_BoundingRect(WinRtRect* out) = 0;
  virtual HRESULT STDMETHODCALLTYPE get_Text(HSTRING* out) = 0;
};
struct IOcrLineAbi : IInspectable {
  virtual HRESULT STDMETHODCALLTYPE get_Words(IVectorViewAbi<IOcrWordAbi>** out) = 0;
};
struct IOcrResultAbi : IInspectable {
  virtual HRESULT STDMETHODCALLTYPE get_Lines(IVectorViewAbi<IOcrLineAbi>** out) = 0;
};
struct IOcrOperationAbi : IInspectable { // IAsyncOperation<OcrResult>
  virtual HRESULT STDMETHODCALLTYPE put_Completed(void*) = 0;
  virtual HRESULT STDMETHODCALLTYPE get_Completed(void**) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetResults(IOcrResultAbi** out) = 0;
};
struct IOcrEngineAbi : IInspectable {
  virtual HRESULT STDMETHODCALLTYPE RecognizeAsync(IInspectable* bitmap,
                                                   IOcrOperationAbi** out) = 0;
};
struct IOcrEngineStaticsAbi : IInspectable {
  virtual HRESULT STDMETHODCALLTYPE get_MaxImageDimension(UINT32*) = 0;
  virtual HRESULT STDMETHODCALLTYPE
  get_AvailableRecognizerLanguages(IVectorViewAbi<IInspectable>** out) = 0;
  virtual HRESULT STDMETHODCALLTYPE IsLanguageSupported(IInspectable*, boolean*) = 0;
  virtual HRESULT STDMETHODCALLTYPE TryCreateFromLanguage(IInspectable* language,
                                                          IOcrEngineAbi** out) = 0;
  virtual HRESULT STDMETHODCALLTYPE TryCreateFromUserProfileLanguages(IOcrEngineAbi** out) = 0;
};

} // namespace templlm::win32::ocr_abi

namespace templlm::win32 {
namespace {

using namespace ocr_abi;

const IID kIidBufferFactory = {
    0x71af914d, 0xc10f, 0x484b, {0xbc, 0x50, 0x14, 0xbc, 0x62, 0x3b, 0x3a, 0x27}};
const IID kIidByteAccess = {
    0x905a0fef, 0xbc53, 0x11df, {0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda}};
const IID kIidSoftwareBitmapStatics = {
    0xdf0385db, 0x672f, 0x4a9d, {0x80, 0x6e, 0xc2, 0x44, 0x2f, 0x34, 0x3e, 0x86}};
const IID kIidOcrEngineStatics = {
    0x5bffa85a, 0x3384, 0x3540, {0x99, 0x40, 0x69, 0x91, 0x20, 0xd4, 0x28, 0xa8}};
const IID kIidAsyncInfo = {
    0x00000036, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

constexpr int kPixelFormatBgra8 = 87;
constexpr ULONGLONG kOcrTimeoutMs = 1500;

template <typename T> class ComPtr {
public:
  ComPtr() = default;
  ~ComPtr() {
    if (ptr_)
      ptr_->Release();
  }
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  T** out() { return &ptr_; }
  void** out_void() { return reinterpret_cast<void**>(&ptr_); }
  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }

private:
  T* ptr_ = nullptr;
};

struct RoSession {
  const HRESULT result = RoInitialize(RO_INIT_MULTITHREADED);
  ~RoSession() {
    if (SUCCEEDED(result))
      RoUninitialize();
  }
};

template <typename T> bool activation_factory(const wchar_t* name, const IID& iid, ComPtr<T>& out) {
  HSTRING_HEADER header{};
  HSTRING text = nullptr;
  return SUCCEEDED(WindowsCreateStringReference(name, static_cast<UINT32>(wcslen(name)), &header,
                                                &text)) &&
         SUCCEEDED(RoGetActivationFactory(text, iid, out.out_void()));
}

bool make_bitmap(const BgraImage& image, ComPtr<IInspectable>& out) {
  ComPtr<IBufferFactoryAbi> buffers;
  ComPtr<ISoftwareBitmapStaticsAbi> bitmaps;
  ComPtr<IBufferAbi> buffer;
  ComPtr<IByteAccessAbi> access;
  BYTE* bytes = nullptr;
  const auto size = static_cast<UINT32>(image.pixels.size());
  if (!activation_factory(L"Windows.Storage.Streams.Buffer", kIidBufferFactory, buffers) ||
      !activation_factory(L"Windows.Graphics.Imaging.SoftwareBitmap", kIidSoftwareBitmapStatics,
                          bitmaps) ||
      FAILED(buffers->Create(size, buffer.out())) ||
      FAILED(buffer->QueryInterface(kIidByteAccess, access.out_void())) ||
      FAILED(access->Buffer(&bytes)) || FAILED(buffer->put_Length(size)))
    return false;
  std::memcpy(bytes, image.pixels.data(), size);
  return SUCCEEDED(bitmaps->CreateCopyFromBuffer(buffer.get(), kPixelFormatBgra8,
                                                 static_cast<INT32>(image.width),
                                                 static_cast<INT32>(image.height), out.out())) &&
         out;
}

bool make_engine(ComPtr<IOcrEngineAbi>& out) {
  ComPtr<IOcrEngineStaticsAbi> engines;
  if (!activation_factory(L"Windows.Media.Ocr.OcrEngine", kIidOcrEngineStatics, engines))
    return false;
  if (SUCCEEDED(engines->TryCreateFromUserProfileLanguages(out.out())) && out)
    return true;
  ComPtr<IVectorViewAbi<IInspectable>> languages;
  ComPtr<IInspectable> first;
  return SUCCEEDED(engines->get_AvailableRecognizerLanguages(languages.out())) && languages &&
         SUCCEEDED(languages->GetAt(0, first.out())) && first &&
         SUCCEEDED(engines->TryCreateFromLanguage(first.get(), out.out())) && out;
}

} // namespace

std::vector<OcrWord> recognize_words(const BgraImage& image) {
  std::vector<OcrWord> found;
  if (image.width == 0 || image.height == 0 ||
      image.pixels.size() != static_cast<std::size_t>(image.width) * image.height * 4)
    return found;

  const RoSession session;
  ComPtr<IInspectable> bitmap;
  ComPtr<IOcrEngineAbi> engine;
  ComPtr<IOcrOperationAbi> operation;
  ComPtr<IAsyncInfo> info;
  if (!make_bitmap(image, bitmap) || !make_engine(engine) ||
      FAILED(engine->RecognizeAsync(bitmap.get(), operation.out())) || !operation ||
      FAILED(operation->QueryInterface(kIidAsyncInfo, info.out_void())))
    return found;

  const ULONGLONG deadline = GetTickCount64() + kOcrTimeoutMs;
  auto status = static_cast<AsyncStatus>(0); // Started
  while (SUCCEEDED(info->get_Status(&status)) && static_cast<int>(status) == 0) {
    if (GetTickCount64() > deadline) {
      info->Cancel();
      return found;
    }
    Sleep(5);
  }

  ComPtr<IOcrResultAbi> result;
  ComPtr<IVectorViewAbi<IOcrLineAbi>> lines;
  UINT32 line_count = 0;
  if (static_cast<int>(status) != 1 || FAILED(operation->GetResults(result.out())) || !result ||
      FAILED(result->get_Lines(lines.out())) || !lines || FAILED(lines->get_Size(&line_count)))
    return found;
  for (UINT32 i = 0; i < line_count; ++i) {
    ComPtr<IOcrLineAbi> line;
    ComPtr<IVectorViewAbi<IOcrWordAbi>> words;
    UINT32 word_count = 0;
    if (FAILED(lines->GetAt(i, line.out())) || !line || FAILED(line->get_Words(words.out())) ||
        !words || FAILED(words->get_Size(&word_count)))
      continue;
    for (UINT32 k = 0; k < word_count; ++k) {
      ComPtr<IOcrWordAbi> word;
      WinRtRect rect{};
      HSTRING text = nullptr;
      if (FAILED(words->GetAt(k, word.out())) || !word || FAILED(word->get_BoundingRect(&rect)) ||
          FAILED(word->get_Text(&text)))
        continue;
      UINT32 length = 0;
      const wchar_t* raw = WindowsGetStringRawBuffer(text, &length);
      found.push_back(
          {wide_to_utf8(std::wstring_view(raw, length)), rect.x, rect.y, rect.width, rect.height});
      WindowsDeleteString(text);
    }
  }
  return found;
}

bool looks_like_image(const BgraImage& image) {
  constexpr std::size_t kBlock = 8;
  constexpr double kSurfaceBlocks = 0.05; // plain blocks of one color that make it a background
  constexpr double kSurfacePixels = 0.25; // for dense text, which leaves no block plain
  constexpr double kPictureBlocks = 0.015;
  constexpr std::size_t kColors = 4096; // 4 bits per channel
  const std::size_t columns = image.width / kBlock;
  const std::size_t rows = image.height / kBlock;
  const auto blocks = static_cast<double>(columns * rows);
  if (blocks == 0 || image.pixels.size() != std::size_t{image.width} * image.height * 4)
    return false;

  auto color_at = [&image](std::size_t block_x, std::size_t block_y, std::size_t i) {
    const std::size_t x = block_x * kBlock + i % kBlock;
    const std::size_t y = block_y * kBlock + i / kBlock;
    const std::uint8_t* p = image.pixels.data() + (y * image.width + x) * 4;
    return static_cast<std::size_t>((p[0] >> 4) << 8 | (p[1] >> 4) << 4 | p[2] >> 4);
  };
  std::vector<std::size_t> pixels(kColors);
  std::vector<std::size_t> plain(kColors);
  for (std::size_t y = 0; y < rows; ++y) {
    for (std::size_t x = 0; x < columns; ++x) {
      const std::size_t first = color_at(x, y, 0);
      bool same = true;
      for (std::size_t i = 0; i < kBlock * kBlock; ++i) {
        const std::size_t color = color_at(x, y, i);
        ++pixels[color];
        same = same && color == first;
      }
      plain[first] += same;
    }
  }
  auto is_surface = [&](std::size_t color) {
    return static_cast<double>(plain[color]) >= kSurfaceBlocks * blocks ||
           static_cast<double>(pixels[color]) >= kSurfacePixels * blocks * kBlock * kBlock;
  };
  std::size_t covered = 0;
  for (std::size_t y = 0; y < rows; ++y) {
    for (std::size_t x = 0; x < columns; ++x) {
      bool background = false;
      for (std::size_t i = 0; i < kBlock * kBlock && !background; ++i)
        background = is_surface(color_at(x, y, i));
      covered += !background;
    }
  }
  return static_cast<double>(covered) >= kPictureBlocks * blocks;
}

std::string words_at(const std::vector<OcrWord>& words, double x, double y) {
  auto distance = [](double value, double from, double size) {
    return std::max({from - value, value - (from + size), 0.0});
  };
  const OcrWord* nearest = nullptr;
  double best = 0.0;
  for (const auto& word : words) {
    const double dx = distance(x, word.x, word.width);
    const double dy = distance(y, word.y, word.height);
    // Lists are read along the row, so a word on the same line wins over a closer one below.
    const double score = dx + 4.0 * dy;
    if (dy > 2.0 * word.height || dx > 12.0 * word.height)
      continue;
    if (!nearest || score < best) {
      nearest = &word;
      best = score;
    }
  }
  if (!nearest)
    return {};

  std::vector<const OcrWord*> row;
  const double middle = nearest->y + nearest->height / 2.0;
  for (const auto& word : words) {
    if (std::abs(word.y + word.height / 2.0 - middle) < nearest->height * 0.6)
      row.push_back(&word);
  }
  std::sort(row.begin(), row.end(), [](const OcrWord* a, const OcrWord* b) { return a->x < b->x; });
  const auto self =
      static_cast<std::size_t>(std::find(row.begin(), row.end(), nearest) - row.begin());
  // A wide gap separates table columns.
  const double max_gap = nearest->height * 1.8;
  auto joined = [&](std::size_t i) { // whether row[i] continues into row[i + 1]
    return row[i + 1]->x - (row[i]->x + row[i]->width) <= max_gap;
  };
  std::size_t first = self;
  std::size_t last = self;
  while (first > 0 && joined(first - 1))
    --first;
  while (last + 1 < row.size() && joined(last))
    ++last;
  std::string out;
  for (std::size_t i = first; i <= last; ++i)
    out += (out.empty() ? "" : " ") + row[i]->text;
  return out;
}

namespace {

// The part of the image within the given distance of a point; empty when nothing is left.
BgraImage crop_around(const BgraImage& image, int x, int y, int half_width, int half_height) {
  const int left = std::max(x - half_width, 0);
  const int top = std::max(y - half_height, 0);
  const int right = std::min(x + half_width, static_cast<int>(image.width));
  const int bottom = std::min(y + half_height, static_cast<int>(image.height));
  BgraImage crop;
  if (right <= left || bottom <= top)
    return crop;
  crop.width = static_cast<std::uint32_t>(right - left);
  crop.height = static_cast<std::uint32_t>(bottom - top);
  const std::size_t stride = static_cast<std::size_t>(crop.width) * 4;
  crop.pixels.resize(stride * crop.height);
  for (std::uint32_t row = 0; row < crop.height; ++row) {
    std::memcpy(crop.pixels.data() + row * stride,
                image.pixels.data() + ((static_cast<std::size_t>(top) + row) * image.width +
                                       static_cast<std::size_t>(left)) *
                                          4,
                stride);
  }
  return crop;
}

} // namespace

PointerTarget read_pointer_target() {
  PointerTarget target;
  POINT pointer{};
  if (!GetCursorPos(&pointer))
    return target;
  if (HWND window = GetAncestor(WindowFromPoint(pointer), GA_ROOT)) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    if (process == GetCurrentProcessId())
      return target; // the pointer rests on the voice bar
    target.window = window_title_utf8(window);
  }

  auto shot = capture_current_monitor_snapshot();
  if (!shot)
    return target;
  constexpr int kHalfWidth = 420;
  constexpr int kHalfHeight = 200;
  constexpr int kPictureHalfWidth = 320;
  constexpr std::uint32_t kZoom = 2; // small interface fonts are misread at their real size
  const BgraImage& screen = shot.value().image;
  const int px = pointer.x - shot.value().left;
  const int py = pointer.y - shot.value().top;
  const BgraImage area = crop_around(screen, px, py, kHalfWidth, kHalfHeight);
  if (area.pixels.empty())
    return target;
  if (auto large = resize_bgra(area, area.width * kZoom, area.height * kZoom)) {
    const auto words = recognize_words(large.value());
    target.text = words_at(words, std::min(px, kHalfWidth) * static_cast<double>(kZoom),
                           std::min(py, kHalfHeight) * static_cast<double>(kZoom));
    for (const auto& word : words)
      target.nearby += (target.nearby.empty() ? "" : " ") + word.text;
  }
  const BgraImage picture = crop_around(screen, px, py, kPictureHalfWidth, kHalfHeight);
  target.looks_like_image = looks_like_image(picture);
  if (auto png = encode_png_bytes(picture))
    target.picture = core::base64::encode(png.value());
  return target;
}

} // namespace templlm::win32
