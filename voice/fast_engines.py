"""Low-latency Vietnamese engines for live conversation (sherpa-onnx, CPU only).

STT: Zipformer transducer trained on ~70k hours of Vietnamese (Apache-2.0).
TTS: Piper "vais1000" VITS voice (MIT voices, VAIS-1000 dataset CC BY 4.0).

Both answer in roughly 0.1-0.3 s on a laptop CPU, which leaves the GPU free for the LLM.
"""

from __future__ import annotations

import hashlib
import importlib.util
import logging
import os
import shutil
import tarfile
import tempfile
import threading
import urllib.request
from pathlib import Path
from typing import Any, Tuple

LOGGER = logging.getLogger("templlm.voice")

_RELEASES = "https://github.com/k2-fsa/sherpa-onnx/releases/download"
STT_DIR = "sherpa-onnx-zipformer-vi-int8-2025-04-20"
TTS_DIR = "vits-piper-vi_VN-vais1000-medium"
ARCHIVES = {
    STT_DIR: (f"{_RELEASES}/asr-models/{STT_DIR}.tar.bz2", "48d0fdc9b3515eb9b00c4dfec2883207ee5ebe5c95b1959e7afce87fc3391938"),
    TTS_DIR: (f"{_RELEASES}/tts-models/{TTS_DIR}.tar.bz2", "fa1367710767d36ed5cf13b4a449e20c35ffd12791c2e47c2e64142bfa55551a"),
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


class FastVietnamese:
    """Lazily loaded STT + TTS pair. Decoding is serialized per engine."""

    def __init__(self, models_dir: Path) -> None:
        self._models_dir = models_dir
        self._stt: Any = None
        self._tts: Any = None
        self._stt_lock = threading.Lock()
        self._tts_lock = threading.Lock()

    def _load_stt(self) -> Any:
        import sherpa_onnx  # type: ignore[import-not-found]

        path = ensure_model(self._models_dir, STT_DIR)
        return sherpa_onnx.OfflineRecognizer.from_transducer(
            encoder=_one(path, "encoder*.onnx"),
            decoder=_one(path, "decoder*.onnx"),
            joiner=_one(path, "joiner*.onnx"),
            tokens=str(path / "tokens.txt"),
            num_threads=_threads(),
        )

    def _load_tts(self) -> Any:
        import sherpa_onnx  # type: ignore[import-not-found]

        path = ensure_model(self._models_dir, TTS_DIR)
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
        """Load both engines and run them once, so the first real turn is already fast."""
        samples, rate = self.synthesize("Xin chào bạn.", 1.0)
        self.transcribe(samples, rate)

    def transcribe(self, samples: Any, sample_rate: int = SAMPLE_RATE) -> str:
        with self._stt_lock:
            if self._stt is None:
                self._stt = self._load_stt()
            stream = self._stt.create_stream()
            stream.accept_waveform(sample_rate, samples)
            self._stt.decode_stream(stream)
            text = stream.result.text
        # The model emits unpunctuated upper case; LLMs read lower case far better.
        return text.strip().lower()

    def synthesize(self, text: str, speed: float) -> Tuple[Any, int]:
        with self._tts_lock:
            if self._tts is None:
                self._tts = self._load_tts()
            audio = self._tts.generate(text, sid=0, speed=speed)
        return audio.samples, audio.sample_rate
