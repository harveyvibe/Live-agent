#pragma once

#include "core/result.hpp"

#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace templlm::core::templates {

enum class TemplateId {
  Ocr,
  Voice,
};

struct Template {
  TemplateId id = TemplateId::Voice;
  std::string_view name;
  std::string_view source;
};

struct RenderError {
  enum class Kind { MissingValue, UnclosedPlaceholder };
  Kind kind = Kind::MissingValue;
  std::string_view template_name;
  std::string key;

  [[nodiscard]] std::string message() const;
  bool operator==(const RenderError& other) const = default;
};

using Binding = std::pair<std::string_view, std::string_view>;

[[nodiscard]] const Template& get(TemplateId id);
[[nodiscard]] std::span<const Template> all();

// Normalizes CRLF to LF and omits only trailing newlines (preserving intentional
// leading whitespace/blank lines used to separate sections).
[[nodiscard]] std::string text(TemplateId id);

// Literal single-pass {{key}} substitution. Values containing {{...}} stay literal.
[[nodiscard]] Result<std::string, RenderError> render(const Template& tpl,
                                                      std::span<const Binding> values);
[[nodiscard]] Result<std::string, RenderError> render(TemplateId id,
                                                      std::span<const Binding> values);

} // namespace templlm::core::templates
