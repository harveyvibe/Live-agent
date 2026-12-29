#pragma once

#include "core/http_client.hpp"
#include "core/prompt.hpp"
#include "core/provider.hpp"
#include "core/voice.hpp"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace snippet::win32 {

// Holds back the audio of a reply that was started before the user had clearly finished speaking.
class PlaybackGate {
public:
  void open();
  [[nodiscard]] bool is_open() const;
  // Blocks until open() or cancellation. Returns false when cancelled.
  [[nodiscard]] bool wait(const core::CancellationToken& cancel);

private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  bool open_ = false;
};

enum class VoiceTurnStage { Transcribing, Thinking, Speaking };

struct VoiceTurnOptions {
  core::VoiceConfig voice;
  std::optional<std::string> api_key;
  // Speak the first clause without waiting for the end of the first sentence.
  bool eager_first_clause = false;
  // Turns the transcript into the full message list; nullopt skips the turn.
  std::function<std::optional<std::vector<core::ChatMessage>>(const std::string&)> build_messages;
  std::function<core::Result<core::ChatMessage, core::ProviderError>(
      std::vector<core::ChatMessage>, const core::CancellationToken&,
      const core::GenerationCallback&)>
      chat;
  std::function<void(const std::vector<std::uint8_t>&, const core::CancellationToken&)> play;
  std::function<void(VoiceTurnStage)> on_stage;
};

struct VoiceTurnResult {
  std::string user_text; // empty when nothing intelligible was said
  std::string reply;
  std::string error;
};

// Runs one turn: speech-to-text, streamed reply, and sentence-by-sentence speech. Synthesis and
// generation overlap with playback. Blocks until the reply was spoken or `cancel` fires.
[[nodiscard]] VoiceTurnResult run_voice_turn(const VoiceTurnOptions& options,
                                             const std::vector<std::int16_t>& samples,
                                             std::uint32_t sample_rate, PlaybackGate& gate,
                                             const core::CancellationToken& cancel);

} // namespace snippet::win32
