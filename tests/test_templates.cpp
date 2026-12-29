#include "core/templates.hpp"

#include <array>
#include <doctest/doctest.h>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace templlm::core::templates;

TEST_CASE("Voice and OCR templates have unique names and render cleanly") {
  const auto catalog = all();
  REQUIRE(catalog.size() == 2u);

  std::set<std::string_view> names;
  for (const auto& tpl : catalog) {
    CHECK(!tpl.name.empty());
    CHECK(names.insert(tpl.name).second);
    CHECK(get(tpl.id).name == tpl.name);

    const auto rendered = render(tpl.id, {});
    REQUIRE(rendered.is_ok());
    CHECK(!rendered.value().empty());
    CHECK(rendered.value().find("{{") == std::string::npos);
  }
}

TEST_CASE("Template render performs single-pass literal substitution") {
  const Template tpl{TemplateId::Voice, "test/single-pass",
                     "Query: {{instruction}} | Tail: {{suffix}}"};
  const std::array<Binding, 2> bindings = {{
      {"instruction", "explain {{suffix}} literally"},
      {"suffix", "DONE"},
  }};
  const auto res = render(tpl, bindings);
  REQUIRE(res.is_ok());
  CHECK(res.value() == "Query: explain {{suffix}} literally | Tail: DONE");

  const Template nested{TemplateId::Voice, "test/no-recurse", "Input={{instruction}}"};
  const std::array<Binding, 1> nested_bindings = {{{"instruction", "{{missing_key}}"}}};
  const auto nested_res = render(nested, nested_bindings);
  REQUIRE(nested_res.is_ok());
  CHECK(nested_res.value() == "Input={{missing_key}}");
}

TEST_CASE("Template normalization converts CRLF and trims trailing newlines only") {
  const Template tpl{TemplateId::Voice, "test/normalize",
                     "  \nLeading line\r\nLine {{val}}\r\n\r\n"};
  const std::array<Binding, 1> bindings = {{{"val", "2"}}};
  const auto res = render(tpl, bindings);
  REQUIRE(res.is_ok());
  CHECK(res.value() == "  \nLeading line\nLine 2");
}

TEST_CASE("Template render reports UnclosedPlaceholder errors") {
  const Template broken{TemplateId::Voice, "test/broken", "Hello {{name"};
  const auto unclosed = render(broken, {});
  REQUIRE(unclosed.is_err());
  CHECK(unclosed.error().kind == RenderError::Kind::UnclosedPlaceholder);
  CHECK(unclosed.error().template_name == "test/broken");
  CHECK(unclosed.error().message().find("Unclosed") != std::string::npos);
}
