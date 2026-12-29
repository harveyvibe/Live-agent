#include "core/templates.hpp"

#include "core/utf8.hpp"

#include <array>

#include "embedded_prompts.hpp"

namespace templlm::core::templates {
namespace {

constexpr std::array<Template, 2> kCatalog = {{
    {TemplateId::Ocr, "ocr", prompts::raw::kOCR},
    {TemplateId::Voice, "voice", prompts::raw::kVOICE},
}};

std::string normalize_template_text(std::string_view raw) {
  std::string normalized = utf8::normalize_lf(raw);
  while (!normalized.empty() && normalized.back() == '\n') {
    normalized.pop_back();
  }
  return normalized;
}

} // namespace

std::string RenderError::message() const {
  if (kind == Kind::MissingValue) {
    return "Missing {{" + key + "}} value in prompt template " + std::string(template_name);
  }
  return "Unclosed placeholder in prompt template " + std::string(template_name);
}

const Template& get(TemplateId id) {
  for (const auto& entry : kCatalog) {
    if (entry.id == id)
      return entry;
  }
  return kCatalog[0];
}

std::span<const Template> all() {
  return kCatalog;
}

std::string text(TemplateId id) {
  return normalize_template_text(get(id).source);
}

Result<std::string, RenderError> render(const Template& tpl, std::span<const Binding> values) {
  const std::string source = normalize_template_text(tpl.source);
  std::string_view rest = source;
  std::string out;
  out.reserve(source.size());

  while (true) {
    const std::size_t open = rest.find("{{");
    if (open == std::string_view::npos) {
      out.append(rest);
      break;
    }
    out.append(rest.substr(0, open));
    const std::string_view after_open = rest.substr(open + 2);
    const std::size_t close = after_open.find("}}");
    if (close == std::string_view::npos) {
      return Result<std::string, RenderError>::err(
          RenderError{RenderError::Kind::UnclosedPlaceholder, tpl.name, ""});
    }
    const std::string_view key = utf8::trim_ascii(after_open.substr(0, close));
    bool found = false;
    for (const auto& [name, val] : values) {
      if (name == key) {
        out.append(val);
        found = true;
        break;
      }
    }
    if (!found) {
      return Result<std::string, RenderError>::err(
          RenderError{RenderError::Kind::MissingValue, tpl.name, std::string(key)});
    }
    rest = after_open.substr(close + 2);
  }

  return Result<std::string, RenderError>::ok(std::move(out));
}

Result<std::string, RenderError> render(TemplateId id, std::span<const Binding> values) {
  return render(get(id), values);
}

} // namespace templlm::core::templates
