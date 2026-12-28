#pragma once

#include "core/result.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace snippet::core::base64 {

[[nodiscard]] std::string encode(std::span<const std::uint8_t> bytes);
[[nodiscard]] std::string encode(std::string_view text);
[[nodiscard]] Result<std::vector<std::uint8_t>> decode(std::string_view encoded);

} // namespace snippet::core::base64
