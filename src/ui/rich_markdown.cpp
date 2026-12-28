#include "ui/rich_markdown.hpp"

#include "win32/win_utils.hpp"

#include <algorithm>
#include <cstring>
#include <richedit.h>
#include <shellapi.h>
#include <string_view>

#ifndef MSFTEDIT_CLASS
#define MSFTEDIT_CLASS L"RICHEDIT50W"
#endif

namespace snippet::ui {
namespace {

template <std::size_t N> void copy_wide_trunc(wchar_t (&dst)[N], std::wstring_view src) {
  const std::size_t n = std::min(src.size(), N - 1);
  if (n > 0) {
    std::memcpy(dst, src.data(), n * sizeof(wchar_t));
  }
  dst[n] = L'\0';
}

HMODULE ensure_msftedit() {
  static HMODULE mod = LoadLibraryW(L"Msftedit.dll");
  return mod;
}

int px_to_twips(int px) {
  return px * 15;
}

} // namespace

RichMarkdownView::~RichMarkdownView() {
  if (hwnd_) {
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
}

bool RichMarkdownView::create(HWND parent, int control_id, int x, int y, int width, int height) {
  ensure_msftedit();
  hwnd_ = CreateWindowExW(0, MSFTEDIT_CLASS, L"",
                          WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
                              ES_AUTOVSCROLL | ES_NOHIDESEL,
                          x, y, width, height, parent,
                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(control_id)),
                          GetModuleHandleW(nullptr), nullptr);
  if (!hwnd_)
    return false;

  SendMessageW(hwnd_, EM_SETEVENTMASK, 0, ENM_LINK);
  SendMessageW(hwnd_, EM_AUTOURLDETECT, TRUE, 0);
  SendMessageW(hwnd_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(10, 10));
  return true;
}

void RichMarkdownView::move(int x, int y, int width, int height) {
  if (hwnd_) {
    MoveWindow(hwnd_, x, y, width, height, TRUE);
  }
}

void RichMarkdownView::apply_theme(const ResolvedTheme& theme) {
  if (!hwnd_)
    return;
  SendMessageW(hwnd_, EM_SETBKGNDCOLOR, 0, static_cast<LPARAM>(theme.surface));
  CHARFORMAT2W cf{};
  cf.cbSize = sizeof(cf);
  cf.dwMask = CFM_COLOR | CFM_FACE | CFM_SIZE;
  cf.crTextColor = theme.foreground;
  cf.yHeight = px_to_twips(theme.response_font_px);
  copy_wide_trunc(cf.szFaceName, theme.response_font_name);
  SendMessageW(hwnd_, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&cf));
}

void RichMarkdownView::append_formatted(std::wstring_view text, COLORREF color, int size_pt,
                                        bool bold, bool italic, const std::wstring& font_face,
                                        COLORREF bg_color, bool underline) {
  if (!hwnd_ || text.empty())
    return;
  const int len = GetWindowTextLengthW(hwnd_);
  CHARRANGE cr{len, len};
  SendMessageW(hwnd_, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&cr));

  CHARFORMAT2W cf{};
  cf.cbSize = sizeof(cf);
  cf.dwMask = CFM_COLOR | CFM_FACE | CFM_SIZE | CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE;
  cf.crTextColor = color;
  cf.yHeight = px_to_twips(size_pt);
  cf.dwEffects = 0;
  if (bold)
    cf.dwEffects |= CFE_BOLD;
  if (italic)
    cf.dwEffects |= CFE_ITALIC;
  if (underline)
    cf.dwEffects |= CFE_UNDERLINE;
  if (bg_color != CLR_INVALID) {
    cf.dwMask |= CFM_BACKCOLOR;
    cf.crBackColor = bg_color;
  }
  copy_wide_trunc(cf.szFaceName, font_face);

  SendMessageW(hwnd_, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&cf));
  std::wstring owned(text);
  SendMessageW(hwnd_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(owned.c_str()));
}

void RichMarkdownView::clear() {
  if (!hwnd_)
    return;
  last_markdown_.clear();
  SetWindowTextW(hwnd_, L"");
}

void RichMarkdownView::set_plain_status(std::string_view text, COLORREF color,
                                        const ResolvedTheme& theme) {
  if (!hwnd_)
    return;
  SendMessageW(hwnd_, WM_SETREDRAW, FALSE, 0);
  SetWindowTextW(hwnd_, L"");
  last_markdown_.clear();
  append_formatted(win32::utf8_to_wide(text), color, theme.response_font_px, false, true,
                   theme.response_font_name);
  SendMessageW(hwnd_, WM_SETREDRAW, TRUE, 0);
  InvalidateRect(hwnd_, nullptr, TRUE);
}

void RichMarkdownView::set_markdown(std::string_view markdown,
                                    const std::vector<core::Source>& sources,
                                    const ResolvedTheme& theme) {
  if (!hwnd_)
    return;
  if (markdown == last_markdown_)
    return;
  last_markdown_.assign(markdown);

  SendMessageW(hwnd_, WM_SETREDRAW, FALSE, 0);
  SetWindowTextW(hwnd_, L"");

  const core::MarkdownDocument doc = core::parse_markdown(markdown, sources);
  for (std::size_t b = 0; b < doc.blocks.size(); ++b) {
    const auto& blk = doc.blocks[b];
    if (b > 0) {
      append_formatted(L"\r\n", theme.foreground, theme.response_font_px, false, false,
                       theme.response_font_name);
    }

    if (blk.kind == core::BlockKind::CodeBlock) {
      if (!blk.language.empty()) {
        append_formatted(win32::utf8_to_wide("[" + blk.language + "]\r\n"), theme.muted_text,
                         theme.code_font_px - 1, true, false, theme.ui_font_name, theme.code_bg);
      }
      append_formatted(win32::utf8_to_wide(blk.raw_code + "\r\n"), theme.foreground,
                       theme.code_font_px, false, false, theme.code_font_name, theme.code_bg);
      continue;
    }

    const bool is_heading = (blk.kind == core::BlockKind::Heading);
    const int size = is_heading ? (theme.response_font_px + std::max(1, 5 - blk.heading_level))
                                : theme.response_font_px;

    if (blk.kind == core::BlockKind::ListItem) {
      append_formatted(L"• ", theme.accent, size, true, false, theme.response_font_name);
    } else if (blk.kind == core::BlockKind::BlockQuote) {
      append_formatted(L"│ ", theme.accent, size, true, false, theme.response_font_name);
    }

    for (const auto& sp : blk.spans) {
      const std::wstring wtext = win32::utf8_to_wide(sp.text);
      switch (sp.style) {
      case core::InlineStyle::Bold:
        append_formatted(wtext, theme.foreground, size, true, false, theme.response_font_name);
        break;
      case core::InlineStyle::Italic:
        append_formatted(wtext, theme.foreground, size, is_heading, true, theme.response_font_name);
        break;
      case core::InlineStyle::Code:
        append_formatted(wtext, theme.foreground, theme.code_font_px, false, false,
                         theme.code_font_name, theme.code_bg);
        break;
      case core::InlineStyle::Link:
        append_formatted(wtext, theme.accent, size, is_heading, false, theme.response_font_name,
                         CLR_INVALID, true);
        if (!sp.url.empty() && sp.url != sp.text) {
          append_formatted(win32::utf8_to_wide(" (" + sp.url + ")"), theme.muted_text,
                           theme.code_font_px - 1, false, false, theme.response_font_name);
        }
        break;
      case core::InlineStyle::Citation:
        append_formatted(wtext, theme.accent, size, true, false, theme.response_font_name);
        break;
      case core::InlineStyle::Plain:
        append_formatted(
            wtext, blk.kind == core::BlockKind::BlockQuote ? theme.muted_text : theme.foreground,
            size, is_heading, blk.kind == core::BlockKind::BlockQuote, theme.response_font_name);
        break;
      }
    }

    append_formatted(L"\r\n", theme.foreground, size, false, false, theme.response_font_name);
  }

  // Keep scrolled near the bottom while streaming.
  SendMessageW(hwnd_, WM_VSCROLL, SB_BOTTOM, 0);
  SendMessageW(hwnd_, WM_SETREDRAW, TRUE, 0);
  InvalidateRect(hwnd_, nullptr, TRUE);
}

void RichMarkdownView::handle_notify_link(NMHDR* nmhdr) {
  if (!nmhdr || nmhdr->hwndFrom != hwnd_ || nmhdr->code != EN_LINK)
    return;
  const auto* link = reinterpret_cast<ENLINK*>(nmhdr);
  if (link->msg != WM_LBUTTONUP)
    return;

  TEXTRANGEW tr{};
  tr.chrg = link->chrg;
  const LONG len = tr.chrg.cpMax - tr.chrg.cpMin;
  if (len <= 0 || len > 2048)
    return;
  std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
  tr.lpstrText = buf.data();
  SendMessageW(hwnd_, EM_GETTEXTRANGE, 0, reinterpret_cast<LPARAM>(&tr));
  if (buf.starts_with(L"http://") || buf.starts_with(L"https://")) {
    ShellExecuteW(nullptr, L"open", buf.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  }
}

} // namespace snippet::ui
