#include "core/endpointer.hpp"

#include <algorithm>
#include <cmath>

namespace templlm::core::voice {
namespace {

constexpr double kOverFloor = 2.5;
constexpr double kQuietRoom = 0.6;     // how far a silent room may lower the threshold
constexpr double kLoudestFloor = 0.12; // ordinary speech must still get through
constexpr double kDigitalSilence = 1e-4;

// Silero's usual pair: harder to start than to continue, so that a word does not flicker.
constexpr double kSpeechStarts = 0.5;
constexpr double kSpeechContinues = 0.35;

constexpr std::uint32_t kLearnEchoMs = 600;
constexpr std::uint32_t kTalkOverMs = 250;
constexpr double kEchoDecayPerMs = 0.996; // to a third within 0.3 s
constexpr double kEchoMargin = 2.0;
constexpr double kAudiblePlayback = 0.01;
constexpr double kQuietestVoice = 0.006;

} // namespace

bool SpeechGate::push(double level, std::uint32_t ms, double sensitivity) {
  const double audible = std::max(level, kDigitalSilence);
  quietest_ = block_ms_ == 0 ? audible : std::min(quietest_, audible);
  block_ms_ += ms;
  if (block_ms_ >= kBlockMs) {
    blocks_[next_] = quietest_;
    next_ = (next_ + 1) % blocks_.size();
    block_ms_ = 0;
  }
  return level >= threshold(sensitivity);
}

double SpeechGate::threshold(double sensitivity) const {
  // The user may be talking from the first moment, so a floor needs a second of evidence.
  if (blocks_[kMinBlocks - 1] == 0.0)
    return sensitivity;
  double floor = blocks_[0];
  for (const double block : blocks_) {
    if (block > 0.0)
      floor = std::min(floor, block);
  }
  return std::clamp(floor * kOverFloor, sensitivity * kQuietRoom,
                    std::max(sensitivity, kLoudestFloor));
}

Endpointer::Event Endpointer::push(double level, std::uint32_t ms,
                                   std::optional<double> speech_probability) {
  // A device that is still starting delivers zeros, which say nothing about the room. Later zeros
  // are real: a noise-suppressing microphone sends them between words.
  if (!has_signal_ && !speech_probability && level <= kDigitalSilence)
    return Event::None;
  has_signal_ = true;

  // The gate keeps learning the room even while the model decides, in case the model drops out.
  const bool loud = gate_.push(level, ms, options_.sensitivity);
  const bool speech = speech_probability
                          ? *speech_probability >= (speaking_ ? kSpeechContinues : kSpeechStarts)
                          : loud;
  if (!speaking_) {
    if (!speech)
      return Event::None;
    speaking_ = true;
    paused_ = false;
    since_start_ms_ = ms;
    last_speech_ms_ = ms;
    return Event::Start;
  }

  since_start_ms_ += ms;
  if (speech) {
    last_speech_ms_ = since_start_ms_;
    if (paused_) {
      paused_ = false;
      return Event::Resume;
    }
    return Event::None;
  }

  const std::uint32_t silence = since_start_ms_ - last_speech_ms_;
  const bool long_enough = last_speech_ms_ >= options_.min_speech_ms;
  if (silence >= options_.silence_ms) {
    speaking_ = false;
    return long_enough ? Event::End : Event::Discard;
  }
  if (options_.pause_ms > 0 && !paused_ && long_enough && silence >= options_.pause_ms) {
    paused_ = true;
    return Event::Pause;
  }
  return Event::None;
}

void EchoGuard::begin_reply() {
  coupling_ *= 0.7; // the volume may have been turned down since
  loudest_echo_ = loudest_playback_ = 0.0;
  learned_ms_ = 0;
  talking_ms_ = 0;
}

bool EchoGuard::push(double microphone, double playback, bool speech, std::uint32_t ms) {
  recent_ = std::max(playback, recent_ * std::pow(kEchoDecayPerMs, ms));
  if (learned_ms_ < kLearnEchoMs) {
    if (recent_ >= kAudiblePlayback) {
      // Peak against peak: in a soft syllable the microphone hears the room, not the echo.
      loudest_echo_ = std::max(loudest_echo_, microphone);
      loudest_playback_ = std::max(loudest_playback_, recent_);
      learned_ms_ += ms;
      if (learned_ms_ >= kLearnEchoMs)
        coupling_ = std::max(coupling_, loudest_echo_ / loudest_playback_);
    }
    return false;
  }
  const double echo = coupling_ * recent_;
  if (speech && microphone > std::max(kEchoMargin * echo, kQuietestVoice))
    talking_ms_ += ms;
  else
    talking_ms_ -= std::min(talking_ms_, ms / 2); // syllables dip; a cough does not add up
  return talking_ms_ >= kTalkOverMs;
}

} // namespace templlm::core::voice
