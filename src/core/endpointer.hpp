#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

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

// Finds where an utterance starts, pauses and ends from a stream of microphone levels. A voice
// activity model decides what is speech when its probability is given; loudness does otherwise.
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
  [[nodiscard]] Event push(double level, std::uint32_t ms,
                           std::optional<double> speech_probability = std::nullopt);

private:
  Options options_;
  SpeechGate& gate_;
  bool has_signal_ = false;
  bool speaking_ = false;
  bool paused_ = false;
  std::uint32_t since_start_ms_ = 0;
  std::uint32_t last_speech_ms_ = 0;
};

// Decides whether the user is talking over the assistant. The microphone also hears the
// loudspeakers, and to a voice activity model that is speech too, so the start of every reply is
// used to learn how loud the echo is; only a clearly louder voice counts.
class EchoGuard {
public:
  void begin_reply();
  // `playback` is the level being played now. True once the user has talked for long enough.
  [[nodiscard]] bool push(double microphone, double playback, bool speech, std::uint32_t ms);

private:
  double coupling_ = 0.0; // microphone level per unit of playback level
  double recent_ = 0.0;   // playback level, falling off as slowly as an echo does
  double loudest_echo_ = 0.0;
  double loudest_playback_ = 0.0;
  std::uint32_t learned_ms_ = 0;
  std::uint32_t talking_ms_ = 0;
};

} // namespace templlm::core::voice
