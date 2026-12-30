#include "win32/screen_text.hpp"

#include "win32/pointer_target.hpp"
#include "win32/win_utils.hpp"
#include "win32/window_capture.hpp"

#include <algorithm>
#include <dwmapi.h>
#include <future>
#include <objbase.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <wrl/client.h>

namespace templlm::win32 {
namespace {

using Microsoft::WRL::ComPtr;

constexpr DWORD kUiaTimeoutMs = 1500;
constexpr int kMaxElements = 3000;
constexpr CLSID kUiaClass = {
    0xe22ad333, 0xb25f, 0x460c, {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}}; // CUIAutomation8
constexpr IID kUia2Id = {
    0x34723aff, 0x0c9d, 0x49d0, {0x98, 0x96, 0x7a, 0xb5, 0x2d, 0xf8, 0xcd, 0x8a}};
constexpr IID kTextPatternId = {
    0x32eba289, 0x3583, 0x42c9, {0x9c, 0x59, 0x3b, 0x6d, 0x9a, 0x1e, 0x9b, 0x6a}};

struct ComSession {
  const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ComSession() = default;
  ComSession(const ComSession&) = delete;
  ComSession& operator=(const ComSession&) = delete;
  ~ComSession() {
    if (SUCCEEDED(result))
      CoUninitialize();
  }
};

bool is_candidate(HWND window) {
  DWORD process = 0;
  GetWindowThreadProcessId(window, &process);
  if (process == GetCurrentProcessId() || !IsWindowVisible(window) || IsIconic(window))
    return false;
  int cloaked = 0; // windows on other desktops and suspended store apps count as visible
  DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
  return cloaked == 0;
}

HWND looked_at_window() {
  POINT pointer{};
  if (GetCursorPos(&pointer)) {
    HWND under = GetAncestor(WindowFromPoint(pointer), GA_ROOT);
    if (under != nullptr && is_candidate(under))
      return under;
  }
  for (HWND w = GetTopWindow(nullptr); w != nullptr; w = GetWindow(w, GW_HWNDNEXT)) {
    RECT rect{};
    if (is_candidate(w) && GetWindowTextLengthW(w) > 0 &&
        (GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) == 0 && GetWindowRect(w, &rect) &&
        rect.right - rect.left > 200 && rect.bottom - rect.top > 150)
      return w;
  }
  return nullptr;
}

std::string take_text(BSTR raw) {
  if (raw == nullptr)
    return {};
  std::string text = wide_to_utf8(std::wstring_view(raw, SysStringLen(raw)));
  SysFreeString(raw);
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos)
    return {};
  return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// Pieces on the same line, such as a name in bold and the message after it, are joined again.
class LineBuilder {
public:
  void add(const std::string& piece, double left, double top, double bottom) {
    if (piece.empty() || (piece == last_ && top == top_ && left == left_))
      return;
    const double middle = (top + bottom) / 2.0;
    const bool same_line = !text_.empty() && middle > top_ && middle < bottom_ && left > left_;
    if (!text_.empty())
      text_ += same_line ? " " : "\n";
    text_ += piece;
    last_ = piece;
    left_ = left;
    top_ = top;
    bottom_ = bottom;
  }
  [[nodiscard]] std::string take() { return std::move(text_); }

private:
  std::string text_;
  std::string last_;
  double left_ = 0.0;
  double top_ = 0.0;
  double bottom_ = 0.0;
};

std::string read_labels(IUIAutomation& uia, IUIAutomationElement& root, const RECT& bounds) {
  VARIANT type{};
  type.vt = VT_I4;
  type.lVal = UIA_TextControlTypeId;
  VARIANT no{};
  no.vt = VT_BOOL;
  no.boolVal = VARIANT_FALSE;
  ComPtr<IUIAutomationCondition> is_text;
  ComPtr<IUIAutomationCondition> is_visible;
  ComPtr<IUIAutomationCondition> both;
  ComPtr<IUIAutomationCacheRequest> cache;
  ComPtr<IUIAutomationElementArray> found;
  int count = 0;
  if (FAILED(uia.CreatePropertyCondition(UIA_ControlTypePropertyId, type, &is_text)) ||
      FAILED(uia.CreatePropertyCondition(UIA_IsOffscreenPropertyId, no, &is_visible)) ||
      FAILED(uia.CreateAndCondition(is_text.Get(), is_visible.Get(), &both)) ||
      FAILED(uia.CreateCacheRequest(&cache)) || FAILED(cache->AddProperty(UIA_NamePropertyId)) ||
      FAILED(cache->AddProperty(UIA_BoundingRectanglePropertyId)) ||
      FAILED(root.FindAllBuildCache(TreeScope_Descendants, both.Get(), cache.Get(), &found)) ||
      !found || FAILED(found->get_Length(&count)))
    return {};

  LineBuilder lines;
  for (int i = 0; i < std::min(count, kMaxElements); ++i) {
    ComPtr<IUIAutomationElement> element;
    RECT rect{};
    RECT shared{};
    BSTR name = nullptr;
    if (FAILED(found->GetElement(i, &element)) || !element ||
        FAILED(element->get_CachedBoundingRectangle(&rect)) ||
        !IntersectRect(&shared, &rect, &bounds) || FAILED(element->get_CachedName(&name)))
      continue;
    lines.add(take_text(name), rect.left, rect.top, rect.bottom);
  }
  return lines.take();
}

// Editors expose their content as one document instead of separate labels.
std::string read_document(IUIAutomation& uia, IUIAutomationElement& root) {
  VARIANT type{};
  type.vt = VT_I4;
  type.lVal = UIA_DocumentControlTypeId;
  ComPtr<IUIAutomationCondition> is_document;
  ComPtr<IUIAutomationElement> document;
  ComPtr<IUIAutomationTextPattern> pattern;
  ComPtr<IUIAutomationTextRangeArray> ranges;
  int count = 0;
  if (FAILED(uia.CreatePropertyCondition(UIA_ControlTypePropertyId, type, &is_document)) ||
      FAILED(root.FindFirst(TreeScope_Descendants, is_document.Get(), &document)) || !document ||
      FAILED(document->GetCurrentPatternAs(UIA_TextPatternId, kTextPatternId,
                                           reinterpret_cast<void**>(pattern.GetAddressOf()))) ||
      !pattern || FAILED(pattern->GetVisibleRanges(&ranges)) || !ranges ||
      FAILED(ranges->get_Length(&count)))
    return {};
  std::string out;
  for (int i = 0; i < std::min(count, kMaxElements); ++i) {
    ComPtr<IUIAutomationTextRange> range;
    BSTR raw = nullptr;
    if (FAILED(ranges->GetElement(i, &range)) || !range || FAILED(range->GetText(20000, &raw)))
      continue;
    const std::string piece = take_text(raw);
    if (!piece.empty())
      out += (out.empty() ? "" : "\n") + piece;
  }
  std::replace(out.begin(), out.end(), '\r', '\n');
  return out;
}

struct Accessible {
  std::string labels;
  std::string document;
};

Accessible read_accessible(HWND window, const RECT& bounds) {
  const ComSession com;
  Accessible out;
  ComPtr<IUIAutomation2> uia;
  ComPtr<IUIAutomationElement> root;
  if (FAILED(CoCreateInstance(kUiaClass, nullptr, CLSCTX_INPROC_SERVER, kUia2Id,
                              reinterpret_cast<void**>(uia.GetAddressOf()))))
    return out;
  (void)uia->put_ConnectionTimeout(kUiaTimeoutMs);
  (void)uia->put_TransactionTimeout(kUiaTimeoutMs);
  if (FAILED(uia->ElementFromHandle(window, &root)) || !root)
    return out;
  out.labels = read_labels(*uia.Get(), *root.Get(), bounds);
  out.document = read_document(*uia.Get(), *root.Get());
  return out;
}

std::string read_pixels(HWND window) {
  const auto image = capture_window_pixels(window);
  if (!image)
    return {};
  LineBuilder lines;
  for (const auto& word : recognize_words(image.value()))
    lines.add(word.text, word.x, word.y, word.y + word.height);
  return lines.take();
}

} // namespace

ScreenText read_screen_text() {
  return read_window_text(looked_at_window());
}

ScreenText read_window_text(HWND window) {
  ScreenText out;
  if (window == nullptr)
    return out;
  out.window = window_title_utf8(window);
  RECT bounds{};
  if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) &&
      !GetWindowRect(window, &bounds))
    return out;

  auto pixels = std::async(std::launch::async, [window] { return read_pixels(window); });
  const Accessible exact = read_accessible(window, bounds);
  const std::string seen = pixels.get();
  // Many apps label only their buttons for accessibility. What is visible tells whether the exact
  // text covers the content.
  const std::string& best =
      exact.labels.size() >= exact.document.size() ? exact.labels : exact.document;
  out.accessible = best;
  out.text_is_accessible = !best.empty() && best.size() * 2 >= seen.size();
  out.text = out.text_is_accessible ? best : seen;
  return out;
}

} // namespace templlm::win32
