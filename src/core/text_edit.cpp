#include "core/text_edit.hpp"

#include <algorithm>

namespace templlm::core {
namespace {

enum class CharClass { Newline, Space, Word, Punct };

bool is_word_code_unit(char16_t ch) {
  // ASCII alphanumeric + underscore
  if ((ch >= u'a' && ch <= u'z') || (ch >= u'A' && ch <= u'Z') || (ch >= u'0' && ch <= u'9') ||
      ch == u'_') {
    return true;
  }
  // Latin-1 Supplement letters (excluding × 0x00D7 and ÷ 0x00F7)
  if (ch >= 0x00C0 && ch <= 0x00FF && ch != 0x00D7 && ch != 0x00F7) {
    return true;
  }
  // Latin Extended-A, Extended-B, IPA, Combining Diacritical Marks (Vietnamese & European)
  if (ch >= 0x0100 && ch <= 0x036F) {
    return true;
  }
  // Greek, Cyrillic, Armenian, Hebrew, Arabic, Devanagari, Thai, etc.
  if (ch >= 0x0370 && ch <= 0x1DFF) {
    return true;
  }
  // Latin Extended Additional (Vietnamese precomposed vowels: 0x1E00..0x1EFF)
  if (ch >= 0x1E00 && ch <= 0x1EFF) {
    return true;
  }
  // CJK, Hiragana, Katakana, Hangul
  if ((ch >= 0x3040 && ch <= 0x30FF) || (ch >= 0x3400 && ch <= 0x9FFF) ||
      (ch >= 0xAC00 && ch <= 0xD7AF)) {
    return true;
  }
  // Surrogate pairs (supplementary planes: emoji / rare scripts)
  if (ch >= 0xD800 && ch <= 0xDFFF) {
    return true;
  }
  return false;
}

CharClass classify(char16_t ch) {
  if (ch == u'\r' || ch == u'\n')
    return CharClass::Newline;
  if (ch == u' ' || ch == u'\t' || ch == 0x00A0 || ch == 0x3000)
    return CharClass::Space;
  if (is_word_code_unit(ch))
    return CharClass::Word;
  return CharClass::Punct;
}

} // namespace

DeleteRange compute_ctrl_backspace_range(std::u16string_view text, std::size_t sel_start,
                                         std::size_t sel_end) {
  const std::size_t n = text.size();
  const std::size_t a = std::min(sel_start, n);
  const std::size_t b = std::min(sel_end, n);
  if (a != b) {
    return DeleteRange{std::min(a, b), std::max(a, b)};
  }
  if (a == 0) {
    return DeleteRange{0, 0};
  }

  std::size_t pos = a;

  // If directly after a newline (\r\n or \n or \r), delete just that line break.
  if (text[pos - 1] == u'\n') {
    --pos;
    if (pos > 0 && text[pos - 1] == u'\r') {
      --pos;
    }
    return DeleteRange{pos, a};
  }
  if (text[pos - 1] == u'\r') {
    return DeleteRange{pos - 1, a};
  }

  // Skip any horizontal spaces right before the cursor (same line).
  while (pos > 0 && classify(text[pos - 1]) == CharClass::Space) {
    --pos;
  }
  if (pos == 0 || classify(text[pos - 1]) == CharClass::Newline) {
    return DeleteRange{pos, a};
  }

  // Delete the contiguous run of the same class (Word or Punct) right before those spaces.
  const CharClass target_cls = classify(text[pos - 1]);
  while (pos > 0 && classify(text[pos - 1]) == target_cls) {
    --pos;
  }
  return DeleteRange{pos, a};
}

} // namespace templlm::core
