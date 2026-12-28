#pragma once

#include "core/conversation.hpp"
#include "core/markdown.hpp"
#include "ui/theme.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace snippet::ui {

// Native RichEdit 4.1 (MSFTEDIT.DLL) control displaying styled, streaming Markdown
// with clickable URLs and accent-colored citations.
class RichMarkdownView {
public:
  RichMarkdownView() = default;
  ~RichMarkdownView();

  RichMarkdownView(const RichMarkdownView&) = delete;
  RichMarkdownView& operator=(const RichMarkdownView&) = delete;

  bool create(HWND parent, int control_id, int x, int y, int width, int height);
  void move(int x, int y, int width, int height);
  void apply_theme(const ResolvedTheme& theme);
  void set_markdown(std::string_view markdown, const std::vector<core::Source>& sources,
                    const ResolvedTheme& theme);
  void set_plain_status(std::string_view text, COLORREF color, const ResolvedTheme& theme);
  void clear();

  [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
  void handle_notify_link(NMHDR* nmhdr);

private:
  void append_formatted(std::wstring_view text, COLORREF color, int size_pt, bool bold, bool italic,
                        const std::wstring& font_face, COLORREF bg_color = CLR_INVALID,
                        bool underline = false);

  HWND hwnd_ = nullptr;
  std::string last_markdown_;
};

} // namespace snippet::ui
