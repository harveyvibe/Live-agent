#pragma once

#include "core/http_client.hpp"
#include "core/ollama_protocol.hpp"
#include "core/provider.hpp"
#include "core/timing.hpp"

#include <string>
#include <string_view>

namespace templlm::win32 {

// Concrete Ollama HTTP provider using any core::HttpClient (WinHttpClient in production,
// mock client in tests).
class OllamaProvider final : public core::LlmProvider {
public:
  OllamaProvider(core::HttpClient& http, std::string base_url, core::TimingTrace trace = {});

  [[nodiscard]] static core::Result<OllamaProvider, core::ProviderError>
  create(core::HttpClient& http, std::string_view base_url, core::TimingTrace trace = {});

  // Starts the installed Ollama if the base URL is its default address and nothing answers there,
  // and waits until it does. Requests do this themselves; calling it early only saves time.
  void start_local_server(const core::CancellationToken& cancellation);

  [[nodiscard]] const std::string& base_url() const noexcept { return base_url_; }

  [[nodiscard]] core::Result<std::vector<core::ModelInfo>, core::ProviderError>
  list_models() override;

  [[nodiscard]] core::Result<std::optional<bool>, core::ProviderError>
  supports_tools(const std::string& model, const core::CancellationToken& cancellation) override;

  [[nodiscard]] core::Result<bool, core::ProviderError>
  supports_vision(const std::string& model, const core::CancellationToken& cancellation) override;

  [[nodiscard]] core::Result<void, core::ProviderError>
  prepare_model(const std::string& model, const core::CancellationToken& cancellation,
                const std::function<void(bool)>& on_loading) override;

  [[nodiscard]] core::Result<core::ChatMessage, core::ProviderError>
  stream_chat(const core::GenerationRequest& request, const core::CancellationToken& cancellation,
              const core::GenerationCallback& on_event,
              const std::vector<nlohmann::json>& tools) override;

  [[nodiscard]] core::Result<void, core::ProviderError>
  stream_ocr(const std::string& model, const std::string& image_base64,
             const core::OcrGenerationOptions& options, const core::CancellationToken& cancellation,
             const core::GenerationCallback& on_event) override;

private:
  [[nodiscard]] std::string endpoint(std::string_view path) const;
  [[nodiscard]] core::Result<nlohmann::json, core::ProviderError>
  fetch_show_metadata(const std::string& model, const core::CancellationToken& cancellation);

  core::HttpClient& http_;
  std::string base_url_;
  core::TimingTrace trace_;
};

} // namespace templlm::win32
