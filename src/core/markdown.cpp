#include "core/markdown.hpp"

#include "core/utf8.hpp"

#include <cctype>
#include <charconv>

namespace templlm::core {
namespace {

std::string find_source_url(const std::vector<Source>& sources, std::size_t id) {
  for (const auto& s : sources) {
    if (s.id == id)
      return s.url;
  }
  return {};
}

bool is_horizontal_rule(std::string_view trimmed) {
  if (trimmed.size() < 3)
    return false;
  char marker = '\0';
  int count = 0;
  for (char c : trimmed) {
    if (c == ' ' || c == '\t')
      continue;
    if (c != '-' && c != '*' && c != '_')
      return false;
    if (marker == '\0')
      marker = c;
    else if (c != marker)
      return false;
    ++count;
  }
  return count >= 3;
}

bool parse_ordered_list_prefix(std::string_view trimmed, std::string& marker_out,
                               std::string_view& rest_out) {
  std::size_t i = 0;
  while (i < trimmed.size() && std::isdigit(static_cast<unsigned char>(trimmed[i])) && i < 6) {
    ++i;
  }
  if (i == 0 || i + 1 >= trimmed.size())
    return false;
  if ((trimmed[i] != '.' && trimmed[i] != ')') || trimmed[i + 1] != ' ')
    return false;
  marker_out = std::string(trimmed.substr(0, i + 1));
  rest_out = utf8::trim_ascii(trimmed.substr(i + 2));
  return true;
}

std::size_t find_closing_inline_dollar(std::string_view line, std::size_t open_pos) {
  // Opening '$' must not be followed by space or another '$'
  if (open_pos + 1 >= line.size() || line[open_pos + 1] == ' ' || line[open_pos + 1] == '\t' ||
      line[open_pos + 1] == '$') {
    return std::string_view::npos;
  }
  for (std::size_t j = open_pos + 1; j < line.size(); ++j) {
    if (line[j] == '\\' && j + 1 < line.size()) {
      ++j;
      continue;
    }
    if (line[j] == '$') {
      // Closing '$' must not be preceded by whitespace and must not be followed by an ASCII digit
      if (line[j - 1] == ' ' || line[j - 1] == '\t') {
        return std::string_view::npos;
      }
      if (j + 1 < line.size() && std::isdigit(static_cast<unsigned char>(line[j + 1]))) {
        return std::string_view::npos;
      }
      return j;
    }
  }
  return std::string_view::npos;
}

void append_bold_inner(std::string_view inner, std::vector<InlineSpan>& spans) {
  std::size_t p = 0;
  std::string buf;
  auto flush = [&]() {
    if (!buf.empty()) {
      spans.push_back(InlineSpan{InlineStyle::Bold, std::move(buf), {}});
      buf.clear();
    }
  };
  while (p < inner.size()) {
    if (inner[p] == '`') {
      const std::size_t end = inner.find('`', p + 1);
      if (end != std::string_view::npos && end > p + 1) {
        flush();
        spans.push_back(
            InlineSpan{InlineStyle::BoldCode, std::string(inner.substr(p + 1, end - p - 1)), {}});
        p = end + 1;
        continue;
      }
    }
    if (inner[p] == '$') {
      const std::size_t end = find_closing_inline_dollar(inner, p);
      if (end != std::string_view::npos && end > p + 1) {
        flush();
        spans.push_back(
            InlineSpan{InlineStyle::InlineMath, std::string(inner.substr(p + 1, end - p - 1)), {}});
        p = end + 1;
        continue;
      }
    }
    buf.push_back(inner[p++]);
  }
  flush();
}

std::vector<InlineSpan> parse_inline(std::string_view line, const std::vector<Source>& sources) {
  std::vector<InlineSpan> spans;
  std::string plain;

  auto flush_plain = [&]() {
    if (!plain.empty()) {
      spans.push_back(InlineSpan{InlineStyle::Plain, std::move(plain), {}});
      plain.clear();
    }
  };

  std::size_t i = 0;
  while (i < line.size()) {
    // Inline LaTeX: \(...\)
    if (line[i] == '\\' && i + 1 < line.size() && line[i + 1] == '(') {
      const std::size_t end = line.find("\\)", i + 2);
      if (end != std::string_view::npos && end > i + 2) {
        flush_plain();
        spans.push_back(InlineSpan{InlineStyle::InlineMath,
                                   std::string(utf8::trim_ascii(line.substr(i + 2, end - i - 2))),
                                   {}});
        i = end + 2;
        continue;
      }
    }

    // Escaped markdown punctuation (\$, \*, \`)
    if (line[i] == '\\' && i + 1 < line.size() &&
        (line[i + 1] == '$' || line[i + 1] == '*' || line[i + 1] == '`')) {
      plain.push_back(line[i + 1]);
      i += 2;
      continue;
    }

    // Inline code: `...`
    if (line[i] == '`') {
      const std::size_t end = line.find('`', i + 1);
      if (end != std::string_view::npos) {
        flush_plain();
        spans.push_back(
            InlineSpan{InlineStyle::Code, std::string(line.substr(i + 1, end - i - 1)), {}});
        i = end + 1;
        continue;
      }
    }

    // Inline math: $$...$$ embedded inside a line, or $...$
    if (line[i] == '$') {
      if (i + 1 < line.size() && line[i + 1] == '$') {
        const std::size_t end = line.find("$$", i + 2);
        if (end != std::string_view::npos && end > i + 2) {
          flush_plain();
          spans.push_back(InlineSpan{
              InlineStyle::InlineMath,
              std::string(utf8::trim_ascii(line.substr(i + 2, end - i - 2))),
              {},
          });
          i = end + 2;
          continue;
        }
      } else {
        const std::size_t end = find_closing_inline_dollar(line, i);
        if (end != std::string_view::npos && end > i + 1) {
          flush_plain();
          spans.push_back(InlineSpan{
              InlineStyle::InlineMath, std::string(line.substr(i + 1, end - i - 1)), {}});
          i = end + 1;
          continue;
        }
      }
    }

    // Bold + Italic: ***...***
    if (i + 2 < line.size() && line[i] == '*' && line[i + 1] == '*' && line[i + 2] == '*') {
      const std::size_t end = line.find("***", i + 3);
      if (end != std::string_view::npos && end > i + 3) {
        flush_plain();
        spans.push_back(
            InlineSpan{InlineStyle::BoldItalic, std::string(line.substr(i + 3, end - i - 3)), {}});
        i = end + 3;
        continue;
      }
    }

    // Bold: **...** (also resolves nested `code` pills cleanly without literal backticks)
    if (i + 1 < line.size() && line[i] == '*' && line[i + 1] == '*') {
      const std::size_t end = line.find("**", i + 2);
      if (end != std::string_view::npos && end > i + 2) {
        flush_plain();
        append_bold_inner(line.substr(i + 2, end - i - 2), spans);
        i = end + 2;
        continue;
      }
    }

    // Italic: *...*
    if (line[i] == '*' && (i + 1 < line.size() && line[i + 1] != ' ')) {
      const std::size_t end = line.find('*', i + 1);
      if (end != std::string_view::npos && end > i + 1) {
        flush_plain();
        const std::string_view inner = line.substr(i + 1, end - i - 1);
        if (inner.size() >= 3 && inner.front() == '`' && inner.back() == '`') {
          spans.push_back(
              InlineSpan{InlineStyle::Code, std::string(inner.substr(1, inner.size() - 2)), {}});
        } else {
          spans.push_back(InlineSpan{InlineStyle::Italic, std::string(inner), {}});
        }
        i = end + 1;
        continue;
      }
    }

    // Image destinations can contain nested parentheses or a path enclosed in angle brackets.
    if (line.substr(i).starts_with("![")) {
      const auto label_end = line.find("](", i + 2);
      if (label_end != line.npos) {
        const auto start = label_end + 2;
        std::size_t end = start;
        int depth = 1;
        for (; end < line.size(); ++end) {
          if (line[end] == '(')
            ++depth;
          if (line[end] == ')' && --depth == 0)
            break;
        }
        if (end < line.size()) {
          auto url = utf8::trim_ascii(line.substr(start, end - start));
          if (url.size() >= 2 && url.front() == '<' && url.back() == '>')
            url = url.substr(1, url.size() - 2);
          flush_plain();
          spans.push_back({InlineStyle::Image, std::string(line.substr(i + 2, label_end - i - 2)),
                           std::string(url)});
          i = end + 1;
          continue;
        }
      }
    }
    // Link [text](url) or citation [1].
    if (line[i] == '[') {
      const std::size_t close_br = line.find(']', i + 1);
      if (close_br != std::string_view::npos) {
        const std::string_view inside = line.substr(i + 1, close_br - i - 1);
        if (close_br + 1 < line.size() && line[close_br + 1] == '(') {
          const std::size_t close_paren = line.find(')', close_br + 2);
          if (close_paren != std::string_view::npos) {
            const std::string_view url = line.substr(close_br + 2, close_paren - close_br - 2);
            flush_plain();
            spans.push_back(InlineSpan{InlineStyle::Link, std::string(inside), std::string(url)});
            i = close_paren + 1;
            continue;
          }
        }
        bool all_digits = !inside.empty();
        for (char c : inside) {
          if (!std::isdigit(static_cast<unsigned char>(c))) {
            all_digits = false;
            break;
          }
        }
        if (all_digits) {
          std::size_t cid = 0;
          const auto [ptr, ec] = std::from_chars(inside.data(), inside.data() + inside.size(), cid);
          if (ec == std::errc{} && ptr == inside.data() + inside.size() && cid > 0) {
            const std::string url = find_source_url(sources, cid);
            if (!url.empty() || sources.empty()) {
              flush_plain();
              spans.push_back(
                  InlineSpan{InlineStyle::Citation, "[" + std::string(inside) + "]", url});
              i = close_br + 1;
              continue;
            }
          }
        }
      }
    }

    plain.push_back(line[i]);
    ++i;
  }

  flush_plain();
  return spans;
}

std::vector<std::string> table_cells(std::string_view line) {
  line = utf8::trim_ascii(line);
  std::vector<std::string> cells;
  if (line.empty())
    return cells;
  if (line.front() == '|')
    line.remove_prefix(1);
  std::string cell;
  for (std::size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '\\' && i + 1 < line.size() && line[i + 1] == '|') {
      cell += '|';
      ++i;
    } else if (line[i] == '|') {
      cells.emplace_back(utf8::trim_ascii(cell));
      cell.clear();
    } else {
      cell += line[i];
    }
  }
  if (!cell.empty())
    cells.emplace_back(utf8::trim_ascii(cell));
  return cells;
}

bool read_table(std::string_view header, std::string_view rest, const std::vector<Source>& sources,
                MarkdownBlock& block, std::size_t& consumed) {
  auto next_line = [&]() {
    const auto end = rest.find('\n');
    const auto line = rest.substr(0, end);
    rest.remove_prefix(end == rest.npos ? rest.size() : end + 1);
    return line;
  };
  const auto initial = rest.size();
  const auto divider = next_line();
  if (divider.find('|') == divider.npos || divider.find('-') == divider.npos)
    return false;
  const auto labels = table_cells(header);
  const auto markers = table_cells(divider);
  if (labels.empty() || labels.size() != markers.size())
    return false;
  for (std::string_view marker : markers) {
    const bool left = marker.starts_with(':');
    const bool right = marker.ends_with(':');
    if (left)
      marker.remove_prefix(1);
    if (right && !marker.empty())
      marker.remove_suffix(1);
    if (marker.empty() || marker.find_first_not_of('-') != marker.npos)
      return false;
    block.alignment.push_back(!right ? TableAlign::Left
                              : left ? TableAlign::Center
                                     : TableAlign::Right);
  }
  block.kind = BlockKind::Table;
  auto add_row = [&](const std::vector<std::string>& cells) {
    auto& row = block.rows.emplace_back();
    for (const auto& cell : cells) {
      if (row.size() == labels.size())
        break;
      row.push_back(parse_inline(cell, sources));
    }
    consumed = initial - rest.size();
  };
  add_row(labels);
  while (!rest.empty()) {
    const auto line = next_line();
    if (line.find('|') == line.npos || utf8::trim_ascii(line).starts_with("```"))
      break;
    add_row(table_cells(line));
  }
  return true;
}

} // namespace

MarkdownDocument parse_markdown(std::string_view input, const std::vector<Source>& sources) {
  const std::string normalized = utf8::normalize_lf(input);
  MarkdownDocument doc;

  bool in_code = false;
  std::string code_lang;
  std::string code_buf;

  enum class MathFence { None, Dollar, Bracket };
  MathFence in_math = MathFence::None;
  std::string math_buf;

  auto flush_math_block = [&]() {
    const std::string_view body = utf8::trim_ascii(math_buf);
    if (!body.empty()) {
      MarkdownBlock blk;
      blk.kind = BlockKind::MathBlock;
      blk.raw_math = std::string(body);
      doc.blocks.push_back(std::move(blk));
    }
    in_math = MathFence::None;
    math_buf.clear();
  };

  std::size_t pos = 0;
  while (pos <= normalized.size()) {
    const std::size_t nl = normalized.find('\n', pos);
    const std::string_view line = (nl == std::string_view::npos)
                                      ? std::string_view(normalized).substr(pos)
                                      : std::string_view(normalized).substr(pos, nl - pos);

    const std::string_view trimmed = utf8::trim_ascii(line);

    if (in_math != MathFence::None) {
      const std::string_view close_tok = (in_math == MathFence::Dollar) ? "$$" : "\\]";
      if (trimmed == close_tok) {
        flush_math_block();
      } else if (trimmed.ends_with(close_tok)) {
        const std::string_view prefix =
            utf8::trim_ascii(trimmed.substr(0, trimmed.size() - close_tok.size()));
        if (!prefix.empty()) {
          if (!math_buf.empty())
            math_buf.push_back('\n');
          math_buf.append(prefix);
        }
        flush_math_block();
      } else {
        if (!math_buf.empty())
          math_buf.push_back('\n');
        math_buf.append(line);
      }
    } else if (trimmed.starts_with("```")) {
      if (!in_code) {
        in_code = true;
        code_lang = std::string(utf8::trim_ascii(trimmed.substr(3)));
        code_buf.clear();
      } else {
        MarkdownBlock blk;
        blk.kind = BlockKind::CodeBlock;
        blk.language = code_lang;
        blk.raw_code = code_buf;
        doc.blocks.push_back(std::move(blk));
        in_code = false;
        code_lang.clear();
        code_buf.clear();
      }
    } else if (in_code) {
      if (!code_buf.empty())
        code_buf.push_back('\n');
      code_buf.append(line);
    } else if (trimmed.starts_with("$$")) {
      if (trimmed.size() > 4 && trimmed.ends_with("$$")) {
        const std::string_view inner = utf8::trim_ascii(trimmed.substr(2, trimmed.size() - 4));
        if (!inner.empty()) {
          MarkdownBlock blk;
          blk.kind = BlockKind::MathBlock;
          blk.raw_math = std::string(inner);
          doc.blocks.push_back(std::move(blk));
        }
      } else {
        in_math = MathFence::Dollar;
        math_buf = std::string(utf8::trim_ascii(trimmed.substr(2)));
      }
    } else if (trimmed.starts_with("\\[")) {
      if (trimmed.size() > 4 && trimmed.ends_with("\\]")) {
        const std::string_view inner = utf8::trim_ascii(trimmed.substr(2, trimmed.size() - 4));
        if (!inner.empty()) {
          MarkdownBlock blk;
          blk.kind = BlockKind::MathBlock;
          blk.raw_math = std::string(inner);
          doc.blocks.push_back(std::move(blk));
        }
      } else {
        in_math = MathFence::Bracket;
        math_buf = std::string(utf8::trim_ascii(trimmed.substr(2)));
      }
    } else if (!trimmed.empty()) {
      if (nl != normalized.npos && trimmed.find('|') != trimmed.npos) {
        MarkdownBlock table;
        std::size_t consumed = 0;
        if (read_table(trimmed, std::string_view(normalized).substr(nl + 1), sources, table,
                       consumed)) {
          doc.blocks.push_back(std::move(table));
          pos = nl + 1 + consumed;
          continue;
        }
      }
      // Heading (#..######).
      std::size_t hashes = 0;
      while (hashes < trimmed.size() && trimmed[hashes] == '#' && hashes < 6) {
        ++hashes;
      }
      std::string ord_marker;
      std::string_view ord_rest;
      if (hashes > 0 && hashes < trimmed.size() && trimmed[hashes] == ' ') {
        MarkdownBlock blk;
        blk.kind = BlockKind::Heading;
        blk.heading_level = static_cast<int>(hashes);
        blk.spans = parse_inline(utf8::trim_ascii(trimmed.substr(hashes + 1)), sources);
        doc.blocks.push_back(std::move(blk));
      } else if (is_horizontal_rule(trimmed)) {
        MarkdownBlock blk;
        blk.kind = BlockKind::HorizontalRule;
        doc.blocks.push_back(std::move(blk));
      } else if (trimmed.starts_with("> ")) {
        MarkdownBlock blk;
        blk.kind = BlockKind::BlockQuote;
        blk.spans = parse_inline(trimmed.substr(2), sources);
        doc.blocks.push_back(std::move(blk));
      } else if (trimmed.starts_with("- ") || trimmed.starts_with("* ")) {
        MarkdownBlock blk;
        blk.kind = BlockKind::ListItem;
        blk.spans = parse_inline(trimmed.substr(2), sources);
        doc.blocks.push_back(std::move(blk));
      } else if (parse_ordered_list_prefix(trimmed, ord_marker, ord_rest)) {
        MarkdownBlock blk;
        blk.kind = BlockKind::OrderedListItem;
        blk.list_marker = std::move(ord_marker);
        blk.spans = parse_inline(ord_rest, sources);
        doc.blocks.push_back(std::move(blk));
      } else {
        MarkdownBlock blk;
        blk.kind = BlockKind::Paragraph;
        blk.spans = parse_inline(trimmed, sources);
        doc.blocks.push_back(std::move(blk));
      }
    }

    if (nl == std::string_view::npos)
      break;
    pos = nl + 1;
  }

  // Handle streaming unclosed code or math blocks gracefully.
  if (in_code) {
    MarkdownBlock blk;
    blk.kind = BlockKind::CodeBlock;
    blk.language = code_lang;
    blk.raw_code = code_buf;
    doc.blocks.push_back(std::move(blk));
  }
  if (in_math != MathFence::None) {
    flush_math_block();
  }

  return doc;
}

std::string format_reply_for_copy(std::string_view markdown, const std::vector<Source>& sources) {
  std::string out(markdown);
  if (!sources.empty()) {
    out.append("\n\nSources:\n");
    for (const auto& s : sources) {
      out.append("[" + std::to_string(s.id) + "] " + s.title + " — " + s.url + "\n");
    }
    while (!out.empty() && out.back() == '\n')
      out.pop_back();
  }
  return out;
}

} // namespace templlm::core
