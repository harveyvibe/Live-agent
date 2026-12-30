"""Live Agent OpenAI-compatible local Voice Sidecar server.

Implements:
  - GET  /health
  - POST /v1/audio/transcriptions  (faster-whisper, CPU int8 default)
  - POST /v1/audio/speech          (auto-routed VieNeu-TTS ONNX + Kokoro ONNX)

Pure-Python helpers (language routing, PCM16 WAV encoding, schemas, CLI parsing)
intentionally depend only on the Python standard library so unit tests run
without requiring ML or web dependencies.
"""

from __future__ import annotations

import argparse
import array
import asyncio
import ctypes
import importlib.util
import inspect
import io
import logging
import math
import os
import re
import site
import struct
import sys
import tempfile
import threading
import time
import unicodedata
import urllib.error
import urllib.request
import wave
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Dict, Mapping, Optional, Sequence, Tuple

try:
    import numpy as np  # type: ignore[import-not-found]
except ImportError:  # pragma: no cover - optional in pure-stdlib test environments
    np = None  # type: ignore[assignment]

try:
    from fastapi import FastAPI, File, Form, Request, UploadFile  # type: ignore[import-not-found]
    from fastapi.responses import JSONResponse, PlainTextResponse, Response  # type: ignore[import-not-found]
    from pydantic import BaseModel, Field  # type: ignore[import-not-found]

    _FASTAPI_AVAILABLE = True
except ImportError:  # pragma: no cover - optional in pure-stdlib test environments
    FastAPI = Any  # type: ignore[misc, assignment]
    File = Form = Request = UploadFile = None  # type: ignore[assignment]
    JSONResponse = PlainTextResponse = Response = None  # type: ignore[assignment]
    BaseModel = object  # type: ignore[misc, assignment]
    Field = None  # type: ignore[assignment]
    _FASTAPI_AVAILABLE = False

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fast_engines  # noqa: E402

LOGGER = logging.getLogger("liveagent.voice")

DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 31700
DEFAULT_WHISPER_MODEL = "small"
DEFAULT_WHISPER_ALLOWED_LANGUAGES: Tuple[str, ...] = ("vi", "en")
DEFAULT_KOKORO_VOICE = "af_heart"
DEFAULT_SAMPLE_RATE = 24000
DEFAULT_VIENEU_MODE = "v3nano"
DEFAULT_VIENEU_NANO_STEPS = 8
DEFAULT_VIENEU_NANO_SWAY = -1.0
# Half the steps cost some polish but keep a conversation going on a laptop CPU.
LIVE_VIENEU_STEPS = 4
LIVE_VIENEU_RETRY_S = 60.0
LIVE_VIENEU_VOICE = "Trúc Ly"

_CUDA_DLL_HANDLES: list[Any] = []
_CUDA_DLL_PRELOADED: list[Any] = []
_CUDA_DLLS_CONFIGURED = False
_CUDA_DLL_LOCK = threading.Lock()


def _configure_cuda_dll_paths() -> bool:
    """Register pip-installed NVIDIA DLL directories on Windows so CTranslate2 finds cuBLAS.

    Returns True if cuBLAS 12 appears loadable on this platform (or non-Windows).
    """
    global _CUDA_DLLS_CONFIGURED
    if os.name != "nt":
        return True

    with _CUDA_DLL_LOCK:
        if not _CUDA_DLLS_CONFIGURED:
            candidate_roots: list[Path] = []
            seen_roots: set[str] = set()
            for root_str in [
                str(Path(sys.prefix) / "Lib" / "site-packages"),
                *(site.getsitepackages() if hasattr(site, "getsitepackages") else []),
            ]:
                if not root_str:
                    continue
                nv_dir = Path(root_str) / "nvidia"
                key = str(nv_dir).lower()
                if key not in seen_roots and nv_dir.is_dir():
                    seen_roots.add(key)
                    candidate_roots.append(nv_dir)

            bin_dirs: list[Path] = []
            seen_bins: set[str] = set()
            for nv_dir in candidate_roots:
                for sub in sorted(nv_dir.glob("*/bin")):
                    if sub.is_dir():
                        key = str(sub).lower()
                        if key not in seen_bins:
                            seen_bins.add(key)
                            bin_dirs.append(sub)

            if bin_dirs:
                for bdir in bin_dirs:
                    if hasattr(os, "add_dll_directory"):
                        try:
                            _CUDA_DLL_HANDLES.append(os.add_dll_directory(str(bdir)))
                        except OSError:
                            pass
                existing_path = os.environ.get("PATH", "")
                existing_parts = {p.lower() for p in existing_path.split(os.pathsep) if p}
                new_parts = [str(d) for d in bin_dirs if str(d).lower() not in existing_parts]
                if new_parts:
                    os.environ["PATH"] = os.pathsep.join(
                        new_parts + ([existing_path] if existing_path else [])
                    )
                for dll_name in ("cublasLt64_12.dll", "cublas64_12.dll"):
                    for bdir in bin_dirs:
                        dll_path = bdir / dll_name
                        if dll_path.is_file():
                            try:
                                _CUDA_DLL_PRELOADED.append(ctypes.WinDLL(str(dll_path)))
                            except OSError:
                                pass
                            break

            _CUDA_DLLS_CONFIGURED = True

    try:
        ctypes.WinDLL("cublas64_12.dll")
        return True
    except OSError:
        return False


def _is_cache_miss_error(exc: Exception) -> bool:
    """Return True if an exception indicates a missing local HuggingFace/Whisper cache entry."""
    if isinstance(exc, (FileNotFoundError, OSError)):
        return True
    name = type(exc).__name__
    if name in ("LocalEntryNotFoundError", "EntryNotFoundError"):
        return True
    msg = str(exc).lower()
    return "local_files_only" in msg or "cannot find the requested files" in msg


def _decode_pcm16_wav_to_16k_float32(audio_bytes: bytes) -> Any:
    """Fast in-memory 16-bit PCM WAV -> 16 kHz mono float32 numpy array (None if unsupported)."""
    if np is None or not _is_wav_bytes(audio_bytes):
        return None
    try:
        with wave.open(io.BytesIO(audio_bytes), "rb") as wf:
            if wf.getcomptype() != "NONE" or wf.getsampwidth() != 2:
                return None
            sample_rate = wf.getframerate()
            channels = wf.getnchannels()
            if sample_rate <= 0 or channels <= 0:
                return None
            raw = wf.readframes(wf.getnframes())
    except (wave.Error, EOFError, struct.error):
        return None

    if not raw:
        return np.zeros(0, dtype=np.float32)

    usable = len(raw) - (len(raw) % (2 * channels))
    if usable <= 0:
        return np.zeros(0, dtype=np.float32)
    pcm = np.frombuffer(raw[:usable], dtype="<i2").astype(np.float32) / 32768.0
    if channels > 1:
        pcm = pcm.reshape(-1, channels).mean(axis=1)
    if sample_rate != 16000 and pcm.size > 0:
        out_len = max(1, int(round(pcm.size * 16000.0 / float(sample_rate))))
        x_old = np.linspace(0.0, 1.0, pcm.size, endpoint=False)
        x_new = np.linspace(0.0, 1.0, out_len, endpoint=False)
        pcm = np.interp(x_new, x_old, pcm).astype(np.float32)
    return np.ascontiguousarray(pcm, dtype=np.float32)


def _resolve_hf_cached_dir(repo_id: str, required_files: Sequence[str], subfolder: Optional[str] = None) -> Optional[str]:
    """Return a local HuggingFace snapshot folder if all required files are already cached."""
    try:
        from huggingface_hub import hf_hub_download  # type: ignore[import-not-found]
    except ImportError:
        return None

    last: Optional[str] = None
    try:
        for fn in required_files:
            last = hf_hub_download(
                repo_id,
                fn,
                repo_type="model",
                subfolder=subfolder or None,
                local_files_only=True,
            )
    except Exception:
        return None
    return str(Path(last).parent) if last else None

KOKORO_MODEL_FILENAME = "kokoro-v1.0.onnx"
KOKORO_VOICES_FILENAME = "voices-v1.0.bin"
KOKORO_RELEASE_BASE = (
    "https://github.com/thewh1teagle/kokoro-onnx/releases/download/model-files-v1.0"
)
KOKORO_MODEL_URL = f"{KOKORO_RELEASE_BASE}/{KOKORO_MODEL_FILENAME}"
KOKORO_VOICES_URL = f"{KOKORO_RELEASE_BASE}/{KOKORO_VOICES_FILENAME}"

MIN_SPEECH_SPEED = 0.25
MAX_SPEECH_SPEED = 4.0

# Vietnamese-specific consonants/vowels and tone-marked vowels (NFC, upper + lower).
_VIETNAMESE_DIACRITICS_RE = re.compile(
    "["
    "ăâđêôơưĂÂĐÊÔƠƯ"
    "àáảãạÀÁẢÃẠ"
    "ằắẳẵặẰẮẲẴẶ"
    "ầấẩẫậẦẤẨẪẬ"
    "èéẻẽẹÈÉẺẼẸ"
    "ềếểễệỀẾỂỄỆ"
    "ìíỉĩịÌÍỈĨỊ"
    "òóỏõọÒÓỎÕỌ"
    "ồốổỗộỒỐỔỖỘ"
    "ờớởỡợỜỚỞỠỢ"
    "ùúủũụÙÚỦŨỤ"
    "ừứửữựỪỨỬỮỰ"
    "ỳýỷỹỵỲÝỶỸỴ"
    "]"
)

_KOKORO_LANG_PREFIX_MAP: Dict[str, str] = {
    "a": "en-us",
    "b": "en-gb",
    "e": "es",
    "f": "fr-fr",
    "h": "hi",
    "i": "it",
    "j": "ja",
    "p": "pt-br",
    "z": "cmn",
}


class EngineUnavailableError(RuntimeError):
    """Raised when a requested STT/TTS engine or model artifact is unavailable."""


class BadRequestError(ValueError):
    """Raised when a client request contains invalid parameters."""


@dataclass(frozen=True)
class HealthResponsePayload:
    """Schema for GET /health response."""

    status: str
    engines: Dict[str, bool]
    models_dir: str

    def to_dict(self) -> Dict[str, Any]:
        return {
            "status": self.status,
            "engines": {
                "whisper": bool(self.engines.get("whisper", False)),
                "kokoro": bool(self.engines.get("kokoro", False)),
                "vieneu": bool(self.engines.get("vieneu", False)),
            },
            "models_dir": self.models_dir,
        }


@dataclass(frozen=True)
class TranscriptionResponsePayload:
    """Schema for POST /v1/audio/transcriptions JSON response."""

    text: str

    def to_dict(self) -> Dict[str, str]:
        return {"text": self.text}


@dataclass(frozen=True)
class SpeechRequestPayload:
    """Validated request schema for POST /v1/audio/speech."""

    input: str
    model: str = "auto"
    voice: str = "auto"
    response_format: str = "wav"
    speed: float = 1.0

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> "SpeechRequestPayload":
        if not isinstance(data, Mapping):
            raise BadRequestError("Request body must be a JSON object.")

        raw_input = data.get("input", "")
        if not isinstance(raw_input, str):
            raise BadRequestError("Field 'input' must be a string.")

        raw_model = data.get("model", "auto")
        if raw_model is None:
            raw_model = "auto"
        if not isinstance(raw_model, str):
            raise BadRequestError("Field 'model' must be a string.")

        raw_voice = data.get("voice", "auto")
        if raw_voice is None:
            raw_voice = "auto"
        if not isinstance(raw_voice, str):
            raise BadRequestError("Field 'voice' must be a string.")

        raw_format = data.get("response_format", "wav")
        if raw_format is None:
            raw_format = "wav"
        if not isinstance(raw_format, str):
            raise BadRequestError("Field 'response_format' must be a string.")

        raw_speed = data.get("speed", 1.0)
        if raw_speed is None:
            raw_speed = 1.0
        if isinstance(raw_speed, bool) or not isinstance(raw_speed, (int, float)):
            raise BadRequestError("Field 'speed' must be a number.")

        payload = cls(
            input=raw_input,
            model=raw_model.strip() or "auto",
            voice=raw_voice.strip(),
            response_format=raw_format.strip().lower() or "wav",
            speed=float(raw_speed),
        )
        payload.validate()
        return payload

    def validate(self) -> None:
        if not self.input or not self.input.strip():
            raise BadRequestError("Field 'input' must be a non-empty string.")
        if self.response_format != "wav":
            raise BadRequestError(
                f"Unsupported response_format '{self.response_format}'. Only 'wav' is supported."
            )
        if (
            math.isnan(self.speed)
            or math.isinf(self.speed)
            or self.speed < MIN_SPEECH_SPEED
            or self.speed > MAX_SPEECH_SPEED
        ):
            raise BadRequestError(
                f"Field 'speed' must be between {MIN_SPEECH_SPEED} and {MAX_SPEECH_SPEED}."
            )
        # Validate model value eagerly.
        resolve_tts_engine(self.model, self.input)


def default_models_dir() -> Path:
    """Resolve the default directory used to store voice model files."""
    env_dir = os.environ.get("LIVE_AGENT_VOICE_MODELS_DIR", "").strip()
    if env_dir:
        return Path(env_dir).expanduser().resolve()
    return (Path(__file__).resolve().parent / "models").resolve()


def check_available_engines() -> Dict[str, bool]:
    """Check whether optional STT/TTS Python packages are installed without importing them."""
    return {
        "whisper": importlib.util.find_spec("faster_whisper") is not None,
        "kokoro": importlib.util.find_spec("kokoro_onnx") is not None,
        "vieneu": importlib.util.find_spec("vieneu") is not None,
        "zipformer": fast_engines.is_installed(),
        "piper": fast_engines.is_installed(),
    }


def contains_vietnamese(text: str) -> bool:
    """Return True if text contains any Vietnamese diacritic characters (NFC-normalized)."""
    if not text:
        return False
    normalized = unicodedata.normalize("NFC", text)
    return _VIETNAMESE_DIACRITICS_RE.search(normalized) is not None


def resolve_tts_engine(model: str, text: str) -> str:
    """Resolve the TTS engine ('piper', 'vieneu' or 'kokoro') for a model and input text."""
    normalized_model = (model or "auto").strip().lower()
    if normalized_model == "piper":
        # Explicit only; `voice` selects the language ("vi" or "en").
        return "piper"
    if normalized_model == "live":
        # VieNeu for Vietnamese, Piper for English and as the fallback; see synthesize_live.
        return "live"
    if normalized_model in ("", "auto", "tts-1", "tts-1-hd"):
        return "vieneu" if contains_vietnamese(text) else "kokoro"
    if (
        normalized_model == "vieneu"
        or normalized_model.startswith("vieneu-")
        or normalized_model.startswith("vieneu_")
    ):
        return "vieneu"
    if (
        normalized_model == "kokoro"
        or normalized_model.startswith("kokoro-")
        or normalized_model.startswith("kokoro_")
    ):
        return "kokoro"
    raise BadRequestError(
        f"Unsupported TTS model '{model}'. Expected 'auto', 'live', 'piper', 'vieneu', or 'kokoro'."
    )


def is_fast_stt_model(model: Optional[str]) -> bool:
    return (model or "").strip().lower() == "zipformer"


def _require_fast_engine() -> None:
    if not fast_engines.is_installed():
        raise EngineUnavailableError(
            "Live voice engine 'sherpa-onnx' is not installed. Run scripts/setup-voice.ps1."
        )


def resolve_whisper_model(model: Optional[str]) -> str:
    """Resolve a requested Whisper model name, mapping empty/auto/whisper-1 to the default."""
    cleaned = (model or "").strip()
    if not cleaned or cleaned.lower() in ("auto", "whisper-1"):
        env_default = os.environ.get("LIVE_AGENT_WHISPER_MODEL", DEFAULT_WHISPER_MODEL).strip()
        return env_default or DEFAULT_WHISPER_MODEL
    return cleaned


def normalize_whisper_language(language: Optional[str]) -> Optional[str]:
    """Normalize an optional STT language code; empty or 'auto' returns None (auto-detect)."""
    if language is None:
        return None
    cleaned = language.strip().lower()
    if not cleaned or cleaned == "auto":
        return None
    return cleaned


def resolve_whisper_allowed_languages() -> Optional[Tuple[str, ...]]:
    """Return allowed languages for Whisper auto-detection (default ('vi', 'en')).

    Set LIVE_AGENT_WHISPER_ALLOWED_LANGUAGES=all (or '*') to allow unconstrained 99-language detection.
    """
    raw = os.environ.get("LIVE_AGENT_WHISPER_ALLOWED_LANGUAGES", "").strip().lower()
    if not raw:
        return DEFAULT_WHISPER_ALLOWED_LANGUAGES
    if raw in ("all", "*"):
        return None
    langs = tuple(dict.fromkeys(part.strip() for part in raw.split(",") if part.strip()))
    return langs or DEFAULT_WHISPER_ALLOWED_LANGUAGES


def _is_unpronounceable_tts_error(exc: Exception) -> bool:
    """Return True if a TTS engine rejected punctuation/symbol-only text that yields no phonemes."""
    msg = str(exc).lower()
    return "nothing to synthesize" in msg or "produced no phonemes" in msg or "no phonemes" in msg


def normalize_transcription_format(response_format: Optional[str]) -> str:
    """Validate and normalize transcription response_format ('json' or 'text')."""
    fmt = (response_format or "json").strip().lower()
    if fmt not in ("json", "text"):
        raise BadRequestError(
            f"Unsupported response_format '{response_format}'. Expected 'json' or 'text'."
        )
    return fmt


def infer_kokoro_lang(voice: str) -> str:
    """Infer Kokoro phonemizer language code from a Kokoro voice identifier."""
    cleaned = (voice or "").strip().lower()
    if cleaned:
        return _KOKORO_LANG_PREFIX_MAP.get(cleaned[0], "en-us")
    return "en-us"


def _is_wav_bytes(data: bytes) -> bool:
    return len(data) >= 12 and data[:4] == b"RIFF" and data[8:12] == b"WAVE"


def extract_audio_and_sample_rate(
    result: Any, default_sample_rate: int = DEFAULT_SAMPLE_RATE
) -> Tuple[Any, int]:
    """Normalize return values across TTS SDK versions into (samples, sample_rate)."""
    if result is None:
        raise RuntimeError("TTS engine returned no audio data.")

    if isinstance(result, Mapping):
        audio = None
        for key in ("audio", "samples", "waveform", "wav"):
            if key in result and result[key] is not None:
                audio = result[key]
                break
        if audio is None:
            raise RuntimeError("TTS engine dict response did not contain audio data.")
        sr = result.get("sample_rate", result.get("sr", default_sample_rate))
        return audio, int(sr)

    if isinstance(result, tuple) and len(result) == 2:
        first, second = result
        if isinstance(second, (int, float)) and not isinstance(second, bool) and second > 0:
            return first, int(second)
        if isinstance(first, (int, float)) and not isinstance(first, bool) and first > 0:
            return second, int(first)

    return result, int(default_sample_rate)


def _float_to_int16(sample: float) -> int:
    if math.isnan(sample) or math.isinf(sample):
        return 0
    clamped = max(-1.0, min(1.0, float(sample)))
    scaled = int(round(clamped * 32767.0))
    return max(-32768, min(32767, scaled))


def _pcm16_bytes_from_samples(audio: Any) -> Tuple[bytes, int]:
    """Convert float/int audio samples into little-endian PCM16 bytes and channel count."""
    if isinstance(audio, (bytes, bytearray, memoryview)):
        return bytes(audio), 1

    if np is not None and isinstance(audio, np.ndarray):
        arr = np.asarray(audio)
        if arr.size == 0:
            return b"", 1
        arr = np.squeeze(arr)
        channels = 1
        if arr.ndim == 0:
            arr = arr.reshape(1)
        elif arr.ndim == 2:
            # Handle (channels, frames) vs (frames, channels)
            if arr.shape[0] <= 8 and arr.shape[1] > arr.shape[0]:
                arr = arr.T
            channels = int(arr.shape[1])
            arr = np.ascontiguousarray(arr)
        elif arr.ndim > 2:
            arr = arr.reshape(-1)

        if np.issubdtype(arr.dtype, np.floating):
            arr = np.nan_to_num(arr, nan=0.0, posinf=1.0, neginf=-1.0)
            arr = np.clip(arr, -1.0, 1.0)
            pcm = np.rint(arr * 32767.0).astype("<i2")
        elif arr.dtype == np.int16:
            pcm = arr.astype("<i2", copy=False)
        elif arr.dtype == np.int32:
            pcm = np.clip(arr >> 16, -32768, 32767).astype("<i2")
        elif arr.dtype == np.uint8:
            pcm = ((arr.astype(np.int16) - 128) << 8).astype("<i2")
        else:
            pcm = np.clip(arr, -32768, 32767).astype("<i2")
        return pcm.tobytes(), channels

    if isinstance(audio, array.array):
        if len(audio) == 0:
            return b"", 1
        if audio.typecode in ("f", "d"):
            packed = struct.pack(f"<{len(audio)}h", *(_float_to_int16(v) for v in audio))
            return packed, 1
        packed = struct.pack(
            f"<{len(audio)}h", *(max(-32768, min(32767, int(v))) for v in audio)
        )
        return packed, 1

    if isinstance(audio, Sequence):
        if len(audio) == 0:
            return b"", 1
        # Flatten nested 1-channel sequences if needed
        if isinstance(audio[0], Sequence) and not isinstance(audio[0], (str, bytes)):
            channels = len(audio[0]) if audio[0] else 1
            flat = [item for frame in audio for item in frame]
        else:
            channels = 1
            flat = list(audio)

        if not flat:
            return b"", channels

        all_int = all(isinstance(v, int) and not isinstance(v, bool) for v in flat)
        if all_int:
            ints = [max(-32768, min(32767, int(v))) for v in flat]
        else:
            ints = [_float_to_int16(float(v)) for v in flat]
        return struct.pack(f"<{len(ints)}h", *ints), channels

    # Generic iterable fallback (e.g., generator)
    collected = list(audio)
    return _pcm16_bytes_from_samples(collected)


def encode_pcm16_wav(
    audio: Any, sample_rate: int = DEFAULT_SAMPLE_RATE, channels: Optional[int] = None
) -> bytes:
    """Encode PCM samples (float [-1, 1], int16, or raw PCM16 bytes) into standard WAV bytes."""
    if sample_rate <= 0:
        raise ValueError(f"Invalid sample_rate: {sample_rate}")

    if isinstance(audio, (bytes, bytearray, memoryview)):
        raw = bytes(audio)
        if _is_wav_bytes(raw):
            return raw

    pcm_bytes, inferred_channels = _pcm16_bytes_from_samples(audio)
    out_channels = inferred_channels if channels is None else int(channels)
    if out_channels <= 0:
        raise ValueError(f"Invalid channel count: {out_channels}")

    buf = io.BytesIO()
    with wave.open(buf, "wb") as wav_file:
        wav_file.setnchannels(out_channels)
        wav_file.setsampwidth(2)  # 16-bit signed PCM
        wav_file.setframerate(int(sample_rate))
        wav_file.writeframes(pcm_bytes)
    return buf.getvalue()


def _download_file(url: str, dest: Path, timeout: int = 60) -> None:
    """Download a file atomically via a .part temporary file."""
    dest.parent.mkdir(parents=True, exist_ok=True)
    part_path = dest.with_suffix(dest.suffix + ".part")
    req = urllib.request.Request(
        url,
        headers={"User-Agent": "Live Agent-Voice-Sidecar/1.0"},
    )
    try:
        LOGGER.info("Downloading %s -> %s", url, dest)
        with urllib.request.urlopen(req, timeout=timeout) as resp, part_path.open("wb") as out:
            while True:
                chunk = resp.read(1024 * 256)
                if not chunk:
                    break
                out.write(chunk)
        if part_path.stat().st_size == 0:
            raise RuntimeError(f"Downloaded empty file from {url}")
        os.replace(part_path, dest)
    except Exception:
        if part_path.exists():
            try:
                part_path.unlink()
            except OSError:
                pass
        raise


def _accepts_kwarg(fn: Any, kwarg: str) -> bool:
    try:
        sig = inspect.signature(fn)
    except (TypeError, ValueError):
        return False
    if kwarg in sig.parameters:
        return True
    return any(p.kind == inspect.Parameter.VAR_KEYWORD for p in sig.parameters.values())


class VoiceEngineManager:
    """Thread-safe lazy loader and execution facade for Whisper, Kokoro, and VieNeu."""

    def __init__(self, models_dir: Optional[Path] = None) -> None:
        self.models_dir: Path = (models_dir or default_models_dir()).expanduser().resolve()
        self._whisper_lock = threading.Lock()
        self._kokoro_lock = threading.Lock()
        self._vieneu_lock = threading.Lock()
        self._whisper_infer_lock = threading.Lock()
        self._kokoro_infer_lock = threading.Lock()
        self._vieneu_infer_lock = threading.Lock()
        self._whisper_models: Dict[str, Any] = {}
        self._whisper_devices: Dict[str, str] = {}
        self._kokoro_engine: Any = None
        self._vieneu_engine: Any = None
        self._engines_cache: Optional[Dict[str, bool]] = None
        self.fast = fast_engines.FastSpeech(self.models_dir)
        self.voice_activity = fast_engines.VoiceActivity()
        self._live_voice_ready = False
        self._live_voice_lock = threading.Lock()
        self._live_voice_retry_at = 0.0

    def health(self) -> HealthResponsePayload:
        if self._engines_cache is None:
            self._engines_cache = check_available_engines()
        return HealthResponsePayload(
            status="ok",
            engines=dict(self._engines_cache),
            models_dir=str(self.models_dir),
        )

    def _default_whisper_cpu_threads(self) -> int:
        raw = os.environ.get("LIVE_AGENT_WHISPER_CPU_THREADS", "").strip()
        if raw.isdigit() and int(raw) > 0:
            return int(raw)
        return min(max((os.cpu_count() or 4), 2), 6)

    def _resolve_whisper_target(self) -> Tuple[str, str]:
        requested_device = os.environ.get("LIVE_AGENT_WHISPER_DEVICE", "auto").strip().lower() or "auto"
        requested_compute = os.environ.get("LIVE_AGENT_WHISPER_COMPUTE_TYPE", "").strip().lower()

        if requested_device == "auto":
            cuda_ready = False
            try:
                has_cublas = _configure_cuda_dll_paths()
                import ctranslate2  # type: ignore[import-not-found]

                if has_cublas and ctranslate2.get_cuda_device_count() > 0:
                    cuda_ready = True
            except Exception:
                cuda_ready = False
            device = "cuda" if cuda_ready else "cpu"
        else:
            if requested_device == "cuda":
                _configure_cuda_dll_paths()
            device = requested_device

        if not requested_compute:
            compute_type = "int8_float16" if device == "cuda" else "int8"
        else:
            compute_type = requested_compute
        return device, compute_type

    def _instantiate_whisper(
        self,
        whisper_cls: Any,
        model_name: str,
        *,
        device: str,
        compute_type: str,
        download_root: Path,
    ) -> Any:
        kwargs: Dict[str, Any] = {
            "device": device,
            "compute_type": compute_type,
            "download_root": str(download_root),
        }
        if device == "cpu" and _accepts_kwarg(whisper_cls, "cpu_threads"):
            kwargs["cpu_threads"] = self._default_whisper_cpu_threads()

        try:
            return whisper_cls(model_name, local_files_only=True, **kwargs)
        except Exception as local_exc:
            if not _is_cache_miss_error(local_exc):
                raise
            LOGGER.info(
                "Whisper model '%s' not found in local cache; downloading into %s",
                model_name,
                download_root,
            )
            return whisper_cls(model_name, local_files_only=False, **kwargs)

    def _load_whisper_model(self, model_name: str, force_cpu: bool = False) -> Tuple[Any, str]:
        try:
            from faster_whisper import WhisperModel  # type: ignore[import-not-found]
        except ImportError as exc:
            raise EngineUnavailableError(
                "STT engine 'faster-whisper' is not installed. "
                "Run scripts/setup-voice.ps1 to install voice dependencies."
            ) from exc

        download_root = self.models_dir / "whisper"
        download_root.mkdir(parents=True, exist_ok=True)

        if force_cpu:
            requested_device, requested_compute = "cpu", "int8"
        else:
            requested_device, requested_compute = self._resolve_whisper_target()

        try:
            LOGGER.info(
                "Loading faster-whisper model '%s' (device=%s, compute_type=%s)",
                model_name,
                requested_device,
                requested_compute,
            )
            model = self._instantiate_whisper(
                WhisperModel,
                model_name,
                device=requested_device,
                compute_type=requested_compute,
                download_root=download_root,
            )
            return model, requested_device
        except Exception as exc:
            if requested_device == "cpu" and requested_compute == "int8":
                raise EngineUnavailableError(
                    f"Failed to load faster-whisper model '{model_name}' on CPU int8: {exc}"
                ) from exc
            LOGGER.warning(
                "Failed to initialize faster-whisper on device=%s (%s); "
                "falling back safely to CPU int8.",
                requested_device,
                exc,
            )
            try:
                model = self._instantiate_whisper(
                    WhisperModel,
                    model_name,
                    device="cpu",
                    compute_type="int8",
                    download_root=download_root,
                )
                return model, "cpu"
            except Exception as fallback_exc:
                raise EngineUnavailableError(
                    f"Failed to load faster-whisper model '{model_name}' even after CPU int8 "
                    f"fallback: {fallback_exc}"
                ) from fallback_exc

    def get_whisper_model(self, model_name: str, *, force_cpu: bool = False) -> Any:
        resolved = resolve_whisper_model(model_name)
        if not force_cpu:
            cached = self._whisper_models.get(resolved)
            if cached is not None:
                return cached
        with self._whisper_lock:
            if not force_cpu:
                cached = self._whisper_models.get(resolved)
                if cached is not None:
                    return cached
            loaded, actual_device = self._load_whisper_model(resolved, force_cpu=force_cpu)
            self._whisper_models[resolved] = loaded
            self._whisper_devices[resolved] = actual_device
            return loaded

    def _detect_constrained_language(
        self,
        whisper_model: Any,
        audio_input: Any,
        allowed_languages: Tuple[str, ...],
    ) -> Optional[str]:
        detect_fn = getattr(whisper_model, "detect_language", None)
        if not callable(detect_fn):
            return None
        try:
            detect_kwargs: Dict[str, Any] = {}
            if _accepts_kwarg(detect_fn, "vad_filter"):
                detect_kwargs["vad_filter"] = True
            detected_lang, _prob, all_probs = detect_fn(audio_input, **detect_kwargs)
        except Exception as exc:
            LOGGER.warning("Whisper language detection failed (%s); defaulting to '%s'.", exc, allowed_languages[0])
            return allowed_languages[0]

        allowed_set = set(allowed_languages)
        if detected_lang in allowed_set:
            return str(detected_lang)

        best_lang: Optional[str] = None
        best_prob = -1.0
        for item in all_probs or ():
            if not isinstance(item, (tuple, list)) or len(item) < 2:
                continue
            lang_code, prob = str(item[0]).lower(), float(item[1])
            if lang_code in allowed_set and prob > best_prob:
                best_lang = lang_code
                best_prob = prob
        chosen = best_lang or allowed_languages[0]
        LOGGER.info(
            "Whisper auto-detected '%s' (outside %s); constrained to '%s' (p=%.3f).",
            detected_lang,
            allowed_languages,
            chosen,
            max(best_prob, 0.0),
        )
        return chosen

    def _run_whisper_transcribe(
        self,
        whisper_model: Any,
        audio_input: Any,
        language: Optional[str],
    ) -> str:
        with self._whisper_infer_lock:
            resolved_language = language
            if resolved_language is None:
                allowed = resolve_whisper_allowed_languages()
                if allowed:
                    resolved_language = self._detect_constrained_language(
                        whisper_model, audio_input, allowed
                    )

            transcribe_fn = whisper_model.transcribe
            kwargs: Dict[str, Any] = {
                "beam_size": 2,
                "vad_filter": True,
                "language": resolved_language,
            }
            optional_fast_kwargs: Dict[str, Any] = {
                "best_of": 1,
                "temperature": 0.0,
                "condition_on_previous_text": False,
                "without_timestamps": True,
            }
            for key, value in optional_fast_kwargs.items():
                if _accepts_kwarg(transcribe_fn, key):
                    kwargs[key] = value

            segments, _info = transcribe_fn(audio_input, **kwargs)
            parts: list[str] = []
            for seg in segments:
                text = getattr(seg, "text", "").strip()
                if not text:
                    continue
                no_speech = getattr(seg, "no_speech_prob", None)
                avg_logprob = getattr(seg, "avg_logprob", None)
                if (
                    isinstance(no_speech, (int, float))
                    and isinstance(avg_logprob, (int, float))
                    and no_speech >= 0.7
                    and avg_logprob < -1.0
                ):
                    continue
                parts.append(text)
            return " ".join(parts).strip()

    def transcribe_audio(
        self,
        audio_bytes: bytes,
        filename: Optional[str] = None,
        model: Optional[str] = DEFAULT_WHISPER_MODEL,
        language: Optional[str] = None,
    ) -> str:
        if not audio_bytes:
            raise BadRequestError("Uploaded audio file is empty.")

        if is_fast_stt_model(model):
            samples = _decode_pcm16_wav_to_16k_float32(audio_bytes)
            if samples is not None:
                if samples.size == 0:
                    return ""
                _require_fast_engine()
                return self.fast.transcribe(samples)
            # Not a PCM16 WAV: let Whisper's decoder handle the container format.
            model = DEFAULT_WHISPER_MODEL

        resolved_model = resolve_whisper_model(model)
        whisper_model = self.get_whisper_model(resolved_model)
        normalized_lang = normalize_whisper_language(language)

        audio_array = _decode_pcm16_wav_to_16k_float32(audio_bytes)
        tmp_path: Optional[str] = None
        try:
            if audio_array is not None:
                if audio_array.size == 0:
                    return ""
                audio_input: Any = audio_array
            else:
                suffix = Path(filename or "audio.wav").suffix
                if not suffix or len(suffix) > 10:
                    suffix = ".wav"
                with tempfile.NamedTemporaryFile(suffix=suffix, delete=False) as tmp_file:
                    tmp_file.write(audio_bytes)
                    tmp_path = tmp_file.name
                audio_input = tmp_path

            try:
                return self._run_whisper_transcribe(whisper_model, audio_input, normalized_lang)
            except Exception as exc:
                active_device = (
                    self._whisper_devices.get(resolved_model)
                    or getattr(whisper_model, "device", "")
                )
                if str(active_device).lower() != "cuda":
                    raise
                LOGGER.warning(
                    "Whisper CUDA decode failed for '%s' (%s); falling back to CPU int8 and replaying audio.",
                    resolved_model,
                    exc,
                )
                cpu_model = self.get_whisper_model(resolved_model, force_cpu=True)
                return self._run_whisper_transcribe(cpu_model, audio_input, normalized_lang)
        finally:
            if tmp_path and os.path.exists(tmp_path):
                try:
                    os.unlink(tmp_path)
                except OSError:
                    pass

    def _ensure_kokoro_files(self) -> Tuple[Path, Path]:
        model_path = self.models_dir / KOKORO_MODEL_FILENAME
        voices_path = self.models_dir / KOKORO_VOICES_FILENAME

        downloads = (
            (KOKORO_MODEL_URL, model_path),
            (KOKORO_VOICES_URL, voices_path),
        )
        for url, dest in downloads:
            if dest.exists() and dest.stat().st_size > 0:
                continue
            try:
                _download_file(url, dest)
            except (urllib.error.URLError, OSError, RuntimeError) as exc:
                raise EngineUnavailableError(
                    f"Failed to download Kokoro model asset '{dest.name}' from {url}: {exc}. "
                    f"Run scripts/setup-voice.ps1 -DownloadModels or place '{dest.name}' in "
                    f"'{self.models_dir}'."
                ) from exc
        return model_path, voices_path

    def _load_kokoro_engine(self) -> Any:
        try:
            from kokoro_onnx import Kokoro  # type: ignore[import-not-found]
        except ImportError as exc:
            raise EngineUnavailableError(
                "TTS engine 'kokoro-onnx' is not installed. "
                "Run scripts/setup-voice.ps1 to install Kokoro ONNX."
            ) from exc

        model_path, voices_path = self._ensure_kokoro_files()
        LOGGER.info("Loading Kokoro ONNX from %s", self.models_dir)
        from_session = getattr(Kokoro, "from_session", None)
        if callable(from_session):
            try:
                import onnxruntime as ort  # type: ignore[import-not-found]

                so = ort.SessionOptions()
                so.graph_optimization_level = ort.GraphOptimizationLevel.ORT_ENABLE_ALL
                so.inter_op_num_threads = 1
                so.intra_op_num_threads = min(max((os.cpu_count() or 4) // 2, 2), 6)
                so.add_session_config_entry("session.intra_op.allow_spinning", "0")
                session = ort.InferenceSession(
                    str(model_path), sess_options=so, providers=["CPUExecutionProvider"]
                )
                return from_session(session, str(voices_path))
            except Exception as exc:
                LOGGER.warning("Tuned Kokoro ONNX session init failed (%s); using default.", exc)
        return Kokoro(str(model_path), str(voices_path))

    def get_kokoro_engine(self) -> Any:
        if self._kokoro_engine is not None:
            return self._kokoro_engine
        with self._kokoro_lock:
            if self._kokoro_engine is not None:
                return self._kokoro_engine
            self._kokoro_engine = self._load_kokoro_engine()
            return self._kokoro_engine

    def synthesize_kokoro(self, text: str, voice: str = "", speed: float = 1.0) -> bytes:
        engine = self.get_kokoro_engine()
        selected_voice = voice.strip()
        if not selected_voice or selected_voice.lower() == "auto":
            selected_voice = DEFAULT_KOKORO_VOICE
        lang = infer_kokoro_lang(selected_voice)
        clamped_speed = max(0.5, min(2.0, float(speed)))

        kwargs: Dict[str, Any] = {"voice": selected_voice, "speed": clamped_speed}
        if _accepts_kwarg(engine.create, "lang"):
            kwargs["lang"] = lang

        # Serialize inference because espeak-ng phonemization uses non-thread-safe global C state.
        with self._kokoro_infer_lock:
            try:
                result = engine.create(text, **kwargs)
            except ValueError as exc:
                if _is_unpronounceable_tts_error(exc):
                    LOGGER.info("Skipping unpronounceable Kokoro chunk %r (%s).", text, exc)
                    return encode_pcm16_wav([], sample_rate=DEFAULT_SAMPLE_RATE)
                raise
        samples, sample_rate = extract_audio_and_sample_rate(
            result, default_sample_rate=DEFAULT_SAMPLE_RATE
        )
        return encode_pcm16_wav(samples, sample_rate=sample_rate)

    def _load_vieneu_engine(self) -> Any:
        try:
            from vieneu import Vieneu  # type: ignore[import-not-found]
        except ImportError as exc:
            raise EngineUnavailableError(
                "TTS engine 'vieneu' is not installed. "
                "Run scripts/setup-voice.ps1 to install VieNeu-TTS ONNX."
            ) from exc

        init_kwargs: Dict[str, Any] = {}
        env_mode = os.environ.get("LIVE_AGENT_VIENEU_MODE", "").strip().lower() or DEFAULT_VIENEU_MODE
        env_backbone = os.environ.get("LIVE_AGENT_VIENEU_BACKBONE", "").strip()
        env_device = os.environ.get("LIVE_AGENT_VIENEU_DEVICE", "cpu").strip() or "cpu"
        env_steps_raw = os.environ.get("LIVE_AGENT_VIENEU_STEPS", "").strip()
        nano_steps = int(env_steps_raw) if env_steps_raw.isdigit() and int(env_steps_raw) > 0 else DEFAULT_VIENEU_NANO_STEPS

        target_fn = Vieneu if callable(Vieneu) and not isinstance(Vieneu, type) else Vieneu.__init__
        if env_mode and _accepts_kwarg(target_fn, "mode"):
            init_kwargs["mode"] = env_mode
        if env_backbone and _accepts_kwarg(target_fn, "backbone_repo"):
            init_kwargs["backbone_repo"] = env_backbone

        if env_mode == "v3nano":
            if _accepts_kwarg(target_fn, "steps"):
                init_kwargs["steps"] = nano_steps
            nano_repo = env_backbone or "pnnbao-ump/VieNeu-TTS-v3-Nano"
            cached_dir = _resolve_hf_cached_dir(
                nano_repo,
                (
                    "text_encoder.onnx",
                    "duration_predictor.onnx",
                    "vector_estimator.onnx",
                    "codec_decoder.onnx",
                    "config.json",
                    "constants.npz",
                ),
            )
            if cached_dir and _accepts_kwarg(target_fn, "onnx_dir"):
                init_kwargs["onnx_dir"] = cached_dir
        elif env_mode == "v3turbo" and _accepts_kwarg(target_fn, "device"):
            init_kwargs["device"] = env_device
            if env_device == "cpu":
                init_kwargs["backend"] = "onnx"

        LOGGER.info("Loading VieNeu-TTS ONNX engine (kwargs=%s)", init_kwargs)
        return Vieneu(**init_kwargs)

    def get_vieneu_engine(self) -> Any:
        if self._vieneu_engine is not None:
            return self._vieneu_engine
        with self._vieneu_lock:
            if self._vieneu_engine is not None:
                return self._vieneu_engine
            self._vieneu_engine = self._load_vieneu_engine()
            return self._vieneu_engine

    def warm_up_live_voice(self) -> None:
        """Load the Vietnamese live voice. Until it is ready, Piper speaks instead.

        Does nothing while it is already loading, or shortly after it failed to load.
        """
        if not self._live_voice_lock.acquire(blocking=False):
            return
        try:
            if self._live_voice_ready or time.monotonic() < self._live_voice_retry_at:
                return
            self.synthesize_vieneu("Xin chào bạn.", LIVE_VIENEU_VOICE, 1.0, LIVE_VIENEU_STEPS)
            self._live_voice_ready = True
        except Exception as exc:
            self._live_voice_retry_at = time.monotonic() + LIVE_VIENEU_RETRY_S
            LOGGER.warning("VieNeu is unavailable, Piper speaks Vietnamese: %s", exc)
        finally:
            self._live_voice_lock.release()

    def synthesize_live(self, text: str, voice: str, speed: float) -> Tuple[bytes, str]:
        """Speak one chunk of a live reply. `voice` is "en", "vi" or "vi:<preset name>"."""
        language, _, name = voice.strip().partition(":")
        if language not in ("vi", "en"):
            language = "vi" if contains_vietnamese(text) else "en"
        name = name.strip()
        if name.lower() in ("", "auto"):
            name = LIVE_VIENEU_VOICE
        if language == "vi" and name.lower() != "piper":
            if self._live_voice_ready:
                try:
                    return self.synthesize_vieneu(text, name, speed, LIVE_VIENEU_STEPS), "vieneu"
                except Exception as exc:
                    LOGGER.warning("VieNeu failed, Piper speaks this chunk: %s", exc)
            else:
                # The server may have been started for something else than live mode.
                threading.Thread(target=self.warm_up_live_voice, daemon=True).start()
        _require_fast_engine()
        samples, sample_rate = self.fast.synthesize(text, speed, language)
        return encode_pcm16_wav(samples, sample_rate=sample_rate), "piper"

    def synthesize_vieneu(
        self, text: str, voice: str = "", speed: float = 1.0, steps: Optional[int] = None
    ) -> bytes:
        engine = self.get_vieneu_engine()
        requested_voice = voice.strip()

        preset_voice: Any = None
        if requested_voice and requested_voice.lower() != "auto":
            get_preset = getattr(engine, "get_preset_voice", None)
            if callable(get_preset):
                try:
                    preset_voice = get_preset(requested_voice)
                except Exception as exc:
                    LOGGER.warning(
                        "VieNeu preset voice '%s' lookup failed (%s); falling back to default.",
                        requested_voice,
                        exc,
                    )
                    preset_voice = None
            else:
                preset_voice = requested_voice

        infer_fn = getattr(engine, "infer", None)
        if not callable(infer_fn):
            raise EngineUnavailableError(
                "Installed 'vieneu' package does not expose an 'infer' method."
            )

        kwargs: Dict[str, Any] = {}
        if preset_voice is not None and _accepts_kwarg(infer_fn, "voice"):
            kwargs["voice"] = preset_voice
        if speed != 1.0 and _accepts_kwarg(infer_fn, "speed"):
            kwargs["speed"] = float(speed)
        if steps is not None and _accepts_kwarg(infer_fn, "steps"):
            kwargs["steps"] = steps
        if _accepts_kwarg(infer_fn, "sway"):
            kwargs["sway"] = DEFAULT_VIENEU_NANO_SWAY
        if _accepts_kwarg(infer_fn, "apply_watermark"):
            kwargs["apply_watermark"] = False

        with self._vieneu_infer_lock:
            try:
                if _accepts_kwarg(infer_fn, "text"):
                    result = infer_fn(text=text, **kwargs)
                else:
                    result = infer_fn(text, **kwargs)
            except ValueError as exc:
                if _is_unpronounceable_tts_error(exc):
                    LOGGER.info("Skipping unpronounceable VieNeu chunk %r (%s).", text, exc)
                    return encode_pcm16_wav([], sample_rate=DEFAULT_SAMPLE_RATE)
                raise

        default_sr = int(getattr(engine, "sample_rate", DEFAULT_SAMPLE_RATE) or DEFAULT_SAMPLE_RATE)
        samples, sample_rate = extract_audio_and_sample_rate(
            result, default_sample_rate=default_sr
        )
        return encode_pcm16_wav(samples, sample_rate=sample_rate)

    def synthesize_speech(self, payload: SpeechRequestPayload) -> Tuple[bytes, str]:
        payload.validate()
        engine_name = resolve_tts_engine(payload.model, payload.input)
        if engine_name == "live":
            return self.synthesize_live(payload.input, payload.voice, float(payload.speed))
        if engine_name == "piper":
            _require_fast_engine()
            # The voice names the language, because a chunk of a reply can lack diacritics.
            language = payload.voice.strip().lower()
            if language not in ("vi", "en"):
                language = "vi" if contains_vietnamese(payload.input) else "en"
            samples, sample_rate = self.fast.synthesize(
                payload.input, float(payload.speed), language
            )
            wav_bytes = encode_pcm16_wav(samples, sample_rate=sample_rate)
        elif engine_name == "vieneu":
            wav_bytes = self.synthesize_vieneu(
                text=payload.input,
                voice=payload.voice,
                speed=payload.speed,
            )
        else:
            wav_bytes = self.synthesize_kokoro(
                text=payload.input,
                voice=payload.voice,
                speed=payload.speed,
            )
        return wav_bytes, engine_name


def _error_json_response(status_code: int, message: str, error_type: str) -> Any:
    return JSONResponse(
        status_code=status_code,
        content={
            "detail": message,
            "error": {
                "message": message,
                "type": error_type,
            },
        },
    )


if _FASTAPI_AVAILABLE:

    class SpeechRequestModel(BaseModel):  # type: ignore[valid-type, misc]
        model: str = Field(default="auto")
        input: str = Field(default="")
        voice: str = Field(default="auto")
        response_format: str = Field(default="wav")
        speed: float = Field(default=1.0)


def create_app(
    models_dir: Optional[Path] = None,
    manager: Optional[VoiceEngineManager] = None,
) -> Any:
    """Create and configure the FastAPI application."""
    if not _FASTAPI_AVAILABLE:
        raise EngineUnavailableError(
            "FastAPI is not installed. Run scripts/setup-voice.ps1 to install voice dependencies."
        )

    engine_manager = manager or VoiceEngineManager(models_dir=models_dir)
    fastapi_app = FastAPI(
        title="Live Agent Voice Sidecar",
        description="OpenAI-compatible local STT (faster-whisper) & TTS (VieNeu-TTS + Kokoro ONNX) server.",
        version="1.0.0",
    )
    fastapi_app.state.voice_manager = engine_manager

    @fastapi_app.exception_handler(EngineUnavailableError)
    async def _handle_engine_unavailable(
        _request: Request, exc: EngineUnavailableError
    ) -> Any:
        return _error_json_response(503, str(exc), "service_unavailable")

    @fastapi_app.exception_handler(BadRequestError)
    async def _handle_bad_request(_request: Request, exc: BadRequestError) -> Any:
        return _error_json_response(400, str(exc), "invalid_request_error")

    @fastapi_app.exception_handler(Exception)
    async def _handle_unexpected_error(_request: Request, exc: Exception) -> Any:
        LOGGER.exception("Unhandled error in voice sidecar: %s", exc)
        return _error_json_response(500, f"{type(exc).__name__}: {exc}", "internal_error")

    @fastapi_app.get("/health")
    async def health() -> Dict[str, Any]:
        return engine_manager.health().to_dict()

    @fastapi_app.post("/v1/audio/transcriptions")
    async def audio_transcriptions(
        file: UploadFile = File(...),
        model: str = Form(DEFAULT_WHISPER_MODEL),
        language: Optional[str] = Form(None),
        response_format: str = Form("json"),
    ) -> Any:
        fmt = normalize_transcription_format(response_format)
        audio_bytes = await file.read()
        text = await asyncio.to_thread(
            engine_manager.transcribe_audio,
            audio_bytes=audio_bytes,
            filename=file.filename,
            model=model,
            language=language,
        )
        if fmt == "text":
            return PlainTextResponse(content=text, media_type="text/plain; charset=utf-8")
        return JSONResponse(content=TranscriptionResponsePayload(text=text).to_dict())

    @fastapi_app.post("/v1/audio/vad")
    async def audio_vad(request: Request, session: str = "") -> Any:
        """Speech probability per 32 ms of raw 16 kHz mono PCM16; state is kept per session."""
        pcm = await request.body()
        if not session or len(pcm) % 2:
            raise BadRequestError("Expected ?session=<id> and a body of 16-bit samples.")
        try:
            scores = await asyncio.to_thread(engine_manager.voice_activity.push, session, pcm)
        except (ImportError, RuntimeError) as exc:
            raise EngineUnavailableError(f"Voice activity detection is unavailable: {exc}") from exc
        return JSONResponse(content={"speech": scores})

    @fastapi_app.post("/v1/audio/speech")
    async def audio_speech(body: SpeechRequestModel) -> Any:
        raw_dict = body.model_dump() if hasattr(body, "model_dump") else body.dict()
        payload = SpeechRequestPayload.from_dict(raw_dict)
        wav_bytes, engine_name = await asyncio.to_thread(engine_manager.synthesize_speech, payload)
        return Response(
            content=wav_bytes,
            media_type="audio/wav",
            headers={"X-Voice-Engine": engine_name},
        )

    return fastapi_app


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    """Parse CLI arguments for launching the Live Agent Voice Sidecar."""
    parser = argparse.ArgumentParser(
        description="Live Agent local OpenAI-compatible Voice Sidecar (STT + TTS)."
    )
    parser.add_argument(
        "--host",
        default=DEFAULT_HOST,
        help=f"Bind address (default: {DEFAULT_HOST}).",
    )
    port = os.environ.get("VOICE_PORT", "")
    valid_port = port.isascii() and port.isdecimal() and len(port) <= 5 and 0 < int(port) <= 65535
    parser.add_argument(
        "--port",
        type=int,
        default=int(port) if valid_port else DEFAULT_PORT,
        help=f"Listen port (default: VOICE_PORT or {DEFAULT_PORT}).",
    )
    parser.add_argument(
        "--models-dir",
        default=None,
        help="Directory for downloaded STT/TTS models (default: voice/models).",
    )
    parser.add_argument(
        "--preload-stt",
        default=None,
        help="Optional Whisper model name to warm up in the background on startup.",
    )
    return parser.parse_args(argv)


app = create_app() if (_FASTAPI_AVAILABLE and __name__ != "__main__") else None


class _QuietVad(logging.Filter):
    """The microphone is checked about ten times a second, which would drown the access log."""

    def filter(self, record: logging.LogRecord) -> bool:
        return "/v1/audio/vad" not in record.getMessage()


def _raise_priority() -> None:
    """Keep speech responsive while something else, such as a build, saturates the CPU."""
    if sys.platform != "win32":
        return
    import ctypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.GetCurrentProcess.restype = ctypes.c_void_p
    kernel32.SetPriorityClass.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    above_normal = 0x00008000
    if not kernel32.SetPriorityClass(kernel32.GetCurrentProcess(), above_normal):
        LOGGER.warning("Could not raise the process priority (error %d).", ctypes.get_last_error())


def main(argv: Optional[Sequence[str]] = None) -> int:
    logging.basicConfig(
        level=logging.INFO,
        format="%(asctime)s [%(levelname)s] %(name)s: %(message)s",
    )
    args = parse_args(argv)

    if not _FASTAPI_AVAILABLE:
        sys.stderr.write(
            "FastAPI is not installed. Run scripts/setup-voice.ps1 to set up voice/.venv.\n"
        )
        return 1

    try:
        import uvicorn  # type: ignore[import-not-found]
    except ImportError:
        sys.stderr.write(
            "Uvicorn is not installed. Run scripts/setup-voice.ps1 to set up voice/.venv.\n"
        )
        return 1

    models_path = Path(args.models_dir) if args.models_dir else None
    manager = VoiceEngineManager(models_dir=models_path)
    if args.preload_stt:
        preload_model = args.preload_stt

        def _warmup() -> None:
            try:
                if is_fast_stt_model(preload_model):
                    _require_fast_engine()
                    manager.fast.warm_up()
                    manager.warm_up_live_voice()
                else:
                    manager.get_whisper_model(preload_model)
                LOGGER.info("Background STT warmup finished for '%s'.", preload_model)
            except Exception as exc:
                LOGGER.warning("Background STT warmup failed for '%s': %s", preload_model, exc)

        threading.Thread(target=_warmup, name="stt-warmup", daemon=True).start()

    _raise_priority()
    logging.getLogger("uvicorn.access").addFilter(_QuietVad())
    server_app = create_app(models_dir=models_path, manager=manager)
    uvicorn.run(server_app, host=args.host, port=args.port)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
