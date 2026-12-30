#include "core/prompt.hpp"
#include "core/utf8.hpp"
#include "core/voice.hpp"

#include <atomic>
#include <doctest/doctest.h>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

using namespace templlm::core;

namespace {

class MockHttpClient final : public HttpClient {
public:
  HttpRequest last_request;
  Result<HttpResponse, HttpError> next_response =
      Result<HttpResponse, HttpError>::ok(HttpResponse{200, {}, R"({"text":"Xin chào bạn"})"});

  Result<HttpResponse, HttpError> send(const HttpRequest& request,
                                       const CancellationToken&) override {
    last_request = request;
    return next_response;
  }

  Result<HttpResponse, HttpError> send_stream(const HttpRequest& request, const CancellationToken&,
                                              const ChunkCallback&) override {
    last_request = request;
    return next_response;
  }

  Result<std::vector<std::string>, HttpError> resolve_host_ips(const std::string&,
                                                               std::uint16_t) override {
    return Result<std::vector<std::string>, HttpError>::ok({"127.0.0.1"});
  }
};

} // namespace

TEST_CASE("VoiceConfig defaults, JSON round-trip, and validation") {
  const VoiceConfig cfg;
  CHECK(cfg.auto_start_sidecar == true);
  CHECK(cfg.stt_base_url == "http://127.0.0.1:31700/v1");
  CHECK(cfg.stt_model == "small");
  CHECK(cfg.tts_base_url == "http://127.0.0.1:31700/v1");
  CHECK(cfg.tts_routing == TtsRouting::Auto);
  CHECK(cfg.tts_voice_vi == "auto");
  CHECK(cfg.tts_voice_en == "af_heart");
  CHECK(cfg.voice_web_search == false);
  CHECK(cfg.voice_barge_in == false);
  CHECK(cfg.vad_silence_ms == 900u);

  const nlohmann::json j = cfg;
  CHECK(j.at("ttsRouting") == "auto");
  CHECK(!j.contains("apiKey"));
  CHECK(!j.contains("voiceApiKey"));
  CHECK(j.get<VoiceConfig>() == cfg);

  VoiceConfig custom = cfg;
  custom.stt_base_url = "  https://api.openai.com/v1/// ";
  custom.tts_base_url = "http://localhost:8880/v1/";
  custom.tts_routing = TtsRouting::VieNeu;
  const auto norm = custom.normalized();
  REQUIRE(norm.is_ok());
  CHECK(norm.value().stt_base_url == "https://api.openai.com/v1");
  CHECK(norm.value().tts_base_url == "http://localhost:8880/v1");

  VoiceConfig bad = cfg;
  bad.stt_base_url = "ftp://invalid";
  CHECK(bad.normalized().is_err());

  bad = cfg;
  bad.tts_speed = 3.5;
  CHECK(bad.normalized().is_err());

  bad = cfg;
  bad.vad_silence_ms = 100;
  CHECK(bad.normalized().is_err());
}

TEST_CASE("Language detection and TTS target routing handle Vi, En, and code-switching") {
  CHECK(voice::detect_speech_language("Hello, how are you today?") == SpeechLanguage::English);
  CHECK(voice::detect_speech_language("Mình thấy lỗi timeout trong WinHTTP rồi.") ==
        SpeechLanguage::Vietnamese);
  CHECK(voice::detect_speech_language("Đây là bản C++20 native cho Windows.") ==
        SpeechLanguage::Vietnamese);
  CHECK(voice::detect_speech_language("Fixing the CMake preset now.") == SpeechLanguage::English);

  VoiceConfig cfg;
  cfg.tts_routing = TtsRouting::Auto;
  cfg.tts_voice_vi = "Hải Đăng";
  cfg.tts_voice_en = "af_bella";

  const auto vi_target = voice::resolve_tts_target(cfg, "Chào bạn, mình xử lý bug này nhé.");
  CHECK(vi_target.model == "vieneu");
  CHECK(vi_target.voice == "Hải Đăng");
  CHECK(vi_target.language == SpeechLanguage::Vietnamese);

  const auto en_target = voice::resolve_tts_target(cfg, "Sure, let's check the logs.");
  CHECK(en_target.model == "kokoro");
  CHECK(en_target.voice == "af_bella");
  CHECK(en_target.language == SpeechLanguage::English);

  cfg.tts_routing = TtsRouting::VieNeu;
  CHECK(voice::resolve_tts_target(cfg, "Pure English sentence.").model == "vieneu");

  cfg.tts_routing = TtsRouting::Kokoro;
  CHECK(voice::resolve_tts_target(cfg, "Câu tiếng Việt.").model == "kokoro");

  cfg.tts_routing = TtsRouting::Custom;
  cfg.tts_model = "tts-1";
  cfg.tts_voice_custom = "nova";
  const auto custom_target = voice::resolve_tts_target(cfg, "Hello");
  CHECK(custom_target.model == "tts-1");
  CHECK(custom_target.voice == "nova");
}

TEST_CASE("sanitize_for_speech strips markdown, code fences, links, and LaTeX") {
  const std::string input = "## Heading\n- **Chào bạn**, xem [tài liệu](https://example.com) nhé!\n"
                            "```cpp\nint x = 1;\n```\nGiá trị là $x = 5$.";
  const std::string clean = voice::sanitize_for_speech(input);
  CHECK(clean.find('#') == std::string::npos);
  CHECK(clean.find('*') == std::string::npos);
  CHECK(clean.find("```") == std::string::npos);
  CHECK(clean.find("https://") == std::string::npos);
  CHECK(clean.find('$') == std::string::npos);
  CHECK(clean.find("Chào bạn") != std::string::npos);
  CHECK(clean.find("tài liệu") != std::string::npos);

  // Punctuation/symbol-only fragments must sanitize to empty so TTS is not invoked on them.
  CHECK(voice::sanitize_for_speech("---").empty());
  CHECK(voice::sanitize_for_speech("...").empty());
  CHECK(voice::sanitize_for_speech("。").empty());
  CHECK(voice::sanitize_for_speech("! ? -").empty());
}

TEST_CASE("SentenceChunker streams natural sentences without splitting decimals or abbreviations") {
  voice::SentenceChunker chunker;
  CHECK(chunker.push("Mình thấy bản v3.0 chạy").empty());
  auto first = chunker.push(" rất mượt. Bạn thử chưa? ");
  REQUIRE(first.size() == 2u);
  CHECK(first[0] == "Mình thấy bản v3.0 chạy rất mượt.");
  CHECK(first[1] == "Bạn thử chưa?");

  CHECK(chunker.push("Dr. Smith nói ").empty());
  CHECK(chunker.push("giá là 3.14 đô").empty());
  const auto tail = chunker.flush();
  REQUIRE(tail.has_value());
  CHECK(*tail == "Dr. Smith nói giá là 3.14 đô");
  CHECK(!chunker.flush().has_value());
}

TEST_CASE("Eager SentenceChunker speaks the first clause early, then whole sentences") {
  voice::SentenceChunker chunker(true);
  // Too short to be worth a separate clip.
  CHECK(chunker.push("Ừ, ").empty());
  const auto first = chunker.push("mình hiểu rồi, để mình xem nhé, ");
  REQUIRE(first.size() == 1u);
  CHECK(first[0] == "Ừ, mình hiểu rồi,");
  CHECK(chunker.push("không sao đâu").empty());
  const auto rest = chunker.push(". Tiếp nào");
  REQUIRE(rest.size() == 1u);
  CHECK(rest[0] == "để mình xem nhé, không sao đâu.");

  chunker.reset();
  CHECK(chunker.push("Câu trả lời mới, tiếp theo").size() == 1u);

  // Without punctuation, break before a new phrase, and never inside a half-streamed word.
  voice::SentenceChunker phrase(true);
  CHECK(phrase.push("Trời có màu xanh l").empty());
  const auto opening = phrase.push("à do ánh sáng");
  REQUIRE(opening.size() == 1u);
  CHECK(opening[0] == "Trời có màu xanh");
  CHECK(phrase.push(" bị tán xạ khi đi qua khí quyển của chúng ta").empty());

  voice::SentenceChunker capped(true);
  const auto five = capped.push("một hai ba bốn năm sáu bảy tám chín mười");
  REQUIRE(five.size() == 1u);
  CHECK(five[0] == "một hai ba bốn năm");
}

TEST_CASE("live_profile switches only the bundled local engines") {
  const VoiceConfig live = voice::live_profile(VoiceConfig{});
  CHECK(live.stt_model == "zipformer");
  CHECK(live.vad_silence_ms == kLiveSilenceMs);
  CHECK(kLivePauseMs < kLiveSilenceMs);
  CHECK(voice::resolve_tts_target(live, "Xin chào") ==
        voice::TtsTarget{"live", "vi", SpeechLanguage::Vietnamese});
  CHECK(voice::resolve_tts_target(live, "Hello there").voice == "en");
  // Same voice for every chunk of a reply, even one without Vietnamese diacritics.
  CHECK(voice::resolve_tts_target(live, "Paris.", SpeechLanguage::Vietnamese).voice == "vi");

  VoiceConfig named;
  named.tts_voice_vi = "Minh Quân";
  CHECK(voice::resolve_tts_target(voice::live_profile(named), "Xin chào").voice == "vi:Minh Quân");

  VoiceConfig remote;
  remote.stt_base_url = "https://api.openai.com/v1";
  remote.stt_model = "whisper-1";
  remote.tts_routing = TtsRouting::Kokoro;
  remote.vad_silence_ms = 350;
  const VoiceConfig kept = voice::live_profile(remote);
  CHECK(kept.stt_model == "whisper-1");
  CHECK(kept.tts_routing == TtsRouting::Kokoro);
  CHECK(kept.vad_silence_ms == 350u);
}

TEST_CASE("a short text without diacritics keeps the language of the conversation") {
  using voice::follow_speech_language;
  constexpr auto vi = SpeechLanguage::Vietnamese;
  constexpr auto en = SpeechLanguage::English;
  CHECK(follow_speech_language("Okay.", vi, 3) == vi);
  CHECK(follow_speech_language("Okay.", en, 3) == en);
  CHECK(follow_speech_language("Hello!", std::nullopt, 3) == en);
  CHECK(follow_speech_language("  Can you  hear me? ", vi, 3) == en);
  CHECK(follow_speech_language("Ừ.", en, 3) == vi);
}

TEST_CASE("with_turn_context names the pointer target and the reply language") {
  using voice::with_turn_context;
  constexpr auto vi = SpeechLanguage::Vietnamese;
  constexpr auto en = SpeechLanguage::English;
  CHECK(with_turn_context("cái này là gì", vi, vi, "", "Notepad") == "cái này là gì");
  const auto asked =
      with_turn_context("xóa được không", vi, std::nullopt, "$Recycle.Bin", "TreeSize \"Free\"\n");
  CHECK(asked.starts_with("xóa được không\n[Chuột đang chỉ vào \"$Recycle.Bin\" trong cửa sổ "
                          "\"TreeSize  Free \"."));
  // Small talk must not turn into a description of whatever the mouse rests on.
  CHECK(with_turn_context("hôm nay mình hơi mệt", vi, vi, "$Recycle.Bin", "TreeSize") ==
        "hôm nay mình hơi mệt");
  CHECK(with_turn_context("What is your name?", en, en, "README", "") ==
        "What is your name?\n(Reply in English.)");
  CHECK(with_turn_context("tiếp đi", vi, en, "", "") == "tiếp đi\n(Trả lời bằng tiếng Việt.)");

  const auto pointed = with_turn_context("What is this?", en, vi, "README", "");
  CHECK(pointed.find("The mouse pointer is on \"README\". ") != std::string::npos);
  CHECK(pointed.ends_with("(Reply in English.)"));
  CHECK(with_turn_context("this", en, en, std::string(5000, 'x'), "").size() < 400u);
}

TEST_CASE("a picture under the pointer is told apart from the page around it") {
  const std::string page = "taoki @justalexoki this just keeps getting better 164.7K Views Post "
                           "your reply Relevant View quotes";
  CHECK(voice::points_at_picture("Dec 24 Introducing Opus 5.6 with Safeguards ???", page, true,
                                 false));
  CHECK_FALSE(voice::points_at_picture("this just keeps gettlng better", page, true, true));
  CHECK(voice::points_at_picture("", page, true, true));        // a photo has no words
  CHECK_FALSE(voice::points_at_picture("", page, true, false)); // neither has a blank margin
  // An image viewer names only its buttons, so whatever is drawn in it is missing from its text.
  const std::string viewer = "Zoom in Zoom out Rotate Delete";
  CHECK(voice::points_at_picture("Introducing Opus with Safeguards", viewer, false, true));
  CHECK(voice::points_at_picture("Introducing Opus with Safeguards", "", false, true));
  // The same goes for a terminal, which has no picture.
  CHECK_FALSE(voice::points_at_picture("cmake build finished without errors", "", false, false));
  // An English OCR engine drops the diacritics.
  const std::string news = "Đoạn văn này giới thiệu những thay đổi của phiên bản mới nhất";
  CHECK_FALSE(voice::points_at_picture("Doan van nay gioi thieu nhung thay doi", news, true, true));
  // What Windows OCR made of this line on an English machine.
  CHECK_FALSE(voice::points_at_picture("Doan vän nay nöi vé nhÜng thay ddi mdi cba phän mem",
                                       "Đoạn văn này nói về những thay đổi mới của phần mềm", true,
                                       true));
  CHECK(voice::points_at_picture("Khuyen mai mua he giam gia lon", news, true, false));

  CHECK(voice::asks_about_pointer("ô đầu tiên này nói gì"));
  CHECK(voice::asks_about_pointer("cái ô đầu tiên"));
  CHECK(voice::asks_about_pointer("what is this"));
  CHECK_FALSE(voice::asks_about_pointer("python dùng để làm gì"));
  CHECK_FALSE(voice::asks_about_pointer("lỗi trong cửa sổ này là gì"));
  CHECK_FALSE(voice::asks_about_pointer("màn hình này có gì"));
  CHECK(voice::asks_about_pointer("ảnh chụp ở đâu"));
  CHECK_FALSE(voice::asks_about_pointer("màn hình này có ảnh gì"));
  CHECK_FALSE(voice::asks_about_pointer("what color is the window"));
  CHECK_FALSE(voice::asks_about_pointer("is it raining"));
  CHECK_FALSE(voice::asks_about_pointer(""));
  CHECK(voice::may_refer_to_screen("giải thích cho tôi cái ô đầu tiên"));
  CHECK(voice::may_refer_to_screen("còn ô thứ hai"));
  CHECK_FALSE(voice::may_refer_to_screen("ô hay thật"));
  CHECK_FALSE(voice::may_refer_to_screen(""));
  const auto note = voice::picture_note(" Dec 24 \"Opus\" ", "taoki on X");
  CHECK(note.find("in the window \"taoki on X\"") != std::string::npos);
  CHECK(note.find("\"Dec 24  Opus \"") != std::string::npos);
  CHECK(note.ends_with("]\n\n"));
  CHECK(voice::picture_note("", "").find("around the pointer") == std::string::npos);
}

TEST_CASE("a forgotten cancellation callback is dropped and never runs") {
  const CancellationToken cancel;
  const auto held = std::make_shared<int>(0);
  int calls = 0;
  const auto id = cancel.on_cancel([held, &calls] { calls += 10; });
  cancel.on_cancel([&calls] { ++calls; });
  cancel.forget(id);
  CHECK(held.use_count() == 1);
  cancel.cancel();
  CHECK(calls == 1);
}

TEST_CASE("screen_note hands over the text of the window") {
  using voice::screen_note;
  CHECK(screen_note("Messenger", " \n").empty());
  const auto note = screen_note("Messenger", "Lan: đi Đà Lạt nhé");
  CHECK(note.find("\"Messenger\"") != std::string::npos);
  CHECK(note.find("Lan: đi Đà Lạt nhé\n]") != std::string::npos);

  std::string chat = "first line";
  for (int i = 0; i < 2000; ++i)
    chat += "\nđấy là dòng " + std::to_string(i);
  for (const auto& text : {chat, std::string(1, 'a') + [] {
                             std::string unbroken;
                             for (int i = 0; i < 4000; ++i)
                               unbroken += "đ";
                             return unbroken;
                           }()}) {
    const auto cut = screen_note("", text);
    CHECK(cut.size() < 4300u);
    CHECK(utf8::is_valid(cut));
  }
  CHECK(screen_note("", chat).find("first line") != std::string::npos);
  CHECK(screen_note("", chat).find("dòng 1999\n]") != std::string::npos);
}

TEST_CASE("asks_about_picture tells a picture from the screen") {
  CHECK(voice::asks_about_picture("trong hình có gì"));
  CHECK(voice::asks_about_picture("What color is it?"));
  CHECK_FALSE(voice::asks_about_picture("đọc màn hình cho mình"));
  CHECK_FALSE(voice::asks_about_picture("tóm tắt đoạn chat này"));
}

TEST_CASE("encode_wav_pcm16 produces valid RIFF WAVE header and payload") {
  const std::vector<std::int16_t> pcm = {0, 1000, -1000, 32767};
  const auto wav = voice::encode_wav_pcm16(pcm, 16000, 1);
  REQUIRE(wav.size() == 44u + pcm.size() * 2u);
  CHECK(wav[0] == 'R');
  CHECK(wav[1] == 'I');
  CHECK(wav[2] == 'F');
  CHECK(wav[3] == 'F');
  CHECK(wav[8] == 'W');
  CHECK(wav[9] == 'A');
  CHECK(wav[10] == 'V');
  CHECK(wav[11] == 'E');
  CHECK(wav[36] == 'd');
  CHECK(wav[37] == 'a');
  CHECK(wav[38] == 't');
  CHECK(wav[39] == 'a');
}

TEST_CASE("OpenAI-compatible STT and TTS HTTP clients format requests and handle errors") {
  MockHttpClient http;
  VoiceConfig cfg;
  CancellationToken cancel;

  const std::vector<std::int16_t> pcm = {100, -100, 200, -200};
  const auto wav = voice::encode_wav_pcm16(pcm, 16000, 1);

  auto stt = voice::transcribe_audio(http, cfg, wav, std::string("sk-test"), cancel);
  REQUIRE(stt.is_ok());
  CHECK(stt.value() == "Xin chào bạn");
  CHECK(http.last_request.url == "http://127.0.0.1:31700/v1/audio/transcriptions");
  CHECK(http.last_request.disable_proxy);
  CHECK(http.last_request.method == "POST");
  CHECK(http.last_request.body.find("name=\"model\"") != std::string::npos);
  CHECK(http.last_request.body.find("audio.wav") != std::string::npos);

  http.next_response = Result<HttpResponse, HttpError>::ok(HttpResponse{200, {}, "RIFFFAKEWAV"});
  auto tts = voice::synthesize_speech(http, cfg, "Chào bạn nhé!", std::nullopt, cancel);
  REQUIRE(tts.is_ok());
  CHECK(tts.value().size() == 11u);
  CHECK(http.last_request.url == "http://127.0.0.1:31700/v1/audio/speech");
  CHECK(http.last_request.disable_proxy);
  const auto req_json = nlohmann::json::parse(http.last_request.body);
  CHECK(req_json.at("model") == "vieneu");
  CHECK(req_json.at("response_format") == "wav");

  cfg.tts_base_url = "https://voice.example.org/v1";
  REQUIRE(voice::synthesize_speech(http, cfg, "Hello", std::nullopt, cancel).is_ok());
  CHECK_FALSE(http.last_request.disable_proxy);

  http.next_response =
      Result<HttpResponse, HttpError>::ok(HttpResponse{503, {}, R"({"detail":"Engine missing"})"});
  auto err_tts = voice::synthesize_speech(http, cfg, "Hello", std::nullopt, cancel);
  REQUIRE(err_tts.is_err());
  CHECK(err_tts.error().find("Engine missing") != std::string::npos);
}

TEST_CASE("build_voice_prompt stays minimal and appends skills catalog only when non-empty") {
  const auto lean = build_voice_prompt("Hôm nay trời đẹp quá");
  REQUIRE(lean.is_ok());
  REQUIRE(lean.value().size() == 2u);
  CHECK(lean.value()[0].role == ChatRole::System);
  CHECK(lean.value()[0].content.find("mình") != std::string::npos);
  CHECK(lean.value()[0].content.find("Optional skills") == std::string::npos);
  CHECK(lean.value()[1].role == ChatRole::User);
  CHECK(lean.value()[1].content == "Hôm nay trời đẹp quá");

  const auto with_skills =
      build_voice_prompt("Giúp mình", "Custom persona", "- weather: Get weather");
  REQUIRE(with_skills.is_ok());
  CHECK(with_skills.value()[0].content.find("Custom persona") != std::string::npos);
  CHECK(with_skills.value()[0].content.find("- weather: Get weather") != std::string::npos);

  CHECK(build_voice_prompt("   ").is_err());
}

TEST_CASE("VoiceBar cancellation pattern stays safe across multi-turn teardown") {
  // Regression test for UAF when session_cancel fires after earlier turn scopes have exited.
  CancellationToken session_cancel;
  std::mutex turn_mutex;
  CancellationToken active_turn_cancel;

  for (int turn = 0; turn < 4; ++turn) {
    CancellationToken turn_cancel;
    {
      std::lock_guard lock(turn_mutex);
      REQUIRE_FALSE(session_cancel.is_cancelled());
      active_turn_cancel = turn_cancel;
    }

    auto queue_state = std::make_shared<std::atomic<bool>>(false);
    turn_cancel.on_cancel([queue_state]() { queue_state->store(true, std::memory_order_release); });

    // Turn finishes normally; clear active_turn_cancel.
    {
      std::lock_guard lock(turn_mutex);
      active_turn_cancel = CancellationToken{};
    }
    CHECK_FALSE(queue_state->load(std::memory_order_acquire));
  }

  // Closing the session must not invoke any destroyed stack objects from prior turns.
  session_cancel.cancel();
  CancellationToken tc;
  {
    std::lock_guard lock(turn_mutex);
    tc = active_turn_cancel;
  }
  tc.cancel();
  CHECK(session_cancel.is_cancelled());
}
