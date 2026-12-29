#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace templlm::core::voice {

// Tells speech from steady background noise. The quietest moment of the last two seconds is taken
// as the noise floor: speech always has short gaps, a fan does not. Keep one instance for as long
// as the microphone stays the same, so that the floor is already known when recording restarts.
class SpeechGate {
public:
  [[nodiscard]] bool push(double level, std::uint32_t ms, double sensitivity);
  [[nodiscard]] double threshold(double sensitivity) const;

private:
  static constexpr std::uint32_t kBlockMs = 150;
  static constexpr std::size_t kMinBlocks = 7;
  std::array<double, 14> blocks_{}; // quietest level per block; 0 marks an unused entry
  std::size_t next_ = 0;
  double quietest_ = 0.0;
  std::uint32_t block_ms_ = 0;
};

// Finds where an utterance starts, pauses and ends from a stream of microphone levels.
class Endpointer {
public:
  struct Options {
    double sensitivity = 0.015; // level that counts as speech in ordinary surroundings
    std::uint32_t silence_ms = 900;
    std::uint32_t min_speech_ms = 150;
    std::uint32_t pause_ms = 0; // 0: do not report pauses
  };
  enum class Event {
    None,
    Start,
    Pause,
    Resume,
    End,
    Discard, // it was only a click or a knock; waiting for speech again
  };

  Endpointer(const Options& options, SpeechGate& gate) : options_(options), gate_(gate) {}
  [[nodiscard]] Event push(double level, std::uint32_t ms);

private:
  Options options_;
  SpeechGate& gate_;
  bool has_signal_ = false;
  bool speaking_ = false;
  bool paused_ = false;
  std::uint32_t since_start_ms_ = 0;
  std::uint32_t last_speech_ms_ = 0;
};

} // namespace templlm::core::voice
