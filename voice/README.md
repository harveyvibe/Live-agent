# Live Agent Voice Sidecar

An open-source, **CPU ONNX (torch-free)** Python voice sidecar for **Live Agent** implementing the **OpenAI-compatible Audio API** locally over HTTP (`http://127.0.0.1:31700`).

- **STT (`/v1/audio/transcriptions`)**: [`faster-whisper`](https://github.com/SYSTRAN/faster-whisper) (CTranslate2, auto-detects NVIDIA CUDA `int8_float16` when `cublas64_12.dll` is present and falls back cleanly to CPU `int8`; low-latency `beam_size=1`, `temperature=0.0`, `without_timestamps=True`, `vad_filter=True`).
- **TTS (`/v1/audio/speech`)**: Automatic language routing between:
  - **Vietnamese (and Vietnamese + English code-switching)** → [`VieNeu-TTS`](https://pypi.org/project/vieneu/) (`v3nano` ONNX CPU by default for fast real-time synthesis; set `LIVE_AGENT_VIENEU_MODE=v3turbo` for highest quality)
  - **English / non-Vietnamese** → [`Kokoro ONNX`](https://github.com/thewh1teagle/kokoro-onnx) (`kokoro-v1.0.onnx` + `voices-v1.0.bin`, 24 kHz PCM16 WAV)

---

## Architecture

```text
+-----------------------+     HTTP (OpenAI Audio API)     +--------------------------------+
|   Live Agent (Win32)     | ------------------------------> |  voice/server.py (FastAPI)     |
|   127.0.0.1:31700      | <------------------------------ |  GET  /health                  |
+-----------------------+       JSON / audio/wav          |  POST /v1/audio/transcriptions |
                                                          |  POST /v1/audio/speech         |
                                                          +---------------+----------------+
                                                                          |
                       +--------------------------------------------------+-------------------+
                       |                                                  |                   |
                       v                                                  v                   v
            +---------------------+                            +--------------------+  +------------------+
            | faster-whisper      |                            | Auto Router        |  | Thread-safe      |
            | CTranslate2 CPU int8|                            | VN diacritics?     |  | Lazy Load +      |
            | (optional CUDA)     |                            |  Yes -> VieNeu-TTS |  | Per-Engine Locks |
            +---------------------+                            |  No  -> Kokoro ONNX|  +------------------+
                                                               +--------------------+
```

### Live mode engines (Vietnamese and English)

Live mode uses smaller engines through [`sherpa-onnx`](https://github.com/k2-fsa/sherpa-onnx), all on the CPU so the GPU stays free for the LLM:

| Request | Engine | Licence |
| --- | --- | --- |
| `model=zipformer` (STT) | Vietnamese: `sherpa-onnx-zipformer-vi-int8-2025-04-20` | Apache-2.0 |
| | English: `sherpa-onnx-nemo-parakeet_tdt_transducer_110m-en-36000-int8` | [CC BY 4.0](https://huggingface.co/nvidia/parakeet-tdt_ctc-110m), NVIDIA |
| `model=live`, `voice=vi` or `vi:<name>` (TTS) | VieNeu-TTS v3 Nano, 4 steps, voice Trúc Ly by default; Piper until it has loaded or if it fails | Apache-2.0 |
| `model=live`, `voice=en` (TTS) | Piper, as below | |
| `model=piper`, `voice=en` (TTS) | Piper `en_US-ljspeech-medium` | Public domain ([LJ Speech](https://keithito.com/LJ-Speech-Dataset/)) |
| `model=piper`, `voice=vi` (TTS) | Piper `vi_VN-vais1000-medium` | MIT; voice trained on [VAIS-1000](https://ieee-dataport.org/documents/vais-1000-vietnamese-speech-synthesis-corpus), CC BY 4.0 |

The first live session downloads about 270 MB of VieNeu files from Hugging Face. To change the Vietnamese voice, enter one of these as the VI voice in Settings: Trúc Ly, Mỹ Duyên, Mai Anh, Xuân Tiên, Ái Hân, Minh Quân, Mạnh Dũng, Hữu Quân, Đức Trí, Anh Khôi, Adam. Enter `piper` for the previous voice, which takes less CPU.

`/v1/audio/vad` runs the Silero v6 voice activity model that comes with faster-whisper. Live Agent uses it to find where speech starts and ends and to notice when you talk over a reply. Loudness decides while the model is unavailable.

Every utterance goes through both recognizers, and the more plausible transcript wins, so you can switch language between turns. Vietnamese transcripts are lower case without punctuation. The English models load in the background after the Vietnamese ones; until then, or if they cannot be downloaded, live mode is Vietnamese only. Archives are checked against a pinned SHA-256 before they are unpacked.

### Key Design Choices
- **Torch-free CPU ONNX stack**: Avoids 2.5 GB+ PyTorch/CUDA wheels, starts fast, and leaves GPU VRAM free for your main LLM or desktop workloads.
- **Lazy loading with per-engine locks**: Models load only on first use and never double-load under concurrent requests.
- **Safe VRAM fallback**: `faster-whisper` defaults to CPU `int8`. If you opt into CUDA via `LIVE_AGENT_WHISPER_DEVICE=cuda` (or `auto`) on a 4 GB VRAM laptop (such as Quadro T1000 / GTX 1650), any initialization failure falls back cleanly to CPU `int8`.
- **Actionable HTTP 503 errors**: If an engine package or model download is unavailable, the server responds with HTTP `503` and an actionable hint to run `scripts/setup-voice.ps1`.

---

## Hardware Recommendations

| Profile | CPU | RAM | GPU / VRAM | Recommended Config |
| --- | --- | --- | --- | --- |
| **Lightweight Laptop (Default)** | 4-core x64 (Intel i5 / Ryzen 5) | 8 GB | Integrated or 4 GB VRAM (e.g., Quadro T1000) | Default CPU `int8`, Whisper `tiny` or `small`, ONNX TTS |
| **Standard Desktop** | 6–8 core x64 | 16 GB | Any | Default CPU `int8`, Whisper `small` or `base`, ONNX TTS |
| **Dedicated GPU (Optional)** | 6+ core x64 | 16 GB | 6 GB+ NVIDIA CUDA | `LIVE_AGENT_WHISPER_DEVICE=cuda` (`int8_float16`) |

---

## Setup & Usage (Windows PowerShell)

### 1. Create `voice/.venv` and install dependencies

```powershell
powershell -ExecutionPolicy Bypass -File scripts\setup-voice.ps1
```

Optional flags:
- `-DownloadModels` — pre-downloads `kokoro-v1.0.onnx` (~326 MB) and `voices-v1.0.bin` (~28 MB) into `voice/models/` (otherwise Kokoro downloads them automatically on the first request).
- `-UseUv` — uses [`uv`](https://docs.astral.sh/uv/) if installed on `PATH` for much faster venv & package installation.
- `-Python <path>` — specify a custom Python 3.10+ interpreter.
- `-ForceRecreate` — wipe and recreate `voice/.venv`.

```powershell
# Fast setup with uv + pre-downloaded Kokoro models
powershell -ExecutionPolicy Bypass -File scripts\setup-voice.ps1 -UseUv -DownloadModels
```

### 2. Run the sidecar server

```powershell
.\voice\.venv\Scripts\python.exe voice\server.py --host 127.0.0.1
```

### 3. Verify endpoints

```powershell
# Health check
Invoke-RestMethod http://127.0.0.1:31700/health

# Synthesize English (auto -> Kokoro ONNX)
Invoke-WebRequest -Uri http://127.0.0.1:31700/v1/audio/speech `
  -Method Post `
  -ContentType "application/json" `
  -Body '{"model":"auto","input":"Hello from Live Agent voice sidecar.","voice":"af_heart","response_format":"wav","speed":1.0}' `
  -OutFile test_en.wav

# Synthesize Vietnamese / code-switching (auto -> VieNeu-TTS)
Invoke-WebRequest -Uri http://127.0.0.1:31700/v1/audio/speech `
  -Method Post `
  -ContentType "application/json" `
  -Body '{"model":"auto","input":"Xin chào, hôm nay mình refactor codebase và deploy API.","voice":"auto","response_format":"wav","speed":1.0}' `
  -OutFile test_vi.wav

# Transcribe a WAV file (faster-whisper)
curl.exe -s -X POST http://127.0.0.1:31700/v1/audio/transcriptions `
  -F "file=@test_en.wav" `
  -F "model=small" `
  -F "response_format=json"
```

### 4. Run unit tests (no ML dependencies required)

```powershell
python -m py_compile voice\server.py voice\test_server.py
python -m unittest voice\test_server.py -v
```

---

## API & Configuration Reference

### Endpoints

| Method & Path | Request | Response |
| --- | --- | --- |
| `GET /health` | — | `{"status":"ok","engines":{"whisper":bool,"kokoro":bool,"vieneu":bool,"zipformer":bool,"piper":bool},"models_dir":str}` |
| `POST /v1/audio/transcriptions` | `multipart/form-data`: `file`, `model` (default `"small"`, or `"zipformer"`), `language` (optional, empty/`"auto"` = auto-detect), `response_format` (`"json"` or `"text"`) | `{"text": "..."}` or `text/plain` |
| `POST /v1/audio/vad?session=<id>` | Raw 16 kHz mono PCM16; state is kept per session | `{"speech": [0.98, ...]}`, one probability per 32 ms |
| `POST /v1/audio/speech` | JSON: `{"model":"auto"\|"live"\|"piper"\|"vieneu"\|"kokoro","input":str,"voice":str,"response_format":"wav","speed":1.0}` | `audio/wav` (PCM16, header `X-Voice-Engine`) |

### CLI Arguments & Environment Variables

| Option / Env Var | Default | Description |
| --- | --- | --- |
| `--host` | `127.0.0.1` | Bind host address |
| `--port` | `31700` | Listen TCP port (defaults to `VOICE_PORT` when set) |
| `--models-dir` / `LIVE_AGENT_VOICE_MODELS_DIR` | `voice/models` | Cache directory for Whisper & Kokoro model files |
| `--preload-stt` | *(none)* | Warm up a Whisper model (or `zipformer`, which also warms up `piper`) in a background thread at startup without blocking `/health` |
| `LIVE_AGENT_WHISPER_DEVICE` | `auto` | Whisper device (`auto`, `cuda`, `cpu`); `auto` uses CUDA `int8_float16` when available and falls back to CPU `int8` even on decode errors |
| `LIVE_AGENT_WHISPER_COMPUTE_TYPE` | `int8_float16` (CUDA) / `int8` (CPU) | CTranslate2 compute precision |
| `LIVE_AGENT_WHISPER_MODEL` | `small` | Default Whisper model when `model` is empty, `"auto"`, or `"whisper-1"` |
| `LIVE_AGENT_VIENEU_MODE` | `v3nano` | VieNeu-TTS mode (`v3nano` for fast low-latency CPU synthesis, or `v3turbo` for 48 kHz quality) |
| `LIVE_AGENT_VIENEU_STEPS` | `8` | Euler diffusion steps for VieNeu `v3nano` (`8` = fast, `16` = higher quality) |

---

## Plugging in External OpenAI-Compatible STT/TTS Servers

Because Live Agent talks to standard **OpenAI Audio API** paths (`/v1/audio/transcriptions` and `/v1/audio/speech`), you can swap out this Python sidecar for any compatible local or cloud provider by changing the base URL (and optional API key / model name) in Live Agent settings:

| Provider / Server | STT (`/v1/audio/transcriptions`) | TTS (`/v1/audio/speech`) | Notes |
| --- | --- | --- | --- |
| **Live Agent Voice Sidecar** *(this repo)* | `http://127.0.0.1:31700/v1` | `http://127.0.0.1:31700/v1` | Local CPU ONNX, auto Vietnamese/English routing |
| **[whisper.cpp server](https://github.com/ggml-org/whisper.cpp)** | `http://127.0.0.1:<port>/v1` (or `/inference`) | — | Native C++ GGML STT server, zero Python |
| **[Kokoro-FastAPI](https://github.com/remsky/Kokoro-FastAPI)** | — | `http://127.0.0.1:8880/v1` | Dedicated OpenAI-compatible Kokoro TTS server |
| **OpenAI Audio API** | `https://api.openai.com/v1` (`whisper-1`, `gpt-4o-mini-transcribe`) | `https://api.openai.com/v1` (`tts-1`, `gpt-4o-mini-tts`) | Requires OpenAI API key |
| **Groq** | `https://api.groq.com/openai/v1` (`whisper-large-v3-turbo`) | — | Ultra-fast cloud Whisper; requires Groq API key |
| **ElevenLabs** | — | Via an OpenAI-compatible TTS proxy (e.g., LiteLLM / OpenAI-Edge-TTS gateway) | High-realism cloud voices; requires ElevenLabs API key |

---

## Tóm tắt tiếng Việt

**Live Agent Voice Sidecar** là máy chủ giọng nói mã nguồn mở chạy cục bộ bằng **CPU ONNX (không cần PyTorch/CUDA)**, tương thích chuẩn **OpenAI Audio API** (`http://127.0.0.1:31700`):

- **Nhận diện giọng nói (STT — `POST /v1/audio/transcriptions`)**: dùng `faster-whisper` (CTranslate2 CPU `int8` mặc định, `beam_size=1`, `vad_filter=True` cho độ trễ thấp; tự động rơi về CPU `int8` an toàn trên laptop 4 GB VRAM như Quadro T1000).
- **Tổng hợp giọng nói (TTS — `POST /v1/audio/speech`)**: tự động nhận diện dấu tiếng Việt (`model="auto"`):
  - Câu tiếng Việt hoặc **pha trộn Việt–Anh (code-switching)** → chuyển sang **VieNeu-TTS** (ONNX CPU).
  - Câu tiếng Anh thuần → chuyển sang **Kokoro ONNX** (`af_heart`, WAV PCM16 24 kHz).
- **Cài đặt nhanh trên Windows**:
  ```powershell
  powershell -ExecutionPolicy Bypass -File scripts\setup-voice.ps1 -DownloadModels
  .\voice\.venv\Scripts\python.exe voice\server.py
  ```
- Bạn cũng có thể thay thế sidecar này bằng bất kỳ máy chủ STT/TTS nào tương thích OpenAI API như `whisper.cpp server`, `kokoro-fastapi`, OpenAI, Groq hoặc proxy cho ElevenLabs.
