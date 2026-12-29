#include "core/skills.hpp"

#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <string>

using namespace snippet::core;

namespace {

struct TempDirGuard {
  std::filesystem::path path;
  explicit TempDirGuard(std::string_view suffix) {
    path = std::filesystem::temp_directory_path() / ("templlm_skills_test_" + std::string(suffix));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path, ec);
  }
  ~TempDirGuard() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

} // namespace

TEST_CASE("Empty or missing skills directory produces zero-token catalog") {
  TempDirGuard dir("empty");
  CHECK(skills::discover_skills(dir.path).empty());
  CHECK(skills::format_skills_catalog({}).empty());
  CHECK(skills::discover_skills(dir.path / "does_not_exist").empty());
}

TEST_CASE("Skills discovery parses YAML frontmatter and blocks path traversal") {
  TempDirGuard dir("valid");
  const auto skill_dir = dir.path / "daily-brief";
  std::filesystem::create_directories(skill_dir);
  {
    std::ofstream out(skill_dir / "SKILL.md", std::ios::binary);
    out << "---\nname: daily-brief\ndescription: \"Summarize my morning priorities\"\n---\n"
        << "# Daily Brief\nKeep it under 3 bullets.\n";
  }

  const auto found = skills::discover_skills(dir.path);
  REQUIRE(found.size() == 1u);
  CHECK(found[0].name == "daily-brief");
  CHECK(found[0].description == "Summarize my morning priorities");

  const std::string catalog = skills::format_skills_catalog(found);
  CHECK(catalog.find("- daily-brief: Summarize my morning priorities") != std::string::npos);

  const auto content = skills::read_skill_content(dir.path, "daily-brief");
  REQUIRE(content.is_ok());
  CHECK(content.value().find("Keep it under 3 bullets.") != std::string::npos);

  CHECK(skills::read_skill_content(dir.path, "../secret").is_err());
  CHECK(skills::read_skill_content(dir.path, "a/b").is_err());
  CHECK(skills::read_skill_content(dir.path, "missing").is_err());
  CHECK(skills::is_path_within_skills(dir.path, skill_dir / "SKILL.md"));
  CHECK_FALSE(skills::is_path_within_skills(dir.path, dir.path.parent_path() / "outside.md"));
}
