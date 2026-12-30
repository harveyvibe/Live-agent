#pragma once

#include "core/endpointer.hpp"
#include "core/http_client.hpp"
#include "core/result.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace templlm::win32 {

inline constexpr std::uint32_t kMicrophoneRate = 16000; // Hz, mono

// Returns how likely each 512 samples of consecutive audio are to be speech, or nothing when it
// cannot tell right now.
using SpeechDetector =
    std::function<std::optional<std::vector<float>>(std::span<const std::int16_t>)>;

struct VadOptions {
  std::uint32_t silence_ms = 900;
  std::uint32_t min_speech_ms = 150;   // anything shorter is a click, and is ignored
  std::uint32_t max_record_ms = 30000; // longest utterance, and longest wait for one
  SpeechDetector detector;             // without one, loudness alone decides what is speech
  double energy_threshold = 0.015;
  std::optional<std::uint64_t> start_at; // stream position to listen from; default: now
  std::uint32_t pre_roll_ms = 400;
  // When non-zero, on_pause fires once per pause of this length and on_resume if speech continues.
  // Both run on the capture thread and must return quickly.
  std::uint32_t pause_ms = 0;
  std::function<void(const std::vector<std::int16_t>&)> on_pause;
  std::function<void()> on_resume;
};

struct RecordedAudio {
  std::vector<std::int16_t> samples;
  bool speech_detected = false;
  bool has_signal = false; // false when the device delivered nothing but digital silence
};

// True when Windows itself silences the default microphone (muted, or its volume at zero). Such a
// microphone still delivers near-silent audio, so recording alone cannot tell it from a quiet room.
[[nodiscard]] bool is_default_microphone_muted();

// Clears the Windows mute of the default microphone. Only call this when the user asks for it.
bool unmute_default_microphone();

// Peak level at the microphone itself, before Windows processes it. Needs an open recording.
[[nodiscard]] float default_microphone_peak();

// After a mute, the Windows audio engine can keep handing silence to every app although the
// microphone hears sound. Opening the device exclusively for a moment makes it start over. This
// interrupts other apps that record, so only call it once the engine is known to be stuck.
bool restart_microphone_stream();

// The default microphone, open for a whole conversation. A thread with audio priority moves the
// sound into memory, so that a busy CPU delays the conversation instead of tearing holes into it.
class MicrophoneStream {
public:
  MicrophoneStream();
  ~MicrophoneStream();
  MicrophoneStream(const MicrophoneStream&) = delete;
  MicrophoneStream& operator=(const MicrophoneStream&) = delete;

  // Does nothing while the stream runs on the current default device.
  [[nodiscard]] core::Result<void> start();
  void stop();

  // Samples captured so far; the position of the next one.
  [[nodiscard]] std::uint64_t position() const;
  // Waits for `count` samples from `position` on and moves it past them. Empty after a timeout, an
  // error once the stream has ended. Audio that is no longer in memory is skipped.
  [[nodiscard]] core::Result<std::vector<std::int16_t>>
  read(std::uint64_t& position, std::size_t count, std::uint32_t timeout_ms);
  // Holes in the audio since the last call.
  [[nodiscard]] std::uint32_t take_dropouts();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Takes single utterances, with a pre-roll, out of the microphone stream.
class AudioRecorder {
public:
  AudioRecorder() = default;
  ~AudioRecorder() = default;

  AudioRecorder(const AudioRecorder&) = delete;
  AudioRecorder& operator=(const AudioRecorder&) = delete;

  [[nodiscard]] core::Result<RecordedAudio>
  record_utterance(MicrophoneStream& microphone, const VadOptions& opts,
                   const core::CancellationToken& cancel,
                   const std::function<void(float)>& on_level = {},
                   const std::function<void()>& on_speech_start = {});

private:
  core::voice::SpeechGate gate_; // the noise level learned in one turn helps the next
};

// Listens while the assistant speaks and reports when the user talks over it.
class BargeInMonitor {
public:
  BargeInMonitor();
  ~BargeInMonitor();

  BargeInMonitor(const BargeInMonitor&) = delete;
  BargeInMonitor& operator=(const BargeInMonitor&) = delete;

  // `on_barge_in` runs on the monitor's thread with the stream position reached. The microphone
  // must outlive the monitor.
  [[nodiscard]] core::Result<void> start(MicrophoneStream& microphone, SpeechDetector detector,
                                         double sensitivity, std::function<float()> playback_level,
                                         std::function<void(std::uint64_t)> on_barge_in);

  void stop();
  [[nodiscard]] bool is_running() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Plays standard 16-bit PCM WAV audio through the default Windows output device
// in short chunks for live waveform metering and low-latency barge-in stops.
class AudioPlayer {
public:
  AudioPlayer();
  ~AudioPlayer();

  AudioPlayer(const AudioPlayer&) = delete;
  AudioPlayer& operator=(const AudioPlayer&) = delete;

  [[nodiscard]] core::Result<void> play_wav(std::span<const std::uint8_t> wav_bytes,
                                            const core::CancellationToken& cancel,
                                            const std::function<void(float)>& on_level = {});

  // Thread-safe; may be called from the UI thread while play_wav runs on a worker thread.
  void stop();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace templlm::win32
