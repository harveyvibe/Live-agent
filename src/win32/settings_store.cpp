#include "win32/settings_store.hpp"

#include "win32/credentials.hpp"
#include "win32/win_utils.hpp"

#include <fstream>
#include <sstream>

namespace snippet::win32 {

SettingsStore::SettingsStore(std::filesystem::path file_path, core::AppConfig config)
    : file_path_(std::move(file_path)), mutex_(std::make_unique<std::mutex>()),
      config_(std::move(config)) {}

SettingsStore::SettingsStore(std::filesystem::path file_path)
    : file_path_(std::move(file_path)), mutex_(std::make_unique<std::mutex>()) {}

core::Result<SettingsStore> SettingsStore::load_default() {
  const auto dir = app_config_dir();
  const auto path = dir / L"settings.json";
  // Carry settings over from the app's previous name.
  const auto legacy = dir.parent_path() / L"com.snippet.app" / L"settings.json";
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) && std::filesystem::exists(legacy, ec)) {
    std::filesystem::create_directories(dir, ec);
    std::filesystem::copy_file(legacy, path, ec);
  }
  return load_from(path);
}

core::Result<SettingsStore> SettingsStore::load_from(std::filesystem::path file_path) {
  core::AppConfig cfg;
  if (std::filesystem::exists(file_path)) {
    std::ifstream in(file_path, std::ios::in | std::ios::binary);
    if (!in) {
      return core::Result<SettingsStore>::err("TempLLM could not read its saved settings file.");
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    const auto parsed = nlohmann::json::parse(ss.str(), nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
      return core::Result<SettingsStore>::err("Saved settings.json contains invalid JSON.");
    }
    auto loaded = parsed.get<core::AppConfig>().normalized();
    if (!loaded) {
      return core::Result<SettingsStore>::err(loaded.error());
    }
    cfg = std::move(loaded.value());
  }
  return core::Result<SettingsStore>::ok(SettingsStore(std::move(file_path), std::move(cfg)));
}

core::Result<core::SettingsSnapshot> SettingsStore::snapshot() const {
  core::AppConfig copy;
  {
    std::lock_guard<std::mutex> lock(*mutex_);
    copy = config_;
  }
  const std::string env_model = get_env_utf8(core::kModelOverrideEnv);
  std::optional<std::string> env_opt;
  if (!env_model.empty())
    env_opt = env_model;

  bool has_key = false;
  auto key_res = read_search_api_key();
  if (key_res && key_res.value().has_value()) {
    has_key = true;
  }

  bool has_openai_key = false;
  auto openai_key_res = read_openai_api_key();
  if (openai_key_res && openai_key_res.value().has_value()) {
    has_openai_key = true;
  }
  return core::Result<core::SettingsSnapshot>::ok(
      core::make_settings_snapshot(copy, std::move(env_opt), has_key, has_openai_key));
}

core::Result<core::SettingsSnapshot> SettingsStore::update(const core::AppConfig& config) {
  auto norm = config.normalized();
  if (!norm) {
    return core::Result<core::SettingsSnapshot>::err(norm.error());
  }

  std::error_code ec;
  if (file_path_.has_parent_path()) {
    std::filesystem::create_directories(file_path_.parent_path(), ec);
    if (ec) {
      return core::Result<core::SettingsSnapshot>::err(
          "TempLLM could not create settings directory: " + ec.message());
    }
  }

  const std::string serialized = nlohmann::json(norm.value()).dump(2);
  std::filesystem::path tmp_path = file_path_;
  tmp_path += L".tmp";

  {
    std::ofstream out(tmp_path, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!out) {
      return core::Result<core::SettingsSnapshot>::err(
          "TempLLM could not write temporary settings file.");
    }
    out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
    out.flush();
    if (!out) {
      std::filesystem::remove(tmp_path, ec);
      return core::Result<core::SettingsSnapshot>::err("TempLLM could not flush settings.json.");
    }
  }

  if (!MoveFileExW(tmp_path.c_str(), file_path_.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::filesystem::remove(tmp_path, ec);
    return core::Result<core::SettingsSnapshot>::err(
        "TempLLM could not replace settings.json atomically.");
  }

  {
    std::lock_guard<std::mutex> lock(*mutex_);
    config_ = std::move(norm.value());
  }
  return snapshot();
}

} // namespace snippet::win32
