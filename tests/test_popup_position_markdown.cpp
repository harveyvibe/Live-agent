#include "core/markdown.hpp"
#include "core/popup_position.hpp"
#include "core/timing.hpp"

#include <chrono>
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

using namespace templlm::core;

TEST_CASE("Markdown preserves inline images, adjacent text, links and code") {
  const auto doc =
      parse_markdown("See ![photo](https://example.org/a(2).png) [link](https://example.org)\n"
                     "![alt](<file:///C:/art folder/test.png>)\n`![code](file.png)`");
  REQUIRE(doc.blocks.size() == 3);
  CHECK(doc.blocks[0].spans.at(1).style == InlineStyle::Image);
  CHECK(doc.blocks[0].spans.at(1).text == "photo");
  CHECK(doc.blocks[0].spans.at(1).url == "https://example.org/a(2).png");
  CHECK(doc.blocks[0].spans.at(3).style == InlineStyle::Link);
  CHECK(doc.blocks[1].spans.at(0).url == "file:///C:/art folder/test.png");
  CHECK(doc.blocks[2].spans.at(0).style == InlineStyle::Code);
}

TEST_CASE("Markdown tables keep inline styles, alignment and following text") {
  const auto doc = parse_markdown("Name | Example | Value\r\n:---|:---:|---:\r\n"
                                  "| **A** | x\\|y | [one](https://example.com) |\n"
                                  "| B | | `2` |\nAfter");
  REQUIRE(doc.blocks.size() == 2);
  const auto& table = doc.blocks.front();
  REQUIRE(table.kind == BlockKind::Table);
  REQUIRE(table.rows.size() == 3);
  REQUIRE(table.alignment.size() == 3);
  CHECK(table.alignment[0] == TableAlign::Left);
  CHECK(table.alignment[1] == TableAlign::Center);
  CHECK(table.alignment[2] == TableAlign::Right);
  CHECK(table.rows.at(1).at(0).at(0).style == InlineStyle::Bold);
  CHECK(table.rows.at(1).at(1).at(0).text == "x|y");
  CHECK(table.rows.at(1).at(2).at(0).style == InlineStyle::Link);
  CHECK(table.rows.at(2).at(1).empty());
  CHECK(table.rows.at(2).at(2).at(0).style == InlineStyle::Code);
  CHECK(doc.blocks.back().spans.at(0).text == "After");
}

TEST_CASE("Markdown tables require a matching divider and respect code fences") {
  CHECK(parse_markdown("a | b\n--- | text").blocks.at(0).kind == BlockKind::Paragraph);
  CHECK(parse_markdown("a | b\n|---|").blocks.at(0).kind == BlockKind::Paragraph);
  CHECK(parse_markdown("```\na | b\n---|---\n```").blocks.at(0).kind == BlockKind::CodeBlock);
  CHECK(parse_markdown("a | b\n---|---\n|partial").blocks.at(0).rows.size() == 2);
}

namespace {

struct TempFileGuard {
  std::filesystem::path path;
  ~TempFileGuard() {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
};

} // namespace

TEST_CASE("compute_popup_position handles anchor, flip, clamp, DPI scale, cursor, and nullopt") {
  PopupPositionInput input;
  input.work_area = ScreenRect{0, 0, 1920, 1080};
  input.size = PopupSize{500, 400};
  input.scale_factor = 1.0;

  // Neither bounds nor cursor.
  CHECK(!compute_popup_position(input).has_value());

  // Below anchor.
  input.bounds = SelectionBounds{ScreenRect{100, 100, 80, 20}, ScreenRect{120, 100, 80, 20}};
  const auto below = compute_popup_position(input);
  REQUIRE(below.has_value());
  CHECK(below->x == 96);  // 120 - 24
  CHECK(below->y == 104); // (100 + 20) + 8 - 24

  // Flips above when overflowing bottom.
  input.bounds = SelectionBounds{ScreenRect{200, 900, 80, 20}, ScreenRect{200, 900, 80, 20}};
  const auto above = compute_popup_position(input);
  REQUIRE(above.has_value());
  CHECK(above->y == 516); // 900 - 8 - 400 + 24

  // Clamps to non-zero monitor work area.
  input.work_area = ScreenRect{1920, 100, 1000, 600};
  input.bounds = SelectionBounds{ScreenRect{3000, 200, 50, 20}, ScreenRect{3000, 200, 50, 20}};
  const auto clamped = compute_popup_position(input);
  REQUIRE(clamped.has_value());
  CHECK(clamped->x == 2420); // 1920 + 1000 - 500
  CHECK(clamped->y == 204);

  // DPI scaling 1.5x and 2.0x.
  input.work_area = ScreenRect{0, 0, 3840, 2160};
  input.bounds = SelectionBounds{ScreenRect{500, 500, 100, 40}, ScreenRect{500, 500, 100, 40}};
  input.scale_factor = 1.5;
  const auto scaled_15 = compute_popup_position(input);
  REQUIRE(scaled_15.has_value());
  CHECK(scaled_15->x == 464); // 500 - 36
  CHECK(scaled_15->y == 516); // 540 + 12 - 36

  input.scale_factor = 2.0;
  const auto scaled_20 = compute_popup_position(input);
  REQUIRE(scaled_20.has_value());
  CHECK(scaled_20->x == 452); // 500 - 48
  CHECK(scaled_20->y == 508); // 540 + 16 - 48

  // Cursor fallback.
  input.bounds.reset();
  input.cursor = ScreenPoint{300, 400};
  input.scale_factor = 1.0;
  const auto cursor_pos = compute_popup_position(input);
  REQUIRE(cursor_pos.has_value());
  CHECK(cursor_pos->x == 284); // 300 + 8 - 24
  CHECK(cursor_pos->y == 386); // 400 + 10 - 24
}

TEST_CASE("parse_markdown handles blocks, inline styles, unclosed fences, and citations") {
  const std::vector<Source> sources = {
      {1, "Spec", "https://example.com/spec", "Excerpt", std::nullopt}};
  const std::string md =
      "# Title\n"
      "Here is **bold**, *italic*, `code`, [Docs](https://example.com/docs), [1], and [99].\n"
      "```cpp\n"
      "int x = 1;\n"
      "```\n"
      "```python\n"
      "print(1)";

  const auto doc = parse_markdown(md, sources);
  REQUIRE(doc.blocks.size() == 4u);

  CHECK(doc.blocks[0].kind == BlockKind::Heading);
  CHECK(doc.blocks[0].heading_level == 1);
  REQUIRE(doc.blocks[0].spans.size() == 1u);
  CHECK(doc.blocks[0].spans[0].text == "Title");

  CHECK(doc.blocks[1].kind == BlockKind::Paragraph);
  bool saw_bold = false;
  bool saw_italic = false;
  bool saw_code = false;
  bool saw_link = false;
  bool saw_resolved_citation = false;
  bool saw_unknown_citation = false;
  for (const auto& sp : doc.blocks[1].spans) {
    if (sp.style == InlineStyle::Bold && sp.text == "bold")
      saw_bold = true;
    if (sp.style == InlineStyle::Italic && sp.text == "italic")
      saw_italic = true;
    if (sp.style == InlineStyle::Code && sp.text == "code")
      saw_code = true;
    if (sp.style == InlineStyle::Link && sp.text == "Docs" &&
        sp.url == "https://example.com/docs") {
      saw_link = true;
    }
    if (sp.style == InlineStyle::Citation && sp.text == "[1]" &&
        sp.url == "https://example.com/spec") {
      saw_resolved_citation = true;
    }
    if (sp.style == InlineStyle::Citation && sp.text == "[99]") {
      saw_unknown_citation = true;
    }
  }
  CHECK(saw_bold);
  CHECK(saw_italic);
  CHECK(saw_code);
  CHECK(saw_link);
  CHECK(saw_resolved_citation);
  CHECK(!saw_unknown_citation);

  CHECK(doc.blocks[2].kind == BlockKind::CodeBlock);
  CHECK(doc.blocks[2].language == "cpp");
  CHECK(doc.blocks[2].raw_code == "int x = 1;");

  // Unclosed streaming code block.
  CHECK(doc.blocks[3].kind == BlockKind::CodeBlock);
  CHECK(doc.blocks[3].language == "python");
  CHECK(doc.blocks[3].raw_code == "print(1)");
}

TEST_CASE("parse_markdown handles LaTeX inline/display math, bold inline code, and currency") {
  const std::string md = "- **`/boost`**: Deep reasoning, costs $5 and $10.\n"
                         "Inline math $E = mc^2$ and \\(\\alpha + \\beta\\).\n"
                         "$$\n"
                         "\\int_0^\\infty e^{-x^2}\\,dx = \\frac{\\sqrt{\\pi}}{2}\n"
                         "$$\n"
                         "\\[ a^2 + b^2 = c^2 \\]\n"
                         "1. Ordered item\n"
                         "---\n";

  const auto doc = parse_markdown(md);
  REQUIRE(doc.blocks.size() == 6u);

  // Bullet with bold inline code (no literal backticks) + currency preserved as plain text
  CHECK(doc.blocks[0].kind == BlockKind::ListItem);
  REQUIRE(!doc.blocks[0].spans.empty());
  CHECK(doc.blocks[0].spans[0].style == InlineStyle::BoldCode);
  CHECK(doc.blocks[0].spans[0].text == "/boost");
  bool saw_inline_math_in_currency = false;
  for (const auto& sp : doc.blocks[0].spans) {
    if (sp.style == InlineStyle::InlineMath)
      saw_inline_math_in_currency = true;
  }
  CHECK(!saw_inline_math_in_currency);

  // Inline $...$ and \(...\)
  CHECK(doc.blocks[1].kind == BlockKind::Paragraph);
  int inline_math_count = 0;
  for (const auto& sp : doc.blocks[1].spans) {
    if (sp.style == InlineStyle::InlineMath) {
      ++inline_math_count;
    }
  }
  CHECK(inline_math_count == 2);

  // Multi-line $$...$$ display math block
  CHECK(doc.blocks[2].kind == BlockKind::MathBlock);
  CHECK(doc.blocks[2].raw_math.find("\\frac{\\sqrt{\\pi}}{2}") != std::string::npos);

  // Single-line \[...\] display math block
  CHECK(doc.blocks[3].kind == BlockKind::MathBlock);
  CHECK(doc.blocks[3].raw_math == "a^2 + b^2 = c^2");

  // Ordered list item
  CHECK(doc.blocks[4].kind == BlockKind::OrderedListItem);
  CHECK(doc.blocks[4].list_marker == "1.");

  // Horizontal rule
  CHECK(doc.blocks[5].kind == BlockKind::HorizontalRule);
}

TEST_CASE("format_reply_for_copy appends Sources when present") {
  CHECK(format_reply_for_copy("Answer text") == "Answer text");

  const std::vector<Source> sources = {
      {1, "First", "https://example.com/1", "ex", std::nullopt},
      {2, "Second", "https://example.com/2", "ex", std::nullopt},
  };
  const std::string formatted = format_reply_for_copy("Answer text", sources);
  CHECK(formatted == "Answer text\n\nSources:\n"
                     "[1] First \xE2\x80\x94 https://example.com/1\n"
                     "[2] Second \xE2\x80\x94 https://example.com/2");
}

TEST_CASE("TimingTrace writes valid single-line JSONL with Ollama metrics and no private text") {
  const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
  TempFileGuard guard{std::filesystem::temp_directory_path() /
                      ("templlm_timing_test_" + std::to_string(unique) + ".jsonl")};

  {
    TimingTrace trace(guard.path.string(), "req-42", "llama3:latest");
    CHECK(trace.enabled());
    auto sp = trace.span("prompt_build");
    sp.finish();
    trace.ollama_metrics("chat", {
                                     {"total_duration", 200000000ULL},
                                     {"load_duration", 50000000ULL},
                                     {"prompt_eval_duration", 25000000ULL},
                                     {"eval_duration", 100000000ULL},
                                     {"prompt_eval_count", 20ULL},
                                     {"eval_count", 50ULL},
                                 });
    trace.finish("ok");
  }

  std::ifstream in(guard.path, std::ios::in | std::ios::binary);
  REQUIRE(in.is_open());
  std::string line;
  REQUIRE(static_cast<bool>(std::getline(in, line)));
  std::string extra;
  CHECK(!std::getline(in, extra));

  const auto rec = nlohmann::json::parse(line);
  CHECK(rec.at("schema_version").get<int>() == 1);
  CHECK(rec.at("request_id").get<std::string>() == "req-42");
  CHECK(rec.at("model").get<std::string>() == "llama3:latest");
  CHECK(rec.at("status").get<std::string>() == "ok");

  bool found_metrics = false;
  for (const auto& ev : rec.at("events")) {
    if (ev.at("name").get<std::string>() == "chat.ollama") {
      found_metrics = true;
      const auto& d = ev.at("detail");
      CHECK(d.at("total_ms").get<double>() == doctest::Approx(200.0));
      CHECK(d.at("load_ms").get<double>() == doctest::Approx(50.0));
      CHECK(d.at("prompt_eval_ms").get<double>() == doctest::Approx(25.0));
      CHECK(d.at("eval_ms").get<double>() == doctest::Approx(100.0));
      CHECK(d.at("prompt_eval_count").get<std::uint64_t>() == 20u);
      CHECK(d.at("eval_count").get<std::uint64_t>() == 50u);
      CHECK(d.at("tokens_per_second").get<double>() == doctest::Approx(500.0));
    }
  }
  CHECK(found_metrics);
  CHECK(line.find("private") == std::string::npos);
}
