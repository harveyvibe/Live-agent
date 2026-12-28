#pragma once

#include "core/result.hpp"

#include "win32/selection_capture.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace snippet::win32 {

// Pure validation helpers exposed for unit testing.
[[nodiscard]] core::Result<void> validate_replacement_text(std::string_view utf8);
[[nodiscard]] std::string to_windows_crlf(std::string_view utf8);

// Remembers a one-use replacement authorization tied to window, control focus ID, and exact text.
[[nodiscard]] std::optional<std::uint64_t>
remember_replacement_target(const CaptureTarget& target, const CapturedSelection& selection);

// Clears any active one-use replacement token.
void clear_replacement_target();

// Consumes token id, re-verifies source window/control/text/editability, and inserts replacement.
[[nodiscard]] core::Result<void> replace_selection(std::uint64_t id, std::string_view utf8_text);

} // namespace snippet::win32
