#include "core/endpointer.hpp"

#include <algorithm>

namespace templlm::core::voice {
namespace {

constexpr double kOverFloor = 2.5;
constexpr double kQuietRoom = 0.6;     // how far a silent room may lower the threshold
constexpr double kLoudestFloor = 0.12; // ordinary speech must still get through
constexpr double kDigitalSilence = 1e-4;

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

Endpointer::Event Endpointer::push(double level, std::uint32_t ms) {
  // A device that is still starting delivers zeros, which say nothing about the room. Later zeros
  // are real: a noise-suppressing microphone sends them between words.
  if (!has_signal_ && level <= kDigitalSilence)
    return Event::None;
  has_signal_ = true;

  const bool speech = gate_.push(level, ms, options_.sensitivity);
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

} // namespace templlm::core::voice
