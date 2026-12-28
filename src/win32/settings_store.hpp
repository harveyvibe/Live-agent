#pragma once

#include "core/result.hpp"
#include "core/settings.hpp"

#include <filesystem>
#include <memory>
#include <mutex>

namespace snippet::win32 {

class SettingsStore {
public:
  explicit SettingsStore(std::filesystem::path file_path);

  SettingsStore(SettingsStore&&) noexcept = default;
  SettingsStore& operator=(SettingsStore&&) noexcept = default;
  SettingsStore(const SettingsStore&) = delete;
  SettingsStore& operator=(const SettingsStore&) = delete;

  [[nodiscard]] static core::Result<SettingsStore> load_default();
  [[nodiscard]] static core::Result<SettingsStore> load_from(std::filesystem::path file_path);

  [[nodiscard]] core::Result<core::SettingsSnapshot> snapshot() const;
  [[nodiscard]] core::Result<core::SettingsSnapshot> update(const core::AppConfig& config);
  [[nodiscard]] const std::filesystem::path& file_path() const noexcept { return file_path_; }

private:
  SettingsStore(std::filesystem::path file_path, core::AppConfig config);

  std::filesystem::path file_path_;
  mutable std::unique_ptr<std::mutex> mutex_;
  core::AppConfig config_;
};

} // namespace snippet::win32
