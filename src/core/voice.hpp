#pragma once

#include "core/http_client.hpp"
#include "core/result.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace templlm::core {

inline constexpr std::uint16_t kDefaultVoicePort = 31700;
[[nodiscard]] std::string default_voice_base_url();
inline constexpr std::string_view kDefaultSttModel = "small";
inline constexpr std::string_view kDefaultTtsModel = "auto";
inline constexpr std::string_view kDefaultTtsVoiceVi = "auto";
inline constexpr std::string_view kDefaultTtsVoiceEn = "af_heart";
inline constexpr std::string_view kDefaultLiveModel = "gemma4:e2b-it-qat";
// Live mode answers once this much silence follows speech, and starts working on the answer at the
// shorter pause so most of it is ready by then.
inline constexpr std::uint32_t kLiveSilenceMs = 480;
inline constexpr std::uint32_t kLivePauseMs = 200;
inline constexpr std::uint32_t kDefaultVadSilenceMs = 900;
inline constexpr std::uint32_t kMinVadSilenceMs = 300;
inline constexpr std::uint32_t kMaxVadSilenceMs = 3000;
inline constexpr double kDefaultVadThreshold = 0.015;
inline constexpr double kMinVadThreshold = 0.002;
inline constexpr double kMaxVadThreshold = 0.25;
inline constexpr double kDefaultTtsSpeed = 1.0;
inline constexpr double kMinTtsSpeed = 0.5;
inline constexpr double kMaxTtsSpeed = 2.0;

enum class TtsRouting { Auto, VieNeu, Kokoro, Custom };
enum class SpeechLanguage { Vietnamese, English };

struct VoiceConfig {
  bool auto_start_sidecar = true;
  // Low-latency conversation: fast local STT/TTS and an on-device Ollama model.
  bool live_mode = true;
  std::string live_model = std::string(kDefaultLiveModel); // empty: use the main chat backend
  std::string stt_base_url = default_voice_base_url();
  std::string stt_model = std::string(kDefaultSttModel);
  std::string tts_base_url = default_voice_base_url();
  TtsRouting tts_routing = TtsRouting::Auto;
  std::string tts_model = std::string(kDefaultTtsModel);
  std::string tts_voice_vi = std::string(kDefaultTtsVoiceVi);
  std::string tts_voice_en = std::string(kDefaultTtsVoiceEn);
  std::string tts_voice_custom;
  double tts_speed = kDefaultTtsSpeed;
  bool voice_web_search = false;
  bool voice_barge_in = false;
  std::uint32_t vad_silence_ms = kDefaultVadSilenceMs;
  double vad_threshold = kDefaultVadThreshold;
  std::string python_path;
  std::string skills_dir;
  std::string custom_system_prompt;

  [[nodiscard]] Result<VoiceConfig> normalized() const;
  bool operator==(const VoiceConfig& other) const = default;
};

[[nodiscard]] std::string to_string(TtsRouting routing);
void to_json(nlohmann::json& j, const VoiceConfig& v);
void from_json(const nlohmann::json& j, VoiceConfig& v);

namespace voice {

// Applies the live-mode engines and timing. Servers the user pointed elsewhere are left alone.
[[nodiscard]] VoiceConfig live_profile(const VoiceConfig& config);

struct TtsTarget {
  std::string model;
  std::string voice;
  SpeechLanguage language = SpeechLanguage::English;
  bool operator==(const TtsTarget& other) const = default;
};

// Detects whether a sentence contains Vietnamese text (including Vi-En code-switching).
[[nodiscard]] SpeechLanguage detect_speech_language(std::string_view text);

// Like detect_speech_language, but a text shorter than `min_words` without Vietnamese letters, such
// as "OK", says nothing about the language and keeps `previous`.
[[nodiscard]] SpeechLanguage follow_speech_language(std::string_view text,
                                                    std::optional<SpeechLanguage> previous,
                                                    std::size_t min_words);

// Resolves the TTS model & voice for a sentence based on VoiceConfig routing rules. Without a
// `language`, it is detected from the sentence alone.
[[nodiscard]] TtsTarget resolve_tts_target(const VoiceConfig& config, std::string_view sentence,
                                           std::optional<SpeechLanguage> language = std::nullopt);

// Strips markdown formatting, code fences, LaTeX markers, and URLs so TTS reads naturally.
[[nodiscard]] std::string sanitize_for_speech(std::string_view text);

// Whether a question may be about something on the screen, such as "can I delete this". A small
// model talks about the pointer whenever it is mentioned, so it must not be in every turn.
[[nodiscard]] bool may_refer_to_screen(std::string_view transcript);

// Whether a question is about what is next to the pointer, such as a picture, rather than the whole
// screen or window, or anything else.
[[nodiscard]] bool asks_about_pointer(std::string_view transcript);

// Whether the words seen around the pointer are missing from the text of the window, so that they
// must be part of a picture. `accessible_text` is what the window itself says; without
// `covers_content`, or with hardly any words, as on a photo, `looks_like_image` decides.
[[nodiscard]] bool points_at_picture(std::string_view nearby_words,
                                     std::string_view accessible_text, bool covers_content,
                                     bool looks_like_image);

// Introduces a picture the user points at; goes before the question, in place of screen_note. A
// small model answers from the page around the picture as soon as it is given that too.
[[nodiscard]] std::string picture_note(std::string_view nearby_words, std::string_view window);

// Whether a question is about how something looks, which text alone cannot answer.
[[nodiscard]] bool asks_about_picture(std::string_view transcript);

// Introduces the text of the shared window to the model; goes before the question. Long text loses
// its middle: titles are at the top, and the newest chat messages at the bottom.
[[nodiscard]] std::string screen_note(std::string_view window, std::string_view text);

// Appends what a small model needs to answer one spoken turn: the language to reply in, and the
// text and window title under the mouse pointer (both empty when the screen is not shared).
[[nodiscard]] std::string with_turn_context(std::string_view transcript, SpeechLanguage language,
                                            std::optional<SpeechLanguage> previous,
                                            std::string_view pointer_text,
                                            std::string_view pointer_window);

// Incrementally splits streamed LLM text into speakable sentences for low-latency TTS.
class SentenceChunker {
public:
  // With `eager_first`, the first chunk may end at a clause boundary instead of a full stop.
  explicit SentenceChunker(bool eager_first = false)
      : eager_first_(eager_first), waiting_for_first_(eager_first) {}
  [[nodiscard]] std::vector<std::string> push(std::string_view delta);
  [[nodiscard]] std::optional<std::string> flush();
  void reset();

private:
  std::string buffer_;
  bool eager_first_;
  bool waiting_for_first_;
};

// Encodes mono/stereo 16-bit PCM samples as a standard RIFF WAVE file.
[[nodiscard]] std::vector<std::uint8_t> encode_wav_pcm16(std::span<const std::int16_t> samples,
                                                         std::uint32_t sample_rate = 16000,
                                                         std::uint16_t channels = 1);

// Calls an OpenAI-compatible POST /audio/transcriptions endpoint with WAV audio.
[[nodiscard]] Result<std::string> transcribe_audio(HttpClient& http, const VoiceConfig& config,
                                                   std::span<const std::uint8_t> wav_bytes,
                                                   const std::optional<std::string>& api_key,
                                                   const CancellationToken& cancellation);

// Asks the bundled server how likely each 32 ms of 16 kHz audio is to be speech. Audio of one
// `session` is a continuous stream. Other speech servers do not offer this and return an error.
[[nodiscard]] Result<std::vector<float>>
speech_probabilities(HttpClient& http, const VoiceConfig& config, std::string_view session,
                     std::span<const std::int16_t> samples, const CancellationToken& cancellation);

// Calls an OpenAI-compatible POST /audio/speech endpoint and returns raw WAV bytes.
[[nodiscard]] Result<std::vector<std::uint8_t>>
synthesize_speech(HttpClient& http, const VoiceConfig& config, std::string_view sentence,
                  const std::optional<std::string>& api_key, const CancellationToken& cancellation,
                  std::optional<SpeechLanguage> language = std::nullopt);

} // namespace voice

} // namespace templlm::core
