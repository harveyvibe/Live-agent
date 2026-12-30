#include "core/voice.hpp"

#include "core/url.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>

namespace templlm::core {
namespace {

bool is_loopback(std::string_view endpoint) {
  const auto parsed = url::parse_http_url(endpoint);
  if (!parsed)
    return false;
  const auto& host = parsed.value().host;
  return host == "127.0.0.1" || host == "localhost" || host == "::1";
}

std::string trim_trailing_slashes(std::string_view raw) {
  std::string out(utf8::trim_ascii(raw));
  while (!out.empty() && out.back() == '/') {
    out.pop_back();
  }
  return out;
}

bool decode_utf8_codepoint(std::string_view text, std::size_t& idx, std::uint32_t& cp) {
  if (idx >= text.size())
    return false;
  const auto b0 = static_cast<unsigned char>(text[idx]);
  if (b0 < 0x80) {
    cp = b0;
    ++idx;
    return true;
  }
  if ((b0 & 0xE0) == 0xC0 && idx + 1 < text.size()) {
    const auto b1 = static_cast<unsigned char>(text[idx + 1]);
    if ((b1 & 0xC0) == 0x80) {
      cp = (static_cast<std::uint32_t>(b0 & 0x1F) << 6) | static_cast<std::uint32_t>(b1 & 0x3F);
      idx += 2;
      return true;
    }
  } else if ((b0 & 0xF0) == 0xE0 && idx + 2 < text.size()) {
    const auto b1 = static_cast<unsigned char>(text[idx + 1]);
    const auto b2 = static_cast<unsigned char>(text[idx + 2]);
    if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
      cp = (static_cast<std::uint32_t>(b0 & 0x0F) << 12) |
           (static_cast<std::uint32_t>(b1 & 0x3F) << 6) | static_cast<std::uint32_t>(b2 & 0x3F);
      idx += 3;
      return true;
    }
  } else if ((b0 & 0xF8) == 0xF0 && idx + 3 < text.size()) {
    const auto b1 = static_cast<unsigned char>(text[idx + 1]);
    const auto b2 = static_cast<unsigned char>(text[idx + 2]);
    const auto b3 = static_cast<unsigned char>(text[idx + 3]);
    if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
      cp = (static_cast<std::uint32_t>(b0 & 0x07) << 18) |
           (static_cast<std::uint32_t>(b1 & 0x3F) << 12) |
           (static_cast<std::uint32_t>(b2 & 0x3F) << 6) | static_cast<std::uint32_t>(b3 & 0x3F);
      idx += 4;
      return true;
    }
  }
  cp = b0;
  ++idx;
  return true;
}

bool is_vietnamese_codepoint(std::uint32_t cp) {
  // Vietnamese Latin Extended Additional block (Ạ..ỹ)
  if (cp >= 0x1EA0 && cp <= 0x1EF9)
    return true;
  // Uniquely Vietnamese letters: Ă/ă, Đ/đ, Ĩ/ĩ, Ũ/ũ, Ơ/ơ, Ư/ư
  if (cp == 0x0102 || cp == 0x0103 || cp == 0x0110 || cp == 0x0111 || cp == 0x0128 ||
      cp == 0x0129 || cp == 0x0168 || cp == 0x0169 || cp == 0x01A0 || cp == 0x01A1 ||
      cp == 0x01AF || cp == 0x01B0) {
    return true;
  }
  // Common Vietnamese tone-marked Latin-1 vowels (àáâãèéêìíòóôõùúý + uppercase)
  switch (cp) {
  case 0x00C0:
  case 0x00C1:
  case 0x00C2:
  case 0x00C3:
  case 0x00C8:
  case 0x00C9:
  case 0x00CA:
  case 0x00CC:
  case 0x00CD:
  case 0x00D2:
  case 0x00D3:
  case 0x00D4:
  case 0x00D5:
  case 0x00D9:
  case 0x00DA:
  case 0x00DD:
  case 0x00E0:
  case 0x00E1:
  case 0x00E2:
  case 0x00E3:
  case 0x00E8:
  case 0x00E9:
  case 0x00EA:
  case 0x00EC:
  case 0x00ED:
  case 0x00F2:
  case 0x00F3:
  case 0x00F4:
  case 0x00F5:
  case 0x00F9:
  case 0x00FA:
  case 0x00FD:
    return true;
  default:
    return false;
  }
}

bool is_abbreviation_before_dot(std::string_view buf, std::size_t dot_pos) {
  if (dot_pos == 0)
    return false;
  // Numbers like 3.14 or versions like v3.0
  if (dot_pos + 1 < buf.size() && std::isdigit(static_cast<unsigned char>(buf[dot_pos + 1])) &&
      std::isdigit(static_cast<unsigned char>(buf[dot_pos - 1]))) {
    return true;
  }
  std::size_t start = dot_pos;
  while (start > 0 && std::isalpha(static_cast<unsigned char>(buf[start - 1]))) {
    --start;
  }
  const std::string word = utf8::to_ascii_lower(buf.substr(start, dot_pos - start));
  static constexpr std::array<std::string_view, 11> kAbbrevs = {
      "mr", "mrs", "ms", "dr", "vs", "eg", "ie", "tp", "ths", "ts", "st",
  };
  for (std::string_view abbr : kAbbrevs) {
    if (word == abbr)
      return true;
  }
  // Single initial letter like "e.g." or "U.S."
  if (word.size() == 1 && start >= 2 && buf[start - 1] == '.') {
    return true;
  }
  return false;
}

// Where the opening words of a reply can be cut without waiting for punctuation: before a word that
// starts a new phrase, or after five words at the latest. Returns npos while undecided.
std::size_t opening_phrase_end(std::string_view text) {
  static constexpr std::array<std::string_view, 14> kPhraseStarters = {
      "và", "thì", "là", "nhưng", "vì", "nên", "để", "mà", "do", "khi", "nếu", "với", "bằng", "như",
  };
  std::size_t words = 0;
  std::size_t start = 0;
  while (true) {
    const std::size_t space = text.find(' ', start);
    if (space == std::string_view::npos)
      return std::string_view::npos; // the last word may still be growing
    if (space > start) {
      const std::string_view word = text.substr(start, space - start);
      if (words >= 3 &&
          std::find(kPhraseStarters.begin(), kPhraseStarters.end(), word) != kPhraseStarters.end())
        return start;
      if (++words == 5)
        return space + 1;
    }
    start = space + 1;
  }
}

void write_le16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
}

void write_le32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
}

std::string extract_error_detail(const HttpResponse& resp) {
  const auto j = nlohmann::json::parse(resp.body, nullptr, false);
  if (!j.is_discarded() && j.is_object()) {
    if (j.contains("detail") && j.at("detail").is_string())
      return j.at("detail").get<std::string>();
    if (j.contains("error") && j.at("error").is_object() && j.at("error").contains("message") &&
        j.at("error").at("message").is_string()) {
      return j.at("error").at("message").get<std::string>();
    }
    if (j.contains("error") && j.at("error").is_string())
      return j.at("error").get<std::string>();
  }
  return {};
}

} // namespace

std::string default_voice_base_url() {
  std::uint16_t port = kDefaultVoicePort;
#ifdef _MSC_VER
  char buffer[16]{};
  std::size_t size = 0;
  const char* raw = getenv_s(&size, buffer, sizeof(buffer), "VOICE_PORT") == 0 ? buffer : nullptr;
#else
  const char* raw = std::getenv("VOICE_PORT");
#endif
  if (raw && *raw && std::strlen(raw) <= 5) {
    const char* end = raw + std::strlen(raw);
    std::uint16_t parsed = 0;
    const auto result = std::from_chars(raw, end, parsed);
    if (result.ec == std::errc{} && result.ptr == end && parsed != 0)
      port = parsed;
  }
  return "http://127.0.0.1:" + std::to_string(port) + "/v1";
}

std::string to_string(TtsRouting routing) {
  switch (routing) {
  case TtsRouting::Auto:
    return "auto";
  case TtsRouting::VieNeu:
    return "vieneu";
  case TtsRouting::Kokoro:
    return "kokoro";
  case TtsRouting::Custom:
    return "custom";
  }
  return "auto";
}

Result<VoiceConfig> VoiceConfig::normalized() const {
  VoiceConfig copy = *this;

  copy.stt_base_url = trim_trailing_slashes(copy.stt_base_url);
  if (copy.stt_base_url.empty()) {
    copy.stt_base_url = default_voice_base_url();
  }
  if (!url::parse_http_url(copy.stt_base_url)) {
    return Result<VoiceConfig>::err("Enter a valid http:// or https:// STT server address.");
  }

  copy.tts_base_url = trim_trailing_slashes(copy.tts_base_url);
  if (copy.tts_base_url.empty()) {
    copy.tts_base_url = default_voice_base_url();
  }
  if (!url::parse_http_url(copy.tts_base_url)) {
    return Result<VoiceConfig>::err("Enter a valid http:// or https:// TTS server address.");
  }

  copy.stt_model = std::string(utf8::trim_ascii(copy.stt_model));
  if (copy.stt_model.empty()) {
    copy.stt_model = std::string(kDefaultSttModel);
  }

  copy.tts_model = std::string(utf8::trim_ascii(copy.tts_model));
  if (copy.tts_model.empty()) {
    copy.tts_model = std::string(kDefaultTtsModel);
  }

  copy.tts_voice_vi = std::string(utf8::trim_ascii(copy.tts_voice_vi));
  if (copy.tts_voice_vi.empty()) {
    copy.tts_voice_vi = std::string(kDefaultTtsVoiceVi);
  }

  copy.tts_voice_en = std::string(utf8::trim_ascii(copy.tts_voice_en));
  if (copy.tts_voice_en.empty()) {
    copy.tts_voice_en = std::string(kDefaultTtsVoiceEn);
  }

  copy.live_model = std::string(utf8::trim_ascii(copy.live_model));
  copy.tts_voice_custom = std::string(utf8::trim_ascii(copy.tts_voice_custom));
  copy.python_path = std::string(utf8::trim_ascii(copy.python_path));
  copy.skills_dir = std::string(utf8::trim_ascii(copy.skills_dir));
  copy.custom_system_prompt = std::string(utf8::trim_ascii(copy.custom_system_prompt));

  if (!std::isfinite(copy.tts_speed) || copy.tts_speed < kMinTtsSpeed ||
      copy.tts_speed > kMaxTtsSpeed) {
    return Result<VoiceConfig>::err("TTS speed must be between 0.5 and 2.0.");
  }
  if (copy.vad_silence_ms < kMinVadSilenceMs || copy.vad_silence_ms > kMaxVadSilenceMs) {
    return Result<VoiceConfig>::err("Voice silence timeout must be between 300 and 3000 ms.");
  }
  if (!std::isfinite(copy.vad_threshold) || copy.vad_threshold < kMinVadThreshold ||
      copy.vad_threshold > kMaxVadThreshold) {
    return Result<VoiceConfig>::err("Voice sensitivity threshold must be between 0.002 and 0.25.");
  }

  return Result<VoiceConfig>::ok(std::move(copy));
}

void to_json(nlohmann::json& j, const VoiceConfig& v) {
  j = nlohmann::json{
      {"autoStartSidecar", v.auto_start_sidecar},
      {"liveMode", v.live_mode},
      {"liveModel", v.live_model},
      {"sttBaseUrl", v.stt_base_url},
      {"sttModel", v.stt_model},
      {"ttsBaseUrl", v.tts_base_url},
      {"ttsRouting", to_string(v.tts_routing)},
      {"ttsModel", v.tts_model},
      {"ttsVoiceVi", v.tts_voice_vi},
      {"ttsVoiceEn", v.tts_voice_en},
      {"ttsVoiceCustom", v.tts_voice_custom},
      {"ttsSpeed", v.tts_speed},
      {"voiceWebSearch", v.voice_web_search},
      {"voiceBargeIn", v.voice_barge_in},
      {"vadSilenceMs", v.vad_silence_ms},
      {"vadThreshold", v.vad_threshold},
      {"pythonPath", v.python_path},
      {"skillsDir", v.skills_dir},
      {"customSystemPrompt", v.custom_system_prompt},
  };
}

void from_json(const nlohmann::json& j, VoiceConfig& v) {
  v = VoiceConfig{};
  if (!j.is_object())
    return;
  auto read_str = [&](const char* key, std::string& dst) {
    if (j.contains(key) && j.at(key).is_string())
      dst = j.at(key).get<std::string>();
  };
  auto read_bool = [&](const char* key, bool& dst) {
    if (j.contains(key) && j.at(key).is_boolean())
      dst = j.at(key).get<bool>();
  };

  read_bool("autoStartSidecar", v.auto_start_sidecar);
  read_bool("liveMode", v.live_mode);
  read_str("liveModel", v.live_model);
  read_str("sttBaseUrl", v.stt_base_url);
  read_str("sttModel", v.stt_model);
  read_str("ttsBaseUrl", v.tts_base_url);
  if (j.contains("ttsRouting") && j.at("ttsRouting").is_string()) {
    const std::string r = utf8::to_ascii_lower(j.at("ttsRouting").get<std::string>());
    if (r == "vieneu")
      v.tts_routing = TtsRouting::VieNeu;
    else if (r == "kokoro")
      v.tts_routing = TtsRouting::Kokoro;
    else if (r == "custom")
      v.tts_routing = TtsRouting::Custom;
    else
      v.tts_routing = TtsRouting::Auto;
  }
  read_str("ttsModel", v.tts_model);
  read_str("ttsVoiceVi", v.tts_voice_vi);
  read_str("ttsVoiceEn", v.tts_voice_en);
  read_str("ttsVoiceCustom", v.tts_voice_custom);
  if (j.contains("ttsSpeed") && j.at("ttsSpeed").is_number())
    v.tts_speed = j.at("ttsSpeed").get<double>();
  read_bool("voiceWebSearch", v.voice_web_search);
  read_bool("voiceBargeIn", v.voice_barge_in);
  if (j.contains("vadSilenceMs") && j.at("vadSilenceMs").is_number_unsigned())
    v.vad_silence_ms = j.at("vadSilenceMs").get<std::uint32_t>();
  if (j.contains("vadThreshold") && j.at("vadThreshold").is_number())
    v.vad_threshold = j.at("vadThreshold").get<double>();
  read_str("pythonPath", v.python_path);
  read_str("skillsDir", v.skills_dir);
  read_str("customSystemPrompt", v.custom_system_prompt);
}

namespace voice {

VoiceConfig live_profile(const VoiceConfig& config) {
  VoiceConfig live = config;
  if (is_loopback(config.stt_base_url))
    live.stt_model = "zipformer";
  if (is_loopback(config.tts_base_url) && config.tts_routing == TtsRouting::Auto) {
    live.tts_routing = TtsRouting::Custom;
    live.tts_model = "live";
    live.tts_voice_custom = "auto";
  }
  live.vad_silence_ms = std::min(config.vad_silence_ms, kLiveSilenceMs);
  return live;
}

SpeechLanguage detect_speech_language(std::string_view text) {
  std::size_t idx = 0;
  std::uint32_t cp = 0;
  while (decode_utf8_codepoint(text, idx, cp)) {
    if (is_vietnamese_codepoint(cp)) {
      return SpeechLanguage::Vietnamese;
    }
  }
  return SpeechLanguage::English;
}

SpeechLanguage follow_speech_language(std::string_view text, std::optional<SpeechLanguage> previous,
                                      std::size_t min_words) {
  const SpeechLanguage detected = detect_speech_language(text);
  if (detected == SpeechLanguage::Vietnamese || !previous)
    return detected;
  std::size_t words = 0;
  bool in_word = false;
  for (const char c : text) {
    const bool space = utf8::is_ascii_whitespace(c);
    if (!space && !in_word)
      ++words;
    in_word = !space;
  }
  return words >= min_words ? detected : *previous;
}

TtsTarget resolve_tts_target(const VoiceConfig& config, std::string_view sentence,
                             std::optional<SpeechLanguage> language) {
  const SpeechLanguage detected = language.value_or(detect_speech_language(sentence));
  switch (config.tts_routing) {
  case TtsRouting::VieNeu:
    return TtsTarget{"vieneu", config.tts_voice_vi.empty() ? "auto" : config.tts_voice_vi,
                     SpeechLanguage::Vietnamese};
  case TtsRouting::Kokoro:
    return TtsTarget{"kokoro", config.tts_voice_en.empty() ? "af_heart" : config.tts_voice_en,
                     SpeechLanguage::English};
  case TtsRouting::Custom: {
    if (config.tts_model == "live" && config.tts_voice_custom == "auto") {
      if (detected == SpeechLanguage::English)
        return TtsTarget{"live", "en", detected};
      const bool named = !config.tts_voice_vi.empty() && config.tts_voice_vi != kDefaultTtsVoiceVi;
      return TtsTarget{"live", named ? "vi:" + config.tts_voice_vi : "vi", detected};
    }
    const std::string model = config.tts_model.empty() ? "tts-1" : config.tts_model;
    const std::string voice = !config.tts_voice_custom.empty()           ? config.tts_voice_custom
                              : (detected == SpeechLanguage::Vietnamese) ? config.tts_voice_vi
                                                                         : config.tts_voice_en;
    return TtsTarget{model, voice.empty() ? "alloy" : voice, detected};
  }
  case TtsRouting::Auto:
  default:
    if (detected == SpeechLanguage::Vietnamese) {
      return TtsTarget{"vieneu", config.tts_voice_vi.empty() ? "auto" : config.tts_voice_vi,
                       SpeechLanguage::Vietnamese};
    }
    return TtsTarget{"kokoro", config.tts_voice_en.empty() ? "af_heart" : config.tts_voice_en,
                     SpeechLanguage::English};
  }
}

namespace {

std::vector<std::string> lower_words(std::string_view text) {
  std::vector<std::string> words(1);
  for (const char c : utf8::to_ascii_lower(text)) {
    const auto byte = static_cast<unsigned char>(c);
    if (byte >= 0x80 || std::isalnum(byte))
      words.back().push_back(c);
    else if (!words.back().empty())
      words.emplace_back();
  }
  return words;
}

// The word without Vietnamese diacritics, which an English OCR engine does not know.
std::string fold_diacritics(std::string_view word) {
  static constexpr struct {
    std::uint32_t first, last;
    char base;
  } kRanges[] = {
      {0xC0, 0xC5, 'a'},     {0xC8, 0xCB, 'e'},     {0xCC, 0xCF, 'i'},     {0xD2, 0xD6, 'o'},
      {0xD9, 0xDC, 'u'},     {0xDD, 0xDD, 'y'},     {0xE0, 0xE5, 'a'},     {0xE8, 0xEB, 'e'},
      {0xEC, 0xEF, 'i'},     {0xF2, 0xF6, 'o'},     {0xF9, 0xFC, 'u'},     {0xFD, 0xFF, 'y'},
      {0x102, 0x103, 'a'},   {0x110, 0x111, 'd'},   {0x128, 0x129, 'i'},   {0x168, 0x169, 'u'},
      {0x1A0, 0x1A1, 'o'},   {0x1AF, 0x1B0, 'u'},   {0x1EA0, 0x1EB7, 'a'}, {0x1EB8, 0x1EC7, 'e'},
      {0x1EC8, 0x1ECB, 'i'}, {0x1ECC, 0x1EE3, 'o'}, {0x1EE4, 0x1EF1, 'u'}, {0x1EF2, 0x1EF9, 'y'}};
  std::string out;
  for (std::size_t i = 0; i < word.size();) {
    const std::size_t from = i;
    std::uint32_t cp = 0;
    if (!decode_utf8_codepoint(word, i, cp)) {
      ++i;
      continue;
    }
    if (cp >= 0x300 && cp <= 0x36F) // a combining mark
      continue;
    const auto* range = std::find_if(std::begin(kRanges), std::end(kRanges),
                                     [cp](const auto& r) { return cp >= r.first && cp <= r.last; });
    if (range != std::end(kRanges))
      out.push_back(range->base);
    else
      out.append(word.substr(from, i - from));
  }
  return out;
}

// Whether two words are the same but for one wrong, missing or extra character.
bool nearly_equal(std::string_view a, std::string_view b) {
  if (a.size() > b.size())
    std::swap(a, b);
  if (b.size() - a.size() > 1)
    return false;
  const auto start =
      static_cast<std::size_t>(std::mismatch(a.begin(), a.end(), b.begin()).first - a.begin());
  return a.substr(std::min(start + (a.size() == b.size()), a.size())) ==
         b.substr(std::min(start + 1, b.size()));
}

} // namespace

bool may_refer_to_screen(std::string_view transcript) {
  static constexpr std::string_view kWords[] = {
      "này",    "nầy",      "đây",    "kia",   "đó",     "đấy",    "ấy",    "nó",    "gì",
      "trỏ",    "chuột",    "hình",   "dòng",  "mục",    "tệp",    "nút",   "xóa",   "xoá",
      "mở",     "bấm",      "nhấn",   "chọn",  "dịch",   "đọc",    "lỗi",   "file",  "folder",
      "this",   "that",     "these",  "those", "here",   "there",  "it",    "mouse", "cursor",
      "screen", "line",     "button", "icon",  "delete", "remove", "open",  "click", "read",
      "error",  "pointing", "window", "tranh", "truyện", "meme",   "panel", "comic"};
  const auto words = lower_words(transcript);
  // "cái ô đầu tiên" is a panel, but "Ô hay" is an exclamation.
  if (std::find(words.begin() + 1, words.end(), "ô") != words.end())
    return true;
  return std::any_of(words.begin(), words.end(), [](const std::string& word) {
    return std::find(std::begin(kWords), std::end(kWords), word) != std::end(kWords);
  });
}

bool asks_about_pointer(std::string_view transcript) {
  static constexpr std::string_view kWords[] = {
      "này",   "nầy",    "đây",  "kia",   "đó",    "đấy",   "ấy",    "nó",    "trỏ",
      "chuột", "hình",   "this", "that",  "these", "those", "here",  "there", "pointing",
      "mouse", "cursor", "meme", "panel", "comic", "tranh", "truyện"};
  const auto words = lower_words(transcript);
  for (std::size_t i = 0; i < words.size(); ++i) {
    // The question is about more than what is next to the pointer.
    if (words[i] == "window" || words[i] == "screen" ||
        (i > 0 && ((words[i - 1] == "cửa" && words[i] == "sổ") ||
                   (words[i - 1] == "màn" && words[i] == "hình"))))
      return false;
  }
  return asks_about_picture(transcript) ||
         std::find(words.begin() + 1, words.end(), "ô") != words.end() ||
         std::any_of(words.begin(), words.end(), [](const std::string& word) {
           return std::find(std::begin(kWords), std::end(kWords), word) != std::end(kWords);
         });
}

bool points_at_picture(std::string_view nearby_words, std::string_view accessible_text,
                       bool covers_content, bool looks_like_image) {
  constexpr std::size_t kLongEnough = 3;   // shorter words match by accident
  constexpr std::size_t kMayBeMisread = 4; // OCR gets a letter of a word wrong now and then
  const auto seen = lower_words(fold_diacritics(accessible_text));
  std::size_t total = 0;
  std::size_t missing = 0;
  for (const auto& word : lower_words(fold_diacritics(nearby_words))) {
    if (word.size() < kLongEnough)
      continue;
    ++total;
    missing += std::none_of(seen.begin(), seen.end(), [&word](const std::string& other) {
      return word == other || (word.size() >= kMayBeMisread && nearly_equal(word, other));
    });
  }
  if (total >= 3 && missing * 2 <= total)
    return false;
  // Too few words to tell a photo from a blank part of the window, or a window that says little
  // about its content, such as an image viewer or a terminal.
  return total >= 3 && covers_content ? true : looks_like_image;
}

std::string picture_note(std::string_view nearby_words, std::string_view window) {
  std::string words = utf8::bounded(utf8::trim_ascii(nearby_words), 400);
  std::replace(words.begin(), words.end(), '"', ' ');
  std::string out = "[The user points at the attached picture";
  if (!window.empty())
    out += ", in the window \"" + utf8::bounded(window, 120) + "\"";
  out += ".";
  if (!words.empty())
    out += " Printed in it around the pointer: \"" + words + "\".";
  return out + "]\n\n";
}

bool asks_about_picture(std::string_view transcript) {
  static constexpr std::string_view kWords[] = {"ảnh",   "màu",   "tranh",  "image", "picture",
                                                "photo", "color", "colour", "chart", "biểu"};
  const auto words = lower_words(transcript);
  for (std::size_t i = 0; i < words.size(); ++i) {
    if (std::find(std::begin(kWords), std::end(kWords), words[i]) != std::end(kWords))
      return true;
    if (words[i] == "hình" && (i == 0 || words[i - 1] != "màn")) // "màn hình" is the screen
      return true;
  }
  return false;
}

std::string screen_note(std::string_view window, std::string_view text) {
  constexpr std::size_t kMaxHead = 1000;
  constexpr std::size_t kMaxTail = 3000;
  std::string shown(utf8::trim_ascii(text));
  if (shown.empty())
    return {};
  if (shown.size() > kMaxHead + kMaxTail) {
    std::size_t tail = shown.find('\n', shown.size() - kMaxTail);
    if (tail == std::string::npos) {
      tail = shown.size() - kMaxTail;
      while (tail < shown.size() && (static_cast<unsigned char>(shown[tail]) & 0xc0) == 0x80)
        ++tail; // not in the middle of a character
      shown = utf8::bounded(shown, kMaxHead) + "\n...\n" + shown.substr(tail);
    } else {
      shown = utf8::bounded(shown, kMaxHead) + "\n..." + shown.substr(tail);
    }
  }
  std::string out = "[You can see the user's screen";
  if (!window.empty())
    out += ", showing the window \"" + utf8::bounded(window, 120) + "\"";
  return out + ". Its text, to use only if the question is about it:\n" + shown + "\n]\n\n";
}

std::string with_turn_context(std::string_view transcript, SpeechLanguage language,
                              std::optional<SpeechLanguage> previous, std::string_view pointer_text,
                              std::string_view pointer_window) {
  auto quoted = [](std::string_view raw) {
    std::string text = utf8::bounded(utf8::trim_ascii(raw), 120);
    std::replace_if(
        text.begin(), text.end(), [](char c) { return c == '"' || c == '\n' || c == '\r'; }, ' ');
    return "\"" + text + "\"";
  };
  const bool english = language == SpeechLanguage::English;
  std::string out(transcript);
  if (!pointer_text.empty() && may_refer_to_screen(transcript)) {
    out += english ? "\n[The mouse pointer is on " : "\n[Chuột đang chỉ vào ";
    out += quoted(pointer_text);
    if (!pointer_window.empty())
      out += (english ? " in the window " : " trong cửa sổ ") + quoted(pointer_window);
    out += english ? ". If asked about it, say what it is, then answer directly.]"
                   : ". Nếu hỏi về nó thì nói rõ đó là gì rồi trả lời thẳng.]";
  }
  // A small model tends to go on in the language of its last reply.
  if (english)
    out += "\n(Reply in English.)";
  else if (previous == SpeechLanguage::English)
    out += "\n(Trả lời bằng tiếng Việt.)";
  return out;
}

std::string sanitize_for_speech(std::string_view text) {
  std::string s = utf8::normalize_lf(text);

  // Strip fenced code blocks (```...```) so raw code is not read character by character.
  std::string no_fences;
  no_fences.reserve(s.size());
  std::size_t pos = 0;
  while (pos < s.size()) {
    const std::size_t fence = s.find("```", pos);
    if (fence == std::string::npos) {
      no_fences.append(s.substr(pos));
      break;
    }
    no_fences.append(s.substr(pos, fence - pos));
    const std::size_t close = s.find("```", fence + 3);
    if (close == std::string::npos) {
      break;
    }
    no_fences.push_back(' ');
    pos = close + 3;
  }

  // Convert markdown links [label](url) -> label.
  std::string no_links;
  no_links.reserve(no_fences.size());
  pos = 0;
  while (pos < no_fences.size()) {
    if (no_fences[pos] == '[') {
      const std::size_t rb = no_fences.find(']', pos + 1);
      if (rb != std::string::npos && rb + 1 < no_fences.size() && no_fences[rb + 1] == '(') {
        const std::size_t rp = no_fences.find(')', rb + 2);
        if (rp != std::string::npos) {
          no_links.append(no_fences.substr(pos + 1, rb - pos - 1));
          pos = rp + 1;
          continue;
        }
      }
    }
    no_links.push_back(no_fences[pos]);
    ++pos;
  }

  // Strip heading prefixes, list bullets, and inline markdown / LaTeX symbols.
  std::string cleaned;
  cleaned.reserve(no_links.size());
  bool at_line_start = true;
  for (std::size_t i = 0; i < no_links.size(); ++i) {
    const char c = no_links[i];
    if (c == '\n') {
      at_line_start = true;
      if (!cleaned.empty() && cleaned.back() != ' ')
        cleaned.push_back(' ');
      continue;
    }
    if (at_line_start) {
      if (c == ' ' || c == '\t' || c == '#' || c == '>')
        continue;
      if ((c == '-' || c == '*' || c == '+') && i + 1 < no_links.size() && no_links[i + 1] == ' ') {
        ++i;
        continue;
      }
      at_line_start = false;
    }
    if (c == '*' || c == '`' || c == '~' || c == '$') {
      continue;
    }
    if (c == '_' &&
        ((i + 1 < no_links.size() && no_links[i + 1] == '_') || i == 0 || no_links[i - 1] == ' ')) {
      continue;
    }
    cleaned.push_back(c);
  }

  // Collapse consecutive whitespace.
  std::string out;
  out.reserve(cleaned.size());
  bool prev_space = true;
  for (char c : cleaned) {
    const bool is_ws = (c == ' ' || c == '\t' || c == '\r' || c == '\n');
    if (is_ws) {
      if (!prev_space) {
        out.push_back(' ');
        prev_space = true;
      }
    } else {
      out.push_back(c);
      prev_space = false;
    }
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }

  // Drop punctuation/symbol-only fragments (e.g. "---", "...", "。") so TTS engines never receive
  // unpronounceable chunks that produce empty phonemes or HTTP 500 errors.
  bool has_speakable = false;
  std::size_t cp_idx = 0;
  std::uint32_t cp = 0;
  while (decode_utf8_codepoint(out, cp_idx, cp)) {
    if (cp < 0x80) {
      if (std::isalnum(static_cast<unsigned char>(cp))) {
        has_speakable = true;
        break;
      }
    } else {
      const bool is_punct_or_symbol =
          (cp >= 0x2000 && cp <= 0x206F) || // General Punctuation (—, …, quotes)
          (cp >= 0x2600 && cp <= 0x27BF) || // Misc Symbols & Dingbats
          (cp >= 0x3000 && cp <= 0x303F) || // CJK Symbols and Punctuation (。, 、, 「」)
          (cp >= 0xFE00 && cp <= 0xFE0F) || // Variation Selectors
          (cp >= 0xFF01 && cp <= 0xFF0F) || // Fullwidth ASCII punctuation
          (cp >= 0xFF1A && cp <= 0xFF20) || (cp >= 0xFF3B && cp <= 0xFF40) ||
          (cp >= 0xFF5B && cp <= 0xFF65) || (cp >= 0x1F300 && cp <= 0x1FAFF); // Emoji blocks
      if (!is_punct_or_symbol) {
        has_speakable = true;
        break;
      }
    }
  }
  if (!has_speakable) {
    return {};
  }
  return out;
}

std::vector<std::string> SentenceChunker::push(std::string_view delta) {
  std::vector<std::string> emitted;
  buffer_.append(delta);

  while (true) {
    std::size_t cut = std::string::npos;
    for (std::size_t i = 0; i < buffer_.size(); ++i) {
      const char c = buffer_[i];
      if (c == '\n') {
        cut = i + 1;
        break;
      }
      if (c == '!' || c == '?') {
        // Consume repeated punctuation like "!!" or "?!"
        std::size_t end = i + 1;
        while (end < buffer_.size() && (buffer_[end] == '!' || buffer_[end] == '?')) {
          ++end;
        }
        if (end < buffer_.size() &&
            (buffer_[end] == ' ' || buffer_[end] == '\n' || buffer_[end] == '"' ||
             buffer_[end] == '\'' || buffer_[end] == ')')) {
          cut = end + 1;
          break;
        }
      }
      if (c == '.') {
        // Ellipsis "..."
        if (i + 2 < buffer_.size() && buffer_[i + 1] == '.' && buffer_[i + 2] == '.') {
          if (i + 3 < buffer_.size() && (buffer_[i + 3] == ' ' || buffer_[i + 3] == '\n')) {
            cut = i + 4;
            break;
          }
          i += 2;
          continue;
        }
        if (!is_abbreviation_before_dot(buffer_, i) && i + 1 < buffer_.size() &&
            (buffer_[i + 1] == ' ' || buffer_[i + 1] == '\n' || buffer_[i + 1] == '"' ||
             buffer_[i + 1] == '\'' || buffer_[i + 1] == ')')) {
          cut = i + 2;
          break;
        }
      }
      // UTF-8 horizontal ellipsis U+2026 (E2 80 A6)
      if (i + 2 < buffer_.size() && static_cast<unsigned char>(buffer_[i]) == 0xE2 &&
          static_cast<unsigned char>(buffer_[i + 1]) == 0x80 &&
          static_cast<unsigned char>(buffer_[i + 2]) == 0xA6) {
        if (i + 3 < buffer_.size() && (buffer_[i + 3] == ' ' || buffer_[i + 3] == '\n')) {
          cut = i + 4;
          break;
        }
      }
    }

    // Break very long streaming sentences at a clause boundary so TTS starts smoothly.
    if (cut == std::string::npos && buffer_.size() >= 180) {
      for (std::size_t i = 100; i < buffer_.size(); ++i) {
        if ((buffer_[i] == ',' || buffer_[i] == ';' || buffer_[i] == ':') &&
            i + 1 < buffer_.size() && buffer_[i + 1] == ' ') {
          cut = i + 2;
          break;
        }
      }
    }

    // The very first words: a clause is enough, as long as it is not just "Ừ,".
    if (cut == std::string::npos && waiting_for_first_) {
      for (std::size_t i = 10; i + 1 < buffer_.size(); ++i) {
        if ((buffer_[i] == ',' || buffer_[i] == ';' || buffer_[i] == ':') &&
            buffer_[i + 1] == ' ') {
          cut = i + 2;
          break;
        }
      }
      if (cut == std::string::npos)
        cut = opening_phrase_end(buffer_);
    }

    if (cut == std::string::npos)
      break;

    std::string chunk = sanitize_for_speech(std::string_view(buffer_).substr(0, cut));
    buffer_.erase(0, cut);
    if (!chunk.empty()) {
      waiting_for_first_ = false;
      emitted.push_back(std::move(chunk));
    }
  }

  return emitted;
}

std::optional<std::string> SentenceChunker::flush() {
  std::string tail = sanitize_for_speech(buffer_);
  buffer_.clear();
  if (tail.empty())
    return std::nullopt;
  return tail;
}

void SentenceChunker::reset() {
  buffer_.clear();
  waiting_for_first_ = eager_first_;
}

std::vector<std::uint8_t> encode_wav_pcm16(std::span<const std::int16_t> samples,
                                           std::uint32_t sample_rate, std::uint16_t channels) {
  const std::uint16_t ch = channels == 0 ? 1 : channels;
  const std::uint16_t bits_per_sample = 16;
  const std::uint16_t block_align = static_cast<std::uint16_t>(ch * (bits_per_sample / 8));
  const std::uint32_t byte_rate = sample_rate * block_align;
  const std::uint32_t data_bytes =
      static_cast<std::uint32_t>(samples.size() * sizeof(std::int16_t));
  const std::uint32_t riff_size = 36 + data_bytes;

  std::vector<std::uint8_t> out;
  out.reserve(44 + data_bytes);
  out.insert(out.end(), {'R', 'I', 'F', 'F'});
  write_le32(out, riff_size);
  out.insert(out.end(), {'W', 'A', 'V', 'E'});
  out.insert(out.end(), {'f', 'm', 't', ' '});
  write_le32(out, 16); // PCM fmt chunk size
  write_le16(out, 1);  // PCM format
  write_le16(out, ch);
  write_le32(out, sample_rate);
  write_le32(out, byte_rate);
  write_le16(out, block_align);
  write_le16(out, bits_per_sample);
  out.insert(out.end(), {'d', 'a', 't', 'a'});
  write_le32(out, data_bytes);

  const std::size_t old_size = out.size();
  out.resize(old_size + data_bytes);
  if (data_bytes > 0) {
    std::memcpy(out.data() + old_size, samples.data(), data_bytes);
  }
  return out;
}

Result<std::string> transcribe_audio(HttpClient& http, const VoiceConfig& config,
                                     std::span<const std::uint8_t> wav_bytes,
                                     const std::optional<std::string>& api_key,
                                     const CancellationToken& cancellation) {
  if (wav_bytes.empty()) {
    return Result<std::string>::err("No audio recorded.");
  }

  const std::string boundary = "----LiveAgentVoiceBoundary7MA4YWxkTrZu0gW";
  std::string body;
  body.reserve(wav_bytes.size() + 512);

  auto add_field = [&](std::string_view name, std::string_view value) {
    body.append("--").append(boundary).append("\r\n");
    body.append("Content-Disposition: form-data; name=\"").append(name).append("\"\r\n\r\n");
    body.append(value).append("\r\n");
  };

  add_field("model",
            config.stt_model.empty() ? kDefaultSttModel : std::string_view(config.stt_model));
  add_field("response_format", "json");

  body.append("--").append(boundary).append("\r\n");
  body.append("Content-Disposition: form-data; name=\"file\"; filename=\"audio.wav\"\r\n");
  body.append("Content-Type: audio/wav\r\n\r\n");
  body.append(reinterpret_cast<const char*>(wav_bytes.data()), wav_bytes.size());
  body.append("\r\n--").append(boundary).append("--\r\n");

  HttpRequest req;
  req.method = "POST";
  req.url = trim_trailing_slashes(config.stt_base_url) + "/audio/transcriptions";
  req.disable_proxy = is_loopback(req.url);
  req.headers.emplace_back("Content-Type", "multipart/form-data; boundary=" + boundary);
  if (api_key.has_value() && !utf8::trim_ascii(*api_key).empty()) {
    req.headers.emplace_back("Authorization", "Bearer " + std::string(utf8::trim_ascii(*api_key)));
  }
  req.body = std::move(body);
  req.connect_timeout_ms = 5000;
  req.timeout_ms = 90000;
  req.max_response_bytes = 2 * 1024 * 1024;

  auto resp = http.send(req, cancellation);
  if (!resp) {
    if (resp.error().kind == HttpError::Kind::Timeout)
      return Result<std::string>::err("STT quá thời gian chờ. Bấm mic để thử lại.");
    return Result<std::string>::err("STT request failed: " + resp.error().message);
  }
  if (resp.value().status_code < 200 || resp.value().status_code >= 300) {
    const std::string detail = extract_error_detail(resp.value());
    return Result<std::string>::err(
        detail.empty() ? ("STT server returned HTTP " + std::to_string(resp.value().status_code))
                       : ("STT error: " + detail));
  }

  const auto j = nlohmann::json::parse(resp.value().body, nullptr, false);
  if (j.is_discarded() || !j.is_object() || !j.contains("text") || !j.at("text").is_string()) {
    return Result<std::string>::err("STT server returned an invalid JSON response.");
  }
  return Result<std::string>::ok(std::string(utf8::trim_ascii(j.at("text").get<std::string>())));
}

Result<std::vector<float>> speech_probabilities(HttpClient& http, const VoiceConfig& config,
                                                std::string_view session,
                                                std::span<const std::int16_t> samples,
                                                const CancellationToken& cancellation) {
  using Res = Result<std::vector<float>>;
  HttpRequest req;
  req.method = "POST";
  req.url =
      trim_trailing_slashes(config.stt_base_url) + "/audio/vad?session=" + std::string(session);
  req.disable_proxy = is_loopback(req.url);
  req.headers.emplace_back("Content-Type", "application/octet-stream");
  req.body.assign(reinterpret_cast<const char*>(samples.data()), samples.size_bytes());
  req.connect_timeout_ms = 500;
  req.timeout_ms = 1500; // the microphone keeps buffering meanwhile
  req.max_response_bytes = 64 * 1024;

  auto resp = http.send(req, cancellation);
  if (!resp)
    return Res::err("VAD request failed: " + resp.error().message);
  if (resp.value().status_code != 200)
    return Res::err("VAD server returned HTTP " + std::to_string(resp.value().status_code));
  const auto j = nlohmann::json::parse(resp.value().body, nullptr, false);
  if (!j.is_object() || !j.contains("speech") || !j.at("speech").is_array())
    return Res::err("VAD server returned an invalid response.");
  std::vector<float> scores;
  for (const auto& score : j.at("speech")) {
    if (!score.is_number())
      return Res::err("VAD server returned an invalid response.");
    scores.push_back(score.get<float>());
  }
  return Res::ok(std::move(scores));
}

Result<std::vector<std::uint8_t>> synthesize_speech(HttpClient& http, const VoiceConfig& config,
                                                    std::string_view sentence,
                                                    const std::optional<std::string>& api_key,
                                                    const CancellationToken& cancellation,
                                                    std::optional<SpeechLanguage> language) {
  const std::string clean = sanitize_for_speech(sentence);
  if (clean.empty()) {
    return Result<std::vector<std::uint8_t>>::ok({});
  }

  const TtsTarget target = resolve_tts_target(config, clean, language);
  const nlohmann::json payload = {
      {"model", target.model},     {"input", clean},
      {"voice", target.voice},     {"response_format", "wav"},
      {"speed", config.tts_speed},
  };

  HttpRequest req;
  req.method = "POST";
  req.url = trim_trailing_slashes(config.tts_base_url) + "/audio/speech";
  req.disable_proxy = is_loopback(req.url);
  req.headers.emplace_back("Content-Type", "application/json");
  if (api_key.has_value() && !utf8::trim_ascii(*api_key).empty()) {
    req.headers.emplace_back("Authorization", "Bearer " + std::string(utf8::trim_ascii(*api_key)));
  }
  req.body = payload.dump();
  req.connect_timeout_ms = 5000;
  req.timeout_ms = 90000;
  req.max_response_bytes = 16 * 1024 * 1024;

  auto resp = http.send(req, cancellation);
  if (!resp) {
    return Result<std::vector<std::uint8_t>>::err("TTS request failed: " + resp.error().message);
  }
  if (resp.value().status_code < 200 || resp.value().status_code >= 300) {
    const std::string detail = extract_error_detail(resp.value());
    return Result<std::vector<std::uint8_t>>::err(
        detail.empty() ? ("TTS server returned HTTP " + std::to_string(resp.value().status_code))
                       : ("TTS error: " + detail));
  }

  const std::string& raw = resp.value().body;
  std::vector<std::uint8_t> bytes(raw.size());
  if (!raw.empty()) {
    std::memcpy(bytes.data(), raw.data(), raw.size());
  }
  return Result<std::vector<std::uint8_t>>::ok(std::move(bytes));
}

} // namespace voice
} // namespace templlm::core
