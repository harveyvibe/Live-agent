#include "core/latex.hpp"
#include "core/text_edit.hpp"

#include <doctest/doctest.h>
#include <string>

using namespace snippet::core;

TEST_CASE("parse_latex parses Greek symbols, fractions, roots, scripts, big ops, and matrices") {
  SUBCASE("Simple equation with superscript") {
    const auto ast = parse_latex("E = mc^2");
    REQUIRE(ast.kind == MathNodeKind::Row);
    CHECK(math_to_plain_text(ast) == "E=mc^2");
  }

  SUBCASE("Greek letters and operators") {
    const auto ast = parse_latex(R"(\alpha + \beta \leq \gamma \times \infty)");
    const std::string plain = math_to_plain_text(ast);
    CHECK(plain.find("\xCE\xB1") != std::string::npos);     // α
    CHECK(plain.find("\xCE\xB2") != std::string::npos);     // β
    CHECK(plain.find("\xE2\x89\xA4") != std::string::npos); // ≤
    CHECK(plain.find("\xCE\xB3") != std::string::npos);     // γ
    CHECK(plain.find("\xC3\x97") != std::string::npos);     // ×
    CHECK(plain.find("\xE2\x88\x9E") != std::string::npos); // ∞
  }

  SUBCASE("Fractions and square roots") {
    const auto ast = parse_latex(R"(\frac{-b \pm \sqrt{b^2 - 4ac}}{2a})");
    REQUIRE(ast.kind == MathNodeKind::Frac);
    REQUIRE(ast.children.size() == 2u);
    const std::string plain = math_to_plain_text(ast);
    CHECK(plain.find("\xC2\xB1") != std::string::npos);      // ±
    CHECK(plain.find("\xE2\x88\x9A(") != std::string::npos); // √(
    CHECK(plain.find("/(2a)") != std::string::npos);
  }

  SUBCASE("Nth root") {
    const auto ast = parse_latex(R"(\sqrt[3]{x+1})");
    REQUIRE(ast.kind == MathNodeKind::Sqrt);
    REQUIRE(ast.children.size() == 2u);
    CHECK(math_to_plain_text(ast) == "[3]\xE2\x88\x9A(x+1)");
  }

  SUBCASE("Big operator with limits") {
    const auto ast = parse_latex(R"(\sum_{i=1}^{n} i^2)");
    REQUIRE(ast.kind == MathNodeKind::Row);
    REQUIRE(ast.children.size() >= 2u);
    CHECK(ast.children[0].kind == MathNodeKind::BigOp);
    CHECK(ast.children[0].text == "\xE2\x88\x91"); // ∑
    const std::string plain = math_to_plain_text(ast);
    CHECK(plain.find("\xE2\x88\x91_(i=1)^(n)") != std::string::npos);
  }

  SUBCASE("Matrix and cases environments") {
    const auto mat = parse_latex(R"(\begin{pmatrix} 1 & 2 \\ 3 & 4 \end{pmatrix})");
    REQUIRE(mat.kind == MathNodeKind::Matrix);
    CHECK(mat.left_delim == "(");
    CHECK(mat.right_delim == ")");
    CHECK(mat.matrix_cols == 2u);
    CHECK(mat.children.size() == 4u);
    CHECK(math_to_plain_text(mat) == "(1, 2; 3, 4)");

    const auto cases = parse_latex(R"(\begin{cases} x & x \ge 0 \\ -x & x < 0 \end{cases})");
    REQUIRE(cases.kind == MathNodeKind::Matrix);
    CHECK(cases.left_delim == "{");
    CHECK(cases.right_delim.empty());
    CHECK(cases.matrix_cols == 2u);
    CHECK(cases.children.size() == 4u);
  }

  SUBCASE("Blackboard bold, accents, and scaled delimiters") {
    const auto bb = parse_latex(R"(x \in \mathbb{R}^n)");
    CHECK(math_to_plain_text(bb).find("\xE2\x84\x9D") != std::string::npos); // ℝ

    const auto acc = parse_latex(R"(\vec{v} + \hat{u})");
    REQUIRE(acc.kind == MathNodeKind::Row);
    REQUIRE(acc.children.size() == 3u);
    CHECK(acc.children[0].kind == MathNodeKind::Accent);
    CHECK(acc.children[0].text == "vec");
    CHECK(acc.children[2].kind == MathNodeKind::Accent);
    CHECK(acc.children[2].text == "hat");

    const auto del = parse_latex(R"(\left( \frac{1}{2} \right))");
    REQUIRE(del.kind == MathNodeKind::Delimited);
    CHECK(del.left_delim == "(");
    CHECK(del.right_delim == ")");
  }

  SUBCASE("Malformed and streaming partial LaTeX does not crash or loop") {
    CHECK(!latex_to_plain_text(R"(\frac{1}{)").empty());
    CHECK(latex_to_plain_text(R"(\sqrt{)").find("\xE2\x88\x9A") != std::string::npos);
    CHECK(latex_to_plain_text(R"(\begin{pmatrix} 1 & 2)").find("(") != std::string::npos);
    CHECK(latex_to_plain_text(R"({{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{x)").size() <= 4u);
    CHECK(latex_to_plain_text(R"(\)").empty());
  }
}

TEST_CASE("compute_ctrl_backspace_range handles English, Vietnamese, spaces, punctuation, CRLF") {
  SUBCASE("Empty and start of text") {
    CHECK(compute_ctrl_backspace_range(u"", 0, 0) == DeleteRange{0, 0});
    CHECK(compute_ctrl_backspace_range(u"hello", 0, 0) == DeleteRange{0, 0});
  }

  SUBCASE("Active selection deletes only selection") {
    CHECK(compute_ctrl_backspace_range(u"hello world", 2, 7) == DeleteRange{2, 7});
    CHECK(compute_ctrl_backspace_range(u"hello world", 7, 2) == DeleteRange{2, 7});
  }

  SUBCASE("English words and trailing spaces") {
    const std::u16string s = u"hello world";
    CHECK(compute_ctrl_backspace_range(s, s.size(), s.size()) == DeleteRange{6, 11});

    const std::u16string sp = u"hello   ";
    CHECK(compute_ctrl_backspace_range(sp, sp.size(), sp.size()) == DeleteRange{0, 8});
  }

  SUBCASE("Vietnamese precomposed Unicode words are deleted as single words") {
    // "xin chào thế giới" -> length 17, "giới" starts at index 13
    const std::u16string vi = u"xin ch\u00E0o th\u1EBF gi\u1EDBi";
    REQUIRE(vi.size() == 17u);
    CHECK(compute_ctrl_backspace_range(vi, 17, 17) == DeleteRange{13, 17});
    // Cursor right after "thế " (index 13) -> deletes "thế " (indices 9..13)
    CHECK(compute_ctrl_backspace_range(vi, 13, 13) == DeleteRange{9, 13});
    // Cursor right after "chào " (index 9) -> deletes "chào " (indices 4..9)
    CHECK(compute_ctrl_backspace_range(vi, 9, 9) == DeleteRange{4, 9});
  }

  SUBCASE("Punctuation runs and slash commands") {
    const std::u16string cmd = u"run /boost";
    CHECK(compute_ctrl_backspace_range(cmd, 10, 10) == DeleteRange{5, 10});
    CHECK(compute_ctrl_backspace_range(cmd, 5, 5) == DeleteRange{4, 5});

    const std::u16string dots = u"abc...";
    CHECK(compute_ctrl_backspace_range(dots, 6, 6) == DeleteRange{3, 6});
  }

  SUBCASE("CRLF and LF line breaks") {
    const std::u16string crlf = u"line1\r\n";
    CHECK(compute_ctrl_backspace_range(crlf, 7, 7) == DeleteRange{5, 7});

    const std::u16string indented = u"line1\r\n   ";
    CHECK(compute_ctrl_backspace_range(indented, 10, 10) == DeleteRange{7, 10});
  }
}
