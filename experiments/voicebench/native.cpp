// Replay one mono PCM16 utterance through the production voice turn without a microphone or
// speaker.
#include "win32/ollama_provider.hpp"
#include "win32/voice_turn.hpp"
#include "win32/winhttp_client.hpp"

#include <chrono>
#include <fstream>
#include <iostream>

using namespace templlm;

int main(int argc, char** argv) {
  if (argc != 4)
    return 2;
  std::ifstream input(argv[2], std::ios::binary | std::ios::ate);
  const std::streamoff size = input.tellg();
  if (size <= 0 || size % 2 || size > 10000000)
    return 2;
  std::vector<std::int16_t> pcm(static_cast<std::size_t>(size / 2));
  if (!input.seekg(0).read(reinterpret_cast<char*>(pcm.data()), size))
    return 2;

  using Clock = std::chrono::steady_clock;
  Clock::time_point start;
  auto ms = [&] { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); };
  double heard = 0, token = 0, audio = 0;
  int clips = 0;
  win32::VoiceTurnOptions turn;
  turn.voice = core::voice::live_profile({});
  turn.eager_first_clause = true;
  turn.build_messages =
      [](const std::string& text,
         core::SpeechLanguage lang) -> std::optional<std::vector<core::ChatMessage>> {
    if (text.empty())
      return std::nullopt;
    return core::build_voice_prompt(core::voice::with_turn_context(text, lang, {}, {}, {}), {}, {})
        .value();
  };
  auto chat = [&](std::vector<core::ChatMessage> messages, const core::CancellationToken& cancel,
                  const core::GenerationCallback& emit, std::uint32_t limit) {
    win32::WinHttpClient http;
    auto provider = win32::OllamaProvider::create(http, "http://127.0.0.1:11434");
    core::GenerationRequest req;
    req.messages = std::move(messages);
    req.model = argv[1];
    req.context_tokens = 4096;
    req.max_output_tokens = limit;
    req.all_layers_on_gpu = true;
    req.temperature = 0.0; // Greedy decoding for reproducibility on both paths.
    req.keep_alive = "5m";
    return provider.value().stream_chat(req, cancel, emit, {});
  };
  turn.warm_up = [&](const core::CancellationToken& cancel) {
    auto messages = core::build_voice_prompt("-", {}, {}).value();
    messages.back().content.clear();
    (void)chat(std::move(messages), cancel, {}, 1);
  };
  turn.chat = [&](auto messages, const auto& cancel, const auto& emit) {
    heard = ms();
    return chat(
        std::move(messages), cancel,
        [&](const core::GenerationEvent& event) {
          if (!event.text.empty() && !token)
            token = ms();
          emit(event);
        },
        220);
  };
  turn.play = [&](const auto&, const auto&) {
    if (++clips == 1)
      audio = ms();
  };
  win32::PlaybackGate gate;
  gate.open();
  const auto rate = static_cast<std::uint32_t>(std::stoul(argv[3]));
  start = Clock::now();
  auto result = win32::run_voice_turn(turn, pcm, rate, gate, {});
  const double total = ms();
  nlohmann::json row = {{"heard_ms", heard},    {"token_ms", token}, {"audio_ms", audio},
                        {"total_ms", total},    {"clips", clips},    {"text", result.user_text},
                        {"reply", result.reply}};
  if (!result.error.empty() || !clips)
    row["error"] = result.error.empty() ? "no audio" : result.error;
  std::cout << row.dump() << '\n';
}
