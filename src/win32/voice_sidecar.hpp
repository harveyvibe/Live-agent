#pragma once

#include "core/http_client.hpp"
#include "core/result.hpp"
#include "core/voice.hpp"

#include "win32/win_utils.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace templlm::win32 {

struct VoiceSidecarOptions {
  std::string base_url = core::default_voice_base_url();
  std::string python_path;
  std::filesystem::path script_path;
  std::string preload_stt;
};

// Manages the local Python voice sidecar process (voice/server.py) with a Win32
// Job Object so the sidecar terminates cleanly whenever LiveAgent exits.
class VoiceSidecar {
public:
  VoiceSidecar() = default;
  ~VoiceSidecar();

  VoiceSidecar(const VoiceSidecar&) = delete;
  VoiceSidecar& operator=(const VoiceSidecar&) = delete;

  [[nodiscard]] static bool is_local_url(std::string_view url);
  [[nodiscard]] static std::optional<std::uint16_t> extract_local_port(std::string_view url);

  [[nodiscard]] core::Result<void>
  ensure_running(const VoiceSidecarOptions& opts, const core::CancellationToken& cancel,
                 const std::function<void(const std::string&)>& on_status = {});

  void stop();
  [[nodiscard]] bool is_running() const;

private:
  mutable std::mutex mutex_;
  std::atomic<bool> stop_requested_{false};
  HANDLE process_ = nullptr;
  HANDLE job_ = nullptr;
};

} // namespace templlm::win32
