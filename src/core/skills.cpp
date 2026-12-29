#include "core/skills.hpp"

#include "core/utf8.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace snippet::core::skills {
namespace {

std::string strip_yaml_quotes(std::string_view raw) {
  std::string_view trimmed = utf8::trim_ascii(raw);
  if (trimmed.size() >= 2 && ((trimmed.front() == '"' && trimmed.back() == '"') ||
                              (trimmed.front() == '\'' && trimmed.back() == '\''))) {
    trimmed = trimmed.substr(1, trimmed.size() - 2);
  }
  return std::string(trimmed);
}

void parse_frontmatter(std::string_view content, std::string& name_out, std::string& desc_out) {
  const std::string normalized = utf8::normalize_lf(content);
  std::string_view sv(normalized);
  if (!sv.starts_with("---\n"))
    return;
  sv.remove_prefix(4);
  const std::size_t end = sv.find("\n---");
  if (end == std::string_view::npos)
    return;
  const std::string_view block = sv.substr(0, end);

  std::size_t pos = 0;
  while (pos < block.size()) {
    const std::size_t nl = block.find('\n', pos);
    const std::string_view line =
        (nl == std::string_view::npos) ? block.substr(pos) : block.substr(pos, nl - pos);
    const std::size_t colon = line.find(':');
    if (colon != std::string_view::npos) {
      const std::string key = utf8::to_ascii_lower(utf8::trim_ascii(line.substr(0, colon)));
      const std::string val = strip_yaml_quotes(line.substr(colon + 1));
      if (key == "name" && !val.empty()) {
        name_out = val;
      } else if (key == "description" && !val.empty()) {
        desc_out = val;
      }
    }
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1;
  }
}

std::string read_bounded_file(const std::filesystem::path& file_path, std::size_t max_bytes) {
  std::ifstream in(file_path, std::ios::in | std::ios::binary);
  if (!in)
    return {};
  std::string out(max_bytes, '\0');
  in.read(out.data(), static_cast<std::streamsize>(max_bytes));
  out.resize(static_cast<std::size_t>(in.gcount()));
  return out;
}

} // namespace

std::vector<SkillSummary> discover_skills(const std::filesystem::path& skills_root) {
  std::vector<SkillSummary> out;
  std::error_code ec;
  if (skills_root.empty() || !std::filesystem::exists(skills_root, ec) ||
      !std::filesystem::is_directory(skills_root, ec)) {
    return out;
  }

  for (std::filesystem::directory_iterator it(skills_root, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::error_code entry_ec;
    if (!it->is_directory(entry_ec))
      continue;
    const std::filesystem::path skill_md = it->path() / "SKILL.md";
    if (!std::filesystem::is_regular_file(skill_md, entry_ec))
      continue;

    const std::string dir_name = it->path().filename().string();
    const std::string header_text = read_bounded_file(skill_md, 4096);

    SkillSummary summary;
    summary.dir_name = dir_name;
    summary.name = dir_name;
    summary.skill_file = skill_md;
    parse_frontmatter(header_text, summary.name, summary.description);
    if (summary.description.size() > 160) {
      summary.description = utf8::bounded(summary.description, 160);
    }
    out.push_back(std::move(summary));
  }

  std::sort(out.begin(), out.end(),
            [](const SkillSummary& a, const SkillSummary& b) { return a.name < b.name; });
  return out;
}

std::string format_skills_catalog(std::span<const SkillSummary> skills) {
  if (skills.empty())
    return {};

  std::string out = "Optional skills (read SKILL.md only when clearly relevant to the user's "
                    "request; otherwise answer directly):\n";
  for (const auto& s : skills) {
    out.append("- ");
    out.append(s.name);
    if (!s.description.empty()) {
      out.append(": ");
      out.append(s.description);
    }
    out.push_back('\n');
  }
  return out;
}

bool is_path_within_skills(const std::filesystem::path& skills_root,
                           const std::filesystem::path& candidate_path) {
  std::error_code ec;
  const auto canon_root = std::filesystem::weakly_canonical(skills_root, ec);
  if (ec || canon_root.empty())
    return false;
  const auto canon_cand = std::filesystem::weakly_canonical(candidate_path, ec);
  if (ec || canon_cand.empty())
    return false;

  auto root_it = canon_root.begin();
  auto cand_it = canon_cand.begin();
  for (; root_it != canon_root.end(); ++root_it, ++cand_it) {
    if (cand_it == canon_cand.end() || *root_it != *cand_it)
      return false;
  }
  return cand_it != canon_cand.end();
}

Result<std::string> read_skill_content(const std::filesystem::path& skills_root,
                                       std::string_view skill_name, std::size_t max_bytes) {
  const std::string_view trimmed = utf8::trim_ascii(skill_name);
  if (trimmed.empty() || trimmed.find("..") != std::string_view::npos ||
      trimmed.find('/') != std::string_view::npos || trimmed.find('\\') != std::string_view::npos) {
    return Result<std::string>::err("Invalid skill name.");
  }

  const auto catalog = discover_skills(skills_root);
  const std::filesystem::path* target = nullptr;
  for (const auto& s : catalog) {
    if (s.name == trimmed || s.dir_name == trimmed) {
      target = &s.skill_file;
      break;
    }
  }
  if (!target) {
    return Result<std::string>::err("Skill not found: " + std::string(trimmed));
  }
  if (!is_path_within_skills(skills_root, *target)) {
    return Result<std::string>::err("Skill path is outside the skills directory.");
  }

  const std::string content = read_bounded_file(*target, max_bytes);
  if (content.empty()) {
    return Result<std::string>::err("Could not read skill file.");
  }
  return Result<std::string>::ok(content);
}

} // namespace snippet::core::skills
