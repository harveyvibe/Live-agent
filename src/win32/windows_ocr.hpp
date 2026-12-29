#pragma once

#include "core/http_client.hpp"
#include "core/provider.hpp"
#include "core/result.hpp"

#include "win32/screen_capture.hpp"

#include <cstdint>
#include <string>

namespace templlm::win32 {

// Scales captures within the OCR engine limit (up to 1.5x) and pads tiny strips (<80px)
// with the top-left edge pixel color for reliable recognition.
[[nodiscard]] core::Result<BgraImage> prepare_ocr_image(const BgraImage& src,
                                                        std::uint32_t max_dimension = 2048);

// Runs local Windows OCR (Windows.Media.Ocr.OcrEngine via headless WinRT PowerShell runner)
// on a temporary PNG deleted via RAII. Honors cancellation by terminating the runner process.
[[nodiscard]] core::Result<std::string, core::ProviderError>
recognize_windows_ocr(const BgraImage& image, const core::CancellationToken& cancellation);

} // namespace templlm::win32
