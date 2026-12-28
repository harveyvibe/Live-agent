#include "core/webpage.hpp"

#include "core/prompt.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <sstream>
#include <unordered_map>

namespace snippet::core::webpage {
namespace {

ProviderError failed(std::string msg) {
  return ProviderError::request_failed(std::move(msg));
}

std::string decode_entities(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (std::size_t i = 0; i < input.size(); ++i) {
    if (input[i] != '&') {
      out.push_back(input[i]);
      continue;
    }
    const std::size_t semi = input.find(';', i + 1);
    if (semi == std::string_view::npos || semi - i > 12) {
      out.push_back('&');
      continue;
    }
    const std::string_view entity = input.substr(i + 1, semi - i - 1);
    if (entity == "amp") {
      out.push_back('&');
    } else if (entity == "lt") {
      out.push_back('<');
    } else if (entity == "gt") {
      out.push_back('>');
    } else if (entity == "quot") {
      out.push_back('"');
    } else if (entity == "apos" || entity == "#39") {
      out.push_back('\'');
    } else if (entity == "nbsp") {
      out.push_back(' ');
    } else if (entity == "mdash") {
      out.append("\xE2\x80\x94");
    } else if (entity == "ndash") {
      out.append("\xE2\x80\x93");
    } else if (entity.size() >= 2 && entity[0] == '#') {
      char32_t cp = 0;
      bool valid = true;
      if (entity[1] == 'x' || entity[1] == 'X') {
        for (std::size_t j = 2; j < entity.size(); ++j) {
          const char c = entity[j];
          cp <<= 4;
          if (c >= '0' && c <= '9') {
            cp |= static_cast<char32_t>(c - '0');
          } else if (c >= 'a' && c <= 'f') {
            cp |= static_cast<char32_t>(c - 'a' + 10);
          } else if (c >= 'A' && c <= 'F') {
            cp |= static_cast<char32_t>(c - 'A' + 10);
          } else {
            valid = false;
            break;
          }
        }
      } else {
        for (std::size_t j = 1; j < entity.size(); ++j) {
          const char c = entity[j];
          if (c < '0' || c > '9') {
            valid = false;
            break;
          }
          cp = cp * 10 + static_cast<char32_t>(c - '0');
        }
      }
      if (valid && cp > 0 && cp <= 0x10FFFF) {
        out.append(utf8::encode_codepoint(cp));
      } else {
        out.push_back('&');
        continue;
      }
    } else {
      out.push_back('&');
      continue;
    }
    i = semi;
  }
  return out;
}

bool is_void_tag(std::string_view tag) {
  static constexpr std::array<std::string_view, 14> kVoid = {
      "area",  "base", "br",   "col",   "embed",  "hr",    "img",
      "input", "link", "meta", "param", "source", "track", "wbr"};
  return std::find(kVoid.begin(), kVoid.end(), tag) != kVoid.end();
}

bool is_raw_text_tag(std::string_view tag) {
  return tag == "script" || tag == "style" || tag == "noscript" || tag == "svg" ||
         tag == "template";
}

bool is_boilerplate_tag(std::string_view tag) {
  return tag == "nav" || tag == "footer" || tag == "aside" || tag == "form" || tag == "button" ||
         tag == "iframe";
}

struct DomNode {
  std::string tag; // empty for text node
  std::string text;
  std::unordered_map<std::string, std::string> attrs;
  std::vector<std::unique_ptr<DomNode>> children;
  DomNode* parent = nullptr;

  [[nodiscard]] bool is_text() const noexcept { return tag.empty(); }
  [[nodiscard]] bool is_hidden() const {
    if (attrs.contains("hidden"))
      return true;
    const auto aria = attrs.find("aria-hidden");
    if (aria != attrs.end() && utf8::to_ascii_lower(aria->second) == "true")
      return true;
    const auto style = attrs.find("style");
    if (style != attrs.end()) {
      const std::string low = utf8::to_ascii_lower(style->second);
      if (low.find("display:none") != std::string::npos ||
          low.find("display: none") != std::string::npos ||
          low.find("visibility:hidden") != std::string::npos ||
          low.find("visibility: hidden") != std::string::npos) {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] bool is_sidebar_class() const {
    for (const char* key : {"class", "id"}) {
      const auto it = attrs.find(key);
      if (it == attrs.end())
        continue;
      const std::string low = utf8::to_ascii_lower(it->second);
      for (std::string_view needle :
           {"sidebar", "navbar", "footer", "cookie", "breadcrumb", "menu"}) {
        if (low.find(needle) != std::string::npos)
          return true;
      }
    }
    return false;
  }
};

std::unique_ptr<DomNode> parse_html_dom(std::string_view html) {
  auto root = std::make_unique<DomNode>();
  root->tag = "document";
  DomNode* current = root.get();

  std::size_t pos = 0;
  while (pos < html.size()) {
    const std::size_t lt = html.find('<', pos);
    if (lt == std::string_view::npos) {
      auto txt = std::make_unique<DomNode>();
      txt->text = decode_entities(html.substr(pos));
      txt->parent = current;
      current->children.push_back(std::move(txt));
      break;
    }

    if (lt > pos) {
      auto txt = std::make_unique<DomNode>();
      txt->text = decode_entities(html.substr(pos, lt - pos));
      txt->parent = current;
      current->children.push_back(std::move(txt));
    }

    // Comment or doctype.
    if (html.substr(lt, 4) == "<!--") {
      const std::size_t end = html.find("-->", lt + 4);
      pos = (end == std::string_view::npos) ? html.size() : (end + 3);
      continue;
    }
    if (lt + 1 < html.size() && (html[lt + 1] == '!' || html[lt + 1] == '?')) {
      const std::size_t gt = html.find('>', lt + 1);
      pos = (gt == std::string_view::npos) ? html.size() : (gt + 1);
      continue;
    }

    const std::size_t gt = html.find('>', lt + 1);
    if (gt == std::string_view::npos)
      break;

    std::string_view tag_body = utf8::trim_ascii(html.substr(lt + 1, gt - lt - 1));
    pos = gt + 1;
    if (tag_body.empty())
      continue;

    // Closing tag.
    if (tag_body.front() == '/') {
      const std::string close_name = utf8::to_ascii_lower(utf8::trim_ascii(tag_body.substr(1)));
      DomNode* cursor = current;
      while (cursor && cursor != root.get()) {
        if (cursor->tag == close_name) {
          current = cursor->parent ? cursor->parent : root.get();
          break;
        }
        cursor = cursor->parent;
      }
      continue;
    }

    bool self_closing = false;
    if (!tag_body.empty() && tag_body.back() == '/') {
      self_closing = true;
      tag_body = utf8::trim_ascii(tag_body.substr(0, tag_body.size() - 1));
    }

    std::size_t name_end = 0;
    while (name_end < tag_body.size() && !utf8::is_ascii_whitespace(tag_body[name_end]) &&
           tag_body[name_end] != '/') {
      ++name_end;
    }
    const std::string tag_name = utf8::to_ascii_lower(tag_body.substr(0, name_end));
    if (tag_name.empty())
      continue;

    // Auto-close implicit HTML tags (<p>, <li>).
    if (tag_name == "p" && current->tag == "p" && current->parent) {
      current = current->parent;
    }
    if (tag_name == "li" && current->tag == "li" && current->parent) {
      current = current->parent;
    }

    auto node = std::make_unique<DomNode>();
    node->tag = tag_name;
    node->parent = current;

    // Parse attributes.
    std::size_t a = name_end;
    while (a < tag_body.size()) {
      while (a < tag_body.size() && utf8::is_ascii_whitespace(tag_body[a]))
        ++a;
      if (a >= tag_body.size())
        break;
      const std::size_t key_start = a;
      while (a < tag_body.size() && tag_body[a] != '=' && !utf8::is_ascii_whitespace(tag_body[a])) {
        ++a;
      }
      std::string key = utf8::to_ascii_lower(tag_body.substr(key_start, a - key_start));
      while (a < tag_body.size() && utf8::is_ascii_whitespace(tag_body[a]))
        ++a;
      std::string val;
      if (a < tag_body.size() && tag_body[a] == '=') {
        ++a;
        while (a < tag_body.size() && utf8::is_ascii_whitespace(tag_body[a]))
          ++a;
        if (a < tag_body.size() && (tag_body[a] == '"' || tag_body[a] == '\'')) {
          const char quote = tag_body[a++];
          const std::size_t v_start = a;
          while (a < tag_body.size() && tag_body[a] != quote)
            ++a;
          val = decode_entities(tag_body.substr(v_start, a - v_start));
          if (a < tag_body.size())
            ++a;
        } else {
          const std::size_t v_start = a;
          while (a < tag_body.size() && !utf8::is_ascii_whitespace(tag_body[a]))
            ++a;
          val = decode_entities(tag_body.substr(v_start, a - v_start));
        }
      }
      if (!key.empty()) {
        node->attrs[std::move(key)] = std::move(val);
      }
    }

    // Skip raw text content (<script>, <style>, etc.).
    if (is_raw_text_tag(tag_name) && !self_closing) {
      const std::string close_pat = "</" + tag_name;
      std::size_t search = pos;
      std::size_t found_close = std::string_view::npos;
      while (search < html.size()) {
        const std::size_t candidate = html.find('<', search);
        if (candidate == std::string_view::npos)
          break;
        if (utf8::to_ascii_lower(html.substr(candidate, close_pat.size())) == close_pat) {
          found_close = html.find('>', candidate + close_pat.size());
          break;
        }
        search = candidate + 1;
      }
      pos = (found_close == std::string_view::npos) ? html.size() : (found_close + 1);
      continue;
    }

    DomNode* inserted = node.get();
    current->children.push_back(std::move(node));
    if (!self_closing && !is_void_tag(tag_name)) {
      current = inserted;
    }
  }

  return root;
}

void find_all_by_tag(const DomNode* node, std::string_view tag, std::vector<const DomNode*>& out) {
  if (!node)
    return;
  if (node->tag == tag)
    out.push_back(node);
  for (const auto& ch : node->children) {
    find_all_by_tag(ch.get(), tag, out);
  }
}

void collect_plain_text(const DomNode* node, std::string& out, bool ignore_hidden = true) {
  if (!node)
    return;
  if (ignore_hidden && (node->is_hidden() || is_raw_text_tag(node->tag)))
    return;
  if (node->is_text()) {
    out.append(node->text);
    return;
  }
  for (const auto& ch : node->children) {
    collect_plain_text(ch.get(), out, ignore_hidden);
  }
}

std::string collapse_spaces(std::string_view s) {
  std::string out;
  bool last_ws = false;
  for (char c : s) {
    if (utf8::is_ascii_whitespace(c)) {
      if (!last_ws && !out.empty()) {
        out.push_back(' ');
        last_ws = true;
      }
    } else {
      out.push_back(c);
      last_ws = false;
    }
  }
  if (!out.empty() && out.back() == ' ')
    out.pop_back();
  return out;
}

void text_stats(const DomNode* node, std::size_t& total_chars, std::size_t& link_chars,
                bool inside_link) {
  if (!node || node->is_hidden() || is_boilerplate_tag(node->tag) || node->is_sidebar_class()) {
    return;
  }
  if (node->is_text()) {
    const std::size_t len = collapse_spaces(node->text).size();
    total_chars += len;
    if (inside_link)
      link_chars += len;
    return;
  }
  const bool next_link = inside_link || node->tag == "a";
  for (const auto& ch : node->children) {
    text_stats(ch.get(), total_chars, link_chars, next_link);
  }
}

std::size_t content_score(const DomNode* node) {
  std::size_t total = 0;
  std::size_t link = 0;
  text_stats(node, total, link, false);
  if (total <= link)
    return 0;
  return total - link;
}

const DomNode* choose_main_node(const DomNode* root) {
  std::vector<const DomNode*> articles;
  find_all_by_tag(root, "article", articles);
  const DomNode* best = nullptr;
  std::size_t best_score = 0;
  for (const auto* n : articles) {
    if (n->is_hidden())
      continue;
    const std::size_t sc = content_score(n);
    if (sc > best_score) {
      best_score = sc;
      best = n;
    }
  }
  if (best && best_score >= 40)
    return best;

  std::vector<const DomNode*> mains;
  find_all_by_tag(root, "main", mains);
  for (const auto* n : mains) {
    if (n->is_hidden())
      continue;
    const std::size_t sc = content_score(n);
    if (sc > best_score) {
      best_score = sc;
      best = n;
    }
  }
  if (best && best_score >= 40)
    return best;

  // Score direct container divs/sections.
  std::vector<const DomNode*> candidates;
  find_all_by_tag(root, "div", candidates);
  find_all_by_tag(root, "section", candidates);
  for (const auto* n : candidates) {
    if (n->is_hidden() || n->is_sidebar_class())
      continue;
    // Prefer leaf-ish content containers over the outer wrapper when scores tie closely.
    std::size_t direct_p_chars = 0;
    for (const auto& ch : n->children) {
      if (ch->tag == "p" || ch->tag == "h1" || ch->tag == "h2" || ch->tag == "h3" ||
          ch->tag == "pre" || ch->tag == "ul" || ch->tag == "ol") {
        std::string txt;
        collect_plain_text(ch.get(), txt);
        direct_p_chars += collapse_spaces(txt).size();
      }
    }
    const std::size_t sc = direct_p_chars;
    if (sc > best_score) {
      best_score = sc;
      best = n;
    }
  }
  if (best && best_score >= 40)
    return best;

  std::vector<const DomNode*> bodies;
  find_all_by_tag(root, "body", bodies);
  return bodies.empty() ? root : bodies.front();
}

void render_markdown(const DomNode* node, const url::ParsedUrl& base, std::string& out, bool in_pre,
                     bool inside_semantic_root, int list_index, int* ordered_counter) {
  if (!node || node->is_hidden() || is_raw_text_tag(node->tag))
    return;
  if (is_boilerplate_tag(node->tag) || node->is_sidebar_class())
    return;
  if (node->tag == "header" && !inside_semantic_root)
    return;

  if (node->is_text()) {
    if (in_pre) {
      out.append(node->text);
    } else {
      const std::string c = collapse_spaces(node->text);
      if (!c.empty()) {
        if (!out.empty() && out.back() != '\n' && out.back() != ' ' && out.back() != '(' &&
            out.back() != '[' && c.front() != ',' && c.front() != '.' && c.front() != ':' &&
            c.front() != ';' && c.front() != ')' && c.front() != ']') {
          out.push_back(' ');
        }
        out.append(c);
      }
    }
    return;
  }

  const std::string& t = node->tag;
  const bool next_sem = inside_semantic_root || t == "article" || t == "main";

  auto ensure_blank_line = [&]() {
    if (out.empty())
      return;
    while (!out.empty() && out.back() == ' ')
      out.pop_back();
    if (out.empty())
      return;
    if (out.back() != '\n') {
      out.append("\n\n");
    } else if (out.size() < 2 || out[out.size() - 2] != '\n') {
      out.push_back('\n');
    }
  };

  if (t == "h1" || t == "h2" || t == "h3" || t == "h4" || t == "h5" || t == "h6") {
    const int level = t[1] - '0';
    ensure_blank_line();
    out.append(static_cast<std::size_t>(level), '#');
    out.push_back(' ');
    for (const auto& ch : node->children) {
      render_markdown(ch.get(), base, out, false, next_sem, 0, nullptr);
    }
    out.append("\n\n");
    return;
  }

  if (t == "p" || t == "blockquote") {
    ensure_blank_line();
    if (t == "blockquote")
      out.append("> ");
    for (const auto& ch : node->children) {
      render_markdown(ch.get(), base, out, false, next_sem, 0, nullptr);
    }
    out.append("\n\n");
    return;
  }

  if (t == "br") {
    out.push_back('\n');
    return;
  }

  if (t == "pre") {
    ensure_blank_line();
    out.append("```\n");
    for (const auto& ch : node->children) {
      render_markdown(ch.get(), base, out, true, next_sem, 0, nullptr);
    }
    if (!out.empty() && out.back() != '\n')
      out.push_back('\n');
    out.append("```\n\n");
    return;
  }

  if (t == "code" && !in_pre) {
    out.push_back('`');
    for (const auto& ch : node->children) {
      render_markdown(ch.get(), base, out, true, next_sem, 0, nullptr);
    }
    out.push_back('`');
    return;
  }

  if (t == "ul") {
    ensure_blank_line();
    for (const auto& ch : node->children) {
      render_markdown(ch.get(), base, out, false, next_sem, 0, nullptr);
    }
    out.push_back('\n');
    return;
  }

  if (t == "ol") {
    ensure_blank_line();
    int counter = 1;
    for (const auto& ch : node->children) {
      render_markdown(ch.get(), base, out, false, next_sem, counter, &counter);
    }
    out.push_back('\n');
    return;
  }

  if (t == "li") {
    if (!out.empty() && out.back() != '\n')
      out.push_back('\n');
    if (ordered_counter != nullptr) {
      out.append(std::to_string(*ordered_counter) + ". ");
      ++(*ordered_counter);
    } else {
      out.append("- ");
    }
    (void)list_index;
    for (const auto& ch : node->children) {
      render_markdown(ch.get(), base, out, false, next_sem, 0, nullptr);
    }
    out.push_back('\n');
    return;
  }

  if (t == "a") {
    std::string label;
    for (const auto& ch : node->children) {
      render_markdown(ch.get(), base, label, in_pre, next_sem, 0, nullptr);
    }
    label = collapse_spaces(label);
    const auto href_it = node->attrs.find("href");
    if (href_it != node->attrs.end()) {
      if (const auto resolved = url::resolve_relative_url(base, href_it->second)) {
        if (!out.empty() && out.back() != '\n' && out.back() != ' ')
          out.push_back(' ');
        out.append("[" + (label.empty() ? *resolved : label) + "](" + *resolved + ")");
        return;
      }
    }
    if (!label.empty()) {
      if (!out.empty() && out.back() != '\n' && out.back() != ' ')
        out.push_back(' ');
      out.append(label);
    }
    return;
  }

  for (const auto& ch : node->children) {
    render_markdown(ch.get(), base, out, in_pre, next_sem, list_index, ordered_counter);
  }
}

std::string trim_excess_blank_lines(std::string_view md) {
  std::string out;
  int newlines = 0;
  for (char c : md) {
    if (c == '\n') {
      ++newlines;
      if (newlines <= 2)
        out.push_back(c);
    } else {
      newlines = 0;
      out.push_back(c);
    }
  }
  return std::string(utf8::trim_ascii(out));
}

} // namespace

Result<url::ParsedUrl, ProviderError> validate_url(std::string_view raw_url) {
  auto parsed = url::parse_http_url(raw_url);
  if (!parsed) {
    return Result<url::ParsedUrl, ProviderError>::err(
        failed("Use a public http:// or https:// URL without credentials."));
  }
  const auto& u = parsed.value();
  if (u.has_userinfo) {
    return Result<url::ParsedUrl, ProviderError>::err(
        failed("URLs containing credentials are not allowed."));
  }
  const std::uint16_t port = u.effective_port();
  if ((u.scheme == "http" && port != 80) || (u.scheme == "https" && port != 443)) {
    return Result<url::ParsedUrl, ProviderError>::err(
        failed("Only standard web ports (80 and 443) are supported."));
  }
  if (url::is_ip_literal(u.host) && !url::is_public_ip(u.host)) {
    return Result<url::ParsedUrl, ProviderError>::err(
        failed("Local or private network addresses cannot be read."));
  }
  return Result<url::ParsedUrl, ProviderError>::ok(u);
}

Result<void, ProviderError> validate_addresses(const std::vector<std::string>& resolved_ips) {
  if (resolved_ips.empty()) {
    return Result<void, ProviderError>::err(failed("Could not resolve the webpage host address."));
  }
  for (const auto& ip : resolved_ips) {
    if (!url::is_public_ip(ip)) {
      return Result<void, ProviderError>::err(
          failed("Webpage resolved to a private or non-public network address."));
    }
  }
  return Result<void, ProviderError>::ok();
}

Result<Webpage, ProviderError> extract_html_markdown(std::string_view html,
                                                     std::string_view requested_url,
                                                     std::string_view final_url) {
  if (!utf8::is_valid(html)) {
    return Result<Webpage, ProviderError>::err(
        failed("This webpage is not valid UTF-8 HTML and cannot be read."));
  }
  auto base = url::parse_http_url(final_url);
  if (!base) {
    return Result<Webpage, ProviderError>::err(failed("Invalid webpage URL."));
  }

  auto root = parse_html_dom(html);

  std::string title;
  std::vector<const DomNode*> title_nodes;
  find_all_by_tag(root.get(), "title", title_nodes);
  if (!title_nodes.empty()) {
    std::string raw_title;
    collect_plain_text(title_nodes.front(), raw_title, false);
    title = collapse_spaces(raw_title);
  }
  if (title.empty())
    title = base.value().host;

  // Reject Cloudflare/challenge and password login pages.
  const std::string lower_title = utf8::to_ascii_lower(title);
  if (lower_title.find("just a moment") != std::string::npos ||
      lower_title.find("attention required") != std::string::npos) {
    return Result<Webpage, ProviderError>::err(
        failed("This webpage is behind a verification challenge and cannot be read."));
  }

  std::vector<const DomNode*> inputs;
  find_all_by_tag(root.get(), "input", inputs);
  const bool has_password = std::any_of(inputs.begin(), inputs.end(), [](const DomNode* n) {
    const auto it = n->attrs.find("type");
    return it != n->attrs.end() && utf8::to_ascii_lower(it->second) == "password";
  });

  const DomNode* main_node = choose_main_node(root.get());
  const bool semantic_root = main_node && (main_node->tag == "article" || main_node->tag == "main");

  std::string raw_md;
  render_markdown(main_node, base.value(), raw_md, false, semantic_root, 0, nullptr);
  std::string md = trim_excess_blank_lines(raw_md);

  if (md.size() < 20) {
    if (has_password) {
      return Result<Webpage, ProviderError>::err(
          failed("This webpage appears to require a login."));
    }
    return Result<Webpage, ProviderError>::err(
        failed("This webpage did not contain readable text (it may require JavaScript)."));
  }

  bool truncated = false;
  if (md.size() > kMaxContentBytes) {
    md = utf8::bounded(md, kMaxContentBytes);
    truncated = true;
  }

  Webpage page;
  page.requested_url = std::string(requested_url);
  page.final_url = base.value().to_string();
  page.title = std::move(title);
  page.content = std::move(md);
  page.retrieved_at_utc = format_utc_rfc3339(std::chrono::system_clock::now());
  page.truncated = truncated;
  return Result<Webpage, ProviderError>::ok(std::move(page));
}

Result<Webpage, ProviderError> read(HttpClient& http, std::string_view raw_url,
                                    const CancellationToken& cancellation) {
  if (cancellation.is_cancelled()) {
    return Result<Webpage, ProviderError>::err(ProviderError::cancelled());
  }

  std::string current_url = std::string(raw_url);
  for (int hop = 0; hop <= kMaxRedirects; ++hop) {
    auto validated = validate_url(current_url);
    if (!validated)
      return Result<Webpage, ProviderError>::err(validated.error());
    const auto& parsed = validated.value();

    std::string pinned_ip;
    if (url::is_ip_literal(parsed.host)) {
      pinned_ip = parsed.host;
    } else {
      auto resolved = http.resolve_host_ips(parsed.host, parsed.effective_port());
      if (!resolved) {
        return Result<Webpage, ProviderError>::err(failed("Could not resolve webpage hostname."));
      }
      auto addr_ok = validate_addresses(resolved.value());
      if (!addr_ok)
        return Result<Webpage, ProviderError>::err(addr_ok.error());
      pinned_ip = resolved.value().front();
    }

    HttpRequest req;
    req.method = "GET";
    req.url = parsed.to_string();
    req.follow_redirects = false;
    req.disable_proxy = true;
    req.connect_timeout_ms = 5000;
    req.timeout_ms = 35000;
    req.max_response_bytes = kMaxBodyBytes;
    req.pinned_ip = pinned_ip;
    req.headers.emplace_back("Accept", "text/html,application/xhtml+xml;q=0.9");

    auto res = http.send(req, cancellation);
    if (!res) {
      if (res.error().kind == HttpError::Kind::Cancelled) {
        return Result<Webpage, ProviderError>::err(ProviderError::cancelled());
      }
      if (res.error().kind == HttpError::Kind::TooLarge) {
        return Result<Webpage, ProviderError>::err(failed("This webpage is too large to read."));
      }
      return Result<Webpage, ProviderError>::err(failed("Could not download this webpage."));
    }

    const int status = res.value().status_code;
    if (status >= 300 && status <= 399) {
      if (hop >= kMaxRedirects) {
        return Result<Webpage, ProviderError>::err(failed("Webpage redirected too many times."));
      }
      const std::string location = res.value().header_value("location");
      auto next = url::resolve_relative_url(parsed, location);
      if (!next.has_value()) {
        return Result<Webpage, ProviderError>::err(
            failed("Webpage redirected to an unsupported URL."));
      }
      current_url = std::move(*next);
      continue;
    }

    if (status < 200 || status >= 300) {
      return Result<Webpage, ProviderError>::err(
          failed("Webpage returned HTTP " + std::to_string(status) + "."));
    }

    const std::string ct = utf8::to_ascii_lower(res.value().header_value("content-type"));
    if (!ct.empty() && ct.find("text/html") == std::string::npos &&
        ct.find("application/xhtml+xml") == std::string::npos) {
      return Result<Webpage, ProviderError>::err(
          failed("Only HTML webpages are supported (received " + ct + ")."));
    }

    return extract_html_markdown(res.value().body, raw_url, parsed.to_string());
  }

  return Result<Webpage, ProviderError>::err(failed("Webpage redirected too many times."));
}

void to_json(nlohmann::json& j, const Webpage& page) {
  j = nlohmann::json{
      {"requested_url", page.requested_url},
      {"final_url", page.final_url},
      {"title", page.title},
      {"content", page.content},
      {"retrieved_at_utc", page.retrieved_at_utc},
      {"truncated", page.truncated},
  };
}

} // namespace snippet::core::webpage
