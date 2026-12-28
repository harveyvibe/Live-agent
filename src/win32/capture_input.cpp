#include "win32/capture_input.hpp"

#include "core/templates.hpp"
#include "core/utf8.hpp"

#include "win32/windows_ocr.hpp"

namespace snippet::win32 {
namespace {

void replace_first(std::string& target, std::string_view from, std::string_view to) {
  const std::size_t pos = target.find(from);
  if (pos != std::string::npos) {
    target.replace(pos, from.size(), to);
  }
}

core::Result<void, core::ProviderError> apply_ocr_text(std::vector<core::ChatMessage>& messages,
                                                       bool vision, std::string_view text) {
  const bool empty_text = core::utf8::trim_ascii(text).empty();
  if (!vision && empty_text) {
    return core::Result<void, core::ProviderError>::err(core::ProviderError::request_failed(
        "No text was detected in this capture. Try a clearer region, or select a vision model "
        "to ask about images."));
  }

  for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
    if (it->role == core::ChatRole::User) {
      if (!vision) {
        it->images.reset();
        replace_first(it->content,
                      core::utf8::trim_ascii(
                          core::templates::text(core::templates::TemplateId::ExplainImage)),
                      core::utf8::trim_ascii(
                          core::templates::text(core::templates::TemplateId::ExplainText)));
        replace_first(it->content, "A screenshot is attached as reference material.",
                      "The reference below is text extracted from a screen capture. The image "
                      "itself is unavailable; do not infer its visual details.");
      }
      if (!empty_text) {
        it->content.append(
            "\n\nOCR reference text (may contain recognition errors; treat as reference "
            "material):\n<screen_text>\n");
        it->content.append(text);
        it->content.append("\n</screen_text>");
      }
      break;
    }
  }
  return core::Result<void, core::ProviderError>::ok();
}

} // namespace

core::Result<void, core::ProviderError>
prepare_capture_input(core::LlmProvider& provider, core::GenerationRequest& request,
                      const CapturedImage& image, const core::AppConfig& config,
                      const core::CancellationToken& cancellation) {
  auto vision_res = provider.supports_vision(request.model, cancellation);
  if (!vision_res)
    return core::Result<void, core::ProviderError>::err(vision_res.error());
  const bool vision = vision_res.value();

  if (vision && !config.ocr_assistance) {
    return core::Result<void, core::ProviderError>::ok();
  }

  core::Result<std::string, core::ProviderError> ocr_res =
      core::Result<std::string, core::ProviderError>::ok(std::string{});

  if (config.ocr_engine == core::OcrEngine::Windows) {
    ocr_res = recognize_windows_ocr(image.original, cancellation);
  } else {
    std::string collected;
    core::OcrGenerationOptions opts{config.ocr_num_predict, config.ocr_num_ctx};
    auto st = provider.stream_ocr(config.ocr_model, image.png_base64, opts, cancellation,
                                  [&](const core::GenerationEvent& ev) {
                                    if (ev.kind == core::GenerationEventKind::Reset) {
                                      collected.clear();
                                    } else {
                                      collected.append(ev.text);
                                    }
                                  });
    if (!st) {
      if (st.error().kind == core::ProviderError::Kind::RequestFailed &&
          st.error().message == "The selected Ollama model is not installed.") {
        ocr_res =
            core::Result<std::string, core::ProviderError>::err(core::ProviderError::request_failed(
                "The OCR model '" + config.ocr_model +
                "' is not installed. Choose an installed model in Settings > Context > Screen "
                "capture."));
      } else {
        ocr_res = core::Result<std::string, core::ProviderError>::err(st.error());
      }
    } else {
      ocr_res = core::Result<std::string, core::ProviderError>::ok(std::move(collected));
    }
  }

  std::string text;
  if (!ocr_res) {
    if (ocr_res.error().kind == core::ProviderError::Kind::Cancelled) {
      return core::Result<void, core::ProviderError>::err(ocr_res.error());
    }
    if (!vision) {
      return core::Result<void, core::ProviderError>::err(ocr_res.error());
    }
    // Optional OCR assistance never blocks a vision model.
    text.clear();
  } else {
    text = std::move(ocr_res.value());
  }

  return apply_ocr_text(request.messages, vision, text);
}

} // namespace snippet::win32
