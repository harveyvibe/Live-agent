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

namespace templlm::win32 {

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
  // Runs alongside transcription, to wake an idle GPU before the reply is requested.
  std::function<void(const core::CancellationToken&)> warm_up;
  // Language of the previous turn, which an ambiguous "OK" continues.
  std::optional<core::SpeechLanguage> previous_language;
  // Turns the transcript into the full message list; nullopt skips the turn.
  std::function<std::optional<std::vector<core::ChatMessage>>(const std::string&,
                                                              core::SpeechLanguage)>
      build_messages;
  std::function<core::Result<core::ChatMessage, core::ProviderError>(
      std::vector<core::ChatMessage>, const core::CancellationToken&,
      const core::GenerationCallback&)>
      chat;
  std::function<void(const std::vector<std::uint8_t>&, const core::CancellationToken&)> play;
  std::function<void(VoiceTurnStage)> on_stage;
  // Tries to bring a failed local speech server back. Called at most once per turn; true retries
  // the sentence that failed.
  std::function<bool(const core::CancellationToken&)> recover_speech;
};

struct VoiceTurnResult {
  std::string user_text; // empty when nothing intelligible was said
  core::SpeechLanguage language = core::SpeechLanguage::Vietnamese; // what the user spoke
  std::string reply; // when cancelled, only the part that was played
  std::string error; // a speech failure is reported only when nothing at all could be played
  bool played_audio = false;
};

// Runs one turn: speech-to-text, streamed reply, and sentence-by-sentence speech. Synthesis and
// generation overlap with playback. Blocks until the reply was spoken or `cancel` fires.
[[nodiscard]] VoiceTurnResult run_voice_turn(const VoiceTurnOptions& options,
                                             const std::vector<std::int16_t>& samples,
                                             std::uint32_t sample_rate, PlaybackGate& gate,
                                             const core::CancellationToken& cancel);

} // namespace templlm::win32
