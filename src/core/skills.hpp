#pragma once

#include "core/result.hpp"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace snippet::core::skills {

inline constexpr std::size_t kMaxSkillFileBytes = 24000;

struct SkillSummary {
  std::string name;
  std::string description;
  std::string dir_name;
  std::filesystem::path skill_file;

  bool operator==(const SkillSummary& other) const = default;
};

// Discovers <skills_root>/<dir>/SKILL.md files and parses YAML frontmatter (name & description).
// Returns an empty vector if skills_root does not exist or contains no valid skills.
[[nodiscard]] std::vector<SkillSummary> discover_skills(const std::filesystem::path& skills_root);

// Formats a minimal on-demand catalog for the system prompt.
// Returns an empty string (0 tokens) when skills is empty.
[[nodiscard]] std::string format_skills_catalog(std::span<const SkillSummary> skills);

// Safely reads a skill's SKILL.md by skill name or directory name, preventing path traversal.
[[nodiscard]] Result<std::string> read_skill_content(const std::filesystem::path& skills_root,
                                                     std::string_view skill_name,
                                                     std::size_t max_bytes = kMaxSkillFileBytes);

// Verifies that candidate_path resolves strictly inside skills_root.
[[nodiscard]] bool is_path_within_skills(const std::filesystem::path& skills_root,
                                         const std::filesystem::path& candidate_path);

} // namespace snippet::core::skills
