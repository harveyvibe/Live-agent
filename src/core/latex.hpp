#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace snippet::core {

enum class MathNodeKind {
  Text,
  Row,
  Frac,
  Sqrt,
  Script,
  BigOp,
  Accent,
  Delimited,
  Matrix,
  Space,
};

enum class MathStyle {
  Normal,
  Italic,
  Bold,
  Monospace,
};

struct MathNode {
  MathNodeKind kind = MathNodeKind::Row;
  MathStyle style = MathStyle::Normal;
  // For Text: rendered UTF-8 symbol/text.
  // For BigOp: operator glyph (e.g. "∑", "∫", "lim").
  // For Accent: accent kind ("hat", "bar", "vec", "tilde", "dot", "ddot", "underline").
  // For Delimited / Matrix: left_delim & right_delim (e.g. "(", ")", "[", "]", "{", "}", "|", "").
  std::string text;
  std::string left_delim;
  std::string right_delim;
  // For Space: width in em units.
  double space_em = 0.0;
  // For Matrix: rows of cells.
  std::size_t matrix_cols = 0;
  // Children:
  // - Row: sequence of items
  // - Frac: [0]=numerator, [1]=denominator
  // - Sqrt: [0]=radicand, optional [1]=index
  // - Script: [0]=base, [1]=sub (may be empty Row), [2]=sup (may be empty Row)
  // - BigOp: [0]=lower limit (may be empty Row), [1]=upper limit (may be empty Row)
  // - Accent: [0]=target
  // - Delimited: [0]=inner
  // - Matrix: flattened row-major cells (size == rows * matrix_cols)
  std::vector<MathNode> children;
};

// Parses a LaTeX math expression (without surrounding $ / $$ / \[ \]) into a MathNode AST.
// Safe on malformed or partially streamed LaTeX.
[[nodiscard]] MathNode parse_latex(std::string_view input);

// Produces a clean, readable Unicode plain-text representation of a MathNode AST
// (used for clipboard copy and fallback accessibility).
[[nodiscard]] std::string math_to_plain_text(const MathNode& node);

// Convenience: parses LaTeX and returns its clean Unicode plain-text projection.
[[nodiscard]] std::string latex_to_plain_text(std::string_view latex);

} // namespace snippet::core
