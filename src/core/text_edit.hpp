#pragma once

#include <cstddef>
#include <string_view>

namespace snippet::core {

struct DeleteRange {
  std::size_t start = 0;
  std::size_t end = 0;

  bool operator==(const DeleteRange& other) const = default;
};

// Computes the UTF-16 code-unit range [start, end) to remove on Ctrl+Backspace.
// Supports English, Vietnamese Unicode diacritics, punctuation runs, and CRLF line breaks.
[[nodiscard]] DeleteRange compute_ctrl_backspace_range(std::u16string_view text,
                                                       std::size_t sel_start, std::size_t sel_end);

} // namespace snippet::core
