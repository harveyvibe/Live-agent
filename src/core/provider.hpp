#pragma once

#include "core/http_client.hpp"
#include "core/prompt.hpp"
#include "core/result.hpp"

#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace templlm::core {

struct GenerationRequest {
  std::string model;
  std::vector<ChatMessage> messages;
  bool thinking = false;
  std::uint32_t context_tokens = 0;    // 0: provider default
  std::uint32_t max_output_tokens = 0; // 0: unlimited
  std::optional<double> temperature;   // empty: model default
  bool all_layers_on_gpu = false;      // Ollama otherwise holds back VRAM and runs some on the CPU
  std::string keep_alive;              // how long Ollama keeps the model loaded; empty: default
};

struct OcrGenerationOptions {
  std::uint32_t num_predict = 2048;
  std::uint32_t num_ctx = 16384;
};

enum class GenerationEventKind { Delta, Reset, GeneratingImage };

struct GenerationEvent {
  GenerationEventKind kind = GenerationEventKind::Delta;
  std::string text;
};

struct ModelInfo {
  std::string name;
  bool operator==(const ModelInfo& other) const = default;
};

struct ProviderError {
  enum class Kind { Unavailable, RequestFailed, InvalidResponse, Cancelled };
  Kind kind = Kind::RequestFailed;
  std::string message;

  [[nodiscard]] std::string user_message() const {
    switch (kind) {
    case Kind::Unavailable:
      return "Ollama is not available. Start Ollama, then try again.";
    case Kind::RequestFailed:
      return message;
    case Kind::InvalidResponse:
      return "Ollama returned an unreadable response. Try again.";
    case Kind::Cancelled:
      return "Generation cancelled.";
    }
    return message;
  }

  static ProviderError unavailable(std::string msg = "Ollama is unavailable.") {
    return ProviderError{Kind::Unavailable, std::move(msg)};
  }
  static ProviderError request_failed(std::string msg) {
    return ProviderError{Kind::RequestFailed, std::move(msg)};
  }
  static ProviderError invalid_response(std::string msg) {
    return ProviderError{Kind::InvalidResponse, std::move(msg)};
  }
  static ProviderError cancelled() {
    return ProviderError{Kind::Cancelled, "Generation cancelled."};
  }
};

using GenerationCallback = std::function<void(const GenerationEvent&)>;

class LlmProvider {
public:
  virtual ~LlmProvider() = default;

  [[nodiscard]] virtual Result<std::vector<ModelInfo>, ProviderError> list_models() = 0;

  [[nodiscard]] virtual Result<std::optional<bool>, ProviderError>
  supports_tools(const std::string& model, const CancellationToken& cancellation) = 0;

  [[nodiscard]] virtual Result<bool, ProviderError>
  supports_vision(const std::string& model, const CancellationToken& cancellation) = 0;

  [[nodiscard]] virtual Result<void, ProviderError>
  prepare_model(const std::string& model, const CancellationToken& cancellation,
                const std::function<void(bool)>& on_loading) = 0;

  [[nodiscard]] virtual Result<ChatMessage, ProviderError>
  stream_chat(const GenerationRequest& request, const CancellationToken& cancellation,
              const GenerationCallback& on_event, const std::vector<nlohmann::json>& tools) = 0;

  [[nodiscard]] virtual Result<void, ProviderError>
  stream_ocr(const std::string& model, const std::string& image_base64,
             const OcrGenerationOptions& options, const CancellationToken& cancellation,
             const GenerationCallback& on_event) = 0;
};

} // namespace templlm::core
