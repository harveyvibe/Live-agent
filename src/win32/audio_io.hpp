#pragma once

#include "core/endpointer.hpp"
#include "core/http_client.hpp"
#include "core/result.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace templlm::win32 {

struct VadOptions {
  std::uint32_t sample_rate = 16000;
  std::uint32_t silence_ms = 900;
  std::uint32_t min_speech_ms = 150;   // anything shorter is a click, and is ignored
  std::uint32_t max_record_ms = 30000; // longest utterance, and longest wait for one
  double energy_threshold = 0.015;
  std::uint32_t pre_roll_ms = 300;
  // When non-zero, on_pause fires once per pause of this length and on_resume if speech continues.
  // Both run on the capture thread and must return quickly.
  std::uint32_t pause_ms = 0;
  std::function<void(const std::vector<std::int16_t>&)> on_pause;
  std::function<void()> on_resume;
};

struct RecordedAudio {
  std::vector<std::int16_t> samples;
  std::uint32_t sample_rate = 16000;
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

// Records a single voice utterance from the default Windows audio input device
// using energy-based VAD that adapts to background noise, with pre-roll buffering and cancellation
// support.
class AudioRecorder {
public:
  AudioRecorder() = default;
  ~AudioRecorder() = default;

  AudioRecorder(const AudioRecorder&) = delete;
  AudioRecorder& operator=(const AudioRecorder&) = delete;

  [[nodiscard]] core::Result<RecordedAudio>
  record_utterance(const VadOptions& opts, const core::CancellationToken& cancel,
                   const std::function<void(float)>& on_level = {},
                   const std::function<void()>& on_speech_start = {});

private:
  core::voice::SpeechGate gate_; // the noise level learned in one turn helps the next
};

// Lightweight background microphone monitor that fires a callback when sustained
// RMS exceeds the configured threshold (e.g. ~180ms) for voice barge-in.
class BargeInMonitor {
public:
  BargeInMonitor();
  ~BargeInMonitor();

  BargeInMonitor(const BargeInMonitor&) = delete;
  BargeInMonitor& operator=(const BargeInMonitor&) = delete;

  [[nodiscard]] core::Result<void> start(double energy_threshold, std::function<void()> on_barge_in,
                                         std::uint32_t sustain_ms = 180,
                                         std::uint32_t sample_rate = 16000);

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
