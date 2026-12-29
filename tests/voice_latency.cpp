// Measures a live voice turn through the production code, without a microphone or speakers.
//   voice_latency <sidecar /v1 url> <ollama url> <model> <question.wav>... [--screen]
// The clock starts when speech ends and stops when the first audio would reach the speakers, so the
// silence needed to decide that the user is done is included.
#include "win32/ollama_provider.hpp"
#include "win32/screen_share.hpp"
#include "win32/voice_turn.hpp"
#include "win32/winhttp_client.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>

using namespace templlm;
using Clock = std::chrono::steady_clock;

namespace {

// Expects the canonical 44-byte header, 16 kHz mono PCM16.
std::vector<std::int16_t> read_samples(const char* path) {
  std::ifstream in(path, std::ios::binary);
  std::vector<char> bytes((std::istreambuf_iterator<char>(in)), {});
  if (bytes.size() <= 44)
    return {};
  std::vector<std::int16_t> samples((bytes.size() - 44) / 2);
  std::memcpy(samples.data(), bytes.data() + 44, samples.size() * 2);
  return samples;
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 5)
    return 2;
  const std::string ollama_url = argv[2];
  const std::string model = argv[3];
  std::vector<const char*> files(argv + 4, argv + argc);
  const bool screen = std::strcmp(files.back(), "--screen") == 0;
  if (screen)
    files.pop_back();

  core::VoiceConfig config;
  config.stt_base_url = argv[1];
  config.tts_base_url = argv[1];
  config = core::voice::live_profile(config);

  auto chat = [&](std::vector<core::ChatMessage> messages, std::uint32_t limit,
                  const core::CancellationToken& cancel, const core::GenerationCallback& on_event) {
    win32::WinHttpClient http;
    auto provider = win32::OllamaProvider::create(http, ollama_url);
    core::GenerationRequest request;
    request.model = model;
    request.messages = std::move(messages);
    request.context_tokens = 4096;
    request.max_output_tokens = limit;
    request.all_layers_on_gpu = true;
    request.temperature = 0.3;
    request.keep_alive = "30m";
    return provider.value().stream_chat(request, cancel, on_event, {});
  };

  auto history = core::build_voice_prompt("Xin chào").value();
  const core::CancellationToken cancel;
  if (auto warm = chat(history, 1, cancel, {}); !warm) {
    std::printf("model: %s\n", warm.error().user_message().c_str());
    return 1;
  }
  history.pop_back();

  win32::ScreenShare share;
  if (screen) {
    share.start(2000, 1024);
    while (share.latest().empty())
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  std::vector<long long> latencies;
  std::optional<core::SpeechLanguage> language;
  for (const char* file : files) {
    const auto samples = read_samples(file);
    const std::string frame = share.latest();
    auto user = [&frame](std::string text) {
      core::ChatMessage message;
      message.role = core::ChatRole::User;
      message.content = std::move(text);
      if (!frame.empty())
        message.images = std::vector<std::string>{frame};
      return message;
    };

    // The user talks for as long as the clip lasts; the app prefills the prompt meanwhile.
    auto opening = history;
    opening.push_back(user({}));
    std::thread prefill([&, opening] { (void)chat(opening, 1, cancel, {}); });
    std::this_thread::sleep_for(std::chrono::milliseconds(samples.size() / 16));

    const auto end_of_speech = Clock::now();
    auto elapsed = [&] {
      return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - end_of_speech)
          .count();
    };
    long long thinking = 0;
    long long first_token = 0;
    long long first_audio = 0;
    win32::PlaybackGate gate;
    win32::VoiceTurnOptions turn;
    turn.voice = config;
    turn.eager_first_clause = true;
    turn.previous_language = language;
    turn.build_messages = [&](const std::string& text, core::SpeechLanguage spoken) {
      auto messages = history;
      messages.push_back(user(core::voice::with_turn_context(text, spoken, language, {}, {})));
      return std::optional(messages);
    };
    turn.warm_up = [&](const core::CancellationToken& token) { (void)chat(opening, 1, token, {}); };
    turn.chat = [&](std::vector<core::ChatMessage> messages, const core::CancellationToken& token,
                    const core::GenerationCallback& on_event) {
      return chat(std::move(messages), 220, token, [&](const core::GenerationEvent& event) {
        if (first_token == 0)
          first_token = elapsed();
        on_event(event);
      });
    };
    turn.on_stage = [&](win32::VoiceTurnStage stage) {
      if (stage == win32::VoiceTurnStage::Thinking)
        thinking = elapsed();
    };
    turn.play = [&](const std::vector<std::uint8_t>&, const core::CancellationToken&) {
      if (first_audio == 0)
        first_audio = elapsed();
    };

    std::this_thread::sleep_for(std::chrono::milliseconds(core::kLivePauseMs));
    std::thread end_of_turn([&] {
      std::this_thread::sleep_for(
          std::chrono::milliseconds(config.vad_silence_ms - core::kLivePauseMs));
      gate.open();
    });
    const auto result = win32::run_voice_turn(turn, samples, 16000, gate, cancel);
    end_of_turn.join();
    prefill.join();
    std::printf("first audio %lld ms (transcript %lld, first token %lld)\n  Q: %s\n  A: %s\n",
                first_audio, thinking, first_token, result.user_text.c_str(),
                result.error.empty() ? result.reply.c_str() : result.error.c_str());
    std::fflush(stdout);
    if (!result.error.empty())
      return 1;
    latencies.push_back(first_audio);
    language = result.language;

    core::ChatMessage asked;
    asked.role = core::ChatRole::User;
    asked.content = result.user_text;
    history.push_back(asked);
    core::ChatMessage reply;
    reply.role = core::ChatRole::Assistant;
    reply.content = result.reply;
    history.push_back(reply);
  }
  std::sort(latencies.begin(), latencies.end());
  std::printf("median %lld ms, worst %lld ms over %zu turns\n", latencies[latencies.size() / 2],
              latencies.back(), latencies.size());
  return 0;
}
