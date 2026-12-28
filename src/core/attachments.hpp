#pragma once

#include "core/result.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <vector>

namespace snippet::core {

inline constexpr std::size_t kMaxAttachmentFileBytes = 512 * 1024;
inline constexpr std::size_t kMaxAttachmentTotalBytes = 2 * 1024 * 1024;
inline constexpr std::size_t kMaxAttachmentFiles = 5;
inline constexpr std::size_t kMaxAttachmentExcerptBytes = 6000;
inline constexpr std::size_t kMaxAttachmentReadLines = 120;

struct AttachmentInfo {
  std::string file_id;
  std::string name;
  std::size_t size_bytes = 0;
  std::size_t total_lines = 0;
  bool operator==(const AttachmentInfo& other) const = default;
};

struct FileExcerpt {
  std::string file_id;
  std::string name;
  std::size_t start_line = 1;
  std::size_t end_line = 1;
  std::size_t total_lines = 1;
  std::string content;
  bool truncated = false;

  [[nodiscard]] Result<std::string> evidence(std::size_t budget) const;
};

class Attachments {
public:
  void clear();
  [[nodiscard]] std::vector<AttachmentInfo> infos() const;
  [[nodiscard]] Result<std::vector<AttachmentInfo>> add(std::string name,
                                                        std::span<const std::uint8_t> bytes);
  [[nodiscard]] Result<std::vector<AttachmentInfo>> remove(std::string_view file_id);
  [[nodiscard]] Result<FileExcerpt> read(std::string_view file_id, std::size_t start_line,
                                         std::size_t line_count) const;

private:
  struct Entry {
    AttachmentInfo info;
    std::shared_ptr<const std::string> text;
  };

  std::uint64_t next_id_ = 0;
  std::vector<Entry> files_;
};

void to_json(nlohmann::json& j, const AttachmentInfo& info);
void to_json(nlohmann::json& j, const FileExcerpt& excerpt);

} // namespace snippet::core
