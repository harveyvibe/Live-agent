#include "win32/voice_turn.hpp"

#include "win32/winhttp_client.hpp"

#include <deque>
#include <memory>
#include <thread>

namespace templlm::win32 {
namespace {

constexpr std::size_t kWavHeaderBytes = 44; // a clip this short holds no samples

template <typename T> class BoundedQueue {
public:
  explicit BoundedQueue(std::size_t capacity) : capacity_(capacity) {}

  void push(T item) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return closed_ || items_.size() < capacity_; });
    if (closed_)
      return;
    items_.push_back(std::move(item));
    changed_.notify_all();
  }

  bool pop(T& out) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return closed_ || !items_.empty(); });
    if (items_.empty())
      return false;
    out = std::move(items_.front());
    items_.pop_front();
    changed_.notify_all();
    return true;
  }

  void close(bool clear_pending) {
    {
      std::lock_guard lock(mutex_);
      closed_ = true;
      if (clear_pending)
        items_.clear();
    }
    changed_.notify_all();
  }

private:
  std::size_t capacity_;
  std::mutex mutex_;
  std::condition_variable changed_;
  std::deque<T> items_;
  bool closed_ = false;
};

} // namespace

void PlaybackGate::open() {
  {
    std::lock_guard lock(mutex_);
    open_ = true;
  }
  changed_.notify_all();
}

bool PlaybackGate::is_open() const {
  std::lock_guard lock(mutex_);
  return open_;
}

bool PlaybackGate::wait(const core::CancellationToken& cancel) {
  std::unique_lock lock(mutex_);
  while (!open_ && !cancel.is_cancelled())
    changed_.wait_for(lock, std::chrono::milliseconds(20));
  return !cancel.is_cancelled();
}

VoiceTurnResult run_voice_turn(const VoiceTurnOptions& options,
                               const std::vector<std::int16_t>& samples, std::uint32_t sample_rate,
                               PlaybackGate& gate, const core::CancellationToken& cancel) {
  VoiceTurnResult result;
  auto stage = [&](VoiceTurnStage value) {
    if (options.on_stage && !cancel.is_cancelled())
      options.on_stage(value);
  };

  stage(VoiceTurnStage::Transcribing);
  std::thread warm_up;
  if (options.warm_up)
    warm_up = std::thread([&] { options.warm_up(cancel); });
  WinHttpClient http;
  const auto wav = core::voice::encode_wav_pcm16(samples, sample_rate, 1);
  auto heard = core::voice::transcribe_audio(http, options.voice, wav, options.api_key, cancel);
  if (warm_up.joinable())
    warm_up.join();
  if (cancel.is_cancelled())
    return result;
  if (!heard) {
    result.error = heard.error();
    return result;
  }
  result.language =
      core::voice::follow_speech_language(heard.value(), options.previous_language, 3);
  auto messages = options.build_messages(heard.value(), result.language);
  if (heard.value().empty() || !messages)
    return result;
  result.user_text = heard.value();
  stage(VoiceTurnStage::Thinking);

  // Shared, because the cancellation callback can outlive this call.
  auto sentences = std::make_shared<BoundedQueue<std::string>>(16);
  struct Clip {
    std::vector<std::uint8_t> wav;
    std::string text;
  };
  auto audio = std::make_shared<BoundedQueue<Clip>>(3);
  cancel.on_cancel([sentences, audio] {
    sentences->close(true);
    audio->close(true);
  });

  std::string speech_error; // written by the synthesis thread, read after it is joined
  std::thread synthesis([&] {
    WinHttpClient tts_http;
    std::string sentence;
    core::SpeechLanguage language = result.language;
    bool may_recover = static_cast<bool>(options.recover_speech);
    while (!cancel.is_cancelled() && sentences->pop(sentence)) {
      // One voice for the whole reply, unless it really switches language.
      language = core::voice::follow_speech_language(sentence, language, 4);
      auto spoken = core::voice::synthesize_speech(tts_http, options.voice, sentence,
                                                   options.api_key, cancel, language);
      if (!spoken && may_recover && !cancel.is_cancelled()) {
        may_recover = false;
        if (options.recover_speech(cancel))
          spoken = core::voice::synthesize_speech(tts_http, options.voice, sentence,
                                                  options.api_key, cancel, language);
      }
      if (cancel.is_cancelled())
        break;
      if (!spoken) {
        if (speech_error.empty())
          speech_error = spoken.error();
      } else if (spoken.value().size() > kWavHeaderBytes) {
        audio->push(Clip{std::move(spoken.value()), sentence});
      }
    }
    audio->close(false);
  });
  std::string played; // like played_audio, read after the playback thread is joined
  std::thread playback([&] {
    Clip clip;
    while (audio->pop(clip)) {
      if (!gate.wait(cancel))
        break;
      stage(VoiceTurnStage::Speaking);
      result.played_audio = true; // read after this thread is joined
      played += (played.empty() ? "" : " ") + clip.text;
      options.play(clip.wav, cancel);
    }
  });

  core::voice::SentenceChunker chunker(options.eager_first_clause);
  auto reply = options.chat(std::move(*messages), cancel, [&](const core::GenerationEvent& event) {
    if (cancel.is_cancelled())
      return;
    if (event.kind == core::GenerationEventKind::Reset) {
      chunker.reset();
      return;
    }
    for (auto& sentence : chunker.push(event.text))
      sentences->push(std::move(sentence));
  });
  if (reply && !cancel.is_cancelled()) {
    if (auto tail = chunker.flush())
      sentences->push(std::move(*tail));
  }
  sentences->close(cancel.is_cancelled());
  synthesis.join();
  playback.join();

  if (!reply)
    result.error = reply.error().user_message();
  else if (!result.played_audio)
    result.error = speech_error;
  if (cancel.is_cancelled())
    result.reply = std::move(played);
  else if (reply)
    result.reply = std::move(reply.value().content);
  return result;
}

} // namespace templlm::win32
