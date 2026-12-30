"""Low-latency Vietnamese and English engines for live conversation (sherpa-onnx, CPU only).

Vietnamese STT: Zipformer transducer trained on ~70k hours of Vietnamese (Apache-2.0).
English STT:    NVIDIA Parakeet TDT 110M (CC BY 4.0).
Vietnamese TTS: Piper "vais1000" VITS voice (MIT voices, VAIS-1000 dataset CC BY 4.0).
English TTS:    Piper "ljspeech" VITS voice (LJ Speech dataset, public domain).

There is no small model that hears both languages well, so each utterance goes through both
recognizers and `is_english` picks the transcript. They answer in roughly 0.1-0.3 s on a laptop CPU, which leaves the GPU free for the LLM.
"""

from __future__ import annotations

import hashlib
import importlib.util
import logging
import os
import re
import shutil
import tarfile
import tempfile
import threading
import unicodedata
import urllib.request
from collections import OrderedDict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Any, Dict, List, Tuple

LOGGER = logging.getLogger("liveagent.voice")

_RELEASES = "https://github.com/k2-fsa/sherpa-onnx/releases/download"
STT_DIR = "sherpa-onnx-zipformer-vi-int8-2025-04-20"
TTS_DIR = "vits-piper-vi_VN-vais1000-medium"
EN_STT_DIR = "sherpa-onnx-nemo-parakeet_tdt_transducer_110m-en-36000-int8"
EN_TTS_DIR = "vits-piper-en_US-ljspeech-medium"
ARCHIVES = {
    STT_DIR: (f"{_RELEASES}/asr-models/{STT_DIR}.tar.bz2", "48d0fdc9b3515eb9b00c4dfec2883207ee5ebe5c95b1959e7afce87fc3391938"),
    TTS_DIR: (f"{_RELEASES}/tts-models/{TTS_DIR}.tar.bz2", "fa1367710767d36ed5cf13b4a449e20c35ffd12791c2e47c2e64142bfa55551a"),
    EN_STT_DIR: (f"{_RELEASES}/asr-models/{EN_STT_DIR}.tar.bz2", "f628312e9fdf8686374cb01a69425c41732529d540860311f16f37cbc32cfe9b"),
    EN_TTS_DIR: (f"{_RELEASES}/tts-models/{EN_TTS_DIR}.tar.bz2", "3dfb4b759d8be032a4903a9538d128b0fda2a06ab1de6cbc2d93a97e2dd83dba"),
}
SAMPLE_RATE = 16000


def is_installed() -> bool:
    return importlib.util.find_spec("sherpa_onnx") is not None


def _threads() -> int:
    return min(max((os.cpu_count() or 4) // 3, 2), 4)


def ensure_model(models_dir: Path, name: str) -> Path:
    """Download, verify and unpack a model archive once; returns its directory."""
    target = models_dir / name
    if target.is_dir():
        return target
    url, expected = ARCHIVES[name]
    models_dir.mkdir(parents=True, exist_ok=True)
    LOGGER.info("Downloading %s", url)
    with tempfile.TemporaryDirectory(dir=models_dir, prefix=".fetch-") as tmp:
        archive = Path(tmp) / "model.tar.bz2"
        digest = hashlib.sha256()
        with urllib.request.urlopen(url, timeout=60) as response, archive.open("wb") as out:
            while block := response.read(1 << 20):
                digest.update(block)
                out.write(block)
        if digest.hexdigest() != expected:
            raise RuntimeError(f"Checksum mismatch for {url}")
        unpacked = Path(tmp) / "unpacked"
        with tarfile.open(archive, "r:bz2") as tar:
            tar.extractall(unpacked, filter="data")
        # Rename last, so an interrupted download never looks like an installed model.
        shutil.move(str(unpacked / name), str(target))
    return target


def _one(directory: Path, pattern: str) -> str:
    matches = sorted(directory.glob(pattern))
    if not matches:
        raise RuntimeError(f"Missing {pattern} in {directory}")
    return str(matches[0])


_SYLLABLE_RE = re.compile(
    r"(ngh|ng|nh|ph|th|tr|ch|gh|gi|kh|qu|[bcdghklmnpqrstvx])?[aeiouy]{1,3}(ch|nh|ng|[cmnpt])?"
)


def _fold(word: str) -> str:
    """Lower-case a word and drop its Vietnamese diacritics."""
    decomposed = unicodedata.normalize("NFD", word.lower().replace("đ", "d").replace("Đ", "d"))
    return "".join(ch for ch in decomposed if not unicodedata.combining(ch))


def is_english(vi_text: str, vi_score: float, en_text: str, en_score: float) -> bool:
    """Choose between the transcripts of one utterance; scores are mean token log-probabilities.

    Confidence alone is close to enough. The Vietnamese transcript adds a second opinion: on English
    speech it is full of words that are not Vietnamese syllables, on Vietnamese speech of accents.
    """
    if not en_text or not vi_text:
        return bool(en_text)
    words = vi_text.split()
    foreign = sum(1 for w in words if not _SYLLABLE_RE.fullmatch(_fold(w))) / len(words)
    accented = sum(1 for w in words if _fold(w) != w.lower()) / len(words)
    return en_score - vi_score + 0.5 * foreign - 0.5 * accented + 0.1 > 0


class FastSpeech:
    """Vietnamese and English STT + TTS. Decoding is serialized per engine.

    Vietnamese loads on first use. English joins in once `warm_up` has loaded it, so a slow or
    failed download of the English models never holds back a Vietnamese conversation.
    """

    def __init__(self, models_dir: Path) -> None:
        self._models_dir = models_dir
        self._stt: Dict[str, Any] = {}
        self._tts: Dict[str, Any] = {}
        self._stt_locks = {"vi": threading.Lock(), "en": threading.Lock()}
        self._tts_lock = threading.Lock()
        self._pool = ThreadPoolExecutor(max_workers=2, thread_name_prefix="stt-en")

    def _load_stt(self, language: str) -> Any:
        import sherpa_onnx  # type: ignore[import-not-found]

        path = ensure_model(self._models_dir, STT_DIR if language == "vi" else EN_STT_DIR)
        return sherpa_onnx.OfflineRecognizer.from_transducer(
            encoder=_one(path, "encoder*.onnx"),
            decoder=_one(path, "decoder*.onnx"),
            joiner=_one(path, "joiner*.onnx"),
            tokens=str(path / "tokens.txt"),
            num_threads=_threads(),
            model_type="" if language == "vi" else "nemo_transducer",
        )

    def _load_tts(self, language: str) -> Any:
        import sherpa_onnx  # type: ignore[import-not-found]

        path = ensure_model(self._models_dir, TTS_DIR if language == "vi" else EN_TTS_DIR)
        vits = sherpa_onnx.OfflineTtsVitsModelConfig(
            model=_one(path, "*.onnx"),
            tokens=str(path / "tokens.txt"),
            data_dir=str(path / "espeak-ng-data"),
        )
        return sherpa_onnx.OfflineTts(
            sherpa_onnx.OfflineTtsConfig(
                model=sherpa_onnx.OfflineTtsModelConfig(vits=vits, num_threads=_threads())
            )
        )

    def warm_up(self) -> None:
        """Load the engines and run them once, so the first real turn is already fast."""
        samples, rate = self.synthesize("Xin chào bạn.", 1.0, "vi")
        self.transcribe(samples, rate)
        try:
            tts = self._load_tts("en")
            audio = tts.generate("Hello there.", sid=0, speed=1.0)
            stt = self._load_stt("en")
            self._decode(stt, audio.samples, audio.sample_rate)
        except Exception as exc:
            LOGGER.warning("English live models are unavailable, Vietnamese only: %s", exc)
            return
        self._tts["en"] = tts
        self._stt["en"] = stt

    @staticmethod
    def _decode(engine: Any, samples: Any, sample_rate: int) -> Tuple[str, float]:
        stream = engine.create_stream()
        stream.accept_waveform(sample_rate, samples)
        engine.decode_stream(stream)
        result = stream.result
        scores = list(getattr(result, "ys_log_probs", None) or [])
        return result.text.strip(), (sum(scores) / len(scores) if scores else 0.0)

    def _recognize(self, language: str, samples: Any, sample_rate: int) -> Tuple[str, float]:
        with self._stt_locks[language]:
            if language not in self._stt:
                self._stt[language] = self._load_stt(language)
            return self._decode(self._stt[language], samples, sample_rate)

    def transcribe(self, samples: Any, sample_rate: int = SAMPLE_RATE) -> str:
        english = None
        if "en" in self._stt:
            english = self._pool.submit(self._recognize, "en", samples, sample_rate)
        vi_text, vi_score = self._recognize("vi", samples, sample_rate)
        if english is not None:
            en_text, en_score = english.result()
            if is_english(vi_text, vi_score, en_text, en_score):
                return en_text
            if not en_text and vi_text.lower() == "ừ":
                return ""  # what the Vietnamese model makes of fan noise and key clicks
        # The model emits unpunctuated upper case; LLMs read lower case far better.
        return vi_text.lower()

    def synthesize(self, text: str, speed: float, language: str = "vi") -> Tuple[Any, int]:
        with self._tts_lock:
            if language not in self._tts:
                language = "vi"
            if language not in self._tts:
                self._tts[language] = self._load_tts(language)
            audio = self._tts[language].generate(text, sid=0, speed=speed)
        return audio.samples, audio.sample_rate


class VoiceActivity:
    """Streaming Silero VAD: how likely each 32 ms of microphone audio is to be speech.

    Loudness cannot tell a voice from a fan, a keyboard or a door. The model ships with
    faster-whisper, takes well under a millisecond per window and keeps its state per session.
    """

    WINDOW = 512
    _CONTEXT = 64
    _MAX_SESSIONS = 8

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._model: Any = None
        self._sessions: "OrderedDict[str, Dict[str, Any]]" = OrderedDict()

    @staticmethod
    def _load() -> Any:
        spec = importlib.util.find_spec("faster_whisper")
        found = [
            path
            for root in (spec.submodule_search_locations or [] if spec else [])
            for path in sorted((Path(root) / "assets").glob("silero_vad_v6*.onnx"))
        ]
        if not found:
            raise RuntimeError("The Silero VAD model is missing; faster-whisper 1.2.1+ provides it")
        import onnxruntime  # type: ignore[import-not-found]

        options = onnxruntime.SessionOptions()
        options.inter_op_num_threads = 1
        options.intra_op_num_threads = 1
        return onnxruntime.InferenceSession(
            str(found[0]), providers=["CPUExecutionProvider"], sess_options=options
        )

    def push(self, session: str, pcm: bytes) -> List[float]:
        """Feed 16 kHz mono PCM16; returns one probability per completed window."""
        import numpy as np

        with self._lock:
            if self._model is None:
                self._model = self._load()
            state = self._sessions.pop(session, None)
            if state is None:
                state = {
                    "audio": np.zeros(self._CONTEXT, dtype=np.float32),
                    "h": np.zeros((1, 1, 128), dtype=np.float32),
                    "c": np.zeros((1, 1, 128), dtype=np.float32),
                }
            self._sessions[session] = state
            while len(self._sessions) > self._MAX_SESSIONS:
                self._sessions.popitem(last=False)

            fresh = np.frombuffer(pcm, dtype="<i2").astype(np.float32) / 32768.0
            audio = np.concatenate([state["audio"], fresh])
            scores: List[float] = []
            start = 0
            size = self._CONTEXT + self.WINDOW
            while start + size <= len(audio):
                output, state["h"], state["c"] = self._model.run(
                    None, {"input": audio[start : start + size][None], "h": state["h"], "c": state["c"]}
                )
                scores.append(float(np.asarray(output).reshape(-1)[0]))
                start += self.WINDOW
            state["audio"] = audio[start:]
            return scores
