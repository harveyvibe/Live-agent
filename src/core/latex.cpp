#include "core/latex.hpp"

#include "core/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_map>

namespace snippet::core {
namespace {

constexpr int kMaxRecursionDepth = 32;

const std::unordered_map<std::string_view, std::string_view>& symbol_table() {
  static const std::unordered_map<std::string_view, std::string_view> kSymbols = {
      // Lowercase Greek
      {"alpha", "\xCE\xB1"},
      {"beta", "\xCE\xB2"},
      {"gamma", "\xCE\xB3"},
      {"delta", "\xCE\xB4"},
      {"epsilon", "\xCF\xB5"},
      {"varepsilon", "\xCE\xB5"},
      {"zeta", "\xCE\xB6"},
      {"eta", "\xCE\xB7"},
      {"theta", "\xCE\xB8"},
      {"vartheta", "\xCF\x91"},
      {"iota", "\xCE\xB9"},
      {"kappa", "\xCE\xBA"},
      {"lambda", "\xCE\xBB"},
      {"mu", "\xCE\xBC"},
      {"nu", "\xCE\xBD"},
      {"xi", "\xCE\xBE"},
      {"omicron", "\xCE\xBF"},
      {"pi", "\xCF\x80"},
      {"varpi", "\xCF\x96"},
      {"rho", "\xCF\x81"},
      {"varrho", "\xCF\xB1"},
      {"sigma", "\xCF\x83"},
      {"varsigma", "\xCF\x82"},
      {"tau", "\xCF\x84"},
      {"upsilon", "\xCF\x85"},
      {"phi", "\xCF\x95"},
      {"varphi", "\xCF\x86"},
      {"chi", "\xCF\x87"},
      {"psi", "\xCF\x88"},
      {"omega", "\xCF\x89"},
      // Uppercase Greek
      {"Gamma", "\xCE\x93"},
      {"Delta", "\xCE\x94"},
      {"Theta", "\xCE\x98"},
      {"Lambda", "\xCE\x9B"},
      {"Xi", "\xCE\x9E"},
      {"Pi", "\xCE\xA0"},
      {"Sigma", "\xCE\xA3"},
      {"Upsilon", "\xCE\xA5"},
      {"Phi", "\xCE\xA6"},
      {"Psi", "\xCE\xA8"},
      {"Omega", "\xCE\xA9"},
      // Binary operators & arithmetic
      {"times", "\xC3\x97"},
      {"div", "\xC3\xB7"},
      {"pm", "\xC2\xB1"},
      {"mp", "\xE2\x88\x93"},
      {"cdot", "\xC2\xB7"},
      {"ast", "\xE2\x88\x97"},
      {"star", "\xE2\x8B\x86"},
      {"circ", "\xE2\x88\x98"},
      {"bullet", "\xE2\x80\xA2"},
      {"oplus", "\xE2\x8A\x95"},
      {"ominus", "\xE2\x8A\x96"},
      {"otimes", "\xE2\x8A\x97"},
      {"oslash", "\xE2\x8A\x98"},
      {"odot", "\xE2\x8A\x99"},
      {"dagger", "\xE2\x80\xA0"},
      {"ddagger", "\xE2\x80\xA1"},
      {"setminus", "\xE2\x88\x96"},
      {"wr", "\xE2\x89\x80"},
      // Relations
      {"leq", "\xE2\x89\xA4"},
      {"le", "\xE2\x89\xA4"},
      {"geq", "\xE2\x89\xA5"},
      {"ge", "\xE2\x89\xA5"},
      {"neq", "\xE2\x89\xA0"},
      {"ne", "\xE2\x89\xA0"},
      {"approx", "\xE2\x89\x88"},
      {"equiv", "\xE2\x89\xA1"},
      {"sim", "\xE2\x88\xBC"},
      {"simeq", "\xE2\x89\x83"},
      {"cong", "\xE2\x89\x85"},
      {"propto", "\xE2\x88\x9D"},
      {"ll", "\xE2\x89\xAA"},
      {"gg", "\xE2\x89\xAB"},
      {"prec", "\xE2\x89\xBA"},
      {"succ", "\xE2\x89\xBB"},
      {"preceq", "\xE2\xAA\xAF"},
      {"succeq", "\xE2\xAA\xB0"},
      {"mid", "\xE2\x88\xA3"},
      {"parallel", "\xE2\x88\xA5"},
      {"perp", "\xE2\x8A\xA5"},
      {"models", "\xE2\x8A\xA8"},
      {"vdash", "\xE2\x8A\xA2"},
      {"dashv", "\xE2\x8A\xA3"},
      {"asymp", "\xE2\x89\x8D"},
      {"doteq", "\xE2\x89\x90"},
      // Set theory & logic
      {"in", "\xE2\x88\x88"},
      {"notin", "\xE2\x88\x89"},
      {"ni", "\xE2\x88\x8B"},
      {"subset", "\xE2\x8A\x82"},
      {"supset", "\xE2\x8A\x83"},
      {"subseteq", "\xE2\x8A\x86"},
      {"supseteq", "\xE2\x8A\x87"},
      {"subsetneq", "\xE2\x8A\x8A"},
      {"supsetneq", "\xE2\x8A\x8B"},
      {"cup", "\xE2\x88\xAA"},
      {"cap", "\xE2\x88\xA9"},
      {"emptyset", "\xE2\x88\x85"},
      {"varnothing", "\xE2\x88\x85"},
      {"forall", "\xE2\x88\x80"},
      {"exists", "\xE2\x88\x83"},
      {"nexists", "\xE2\x88\x84"},
      {"land", "\xE2\x88\xA7"},
      {"wedge", "\xE2\x88\xA7"},
      {"lor", "\xE2\x88\xA8"},
      {"vee", "\xE2\x88\xA8"},
      {"lnot", "\xC2\xAC"},
      {"neg", "\xC2\xAC"},
      {"top", "\xE2\x8A\xA4"},
      {"bot", "\xE2\x8A\xA5"},
      {"therefore", "\xE2\x88\xB4"},
      {"because", "\xE2\x88\xB5"},
      // Arrows
      {"to", "\xE2\x86\x92"},
      {"rightarrow", "\xE2\x86\x92"},
      {"gets", "\xE2\x86\x90"},
      {"leftarrow", "\xE2\x86\x90"},
      {"leftrightarrow", "\xE2\x86\x94"},
      {"uparrow", "\xE2\x86\x91"},
      {"downarrow", "\xE2\x86\x93"},
      {"Rightarrow", "\xE2\x87\x92"},
      {"implies", "\xE2\x87\x92"},
      {"Leftarrow", "\xE2\x87\x90"},
      {"Leftrightarrow", "\xE2\x87\x94"},
      {"iff", "\xE2\x87\x94"},
      {"mapsto", "\xE2\x86\xA6"},
      {"longrightarrow", "\xE2\x9F\xB6"},
      {"longleftarrow", "\xE2\x9F\xB5"},
      {"longleftrightarrow", "\xE2\x9F\xB7"},
      {"Longrightarrow", "\xE2\x9F\xB9"},
      {"Longleftarrow", "\xE2\x9F\xB8"},
      {"Longleftrightarrow", "\xE2\x9F\xBA"},
      {"nearrow", "\xE2\x86\x97"},
      {"searrow", "\xE2\x86\x98"},
      {"swarrow", "\xE2\x86\x99"},
      {"nwarrow", "\xE2\x86\x96"},
      // Calculus, geometry & misc
      {"infty", "\xE2\x88\x9E"},
      {"partial", "\xE2\x88\x82"},
      {"nabla", "\xE2\x88\x87"},
      {"prime", "\xE2\x80\xB2"},
      {"degree", "\xC2\xB0"},
      {"angle", "\xE2\x88\xA0"},
      {"triangle", "\xE2\x96\xB3"},
      {"square", "\xE2\x96\xA1"},
      {"diamond", "\xE2\x97\x87"},
      {"hbar", "\xE2\x84\x8F"},
      {"ell", "\xE2\x84\x93"},
      {"Re", "\xE2\x84\x9C"},
      {"Im", "\xE2\x84\x91"},
      {"aleph", "\xE2\x84\xB5"},
      {"wp", "\xE2\x84\x98"},
      {"ldots", "\xE2\x80\xA6"},
      {"dots", "\xE2\x80\xA6"},
      {"cdots", "\xE2\x8B\xAF"},
      {"vdots", "\xE2\x8B\xAE"},
      {"ddots", "\xE2\x8B\xB1"},
      {"langle", "\xE2\x9F\xA8"},
      {"rangle", "\xE2\x9F\xA9"},
      {"lfloor", "\xE2\x8C\x8A"},
      {"rfloor", "\xE2\x8C\x8B"},
      {"lceil", "\xE2\x8C\x88"},
      {"rceil", "\xE2\x8C\x89"},
      {"|", "\xE2\x80\x96"},
      {"Vert", "\xE2\x80\x96"},
      {"vert", "|"},
      {"{", "{"},
      {"}", "}"},
      {"%", "%"},
      {"_", "_"},
      {"&", "&"},
      {"#", "#"},
      {"$", "$"},
      {"backslash", "\\"},
  };
  return kSymbols;
}

const std::unordered_map<std::string_view, std::string_view>& big_op_table() {
  static const std::unordered_map<std::string_view, std::string_view> kBigOps = {
      {"sum", "\xE2\x88\x91"},
      {"prod", "\xE2\x88\x8F"},
      {"coprod", "\xE2\x88\x90"},
      {"int", "\xE2\x88\xAB"},
      {"iint", "\xE2\x88\xAC"},
      {"iiint", "\xE2\x88\xAD"},
      {"oint", "\xE2\x88\xAE"},
      {"bigcup", "\xE2\x8B\x83"},
      {"bigcap", "\xE2\x8B\x82"},
      {"bigoplus", "\xE2\xA8\x81"},
      {"bigotimes", "\xE2\xA8\x82"},
      {"bigvee", "\xE2\x8B\x81"},
      {"bigwedge", "\xE2\x8B\x80"},
      {"lim", "lim"},
      {"limsup", "lim sup"},
      {"liminf", "lim inf"},
      {"sup", "sup"},
      {"inf", "inf"},
      {"max", "max"},
      {"min", "min"},
      {"arg", "arg"},
      {"det", "det"},
      {"Pr", "Pr"},
  };
  return kBigOps;
}

const std::unordered_map<std::string_view, std::string_view>& operator_name_table() {
  static const std::unordered_map<std::string_view, std::string_view> kOps = {
      {"sin", "sin"},       {"cos", "cos"},   {"tan", "tan"},       {"cot", "cot"},
      {"sec", "sec"},       {"csc", "csc"},   {"arcsin", "arcsin"}, {"arccos", "arccos"},
      {"arctan", "arctan"}, {"sinh", "sinh"}, {"cosh", "cosh"},     {"tanh", "tanh"},
      {"coth", "coth"},     {"log", "log"},   {"ln", "ln"},         {"lg", "lg"},
      {"exp", "exp"},       {"deg", "deg"},   {"gcd", "gcd"},       {"lcm", "lcm"},
      {"dim", "dim"},       {"ker", "ker"},   {"hom", "hom"},       {"mod", "mod"},
      {"bmod", "mod"},      {"pmod", "mod"},  {"sgn", "sgn"},       {"rank", "rank"},
      {"tr", "tr"},         {"var", "Var"},   {"cov", "Cov"},
  };
  return kOps;
}

std::string map_blackboard(std::string_view raw) {
  std::string out;
  for (char c : raw) {
    switch (c) {
    case 'C':
      out.append("\xE2\x84\x82");
      break;
    case 'H':
      out.append("\xE2\x84\x8D");
      break;
    case 'N':
      out.append("\xE2\x84\x95");
      break;
    case 'P':
      out.append("\xE2\x84\x99");
      break;
    case 'Q':
      out.append("\xE2\x84\x9A");
      break;
    case 'R':
      out.append("\xE2\x84\x9D");
      break;
    case 'Z':
      out.append("\xE2\x84\xA4");
      break;
    case 'E':
      out.append("\xF0\x9D\x94\xBC");
      break;
    case 'F':
      out.append("\xF0\x9D\x94\xBD");
      break;
    case 'K':
      out.append("\xF0\x9D\x95\x82");
      break;
    case 'O':
      out.append("\xF0\x9D\x95\x86");
      break;
    case '1':
      out.append("\xF0\x9D\x9F\x99");
      break;
    default:
      out.push_back(c);
      break;
    }
  }
  return out;
}

MathNode make_text(std::string text, MathStyle style = MathStyle::Normal) {
  MathNode n;
  n.kind = MathNodeKind::Text;
  n.style = style;
  n.text = std::move(text);
  return n;
}

MathNode make_space(double em) {
  MathNode n;
  n.kind = MathNodeKind::Space;
  n.space_em = em;
  return n;
}

bool is_empty_node(const MathNode& n) {
  return n.kind == MathNodeKind::Row && n.children.empty();
}

void apply_style_recursive(MathNode& node, MathStyle style) {
  if (node.kind == MathNodeKind::Text) {
    node.style = style;
  }
  for (auto& ch : node.children) {
    apply_style_recursive(ch, style);
  }
}

class LatexParser {
public:
  explicit LatexParser(std::string_view input) : src_(input) {}

  MathNode parse_all() { return parse_sequence(0, false, {}); }

private:
  void skip_ws() {
    while (pos_ < src_.size() &&
           (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' || src_[pos_] == '\n')) {
      ++pos_;
    }
  }

  std::string_view read_command() {
    if (pos_ >= src_.size() || src_[pos_] != '\\')
      return {};
    ++pos_;
    if (pos_ >= src_.size())
      return {};
    const std::size_t start = pos_;
    if (std::isalpha(static_cast<unsigned char>(src_[pos_]))) {
      while (pos_ < src_.size() && std::isalpha(static_cast<unsigned char>(src_[pos_]))) {
        ++pos_;
      }
      if (pos_ < src_.size() && src_[pos_] == '*') {
        ++pos_;
      }
    } else {
      ++pos_;
    }
    return src_.substr(start, pos_ - start);
  }

  std::string read_braced_raw() {
    skip_ws();
    if (pos_ >= src_.size())
      return {};
    if (src_[pos_] != '{') {
      if (src_[pos_] == '\\') {
        const std::string_view cmd = read_command();
        return "\\" + std::string(cmd);
      }
      std::string single(1, src_[pos_++]);
      return single;
    }
    ++pos_; // consume '{'
    int depth = 1;
    std::string out;
    while (pos_ < src_.size() && depth > 0) {
      const char c = src_[pos_++];
      if (c == '\\' && pos_ < src_.size()) {
        out.push_back(c);
        out.push_back(src_[pos_++]);
        continue;
      }
      if (c == '{') {
        ++depth;
        out.push_back(c);
      } else if (c == '}') {
        --depth;
        if (depth > 0)
          out.push_back(c);
      } else {
        out.push_back(c);
      }
    }
    return out;
  }

  std::string read_bracket_raw() {
    skip_ws();
    if (pos_ >= src_.size() || src_[pos_] != '[')
      return {};
    ++pos_;
    int depth = 1;
    std::string out;
    while (pos_ < src_.size() && depth > 0) {
      const char c = src_[pos_++];
      if (c == '[') {
        ++depth;
        out.push_back(c);
      } else if (c == ']') {
        --depth;
        if (depth > 0)
          out.push_back(c);
      } else {
        out.push_back(c);
      }
    }
    return out;
  }

  std::string read_delimiter() {
    skip_ws();
    if (pos_ >= src_.size())
      return {};
    const char c = src_[pos_];
    if (c == '.') {
      ++pos_;
      return {};
    }
    if (c == '(' || c == ')' || c == '[' || c == ']' || c == '|' || c == '/') {
      ++pos_;
      return std::string(1, c);
    }
    if (c == '\\') {
      const std::string_view cmd = read_command();
      if (cmd == "{" || cmd == "lbrace")
        return "{";
      if (cmd == "}" || cmd == "rbrace")
        return "}";
      if (cmd == "|" || cmd == "Vert")
        return "\xE2\x80\x96";
      if (cmd == "vert")
        return "|";
      if (cmd == "langle")
        return "\xE2\x9F\xA8";
      if (cmd == "rangle")
        return "\xE2\x9F\xA9";
      if (cmd == "lfloor")
        return "\xE2\x8C\x8A";
      if (cmd == "rfloor")
        return "\xE2\x8C\x8B";
      if (cmd == "lceil")
        return "\xE2\x8C\x88";
      if (cmd == "rceil")
        return "\xE2\x8C\x89";
      if (cmd == "backslash")
        return "\\";
    }
    return {};
  }

  bool peek_end_env(std::string_view env_name) const {
    std::size_t p = pos_;
    while (p < src_.size() &&
           (src_[p] == ' ' || src_[p] == '\t' || src_[p] == '\r' || src_[p] == '\n'))
      ++p;
    if (!src_.substr(p).starts_with("\\end"))
      return false;
    p += 4;
    while (p < src_.size() && (src_[p] == ' ' || src_[p] == '\t'))
      ++p;
    if (p >= src_.size() || src_[p] != '{')
      return false;
    ++p;
    const std::size_t close = src_.find('}', p);
    if (close == std::string_view::npos)
      return false;
    return utf8::trim_ascii(src_.substr(p, close - p)) == env_name;
  }

  bool peek_right() const {
    std::size_t p = pos_;
    while (p < src_.size() &&
           (src_[p] == ' ' || src_[p] == '\t' || src_[p] == '\r' || src_[p] == '\n'))
      ++p;
    if (!src_.substr(p).starts_with("\\right"))
      return false;
    const std::size_t after = p + 6;
    return after >= src_.size() || !std::isalpha(static_cast<unsigned char>(src_[after]));
  }

  MathNode parse_group_or_atom(int depth) {
    skip_ws();
    if (pos_ >= src_.size() || depth >= kMaxRecursionDepth) {
      return MathNode{};
    }
    if (src_[pos_] == '{') {
      ++pos_;
      return parse_sequence(depth + 1, true, {});
    }
    return parse_atom(depth + 1);
  }

  MathNode parse_matrix(std::string_view env_name, int depth) {
    if (env_name == "array") {
      // Skip alignment spec like {cc} or {l|r}
      skip_ws();
      if (pos_ < src_.size() && src_[pos_] == '{') {
        (void)read_braced_raw();
      }
    }

    std::vector<std::vector<MathNode>> rows;
    std::vector<MathNode> current_row;
    MathNode current_cell;
    current_cell.kind = MathNodeKind::Row;

    auto push_cell = [&]() {
      current_row.push_back(std::move(current_cell));
      current_cell = MathNode{};
      current_cell.kind = MathNodeKind::Row;
    };

    auto push_row = [&]() {
      push_cell();
      rows.push_back(std::move(current_row));
      current_row.clear();
    };

    while (pos_ < src_.size() && depth < kMaxRecursionDepth) {
      skip_ws();
      if (pos_ >= src_.size())
        break;
      if (peek_end_env(env_name)) {
        (void)read_command();    // \end
        (void)read_braced_raw(); // {env}
        break;
      }
      if (src_[pos_] == '&') {
        ++pos_;
        push_cell();
        continue;
      }
      if (src_[pos_] == '\\' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '\\') {
        pos_ += 2;
        // Optional row spacing like \\[4pt]
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '[') {
          (void)read_bracket_raw();
        }
        push_row();
        continue;
      }
      MathNode item = parse_item(depth + 1);
      if (!is_empty_node(item)) {
        current_cell.children.push_back(std::move(item));
      }
    }

    if (!current_cell.children.empty() || !current_row.empty()) {
      push_row();
    }

    std::size_t max_cols = 0;
    for (const auto& r : rows) {
      max_cols = std::max(max_cols, r.size());
    }
    if (max_cols == 0)
      max_cols = 1;

    MathNode mat;
    mat.kind = MathNodeKind::Matrix;
    mat.matrix_cols = max_cols;
    if (env_name == "pmatrix") {
      mat.left_delim = "(";
      mat.right_delim = ")";
    } else if (env_name == "bmatrix") {
      mat.left_delim = "[";
      mat.right_delim = "]";
    } else if (env_name == "Bmatrix") {
      mat.left_delim = "{";
      mat.right_delim = "}";
    } else if (env_name == "vmatrix") {
      mat.left_delim = "|";
      mat.right_delim = "|";
    } else if (env_name == "Vmatrix") {
      mat.left_delim = "\xE2\x80\x96";
      mat.right_delim = "\xE2\x80\x96";
    } else if (env_name == "cases" || env_name == "dcases") {
      mat.left_delim = "{";
      mat.right_delim = "";
    }

    for (auto& r : rows) {
      for (std::size_t c = 0; c < max_cols; ++c) {
        if (c < r.size()) {
          mat.children.push_back(std::move(r[c]));
        } else {
          mat.children.push_back(MathNode{});
        }
      }
    }
    return mat;
  }

  MathNode parse_sequence(int depth, bool stop_at_brace, std::string_view stop_at_right_marker) {
    MathNode row;
    row.kind = MathNodeKind::Row;
    if (depth >= kMaxRecursionDepth)
      return row;

    while (pos_ < src_.size()) {
      skip_ws();
      if (pos_ >= src_.size())
        break;
      if (stop_at_brace && src_[pos_] == '}') {
        ++pos_;
        break;
      }
      if (!stop_at_right_marker.empty() && peek_right()) {
        break;
      }
      MathNode item = parse_item(depth);
      if (!is_empty_node(item)) {
        row.children.push_back(std::move(item));
      }
    }
    if (row.children.size() == 1) {
      return std::move(row.children[0]);
    }
    return row;
  }

  MathNode parse_item(int depth) {
    MathNode base = parse_atom(depth);
    if (depth >= kMaxRecursionDepth)
      return base;

    MathNode sub;
    MathNode sup;
    bool has_sub = false;
    bool has_sup = false;

    while (pos_ < src_.size()) {
      skip_ws();
      if (pos_ >= src_.size())
        break;
      if (src_[pos_] == '_') {
        ++pos_;
        sub = parse_group_or_atom(depth + 1);
        has_sub = true;
      } else if (src_[pos_] == '^') {
        ++pos_;
        sup = parse_group_or_atom(depth + 1);
        has_sup = true;
      } else if (src_[pos_] == '\'') {
        std::string primes;
        while (pos_ < src_.size() && src_[pos_] == '\'') {
          primes.append("\xE2\x80\xB2");
          ++pos_;
        }
        if (has_sup) {
          MathNode combined;
          combined.kind = MathNodeKind::Row;
          combined.children.push_back(std::move(sup));
          combined.children.push_back(make_text(primes));
          sup = std::move(combined);
        } else {
          sup = make_text(primes);
          has_sup = true;
        }
      } else {
        break;
      }
    }

    if (!has_sub && !has_sup) {
      return base;
    }

    if (base.kind == MathNodeKind::BigOp) {
      base.children.resize(2);
      if (has_sub)
        base.children[0] = std::move(sub);
      if (has_sup)
        base.children[1] = std::move(sup);
      return base;
    }

    MathNode script;
    script.kind = MathNodeKind::Script;
    script.children.push_back(std::move(base));
    script.children.push_back(std::move(sub));
    script.children.push_back(std::move(sup));
    return script;
  }

  MathNode parse_atom(int depth) {
    skip_ws();
    if (pos_ >= src_.size() || depth >= kMaxRecursionDepth) {
      return MathNode{};
    }

    const char c = src_[pos_];
    if (c == '{') {
      ++pos_;
      return parse_sequence(depth + 1, true, {});
    }
    if (c == '}') {
      ++pos_;
      return MathNode{};
    }
    if (c == '\\') {
      const std::string_view cmd = read_command();
      if (cmd.empty())
        return MathNode{};

      // Spacing commands
      if (cmd == "," || cmd == "thinspace")
        return make_space(0.18);
      if (cmd == ":" || cmd == "medspace")
        return make_space(0.25);
      if (cmd == ";" || cmd == "thickspace")
        return make_space(0.32);
      if (cmd == " ")
        return make_space(0.30);
      if (cmd == "quad")
        return make_space(0.90);
      if (cmd == "qquad")
        return make_space(1.60);
      if (cmd == "!")
        return make_space(0.0);

      // Sizing / layout hints to ignore cleanly
      if (cmd == "displaystyle" || cmd == "textstyle" || cmd == "scriptstyle" ||
          cmd == "scriptscriptstyle" || cmd == "limits" || cmd == "nolimits" || cmd == "big" ||
          cmd == "Big" || cmd == "bigg" || cmd == "Bigg" || cmd == "bigl" || cmd == "bigr" ||
          cmd == "Bigl" || cmd == "Bigr" || cmd == "biggl" || cmd == "biggr" || cmd == "Biggl" ||
          cmd == "Biggr" || cmd == "middle" || cmd == "notag" || cmd == "nonumber") {
        return MathNode{};
      }
      if (cmd == "hspace" || cmd == "vspace" || cmd == "phantom") {
        (void)read_braced_raw();
        return make_space(0.35);
      }

      // Fractions & binomials
      if (cmd == "frac" || cmd == "dfrac" || cmd == "tfrac" || cmd == "cfrac") {
        MathNode f;
        f.kind = MathNodeKind::Frac;
        f.children.push_back(parse_group_or_atom(depth + 1));
        f.children.push_back(parse_group_or_atom(depth + 1));
        return f;
      }
      if (cmd == "binom" || cmd == "dbinom" || cmd == "tbinom") {
        MathNode mat;
        mat.kind = MathNodeKind::Matrix;
        mat.left_delim = "(";
        mat.right_delim = ")";
        mat.matrix_cols = 1;
        mat.children.push_back(parse_group_or_atom(depth + 1));
        mat.children.push_back(parse_group_or_atom(depth + 1));
        return mat;
      }

      // Square root / nth root
      if (cmd == "sqrt") {
        MathNode s;
        s.kind = MathNodeKind::Sqrt;
        MathNode idx;
        bool has_idx = false;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '[') {
          const std::string raw_idx = read_bracket_raw();
          idx = parse_latex(raw_idx);
          has_idx = true;
        }
        s.children.push_back(parse_group_or_atom(depth + 1));
        if (has_idx) {
          s.children.push_back(std::move(idx));
        }
        return s;
      }

      // Accents
      if (cmd == "hat" || cmd == "widehat" || cmd == "bar" || cmd == "overline" || cmd == "vec" ||
          cmd == "overrightarrow" || cmd == "tilde" || cmd == "widetilde" || cmd == "dot" ||
          cmd == "ddot" || cmd == "underline") {
        MathNode acc;
        acc.kind = MathNodeKind::Accent;
        if (cmd == "hat" || cmd == "widehat")
          acc.text = "hat";
        else if (cmd == "bar" || cmd == "overline")
          acc.text = "bar";
        else if (cmd == "vec" || cmd == "overrightarrow")
          acc.text = "vec";
        else if (cmd == "tilde" || cmd == "widetilde")
          acc.text = "tilde";
        else if (cmd == "dot")
          acc.text = "dot";
        else if (cmd == "ddot")
          acc.text = "ddot";
        else
          acc.text = "underline";
        acc.children.push_back(parse_group_or_atom(depth + 1));
        return acc;
      }

      // Text & font styles
      if (cmd == "text" || cmd == "textrm" || cmd == "mbox" || cmd == "operatorname") {
        return make_text(read_braced_raw(), MathStyle::Normal);
      }
      if (cmd == "mathrm" || cmd == "mathsf") {
        MathNode inner = parse_group_or_atom(depth + 1);
        apply_style_recursive(inner, MathStyle::Normal);
        return inner;
      }
      if (cmd == "mathbf" || cmd == "textbf" || cmd == "boldsymbol" || cmd == "bm") {
        MathNode inner = parse_group_or_atom(depth + 1);
        apply_style_recursive(inner, MathStyle::Bold);
        return inner;
      }
      if (cmd == "mathit" || cmd == "textit") {
        MathNode inner = parse_group_or_atom(depth + 1);
        apply_style_recursive(inner, MathStyle::Italic);
        return inner;
      }
      if (cmd == "mathtt" || cmd == "texttt") {
        MathNode inner = parse_group_or_atom(depth + 1);
        apply_style_recursive(inner, MathStyle::Monospace);
        return inner;
      }
      if (cmd == "mathbb") {
        return make_text(map_blackboard(read_braced_raw()), MathStyle::Normal);
      }
      if (cmd == "mathcal" || cmd == "mathscr" || cmd == "mathfrak") {
        MathNode inner = parse_group_or_atom(depth + 1);
        apply_style_recursive(inner, MathStyle::Italic);
        return inner;
      }
      if (cmd == "color" || cmd == "textcolor") {
        (void)read_braced_raw();
        if (cmd == "textcolor") {
          return parse_group_or_atom(depth + 1);
        }
        return MathNode{};
      }

      // Scaled delimiters \left ... \right
      if (cmd == "left") {
        MathNode del;
        del.kind = MathNodeKind::Delimited;
        del.left_delim = read_delimiter();
        del.children.push_back(parse_sequence(depth + 1, false, "right"));
        if (peek_right()) {
          (void)read_command(); // \right
          del.right_delim = read_delimiter();
        }
        return del;
      }
      if (cmd == "right") {
        (void)read_delimiter();
        return MathNode{};
      }

      // Environments \begin{...}...\end{...}
      if (cmd == "begin") {
        const std::string env = std::string(utf8::trim_ascii(read_braced_raw()));
        return parse_matrix(env, depth + 1);
      }

      // Big operators
      if (const auto it = big_op_table().find(cmd); it != big_op_table().end()) {
        MathNode op;
        op.kind = MathNodeKind::BigOp;
        op.text = std::string(it->second);
        op.children.resize(2);
        return op;
      }

      // Named math operators (sin, cos, log, ...)
      if (const auto it = operator_name_table().find(cmd); it != operator_name_table().end()) {
        return make_text(std::string(it->second), MathStyle::Normal);
      }

      // Symbols & Greek letters
      if (const auto it = symbol_table().find(cmd); it != symbol_table().end()) {
        return make_text(std::string(it->second), MathStyle::Normal);
      }

      // Unknown command: show readable fallback without crashing
      return make_text(std::string(cmd), MathStyle::Normal);
    }

    // Numbers: contiguous digits/decimal
    if (std::isdigit(static_cast<unsigned char>(c))) {
      std::string num;
      while (pos_ < src_.size() &&
             (std::isdigit(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '.')) {
        num.push_back(src_[pos_++]);
      }
      return make_text(std::move(num), MathStyle::Normal);
    }

    // Single ASCII letter -> italic math variable
    if (std::isalpha(static_cast<unsigned char>(c))) {
      ++pos_;
      return make_text(std::string(1, c), MathStyle::Italic);
    }

    // Binary / relational ASCII operators with clean mathematical spacing/glyphs
    ++pos_;
    if (c == '-') {
      return make_text("\xE2\x88\x92", MathStyle::Normal); // Unicode minus −
    }
    if (c == '*') {
      return make_text("\xE2\x88\x97", MathStyle::Normal);
    }
    if (c == '+' || c == '=' || c == '<' || c == '>' || c == ',' || c == ';' || c == ':' ||
        c == '(' || c == ')' || c == '[' || c == ']' || c == '|' || c == '/' || c == '!' ||
        c == '?') {
      return make_text(std::string(1, c), MathStyle::Normal);
    }

    // Non-ASCII UTF-8 sequence (e.g., Vietnamese or direct Unicode math symbols)
    std::string ch(1, c);
    while (pos_ < src_.size() && (static_cast<unsigned char>(src_[pos_]) & 0xC0u) == 0x80u) {
      ch.push_back(src_[pos_++]);
    }
    return make_text(std::move(ch), MathStyle::Normal);
  }

  std::string_view src_;
  std::size_t pos_ = 0;
};

void append_plain(const MathNode& node, std::string& out) {
  switch (node.kind) {
  case MathNodeKind::Text:
    out.append(node.text);
    break;
  case MathNodeKind::Space:
    if (node.space_em > 0.0)
      out.push_back(' ');
    break;
  case MathNodeKind::Row:
    for (const auto& ch : node.children) {
      append_plain(ch, out);
    }
    break;
  case MathNodeKind::Frac:
    if (node.children.size() >= 2) {
      std::string num;
      std::string den;
      append_plain(node.children[0], num);
      append_plain(node.children[1], den);
      const bool wrap_num = num.size() > 1;
      const bool wrap_den = den.size() > 1;
      if (wrap_num)
        out.push_back('(');
      out.append(num);
      if (wrap_num)
        out.push_back(')');
      out.push_back('/');
      if (wrap_den)
        out.push_back('(');
      out.append(den);
      if (wrap_den)
        out.push_back(')');
    }
    break;
  case MathNodeKind::Sqrt:
    if (!node.children.empty()) {
      if (node.children.size() >= 2 && !is_empty_node(node.children[1])) {
        out.push_back('[');
        append_plain(node.children[1], out);
        out.push_back(']');
      }
      out.append("\xE2\x88\x9A(");
      append_plain(node.children[0], out);
      out.push_back(')');
    }
    break;
  case MathNodeKind::Script:
    if (!node.children.empty()) {
      append_plain(node.children[0], out);
      if (node.children.size() >= 2 && !is_empty_node(node.children[1])) {
        std::string s;
        append_plain(node.children[1], s);
        out.push_back('_');
        if (s.size() > 1)
          out.push_back('(');
        out.append(s);
        if (s.size() > 1)
          out.push_back(')');
      }
      if (node.children.size() >= 3 && !is_empty_node(node.children[2])) {
        std::string s;
        append_plain(node.children[2], s);
        out.push_back('^');
        if (s.size() > 1)
          out.push_back('(');
        out.append(s);
        if (s.size() > 1)
          out.push_back(')');
      }
    }
    break;
  case MathNodeKind::BigOp:
    out.append(node.text);
    if (node.children.size() >= 1 && !is_empty_node(node.children[0])) {
      out.append("_(");
      append_plain(node.children[0], out);
      out.push_back(')');
    }
    if (node.children.size() >= 2 && !is_empty_node(node.children[1])) {
      out.append("^(");
      append_plain(node.children[1], out);
      out.push_back(')');
    }
    out.push_back(' ');
    break;
  case MathNodeKind::Accent:
    if (!node.children.empty()) {
      append_plain(node.children[0], out);
      if (node.text == "hat")
        out.append("\xCC\x82");
      else if (node.text == "bar")
        out.append("\xCC\x84");
      else if (node.text == "vec")
        out.append("\xE2\x83\x97");
      else if (node.text == "tilde")
        out.append("\xCC\x83");
      else if (node.text == "dot")
        out.append("\xCC\x87");
      else if (node.text == "ddot")
        out.append("\xCC\x88");
    }
    break;
  case MathNodeKind::Delimited:
    out.append(node.left_delim);
    if (!node.children.empty()) {
      append_plain(node.children[0], out);
    }
    out.append(node.right_delim);
    break;
  case MathNodeKind::Matrix: {
    out.append(node.left_delim);
    const std::size_t cols = std::max<std::size_t>(1, node.matrix_cols);
    const std::size_t rows = (node.children.size() + cols - 1) / cols;
    for (std::size_t r = 0; r < rows; ++r) {
      if (r > 0)
        out.append("; ");
      for (std::size_t c = 0; c < cols; ++c) {
        const std::size_t idx = r * cols + c;
        if (idx >= node.children.size())
          break;
        if (c > 0)
          out.append(", ");
        append_plain(node.children[idx], out);
      }
    }
    out.append(node.right_delim);
    break;
  }
  }
}

} // namespace

MathNode parse_latex(std::string_view input) {
  LatexParser parser(input);
  return parser.parse_all();
}

std::string math_to_plain_text(const MathNode& node) {
  std::string out;
  append_plain(node, out);
  return out;
}

std::string latex_to_plain_text(std::string_view latex) {
  return math_to_plain_text(parse_latex(latex));
}

} // namespace snippet::core
