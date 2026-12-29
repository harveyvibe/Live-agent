#pragma once

#include "core/http_client.hpp"
#include "core/openai_protocol.hpp"
#include "core/provider.hpp"
#include "core/timing.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace templlm::win32 {

// Concrete OpenAI-compatible HTTP provider using any core::HttpClient (WinHttpClient in
// production, mock client in tests). Works with any server implementing GET /models and
// POST /chat/completions (streaming SSE or JSON).
class OpenAiProvider final : public core::LlmProvider {
public:
  OpenAiProvider(core::HttpClient& http, std::string base_url,
                 std::optional<std::string> api_key = std::nullopt, core::TimingTrace trace = {});

  [[nodiscard]] static core::Result<OpenAiProvider, core::ProviderError>
  create(core::HttpClient& http, std::string_view base_url,
         std::optional<std::string> api_key = std::nullopt, core::TimingTrace trace = {});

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
  void attach_auth(core::HttpRequest& req) const;

  core::HttpClient& http_;
  std::string base_url_;
  std::optional<std::string> api_key_;
  core::TimingTrace trace_;
};

} // namespace templlm::win32
