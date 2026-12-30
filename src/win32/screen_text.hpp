#pragma once

#include "win32/win_utils.hpp"

#include <string>

namespace templlm::win32 {

// The text of the window the user is looking at: the one under the mouse pointer, or the topmost
// one when the pointer rests on LiveAgent itself.
struct ScreenText {
  std::string window; // title; may be empty
  std::string text;   // one screen line per line; empty when nothing could be read
  // What the window itself says, without words that are only drawn, such as those in a picture.
  std::string accessible;
  bool text_is_accessible = false; // otherwise `text` was read from the pixels, pictures included
};

// Asks the window itself first, which is exact in every language, and falls back to Windows OCR.
// Takes up to a few seconds in the worst case. Must not run on a UI thread.
[[nodiscard]] ScreenText read_screen_text();
[[nodiscard]] ScreenText read_window_text(HWND window);

} // namespace templlm::win32
