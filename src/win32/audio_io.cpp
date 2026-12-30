#include "win32/audio_io.hpp"

#include "win32/win_utils.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <deque>
#include <future>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

// clang-format off
#include <mmsystem.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <wrl/client.h>
// clang-format on

namespace templlm::win32 {
namespace {

// One window of the voice activity model. Audio is judged a few windows at a time, because each
// batch is a request to the speech server.
constexpr std::size_t kRecordChunk = 512;
constexpr std::size_t kChunksPerBatch = 3;
constexpr DWORD kReadSliceMs = 50;
constexpr std::size_t kHistorySamples = 45 * kMicrophoneRate;
constexpr REFERENCE_TIME kCaptureBuffer = 10'000'000; // 1 s
constexpr int kMaxDetectorFailures = 3;
constexpr std::size_t kPlayBufferCount = 3;
constexpr std::uint32_t kPlayChunkMs = 40;
constexpr DWORD kWaitSliceMs = 20;
// A healthy device returns a buffer every few dozen ms. After an unplugged headset or a sleep it
// may never return one again, and only reopening it helps.
constexpr ULONGLONG kDeviceStallMs = 2000;

// Thread-safe event wrapper that may be shared with CancellationToken callbacks
// without risking use-after-close once the audio operation finishes.
struct EventSignal {
  std::mutex mutex;
  HANDLE handle = nullptr;

  [[nodiscard]] bool create() {
    handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return handle != nullptr;
  }

  void signal() {
    std::lock_guard<std::mutex> lock(mutex);
    if (handle != nullptr) {
      SetEvent(handle);
    }
  }

  void close() {
    HANDLE to_close = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex);
      to_close = handle;
      handle = nullptr;
    }
    if (to_close != nullptr) {
      CloseHandle(to_close);
    }
  }

  ~EventSignal() { close(); }
};

[[nodiscard]] float compute_pcm16_rms(const std::int16_t* samples, std::size_t count) noexcept {
  if (samples == nullptr || count == 0) {
    return 0.0f;
  }
  double sum_sq = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const double norm = static_cast<double>(samples[i]) / 32768.0;
    sum_sq += norm * norm;
  }
  const double rms = std::sqrt(sum_sq / static_cast<double>(count));
  return static_cast<float>(std::clamp(rms, 0.0, 1.0));
}

[[nodiscard]] std::string wave_out_error(std::string_view context, MMRESULT mm) {
  wchar_t text[MAXERRORLENGTH]{};
  if (waveOutGetErrorTextW(mm, text, MAXERRORLENGTH) == MMSYSERR_NOERROR) {
    return std::string(context) + ": " + wide_to_utf8(text);
  }
  return std::string(context) + " (MMRESULT " + std::to_string(mm) + ")";
}

[[nodiscard]] WAVEFORMATEX make_pcm16_format(std::uint32_t sample_rate,
                                             std::uint16_t channels) noexcept {
  WAVEFORMATEX wfx{};
  wfx.wFormatTag = WAVE_FORMAT_PCM;
  wfx.nChannels = channels;
  wfx.nSamplesPerSec = sample_rate;
  wfx.wBitsPerSample = 16;
  wfx.nBlockAlign = static_cast<WORD>((wfx.nChannels * wfx.wBitsPerSample) / 8u);
  wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
  wfx.cbSize = 0;
  return wfx;
}

[[nodiscard]] std::uint16_t read_u16_le(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                    (static_cast<std::uint16_t>(p[1]) << 8u));
}

[[nodiscard]] std::uint32_t read_u32_le(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8u) |
         (static_cast<std::uint32_t>(p[2]) << 16u) | (static_cast<std::uint32_t>(p[3]) << 24u);
}

struct ParsedWav {
  std::uint16_t channels = 0;
  std::uint32_t sample_rate = 0;
  std::uint16_t bits_per_sample = 0;
  std::span<const std::uint8_t> pcm_data;
};

[[nodiscard]] core::Result<ParsedWav> parse_pcm_wav(std::span<const std::uint8_t> wav_bytes) {
  using Res = core::Result<ParsedWav>;
  if (wav_bytes.size() < 12) {
    return Res::err("WAV buffer is too small.");
  }
  if (std::memcmp(wav_bytes.data(), "RIFF", 4) != 0 ||
      std::memcmp(wav_bytes.data() + 8, "WAVE", 4) != 0) {
    return Res::err("Invalid WAV header (missing RIFF/WAVE signature).");
  }

  static constexpr std::array<std::uint8_t, 16> kPcmSubFormatGuid = {
      0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
      0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};

  ParsedWav out;
  bool found_fmt = false;
  bool found_data = false;

  std::size_t offset = 12;
  while (offset + 8 <= wav_bytes.size()) {
    const std::uint8_t* chunk_hdr = wav_bytes.data() + offset;
    const std::uint32_t chunk_size = read_u32_le(chunk_hdr + 4);
    const std::size_t payload_offset = offset + 8;
    const std::size_t remaining = wav_bytes.size() - payload_offset;

    if (std::memcmp(chunk_hdr, "fmt ", 4) == 0) {
      if (chunk_size < 16 || remaining < 16) {
        return Res::err("WAV fmt chunk is truncated.");
      }
      const std::uint8_t* fmt = wav_bytes.data() + payload_offset;
      const std::uint16_t format_tag = read_u16_le(fmt + 0);
      const std::uint16_t channels = read_u16_le(fmt + 2);
      const std::uint32_t sample_rate = read_u32_le(fmt + 4);
      const std::uint16_t bits_per_sample = read_u16_le(fmt + 14);

      bool is_pcm = (format_tag == WAVE_FORMAT_PCM);
      if (!is_pcm && format_tag == 0xFFFEu && chunk_size >= 40 && remaining >= 40) {
        is_pcm = std::memcmp(fmt + 24, kPcmSubFormatGuid.data(), kPcmSubFormatGuid.size()) == 0;
      }
      if (!is_pcm) {
        return Res::err("Unsupported WAV format (only uncompressed PCM is supported).");
      }
      if (channels < 1 || channels > 2) {
        return Res::err("Unsupported WAV channel count (only mono and stereo are supported).");
      }
      if (bits_per_sample != 16) {
        return Res::err("Unsupported WAV bit depth (only 16-bit PCM is supported).");
      }
      if (sample_rate == 0 || sample_rate > 384000) {
        return Res::err("Unsupported WAV sample rate.");
      }

      out.channels = channels;
      out.sample_rate = sample_rate;
      out.bits_per_sample = bits_per_sample;
      found_fmt = true;
    } else if (std::memcmp(chunk_hdr, "data", 4) == 0) {
      const std::size_t data_len =
          (chunk_size == 0xFFFFFFFFu || chunk_size > remaining) ? remaining : chunk_size;
      out.pcm_data = wav_bytes.subspan(payload_offset, data_len);
      found_data = true;
    }

    if (found_fmt && found_data) {
      break;
    }

    if (chunk_size > remaining) {
      break;
    }
    const std::size_t pad = (chunk_size & 1u);
    if (chunk_size + pad > remaining) {
      break;
    }
    offset = payload_offset + chunk_size + pad;
  }

  if (!found_fmt) {
    return Res::err("WAV file is missing a fmt chunk.");
  }
  if (!found_data) {
    return Res::err("WAV file is missing a data chunk.");
  }

  const std::size_t block_align =
      static_cast<std::size_t>(out.channels) * static_cast<std::size_t>(out.bits_per_sample / 8u);
  if (block_align > 0) {
    const std::size_t aligned_size = (out.pcm_data.size() / block_align) * block_align;
    out.pcm_data = out.pcm_data.subspan(0, aligned_size);
  }
  return Res::ok(out);
}

constexpr float kUnmutedLevel = 0.8f;
constexpr REFERENCE_TIME kExclusiveBuffer = 1'000'000; // 100 ms
constexpr DWORD kExclusiveMs = 200;
constexpr GUID kPcmSubFormat = {
    0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

} // namespace

// IAudioMeterInformation, whose methods MinGW's headers leave out. Not in the anonymous namespace,
// where GCC may assume that no implementation exists and drop the virtual call.
struct PeakMeter : IUnknown {
  virtual HRESULT STDMETHODCALLTYPE GetPeakValue(float* peak) = 0;
};

namespace {

constexpr GUID kPeakMeterId = {
    0xc02216f6, 0x8c67, 0x4b5b, {0x9d, 0x00, 0xd0, 0x08, 0xe7, 0x3e, 0x00, 0x64}};

template <typename Interface, typename Use> void with_microphone(const GUID& id, Use use) {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> microphone;
    ComPtr<Interface> object;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   IID_PPV_ARGS(devices.GetAddressOf()))) &&
        SUCCEEDED(devices->GetDefaultAudioEndpoint(eCapture, eConsole, &microphone)) &&
        SUCCEEDED(microphone->Activate(id, CLSCTX_ALL, nullptr,
                                       reinterpret_cast<void**>(object.GetAddressOf())))) {
      use(*object.Get());
    }
  }
  if (SUCCEEDED(com))
    CoUninitialize();
}

} // namespace

bool is_default_microphone_muted() {
  bool muted = false;
  with_microphone<IAudioEndpointVolume>(
      __uuidof(IAudioEndpointVolume), [&](IAudioEndpointVolume& volume) {
        BOOL mute = FALSE;
        float level = 1.0f;
        muted = (SUCCEEDED(volume.GetMute(&mute)) && mute != FALSE) ||
                (SUCCEEDED(volume.GetMasterVolumeLevelScalar(&level)) && level <= 0.0f);
      });
  return muted;
}

bool unmute_default_microphone() {
  bool done = false;
  with_microphone<IAudioEndpointVolume>(
      __uuidof(IAudioEndpointVolume), [&](IAudioEndpointVolume& volume) {
        float level = 1.0f;
        if (SUCCEEDED(volume.GetMasterVolumeLevelScalar(&level)) && level <= 0.0f)
          (void)volume.SetMasterVolumeLevelScalar(kUnmutedLevel, nullptr);
        done = SUCCEEDED(volume.SetMute(FALSE, nullptr));
      });
  return done;
}

float default_microphone_peak() {
  float peak = 0.0f;
  with_microphone<PeakMeter>(kPeakMeterId,
                             [&](PeakMeter& meter) { (void)meter.GetPeakValue(&peak); });
  return peak;
}

bool restart_microphone_stream() {
  bool done = false;
  with_microphone<IAudioClient>(__uuidof(IAudioClient), [&](IAudioClient& client) {
    // Exclusive mode takes only formats the hardware has; these cover common microphones.
    for (const std::uint16_t channels : std::array<std::uint16_t, 3>{2, 1, 4}) {
      for (const std::uint32_t rate : {48000u, 44100u, 16000u}) {
        WAVEFORMATEXTENSIBLE format{};
        format.Format = make_pcm16_format(rate, channels);
        format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        format.Format.cbSize = sizeof(format) - sizeof(format.Format);
        format.Samples.wValidBitsPerSample = 16;
        format.SubFormat = kPcmSubFormat;
        if (client.IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &format.Format, nullptr) != S_OK)
          continue;
        if (SUCCEEDED(client.Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, kExclusiveBuffer, 0,
                                        &format.Format, nullptr)) &&
            SUCCEEDED(client.Start())) {
          Sleep(kExclusiveMs);
          (void)client.Stop();
          done = true;
        }
        return;
      }
    }
  });
  return done;
}

struct MicrophoneStream::Impl {
  std::mutex control; // start() and stop()
  std::thread worker;
  std::wstring device_id;
  HANDLE stop_event = nullptr;

  mutable std::mutex mutex;
  std::condition_variable changed;
  std::deque<std::int16_t> samples; // the newest kHistorySamples
  std::uint64_t end = 0;            // samples captured in total
  std::uint32_t dropouts = 0;
  bool running = false;
  std::string error;

  void capture(std::promise<core::Result<void>>& ready);
  void finish(std::string reason) {
    {
      std::lock_guard lock(mutex);
      running = false;
      error = std::move(reason);
    }
    changed.notify_all();
  }
};

namespace {

std::string audio_error(const char* what, HRESULT hr) {
  if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND))
    return "No microphone found.";
  if (hr == E_ACCESSDENIED)
    return "Windows blocks the microphone for desktop apps (Settings > Privacy > Microphone).";
  char code[16];
  std::snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(hr));
  return std::string(what) + " (" + code + ")";
}

HRESULT default_microphone(Microsoft::WRL::ComPtr<IMMDevice>& device, std::wstring& id) {
  Microsoft::WRL::ComPtr<IMMDeviceEnumerator> devices;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(devices.GetAddressOf()));
  if (SUCCEEDED(hr))
    hr = devices->GetDefaultAudioEndpoint(eCapture, eConsole, device.ReleaseAndGetAddressOf());
  LPWSTR raw = nullptr;
  if (SUCCEEDED(hr) && SUCCEEDED(device->GetId(&raw))) {
    id = raw;
    CoTaskMemFree(raw);
  }
  return hr;
}

HRESULT open_capture(IMMDevice& device, bool raw, HANDLE ready,
                     Microsoft::WRL::ComPtr<IAudioClient2>& client) {
  HRESULT hr = device.Activate(__uuidof(IAudioClient2), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void**>(client.ReleaseAndGetAddressOf()));
  if (FAILED(hr))
    return hr;
  AudioClientProperties properties{};
  properties.cbSize = sizeof(properties);
  properties.eCategory = AudioCategory_Other;
  properties.Options = raw ? AUDCLNT_STREAMOPTIONS_RAW : AUDCLNT_STREAMOPTIONS_NONE;
  hr = client->SetClientProperties(&properties);
  if (FAILED(hr))
    return hr;
  constexpr DWORD kAutoConvert = 0x80000000; // AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
  constexpr DWORD kGoodResampler = 0x08000000;
  WAVEFORMATEX format = make_pcm16_format(kMicrophoneRate, 1);
  hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                          AUDCLNT_STREAMFLAGS_EVENTCALLBACK | kAutoConvert | kGoodResampler,
                          kCaptureBuffer, 0, &format, nullptr);
  return SUCCEEDED(hr) ? client->SetEventHandle(ready) : hr;
}

// Lets the thread run ahead of ordinary work, as audio threads should. Loaded on demand so that
// nothing else depends on avrt.dll.
class AudioPriority {
public:
  AudioPriority() : library_(LoadLibraryExW(L"avrt.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
    if (library_ == nullptr)
      return;
    using Enter = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
    DWORD index = 0;
    if (auto enter = reinterpret_cast<Enter>(
            reinterpret_cast<void*>(GetProcAddress(library_, "AvSetMmThreadCharacteristicsW"))))
      task_ = enter(L"Pro Audio", &index);
  }
  ~AudioPriority() {
    using Leave = BOOL(WINAPI*)(HANDLE);
    if (task_ != nullptr) {
      if (auto leave = reinterpret_cast<Leave>(
              reinterpret_cast<void*>(GetProcAddress(library_, "AvRevertMmThreadCharacteristics"))))
        leave(task_);
    }
    if (library_ != nullptr)
      FreeLibrary(library_);
  }
  AudioPriority(const AudioPriority&) = delete;
  AudioPriority& operator=(const AudioPriority&) = delete;

private:
  HMODULE library_ = nullptr;
  HANDLE task_ = nullptr;
};

} // namespace

void MicrophoneStream::Impl::capture(std::promise<core::Result<void>>& ready) {
  using Res = core::Result<void>;
  using Microsoft::WRL::ComPtr;
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const HANDLE packet = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  std::string reason;
  {
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient2> client;
    ComPtr<IAudioCaptureClient> reader;
    HRESULT hr = default_microphone(device, device_id);
    if (SUCCEEDED(hr)) {
      // Raw skips the noise suppression of the driver, which eats soft speech.
      hr = open_capture(*device.Get(), true, packet, client);
      if (FAILED(hr))
        hr = open_capture(*device.Get(), false, packet, client);
    }
    if (SUCCEEDED(hr))
      hr = client->GetService(IID_PPV_ARGS(reader.GetAddressOf()));
    if (SUCCEEDED(hr))
      hr = client->Start();

    if (FAILED(hr)) {
      ready.set_value(Res::err(audio_error("Failed to open microphone", hr)));
    } else {
      {
        std::lock_guard lock(mutex);
        running = true;
        error.clear();
      }
      ready.set_value(Res::ok());

      const AudioPriority priority;
      const HANDLE events[] = {stop_event, packet};
      ULONGLONG last_packet_at = GetTickCount64();
      bool first = true;
      while (SUCCEEDED(hr)) {
        if (WaitForMultipleObjects(2, events, FALSE, 200) == WAIT_OBJECT_0)
          break;
        UINT32 frames = 0;
        while (SUCCEEDED(hr = reader->GetNextPacketSize(&frames)) && frames > 0) {
          BYTE* data = nullptr;
          DWORD flags = 0;
          hr = reader->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
          if (FAILED(hr))
            break;
          {
            std::lock_guard lock(mutex);
            const auto* pcm = reinterpret_cast<const std::int16_t*>(data);
            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0)
              samples.insert(samples.end(), frames, std::int16_t{0});
            else
              samples.insert(samples.end(), pcm, pcm + frames);
            if (samples.size() > kHistorySamples)
              samples.erase(samples.begin(),
                            samples.end() - static_cast<std::ptrdiff_t>(kHistorySamples));
            end += frames;
            if (!first && (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0)
              ++dropouts;
          }
          first = false;
          last_packet_at = GetTickCount64();
          reader->ReleaseBuffer(frames);
          changed.notify_all();
        }
        if (SUCCEEDED(hr) && GetTickCount64() - last_packet_at > kDeviceStallMs) {
          reason = "The microphone stopped sending audio.";
          break;
        }
      }
      if (FAILED(hr))
        reason = audio_error("Microphone capture interrupted", hr);
      client->Stop();
    }
  }
  if (packet != nullptr)
    CloseHandle(packet);
  if (SUCCEEDED(com))
    CoUninitialize();
  finish(std::move(reason));
}

MicrophoneStream::MicrophoneStream() : impl_(std::make_unique<Impl>()) {}

MicrophoneStream::~MicrophoneStream() {
  stop();
}

core::Result<void> MicrophoneStream::start() {
  using Res = core::Result<void>;
  bool running = false;
  {
    std::lock_guard lock(impl_->mutex);
    running = impl_->running;
  }
  if (running) {
    // Follow the user to a headset that was plugged in meanwhile.
    std::wstring now;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
      Microsoft::WRL::ComPtr<IMMDevice> device;
      (void)default_microphone(device, now);
    }
    if (SUCCEEDED(com))
      CoUninitialize();
    std::lock_guard control(impl_->control);
    if (now.empty() || now == impl_->device_id)
      return Res::ok();
  }
  stop();

  std::lock_guard control(impl_->control);
  impl_->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (impl_->stop_event == nullptr)
    return Res::err("Failed to create audio capture event.");
  std::promise<Res> ready;
  auto opened = ready.get_future();
  impl_->worker = std::thread(
      [impl = impl_.get(), ready = std::move(ready)]() mutable { impl->capture(ready); });
  return opened.get();
}

void MicrophoneStream::stop() {
  std::lock_guard control(impl_->control);
  if (impl_->stop_event != nullptr)
    SetEvent(impl_->stop_event);
  if (impl_->worker.joinable())
    impl_->worker.join();
  if (impl_->stop_event != nullptr) {
    CloseHandle(impl_->stop_event);
    impl_->stop_event = nullptr;
  }
  std::lock_guard lock(impl_->mutex);
  impl_->samples = {}; // nothing that was said stays in memory
}

std::uint64_t MicrophoneStream::position() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->end;
}

std::uint32_t MicrophoneStream::take_dropouts() {
  std::lock_guard lock(impl_->mutex);
  return std::exchange(impl_->dropouts, 0);
}

core::Result<std::vector<std::int16_t>>
MicrophoneStream::read(std::uint64_t& position, std::size_t count, std::uint32_t timeout_ms) {
  using Res = core::Result<std::vector<std::int16_t>>;
  std::unique_lock lock(impl_->mutex);
  impl_->changed.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                          [&] { return impl_->end >= position + count || !impl_->running; });
  const std::uint64_t oldest = impl_->end - impl_->samples.size();
  position = std::max(position, oldest);
  if (impl_->end < position + count) {
    if (impl_->running)
      return Res::ok({});
    return Res::err(impl_->error.empty() ? "The microphone is closed." : impl_->error);
  }
  const auto from = impl_->samples.begin() + static_cast<std::ptrdiff_t>(position - oldest);
  position += count;
  return Res::ok(std::vector<std::int16_t>(from, from + static_cast<std::ptrdiff_t>(count)));
}

namespace {

// Judges a batch of audio, one probability per chunk. Without an answer, loudness decides.
class ChunkJudge {
public:
  explicit ChunkJudge(const SpeechDetector& detector) : detector_(detector) {}

  [[nodiscard]] std::vector<std::optional<double>> judge(std::span<const std::int16_t> batch) {
    std::vector<std::optional<double>> out(batch.size() / kRecordChunk);
    if (batch.empty() || !detector_ || failures_ >= kMaxDetectorFailures)
      return out;
    const auto scores = detector_(batch);
    if (!scores || scores->size() != out.size()) {
      ++failures_;
      return out;
    }
    failures_ = 0;
    std::copy(scores->begin(), scores->end(), out.begin());
    return out;
  }

private:
  const SpeechDetector& detector_;
  int failures_ = 0;
};

constexpr std::uint32_t kChunkMs = kRecordChunk * 1000 / kMicrophoneRate;

} // namespace

core::Result<RecordedAudio> AudioRecorder::record_utterance(
    MicrophoneStream& microphone, const VadOptions& opts, const core::CancellationToken& cancel,
    const std::function<void(float)>& on_level, const std::function<void()>& on_speech_start) {
  using Res = core::Result<RecordedAudio>;
  RecordedAudio result;
  if (cancel.is_cancelled())
    return Res::ok(std::move(result));
  if (auto started = microphone.start(); !started)
    return Res::err(started.error());

  using Event = core::voice::Endpointer::Event;
  core::voice::Endpointer endpointer(
      {opts.energy_threshold, opts.silence_ms, opts.min_speech_ms, opts.pause_ms}, gate_);
  ChunkJudge judge(opts.detector);
  std::uint64_t position = opts.start_at.value_or(microphone.position());
  const std::size_t pre_roll = static_cast<std::size_t>(kMicrophoneRate) * opts.pre_roll_ms / 1000u;
  std::vector<std::int16_t> before; // what was heard before speech, so that its onset is kept
  std::uint64_t waited_samples = 0;
  bool done = false;

  while (!done && !cancel.is_cancelled()) {
    auto batch = microphone.read(position, kRecordChunk * kChunksPerBatch, kReadSliceMs);
    if (!batch) {
      if (on_level)
        on_level(0.0f);
      return Res::err(batch.error());
    }
    const auto speech = judge.judge(batch.value());
    for (std::size_t i = 0; i < speech.size() && !done && !cancel.is_cancelled(); ++i) {
      const auto pcm =
          std::span<const std::int16_t>(batch.value()).subspan(i * kRecordChunk, kRecordChunk);
      const float rms = compute_pcm16_rms(pcm.data(), pcm.size());
      if (on_level)
        on_level(rms);
      result.has_signal = result.has_signal || rms > 0.0f;

      const auto event = endpointer.push(rms, kChunkMs, speech[i]);
      if (event == Event::Start) {
        result.speech_detected = true;
        result.samples = std::exchange(before, {});
      }
      if (result.speech_detected) {
        result.samples.insert(result.samples.end(), pcm.begin(), pcm.end());
      } else {
        before.insert(before.end(), pcm.begin(), pcm.end());
        waited_samples += pcm.size();
      }

      switch (event) {
      case Event::Start:
        if (on_speech_start)
          on_speech_start();
        break;
      case Event::Pause:
        if (opts.on_pause)
          opts.on_pause(result.samples);
        break;
      case Event::Resume:
        if (opts.on_resume)
          opts.on_resume();
        break;
      case Event::End:
        done = true;
        break;
      case Event::Discard:
        before = std::exchange(result.samples, {});
        result.speech_detected = false;
        break;
      case Event::None:
        break;
      }
      if (before.size() > pre_roll)
        before.erase(before.begin(), before.end() - static_cast<std::ptrdiff_t>(pre_roll));

      const std::uint64_t length = result.speech_detected ? result.samples.size() : waited_samples;
      if (opts.max_record_ms > 0 && length * 1000u / kMicrophoneRate >= opts.max_record_ms)
        done = true;
    }
  }

  if (on_level)
    on_level(0.0f);
  return Res::ok(cancel.is_cancelled() ? RecordedAudio{} : std::move(result));
}

struct BargeInMonitor::Impl {
  std::mutex mutex;
  std::thread worker;
  std::atomic<bool> stop_requested{false};
  std::atomic<bool> running{false};
  core::voice::SpeechGate gate;
  core::voice::EchoGuard guard; // what it learned about the loudspeakers helps the next reply
};

BargeInMonitor::BargeInMonitor() : impl_(std::make_unique<Impl>()) {}

BargeInMonitor::~BargeInMonitor() {
  stop();
}

core::Result<void> BargeInMonitor::start(MicrophoneStream& microphone, SpeechDetector detector,
                                         double sensitivity, std::function<float()> playback_level,
                                         std::function<void(std::uint64_t)> on_barge_in) {
  using Res = core::Result<void>;
  stop();
  if (auto started = microphone.start(); !started)
    return Res::err(started.error());

  std::lock_guard lock(impl_->mutex);
  impl_->stop_requested.store(false, std::memory_order_release);
  impl_->running.store(true, std::memory_order_release);
  impl_->worker = std::thread([this, &microphone, detector = std::move(detector), sensitivity,
                               playback_level = std::move(playback_level),
                               on_barge_in = std::move(on_barge_in)] {
    ChunkJudge judge(detector);
    std::uint64_t position = microphone.position();
    impl_->guard.begin_reply();
    bool triggered = false;
    while (!triggered && !impl_->stop_requested.load(std::memory_order_acquire)) {
      auto batch = microphone.read(position, kRecordChunk * kChunksPerBatch, kReadSliceMs);
      if (!batch)
        break;
      const float playback = playback_level();
      const auto speech = judge.judge(batch.value());
      for (std::size_t i = 0; i < speech.size() && !triggered; ++i) {
        const float rms = compute_pcm16_rms(batch.value().data() + i * kRecordChunk, kRecordChunk);
        const bool loud = impl_->gate.push(rms, kChunkMs, sensitivity);
        triggered =
            impl_->guard.push(rms, playback, speech[i] ? *speech[i] >= 0.5 : loud, kChunkMs);
      }
    }
    impl_->running.store(false, std::memory_order_release);
    if (triggered && !impl_->stop_requested.load(std::memory_order_acquire))
      on_barge_in(position);
  });
  return Res::ok();
}

void BargeInMonitor::stop() {
  impl_->stop_requested.store(true, std::memory_order_release);
  std::thread to_join;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->worker.joinable() && impl_->worker.get_id() != std::this_thread::get_id())
      to_join = std::move(impl_->worker);
  }
  if (to_join.joinable())
    to_join.join();
  impl_->running.store(false, std::memory_order_release);
}

bool BargeInMonitor::is_running() const noexcept {
  return impl_->running.load(std::memory_order_acquire);
}

struct AudioPlayer::Impl {
  std::mutex play_mutex;
  std::mutex state_mutex;
  std::shared_ptr<EventSignal> active_signal;
  std::atomic<bool> stop_requested{false};
};

AudioPlayer::AudioPlayer() : impl_(std::make_unique<Impl>()) {}

AudioPlayer::~AudioPlayer() {
  stop();
}

void AudioPlayer::stop() {
  impl_->stop_requested.store(true, std::memory_order_release);
  std::shared_ptr<EventSignal> sig;
  {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    sig = impl_->active_signal;
  }
  if (sig) {
    sig->signal();
  }
}

core::Result<void> AudioPlayer::play_wav(std::span<const std::uint8_t> wav_bytes,
                                         const core::CancellationToken& cancel,
                                         const std::function<void(float)>& on_level) {
  using Res = core::Result<void>;

  auto parsed = parse_pcm_wav(wav_bytes);
  if (!parsed) {
    return Res::err(std::move(parsed.error()));
  }
  const ParsedWav wav = parsed.value();
  if (wav.pcm_data.empty()) {
    return Res::ok();
  }

  std::lock_guard<std::mutex> play_lock(impl_->play_mutex);
  if (cancel.is_cancelled()) {
    return Res::ok();
  }

  auto signal = std::make_shared<EventSignal>();
  if (!signal->create()) {
    return Res::err("Failed to create audio playback event.");
  }

  {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    impl_->stop_requested.store(false, std::memory_order_release);
    impl_->active_signal = signal;
  }
  cancel.on_cancel([signal]() { signal->signal(); });

  auto clear_active_signal = [&]() {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    if (impl_->active_signal == signal) {
      impl_->active_signal.reset();
    }
  };

  WAVEFORMATEX wfx = make_pcm16_format(wav.sample_rate, wav.channels);
  HWAVEOUT hwo = nullptr;
  MMRESULT mm = waveOutOpen(&hwo, WAVE_MAPPER, &wfx, reinterpret_cast<DWORD_PTR>(signal->handle), 0,
                            CALLBACK_EVENT);
  if (mm != MMSYSERR_NOERROR) {
    clear_active_signal();
    signal->close();
    return Res::err(wave_out_error("Failed to open audio output device", mm));
  }

  const std::size_t block_align = wfx.nBlockAlign;
  const std::size_t frames_per_chunk =
      std::max<std::size_t>(1, (static_cast<std::size_t>(wav.sample_rate) * kPlayChunkMs) / 1000u);
  const std::size_t bytes_per_chunk = frames_per_chunk * block_align;

  struct OutSlot {
    WAVEHDR hdr{};
    std::vector<std::int16_t> samples;
    float rms = 0.0f;
    bool prepared = false;
    bool in_flight = false;
  };
  std::array<OutSlot, kPlayBufferCount> slots;
  for (auto& slot : slots) {
    slot.samples.resize(bytes_per_chunk / sizeof(std::int16_t));
  }

  std::size_t cursor = 0;
  std::size_t in_flight_count = 0;
  std::string write_error;

  auto submit_slot = [&](OutSlot& slot) -> bool {
    const std::size_t remaining = wav.pcm_data.size() - cursor;
    const std::size_t chunk_bytes = std::min(bytes_per_chunk, remaining);
    const std::size_t sample_count = chunk_bytes / sizeof(std::int16_t);
    if (sample_count == 0) {
      return false;
    }

    std::memcpy(slot.samples.data(), wav.pcm_data.data() + cursor, chunk_bytes);
    cursor += chunk_bytes;
    slot.rms = compute_pcm16_rms(slot.samples.data(), sample_count);

    slot.hdr = WAVEHDR{};
    slot.hdr.lpData = reinterpret_cast<LPSTR>(slot.samples.data());
    slot.hdr.dwBufferLength = static_cast<DWORD>(chunk_bytes);

    MMRESULT res = waveOutPrepareHeader(hwo, &slot.hdr, sizeof(WAVEHDR));
    if (res != MMSYSERR_NOERROR) {
      write_error = wave_out_error("Failed to prepare audio output buffer", res);
      return false;
    }
    slot.prepared = true;

    res = waveOutWrite(hwo, &slot.hdr, sizeof(WAVEHDR));
    if (res != MMSYSERR_NOERROR) {
      waveOutUnprepareHeader(hwo, &slot.hdr, sizeof(WAVEHDR));
      slot.prepared = false;
      write_error = wave_out_error("Failed to write audio output buffer", res);
      return false;
    }
    slot.in_flight = true;
    ++in_flight_count;
    return true;
  };

  auto should_stop = [&]() noexcept {
    return cancel.is_cancelled() || impl_->stop_requested.load(std::memory_order_acquire);
  };

  for (std::size_t i = 0; i < kPlayBufferCount && cursor < wav.pcm_data.size(); ++i) {
    if (should_stop() || !submit_slot(slots[i])) {
      break;
    }
  }

  std::size_t head = 0;
  if (in_flight_count > 0 && on_level && !should_stop()) {
    on_level(slots[head].rms);
  }

  ULONGLONG last_progress_at = GetTickCount64();
  while (in_flight_count > 0 && write_error.empty()) {
    if (should_stop()) {
      waveOutReset(hwo);
      break;
    }

    bool progressed = false;
    while (in_flight_count > 0 && (slots[head].hdr.dwFlags & WHDR_DONE) != 0) {
      progressed = true;
      OutSlot& finished = slots[head];
      if (finished.prepared) {
        waveOutUnprepareHeader(hwo, &finished.hdr, sizeof(WAVEHDR));
        finished.prepared = false;
      }
      finished.in_flight = false;
      --in_flight_count;

      if (cursor < wav.pcm_data.size() && !should_stop()) {
        if (!submit_slot(finished)) {
          break;
        }
      }

      head = (head + 1) % kPlayBufferCount;
      if (in_flight_count > 0 && on_level && !should_stop()) {
        on_level(slots[head].rms);
      }
    }

    if (in_flight_count == 0 || !write_error.empty()) {
      break;
    }
    if (progressed) {
      last_progress_at = GetTickCount64();
    } else {
      if (GetTickCount64() - last_progress_at > kDeviceStallMs) {
        write_error = "The audio output device stopped playing.";
        break;
      }
      WaitForSingleObject(signal->handle, kWaitSliceMs);
    }
  }

  clear_active_signal();
  waveOutReset(hwo);
  for (auto& slot : slots) {
    if (slot.prepared) {
      waveOutUnprepareHeader(hwo, &slot.hdr, sizeof(WAVEHDR));
      slot.prepared = false;
      slot.in_flight = false;
    }
  }
  waveOutClose(hwo);
  signal->close();

  if (on_level) {
    on_level(0.0f);
  }

  if (!write_error.empty()) {
    return Res::err(std::move(write_error));
  }
  return Res::ok();
}

} // namespace templlm::win32
