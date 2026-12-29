#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace templlm::core::utf8 {

// Returns true if bytes form strictly valid UTF-8 (rejects surrogates and overlongs).
[[nodiscard]] bool is_valid(std::string_view input);

// Decodes one UTF-8 code point starting at index and advances index.
// Returns std::nullopt if malformed.
[[nodiscard]] std::optional<char32_t> next_codepoint(std::string_view input, std::size_t& index);

// Encodes a Unicode scalar value to UTF-8 (returns empty string if invalid).
[[nodiscard]] std::string encode_codepoint(char32_t cp);

// Returns true if index is a valid UTF-8 character boundary in input.
[[nodiscard]] bool is_char_boundary(std::string_view input, std::size_t index);

// Truncates input to at most max_bytes on a UTF-8 code point boundary.
[[nodiscard]] std::string bounded(std::string_view input, std::size_t max_bytes);

// Counts Unicode scalar values in valid UTF-8 (falls back to byte count on invalid bytes).
[[nodiscard]] std::size_t codepoint_count(std::string_view input);

// Strips leading UTF-8 BOM (EF BB BF) if present.
[[nodiscard]] std::string_view strip_bom(std::string_view input);

// Returns true for Unicode/ASCII control characters (C0, DEL, C1).
[[nodiscard]] bool is_control(char32_t cp);

// Returns true for ASCII whitespace (' ', '\t', '\r', '\n', '\v', '\f').
[[nodiscard]] bool is_ascii_whitespace(char ch);

// Trims leading and trailing ASCII whitespace.
[[nodiscard]] std::string_view trim_ascii(std::string_view input);

// Converts ASCII letters to lowercase.
[[nodiscard]] std::string to_ascii_lower(std::string_view input);

// Normalizes CRLF and CR line endings to LF.
[[nodiscard]] std::string normalize_lf(std::string_view input);

// Counts lines matching Rust's str::split_inclusive('\n').count().
[[nodiscard]] std::size_t count_lines_inclusive(std::string_view input);

} // namespace templlm::core::utf8
