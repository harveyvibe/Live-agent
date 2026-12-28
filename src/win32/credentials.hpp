#pragma once

#include "core/result.hpp"

#include <optional>
#include <string>

namespace snippet::win32 {

// Reads the optional You.com API key from Windows Credential Manager ("Snippet/You.com").
[[nodiscard]] core::Result<std::optional<std::string>> read_search_api_key();

// Writes (or deletes when nullopt/empty) the You.com API key in Windows Credential Manager.
// Never stores the key in settings.json or logs; zeroes temporary key memory after CredWriteW.
[[nodiscard]] core::Result<void> write_search_api_key(const std::optional<std::string>& raw_key);

} // namespace snippet::win32
