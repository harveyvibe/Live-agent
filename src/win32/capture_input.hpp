#pragma once

#include "core/provider.hpp"
#include "core/result.hpp"
#include "core/settings.hpp"

#include "win32/screen_capture.hpp"

namespace snippet::win32 {

// Adapts a captured screenshot to the selected chat model:
// - Vision models receive the image directly (plus OCR text if ocr_assistance is enabled).
// - Text-only models receive OCR text only, with the image stripped from the request.
[[nodiscard]] core::Result<void, core::ProviderError>
prepare_capture_input(core::LlmProvider& provider, core::GenerationRequest& request,
                      const CapturedImage& image, const core::AppConfig& config,
                      const core::CancellationToken& cancellation);

} // namespace snippet::win32
