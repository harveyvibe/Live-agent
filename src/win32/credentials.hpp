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

// Reads/writes optional Voice (STT/TTS) API key from Windows Credential Manager
// ("Snippet/VoiceApiKey") for users connecting to remote OpenAI/Groq/ElevenLabs endpoints.
[[nodiscard]] core::Result<std::optional<std::string>> read_voice_api_key();
[[nodiscard]] core::Result<void> write_voice_api_key(const std::optional<std::string>& raw_key);

// Reads/writes optional OpenAI-compatible chat API key from Windows Credential Manager
// ("Snippet/OpenAiApiKey").
[[nodiscard]] core::Result<std::optional<std::string>> read_openai_api_key();
[[nodiscard]] core::Result<void> write_openai_api_key(const std::optional<std::string>& raw_key);

} // namespace snippet::win32
