#pragma once

#include "core/conversation.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace templlm::core {

enum class InlineStyle {
  Plain,
  Bold,
  Italic,
  BoldItalic,
  Code,
  BoldCode,
  Link,
  Image,
  Citation,
  InlineMath,
};

struct InlineSpan {
  InlineStyle style = InlineStyle::Plain;
  std::string text;
  std::string url; // populated for Link and resolved Citation
};

enum class BlockKind {
  Paragraph,
  Heading,
  CodeBlock,
  MathBlock,
  ListItem,
  OrderedListItem,
  BlockQuote,
  HorizontalRule,
  Table,
};

enum class TableAlign { Left, Center, Right };
using TableRow = std::vector<std::vector<InlineSpan>>;

struct MarkdownBlock {
  BlockKind kind = BlockKind::Paragraph;
  int heading_level = 0;   // 1..6 when kind == Heading
  std::string language;    // when kind == CodeBlock
  std::string raw_code;    // when kind == CodeBlock
  std::string raw_math;    // when kind == MathBlock
  std::string list_marker; // e.g. "1." when kind == OrderedListItem
  std::vector<InlineSpan> spans;
  std::vector<TableAlign> alignment;
  std::vector<TableRow> rows; // First row is the header.
};

struct MarkdownDocument {
  std::vector<MarkdownBlock> blocks;
};

[[nodiscard]] MarkdownDocument parse_markdown(std::string_view input,
                                              const std::vector<Source>& sources = {});

// Formats response text for clipboard copy, appending source URLs when present.
[[nodiscard]] std::string format_reply_for_copy(std::string_view markdown,
                                                const std::vector<Source>& sources = {});

} // namespace templlm::core
