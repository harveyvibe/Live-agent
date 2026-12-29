#include "core/base64.hpp"

#include <array>

namespace templlm::core::base64 {
namespace {

constexpr std::string_view kAlphabet =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

constexpr std::array<int, 256> make_decode_table() {
  std::array<int, 256> table{};
  table.fill(-1);
  for (int i = 0; i < 64; ++i) {
    table[static_cast<unsigned char>(kAlphabet[static_cast<std::size_t>(i)])] = i;
  }
  return table;
}

constexpr auto kDecodeTable = make_decode_table();

} // namespace

std::string encode(std::span<const std::uint8_t> bytes) {
  std::string out;
  out.reserve(((bytes.size() + 2) / 3) * 4);

  std::size_t i = 0;
  while (i + 2 < bytes.size()) {
    const std::uint32_t triple = (static_cast<std::uint32_t>(bytes[i]) << 16) |
                                 (static_cast<std::uint32_t>(bytes[i + 1]) << 8) |
                                 static_cast<std::uint32_t>(bytes[i + 2]);
    out.push_back(kAlphabet[(triple >> 18) & 0x3F]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3F]);
    out.push_back(kAlphabet[(triple >> 6) & 0x3F]);
    out.push_back(kAlphabet[triple & 0x3F]);
    i += 3;
  }

  const std::size_t rem = bytes.size() - i;
  if (rem == 1) {
    const std::uint32_t triple = static_cast<std::uint32_t>(bytes[i]) << 16;
    out.push_back(kAlphabet[(triple >> 18) & 0x3F]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3F]);
    out.push_back('=');
    out.push_back('=');
  } else if (rem == 2) {
    const std::uint32_t triple = (static_cast<std::uint32_t>(bytes[i]) << 16) |
                                 (static_cast<std::uint32_t>(bytes[i + 1]) << 8);
    out.push_back(kAlphabet[(triple >> 18) & 0x3F]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3F]);
    out.push_back(kAlphabet[(triple >> 6) & 0x3F]);
    out.push_back('=');
  }

  return out;
}

std::string encode(std::string_view text) {
  return encode(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()),
                                              text.size()));
}

Result<std::vector<std::uint8_t>> decode(std::string_view encoded) {
  std::vector<std::uint8_t> out;
  out.reserve((encoded.size() / 4) * 3);

  std::uint32_t buf = 0;
  int bits = 0;
  int pad = 0;

  for (char ch : encoded) {
    if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') {
      continue;
    }
    if (ch == '=') {
      ++pad;
      if (pad > 2) {
        return Result<std::vector<std::uint8_t>>::err("Invalid base64 padding.");
      }
      continue;
    }
    if (pad > 0) {
      return Result<std::vector<std::uint8_t>>::err("Invalid base64 data after padding.");
    }
    const int val = kDecodeTable[static_cast<unsigned char>(ch)];
    if (val < 0) {
      return Result<std::vector<std::uint8_t>>::err("Invalid base64 character.");
    }
    buf = (buf << 6) | static_cast<std::uint32_t>(val);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<std::uint8_t>((buf >> bits) & 0xFF));
    }
  }

  return Result<std::vector<std::uint8_t>>::ok(std::move(out));
}

} // namespace templlm::core::base64
