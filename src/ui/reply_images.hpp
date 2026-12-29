#pragma once

#include "core/http_client.hpp"

#include <filesystem>
#include <map>
#include <memory>

namespace Gdiplus {
class Bitmap;
}

namespace templlm::ui {

struct ReplyImage {
  std::shared_ptr<Gdiplus::Bitmap> bitmap;
  std::vector<std::uint8_t> original;
  std::wstring extension;

  [[nodiscard]] bool save(const std::filesystem::path& path) const;
  [[nodiscard]] std::vector<std::uint8_t> clipboard_dib() const;
};

using ReplyImages = std::map<std::string, std::shared_ptr<ReplyImage>>;

// Run on the turn worker. Replace embedded data URLs with short, turn-local references.
ReplyImages load_reply_images(std::string& markdown, core::HttpClient& http,
                              const core::CancellationToken& cancel,
                              const std::vector<std::filesystem::path>& roots);

} // namespace templlm::ui
