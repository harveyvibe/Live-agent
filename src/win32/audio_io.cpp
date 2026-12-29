#include "win32/audio_io.hpp"

#include "win32/win_utils.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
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

constexpr std::size_t kRecordBufferCount = 6;
constexpr std::uint32_t kRecordChunkMs = 30;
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

class PreRollBuffer {
public:
  explicit PreRollBuffer(std::size_t capacity) : buf_(capacity) {}

  void push(const std::int16_t* data, std::size_t count) {
    if (buf_.empty() || data == nullptr || count == 0) {
      return;
    }
    if (count >= buf_.size()) {
      const std::int16_t* tail = data + (count - buf_.size());
      std::copy(tail, tail + buf_.size(), buf_.begin());
      head_ = 0;
      size_ = buf_.size();
      return;
    }
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t idx = (head_ + size_) % buf_.size();
      buf_[idx] = data[i];
      if (size_ < buf_.size()) {
        ++size_;
      } else {
        head_ = (head_ + 1) % buf_.size();
      }
    }
  }

  void flush_into(std::vector<std::int16_t>& out) {
    if (size_ == 0) {
      return;
    }
    out.reserve(out.size() + size_);
    const std::size_t first_part = std::min(size_, buf_.size() - head_);
    out.insert(out.end(), buf_.begin() + static_cast<std::ptrdiff_t>(head_),
               buf_.begin() + static_cast<std::ptrdiff_t>(head_ + first_part));
    if (size_ > first_part) {
      out.insert(out.end(), buf_.begin(),
                 buf_.begin() + static_cast<std::ptrdiff_t>(size_ - first_part));
    }
    head_ = 0;
    size_ = 0;
  }

private:
  std::vector<std::int16_t> buf_;
  std::size_t head_ = 0;
  std::size_t size_ = 0;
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

[[nodiscard]] std::string wave_in_error(std::string_view context, MMRESULT mm) {
  wchar_t text[MAXERRORLENGTH]{};
  if (waveInGetErrorTextW(mm, text, MAXERRORLENGTH) == MMSYSERR_NOERROR) {
    return std::string(context) + ": " + wide_to_utf8(text);
  }
  return std::string(context) + " (MMRESULT " + std::to_string(mm) + ")";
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

void cleanup_wave_in(HWAVEIN& hwi, std::vector<WAVEHDR>& headers,
                     std::vector<bool>& prepared) noexcept {
  if (hwi == nullptr) {
    return;
  }
  waveInStop(hwi);
  waveInReset(hwi);
  for (std::size_t i = 0; i < headers.size(); ++i) {
    if (i < prepared.size() && prepared[i]) {
      waveInUnprepareHeader(hwi, &headers[i], sizeof(WAVEHDR));
      prepared[i] = false;
    }
  }
  waveInClose(hwi);
  hwi = nullptr;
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

core::Result<RecordedAudio>
AudioRecorder::record_utterance(const VadOptions& opts, const core::CancellationToken& cancel,
                                const std::function<void(float)>& on_level,
                                const std::function<void()>& on_speech_start) {
  using Res = core::Result<RecordedAudio>;

  if (opts.sample_rate == 0 || opts.sample_rate > 192000) {
    return Res::err("Invalid recording sample rate.");
  }

  RecordedAudio empty_audio;
  empty_audio.sample_rate = opts.sample_rate;
  empty_audio.speech_detected = false;

  if (cancel.is_cancelled()) {
    return Res::ok(std::move(empty_audio));
  }

  auto signal = std::make_shared<EventSignal>();
  if (!signal->create()) {
    return Res::err("Failed to create audio capture event.");
  }
  cancel.on_cancel([signal]() { signal->signal(); });

  WAVEFORMATEX wfx = make_pcm16_format(opts.sample_rate, 1);
  HWAVEIN hwi = nullptr;
  MMRESULT mm = waveInOpen(&hwi, WAVE_MAPPER, &wfx, reinterpret_cast<DWORD_PTR>(signal->handle), 0,
                           CALLBACK_EVENT);
  if (mm != MMSYSERR_NOERROR) {
    signal->close();
    return Res::err(wave_in_error("Failed to open microphone", mm));
  }

  const std::size_t samples_per_chunk = std::max<std::size_t>(
      1, (static_cast<std::size_t>(opts.sample_rate) * kRecordChunkMs) / 1000u);
  const DWORD bytes_per_chunk = static_cast<DWORD>(samples_per_chunk * sizeof(std::int16_t));

  std::vector<std::vector<std::int16_t>> buffers(kRecordBufferCount,
                                                 std::vector<std::int16_t>(samples_per_chunk));
  std::vector<WAVEHDR> headers(kRecordBufferCount);
  std::vector<bool> prepared(kRecordBufferCount, false);

  for (std::size_t i = 0; i < kRecordBufferCount; ++i) {
    headers[i] = WAVEHDR{};
    headers[i].lpData = reinterpret_cast<LPSTR>(buffers[i].data());
    headers[i].dwBufferLength = bytes_per_chunk;

    mm = waveInPrepareHeader(hwi, &headers[i], sizeof(WAVEHDR));
    if (mm != MMSYSERR_NOERROR) {
      cleanup_wave_in(hwi, headers, prepared);
      signal->close();
      return Res::err(wave_in_error("Failed to prepare audio input buffer", mm));
    }
    prepared[i] = true;

    mm = waveInAddBuffer(hwi, &headers[i], sizeof(WAVEHDR));
    if (mm != MMSYSERR_NOERROR) {
      cleanup_wave_in(hwi, headers, prepared);
      signal->close();
      return Res::err(wave_in_error("Failed to queue audio input buffer", mm));
    }
  }

  mm = waveInStart(hwi);
  if (mm != MMSYSERR_NOERROR) {
    cleanup_wave_in(hwi, headers, prepared);
    signal->close();
    return Res::err(wave_in_error("Failed to start microphone capture", mm));
  }

  const std::size_t pre_roll_samples =
      (static_cast<std::size_t>(opts.sample_rate) * opts.pre_roll_ms) / 1000u;
  PreRollBuffer pre_roll(pre_roll_samples);

  RecordedAudio result;
  result.sample_rate = opts.sample_rate;
  result.speech_detected = false;

  std::size_t next_idx = 0;
  core::voice::Endpointer endpointer(
      {opts.energy_threshold, opts.silence_ms, opts.min_speech_ms, opts.pause_ms}, gate_);
  using Event = core::voice::Endpointer::Event;
  std::uint64_t waited_samples = 0;
  ULONGLONG last_buffer_at = GetTickCount64();
  bool done = false;

  while (!done && !cancel.is_cancelled()) {
    bool processed_any = false;
    while (!done && !cancel.is_cancelled() && (headers[next_idx].dwFlags & WHDR_DONE) != 0) {
      processed_any = true;
      WAVEHDR& hdr = headers[next_idx];
      const std::size_t count =
          static_cast<std::size_t>(hdr.dwBytesRecorded) / sizeof(std::int16_t);
      const std::int16_t* pcm = buffers[next_idx].data();

      if (count > 0) {
        const float rms = compute_pcm16_rms(pcm, count);
        if (on_level) {
          on_level(rms);
        }

        result.has_signal = result.has_signal || rms > 0.0f;
        const auto event =
            endpointer.push(rms, static_cast<std::uint32_t>((count * 1000ULL) / opts.sample_rate));
        if (event == Event::Start) {
          result.speech_detected = true;
          pre_roll.flush_into(result.samples);
        }
        if (result.speech_detected) {
          result.samples.insert(result.samples.end(), pcm, pcm + count);
        } else {
          pre_roll.push(pcm, count);
          waited_samples += count;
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
          pre_roll.push(result.samples.data(), result.samples.size());
          result.samples.clear();
          result.speech_detected = false;
          break;
        case Event::None:
          break;
        }

        const std::uint64_t length =
            result.speech_detected ? result.samples.size() : waited_samples;
        if (opts.max_record_ms > 0 && (length * 1000ULL) / opts.sample_rate >= opts.max_record_ms) {
          done = true;
        }
      }

      if (!done && !cancel.is_cancelled()) {
        hdr.dwFlags &= ~static_cast<DWORD>(WHDR_DONE);
        hdr.dwBytesRecorded = 0;
        mm = waveInAddBuffer(hwi, &hdr, sizeof(WAVEHDR));
        if (mm != MMSYSERR_NOERROR) {
          cleanup_wave_in(hwi, headers, prepared);
          signal->close();
          if (on_level) {
            on_level(0.0f);
          }
          return Res::err(wave_in_error("Microphone capture interrupted", mm));
        }
      }

      next_idx = (next_idx + 1) % kRecordBufferCount;
    }

    if (processed_any) {
      last_buffer_at = GetTickCount64();
    } else if (!done && !cancel.is_cancelled()) {
      if (GetTickCount64() - last_buffer_at > kDeviceStallMs) {
        cleanup_wave_in(hwi, headers, prepared);
        signal->close();
        return Res::err("The microphone stopped sending audio.");
      }
      WaitForSingleObject(signal->handle, kWaitSliceMs);
    }
  }

  cleanup_wave_in(hwi, headers, prepared);
  signal->close();

  if (on_level) {
    on_level(0.0f);
  }

  if (cancel.is_cancelled()) {
    return Res::ok(std::move(empty_audio));
  }
  return Res::ok(std::move(result));
}

struct BargeInMonitor::Impl {
  std::mutex mutex;
  std::thread worker;
  std::shared_ptr<EventSignal> signal;
  std::atomic<bool> stop_requested{false};
  std::atomic<bool> running{false};
};

BargeInMonitor::BargeInMonitor() : impl_(std::make_unique<Impl>()) {}

BargeInMonitor::~BargeInMonitor() {
  stop();
}

core::Result<void> BargeInMonitor::start(double energy_threshold, std::function<void()> on_barge_in,
                                         std::uint32_t sustain_ms, std::uint32_t sample_rate) {
  using Res = core::Result<void>;
  stop();

  if (sample_rate == 0 || sample_rate > 192000) {
    return Res::err("Invalid sample rate for barge-in monitor.");
  }

  auto signal = std::make_shared<EventSignal>();
  if (!signal->create()) {
    return Res::err("Failed to create barge-in monitor event.");
  }

  WAVEFORMATEX wfx = make_pcm16_format(sample_rate, 1);
  HWAVEIN hwi = nullptr;
  MMRESULT mm = waveInOpen(&hwi, WAVE_MAPPER, &wfx, reinterpret_cast<DWORD_PTR>(signal->handle), 0,
                           CALLBACK_EVENT);
  if (mm != MMSYSERR_NOERROR) {
    signal->close();
    return Res::err(wave_in_error("Failed to open microphone for barge-in", mm));
  }

  const std::size_t samples_per_chunk =
      std::max<std::size_t>(1, (static_cast<std::size_t>(sample_rate) * kRecordChunkMs) / 1000u);
  const DWORD bytes_per_chunk = static_cast<DWORD>(samples_per_chunk * sizeof(std::int16_t));

  auto buffers = std::make_shared<std::vector<std::vector<std::int16_t>>>(
      kRecordBufferCount, std::vector<std::int16_t>(samples_per_chunk));
  auto headers = std::make_shared<std::vector<WAVEHDR>>(kRecordBufferCount);
  auto prepared = std::make_shared<std::vector<bool>>(kRecordBufferCount, false);

  for (std::size_t i = 0; i < kRecordBufferCount; ++i) {
    (*headers)[i] = WAVEHDR{};
    (*headers)[i].lpData = reinterpret_cast<LPSTR>((*buffers)[i].data());
    (*headers)[i].dwBufferLength = bytes_per_chunk;

    mm = waveInPrepareHeader(hwi, &(*headers)[i], sizeof(WAVEHDR));
    if (mm != MMSYSERR_NOERROR) {
      cleanup_wave_in(hwi, *headers, *prepared);
      signal->close();
      return Res::err(wave_in_error("Failed to prepare barge-in buffer", mm));
    }
    (*prepared)[i] = true;

    mm = waveInAddBuffer(hwi, &(*headers)[i], sizeof(WAVEHDR));
    if (mm != MMSYSERR_NOERROR) {
      cleanup_wave_in(hwi, *headers, *prepared);
      signal->close();
      return Res::err(wave_in_error("Failed to queue barge-in buffer", mm));
    }
  }

  mm = waveInStart(hwi);
  if (mm != MMSYSERR_NOERROR) {
    cleanup_wave_in(hwi, *headers, *prepared);
    signal->close();
    return Res::err(wave_in_error("Failed to start barge-in capture", mm));
  }

  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->stop_requested.store(false, std::memory_order_release);
  impl_->running.store(true, std::memory_order_release);
  impl_->signal = signal;

  impl_->worker = std::thread([this, hwi, signal, buffers, headers, prepared, energy_threshold,
                               sustain_ms, sample_rate, cb = std::move(on_barge_in)]() mutable {
    HWAVEIN device = hwi;
    std::size_t next_idx = 0;
    std::uint64_t sustained_samples = 0;
    bool triggered = false;

    while (!impl_->stop_requested.load(std::memory_order_acquire) && !triggered) {
      bool processed_any = false;
      while (!impl_->stop_requested.load(std::memory_order_acquire) && !triggered &&
             ((*headers)[next_idx].dwFlags & WHDR_DONE) != 0) {
        processed_any = true;
        WAVEHDR& hdr = (*headers)[next_idx];
        const std::size_t count =
            static_cast<std::size_t>(hdr.dwBytesRecorded) / sizeof(std::int16_t);
        if (count > 0) {
          const float rms = compute_pcm16_rms((*buffers)[next_idx].data(), count);
          if (static_cast<double>(rms) >= energy_threshold) {
            sustained_samples += count;
            const std::uint64_t sustained_ms = (sustained_samples * 1000ULL) / sample_rate;
            if (sustained_ms >= sustain_ms) {
              triggered = true;
            }
          } else {
            sustained_samples = 0;
          }
        }

        if (!triggered && !impl_->stop_requested.load(std::memory_order_acquire)) {
          hdr.dwFlags &= ~static_cast<DWORD>(WHDR_DONE);
          hdr.dwBytesRecorded = 0;
          if (waveInAddBuffer(device, &hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            break;
          }
        }
        next_idx = (next_idx + 1) % kRecordBufferCount;
      }

      if (!triggered && !impl_->stop_requested.load(std::memory_order_acquire) && !processed_any) {
        WaitForSingleObject(signal->handle, kWaitSliceMs);
      }
    }

    cleanup_wave_in(device, *headers, *prepared);
    signal->close();
    impl_->running.store(false, std::memory_order_release);

    if (triggered && cb) {
      cb();
    }
  });

  return Res::ok();
}

void BargeInMonitor::stop() {
  impl_->stop_requested.store(true, std::memory_order_release);

  std::thread to_join;
  std::shared_ptr<EventSignal> sig;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    sig = impl_->signal;
    if (impl_->worker.joinable() && impl_->worker.get_id() != std::this_thread::get_id()) {
      to_join = std::move(impl_->worker);
      impl_->signal.reset();
    }
  }

  if (sig) {
    sig->signal();
  }
  if (to_join.joinable()) {
    to_join.join();
  }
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
