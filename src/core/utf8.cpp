#include "core/utf8.hpp"

#include <algorithm>
#include <cctype>

namespace snippet::core::utf8 {

std::optional<char32_t> next_codepoint(std::string_view input, std::size_t& index) {
  if (index >= input.size()) {
    return std::nullopt;
  }
  const auto b0 = static_cast<unsigned char>(input[index]);
  if (b0 < 0x80) {
    ++index;
    return static_cast<char32_t>(b0);
  }
  if ((b0 & 0xE0) == 0xC0) {
    if (index + 1 >= input.size())
      return std::nullopt;
    const auto b1 = static_cast<unsigned char>(input[index + 1]);
    if ((b1 & 0xC0) != 0x80)
      return std::nullopt;
    const char32_t cp = ((b0 & 0x1F) << 6) | (b1 & 0x3F);
    if (cp < 0x80)
      return std::nullopt;
    index += 2;
    return cp;
  }
  if ((b0 & 0xF0) == 0xE0) {
    if (index + 2 >= input.size())
      return std::nullopt;
    const auto b1 = static_cast<unsigned char>(input[index + 1]);
    const auto b2 = static_cast<unsigned char>(input[index + 2]);
    if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80)
      return std::nullopt;
    const char32_t cp = ((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F);
    if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))
      return std::nullopt;
    index += 3;
    return cp;
  }
  if ((b0 & 0xF8) == 0xF0) {
    if (index + 3 >= input.size())
      return std::nullopt;
    const auto b1 = static_cast<unsigned char>(input[index + 1]);
    const auto b2 = static_cast<unsigned char>(input[index + 2]);
    const auto b3 = static_cast<unsigned char>(input[index + 3]);
    if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80)
      return std::nullopt;
    const char32_t cp =
        ((b0 & 0x07) << 18) | ((b1 & 0x3F) << 12) | ((b2 & 0x3F) << 6) | (b3 & 0x3F);
    if (cp < 0x10000 || cp > 0x10FFFF)
      return std::nullopt;
    index += 4;
    return cp;
  }
  return std::nullopt;
}

bool is_valid(std::string_view input) {
  std::size_t idx = 0;
  while (idx < input.size()) {
    if (!next_codepoint(input, idx).has_value()) {
      return false;
    }
  }
  return true;
}

std::string encode_codepoint(char32_t cp) {
  std::string out;
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    if (cp >= 0xD800 && cp <= 0xDFFF)
      return {};
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
  return out;
}

bool is_char_boundary(std::string_view input, std::size_t index) {
  if (index == 0 || index == input.size())
    return true;
  if (index > input.size())
    return false;
  const auto byte = static_cast<unsigned char>(input[index]);
  return (byte & 0xC0) != 0x80;
}

std::string bounded(std::string_view input, std::size_t max_bytes) {
  std::size_t end = std::min(input.size(), max_bytes);
  while (end > 0 && !is_char_boundary(input, end)) {
    --end;
  }
  return std::string(input.substr(0, end));
}

std::size_t codepoint_count(std::string_view input) {
  std::size_t count = 0;
  std::size_t idx = 0;
  while (idx < input.size()) {
    if (!next_codepoint(input, idx).has_value()) {
      ++idx;
    }
    ++count;
  }
  return count;
}

std::string_view strip_bom(std::string_view input) {
  if (input.size() >= 3 && static_cast<unsigned char>(input[0]) == 0xEF &&
      static_cast<unsigned char>(input[1]) == 0xBB &&
      static_cast<unsigned char>(input[2]) == 0xBF) {
    return input.substr(3);
  }
  return input;
}

bool is_control(char32_t cp) {
  return cp <= 0x1F || (cp >= 0x7F && cp <= 0x9F);
}

bool is_ascii_whitespace(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
}

std::string_view trim_ascii(std::string_view input) {
  std::size_t start = 0;
  while (start < input.size() && is_ascii_whitespace(input[start])) {
    ++start;
  }
  std::size_t end = input.size();
  while (end > start && is_ascii_whitespace(input[end - 1])) {
    --end;
  }
  return input.substr(start, end - start);
}

std::string to_ascii_lower(std::string_view input) {
  std::string out(input);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

std::string normalize_lf(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (std::size_t i = 0; i < input.size(); ++i) {
    if (input[i] == '\r') {
      if (i + 1 < input.size() && input[i + 1] == '\n') {
        ++i;
      }
      out.push_back('\n');
    } else {
      out.push_back(input[i]);
    }
  }
  return out;
}

std::size_t count_lines_inclusive(std::string_view input) {
  if (input.empty())
    return 0;
  std::size_t lines = 0;
  for (char c : input) {
    if (c == '\n')
      ++lines;
  }
  if (input.back() != '\n')
    ++lines;
  return lines;
}

} // namespace snippet::core::utf8
