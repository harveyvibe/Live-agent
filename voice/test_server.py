"""Pure-Python unit tests for Live Agent Voice Sidecar (voice/server.py).

Designed to run with the Python standard library only — no FastAPI, NumPy,
faster-whisper, kokoro-onnx, or vieneu packages are required.
"""

from __future__ import annotations

import array
import asyncio
import io
import math
import os
import struct
import sys
import tempfile
import threading
import time
import unicodedata
import unittest
import wave
from pathlib import Path
from unittest import mock

VOICE_DIR = Path(__file__).resolve().parent
if str(VOICE_DIR) not in sys.path:
    sys.path.insert(0, str(VOICE_DIR))

import server  # noqa: E402


class TestFastEngines(unittest.TestCase):
    def test_piper_keeps_one_voice_even_without_diacritics(self) -> None:
        self.assertEqual(server.resolve_tts_engine("piper", "Paris."), "piper")
        self.assertEqual(server.resolve_tts_engine("piper", "Xin chào"), "piper")

    def test_live_voice_falls_back_to_piper(self) -> None:
        manager = server.VoiceEngineManager()
        spoken = []
        manager.fast.synthesize = lambda text, speed, language: (
            spoken.append(language) or [0.0] * 10, 16000)
        speak = lambda voice, text="Xin chào": manager.synthesize_speech(
            server.SpeechRequestPayload(input=text, model="live", voice=voice))[1]
        with mock.patch.object(server.fast_engines, "is_installed", return_value=True):
            loading = threading.Event()
            with mock.patch.object(manager, "warm_up_live_voice", side_effect=loading.set):
                self.assertEqual(speak("vi"), "piper")  # not loaded yet
                self.assertTrue(loading.wait(5))
            with mock.patch.object(manager, "synthesize_vieneu", return_value=b"wav") as vieneu:
                vieneu.side_effect = RuntimeError("no network")
                manager.warm_up_live_voice()
                manager.warm_up_live_voice()  # too soon after the failure
                self.assertEqual(vieneu.call_count, 1)
                self.assertFalse(manager._live_voice_ready)
                vieneu.side_effect = None
                manager._live_voice_retry_at = 0.0
                manager.warm_up_live_voice()
                self.assertTrue(manager._live_voice_ready)
            with mock.patch.object(manager, "synthesize_vieneu", return_value=b"wav") as vieneu:
                self.assertEqual(speak("vi"), "vieneu")
                self.assertEqual(vieneu.call_args.args[1], server.LIVE_VIENEU_VOICE)
                self.assertEqual(speak("vi:Minh Quân", "Paris."), "vieneu")
                self.assertEqual(vieneu.call_args.args[1], "Minh Quân")
                self.assertEqual(speak("vi:piper"), "piper")
                self.assertEqual(speak("en", "Hello"), "piper")
                vieneu.side_effect = RuntimeError("broken")
                self.assertEqual(speak("vi"), "piper")
        self.assertEqual(spoken, ["vi", "vi", "en", "vi"])

    def test_voice_activity_keeps_state_between_requests(self) -> None:
        try:
            import numpy as np
        except ImportError:
            self.skipTest("numpy is not installed")

        class Model:
            def run(self, _outputs, inputs):
                assert inputs["input"].shape == (1, 576)
                return [np.array([[inputs["h"].max()]])], inputs["h"] + 1, inputs["c"]

        vad = server.fast_engines.VoiceActivity()
        vad._model = Model()
        second = b"\0\0" * 16000
        self.assertEqual(vad.push("a", second[:1000]), [])  # less than one window
        self.assertEqual(vad.push("a", second[:1048]), [0.0, 1.0])
        self.assertEqual(vad.push("b", second[:1024]), [0.0])
        self.assertEqual(vad.push("a", second[:1024]), [2.0])
        for i in range(20):
            vad.push(str(i), b"")
        self.assertLessEqual(len(vad._sessions), vad._MAX_SESSIONS)

    def test_transcript_language_choice(self) -> None:
        # Real output of both recognizers, (Vietnamese, English), for the same clip.
        choose = server.fast_engines.is_english
        self.assertTrue(choose("ALÔ HI YOUTUBE", -0.40, "Hello, how are you today?", -0.07))
        self.assertTrue(choose("AI DLIC REXIT POBIN", -0.50, "Can I do it to recycle bin?", -0.11))
        self.assertTrue(choose("", 0.0, "Stop.", -0.23))
        self.assertFalse(choose("CÁI NÀY CÓ XÓA ĐƯỢC KHÔNG", -0.29, "Bye, it got to come.", -0.56))
        self.assertFalse(choose("HƯ", -0.48, "Huh?", -0.30))
        self.assertFalse(choose("XIN CHÀO BẠN", -0.18, "", 0.0))

    def test_noise_is_not_a_yes(self) -> None:
        fast = server.fast_engines.FastSpeech(Path("."))
        heard = {"vi": ("Ừ", -0.05), "en": ("", 0.0)}
        with mock.patch.object(fast, "_recognize", side_effect=lambda lang, *_: heard[lang]):
            self.assertEqual(fast.transcribe([]), "ừ")  # no second opinion yet
            fast._stt["en"] = object()
            self.assertEqual(fast.transcribe([]), "")
            heard["en"] = ("Huh?", -0.30)
            self.assertEqual(fast.transcribe([]), "ừ")

    def test_only_zipformer_selects_the_fast_stt(self) -> None:
        self.assertTrue(server.is_fast_stt_model(" Zipformer "))
        for model in (None, "", "auto", "small", "whisper-1"):
            self.assertFalse(server.is_fast_stt_model(model))

    def test_missing_package_is_reported_not_crashed(self) -> None:
        manager = server.VoiceEngineManager()
        payload = server.SpeechRequestPayload(input="Xin chào", model="piper")
        with mock.patch.object(server.fast_engines, "is_installed", return_value=False):
            with self.assertRaises(server.EngineUnavailableError):
                manager.synthesize_speech(payload)

    def test_every_live_model_can_be_downloaded(self) -> None:
        # Models already on disk hide a missing entry, so ask with an empty folder.
        engines = server.fast_engines
        with tempfile.TemporaryDirectory() as tmp:
            fast = engines.FastSpeech(Path(tmp))
            with mock.patch.dict("sys.modules", {"sherpa_onnx": mock.MagicMock()}):
                for load in (fast._load_stt, fast._load_tts):
                    for language in ("vi", "en"):
                        with mock.patch.object(
                            engines.urllib.request, "urlopen", return_value=io.BytesIO(b"junk")
                        ):
                            with self.assertRaisesRegex(RuntimeError, "Checksum mismatch"):
                                load(language)

    def test_download_with_wrong_checksum_leaves_nothing_behind(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            with mock.patch.object(
                server.fast_engines.urllib.request, "urlopen", return_value=io.BytesIO(b"junk")
            ):
                with self.assertRaises(RuntimeError):
                    server.fast_engines.ensure_model(Path(tmp), server.fast_engines.STT_DIR)
            self.assertEqual(os.listdir(tmp), [])


class TestLanguageRouting(unittest.TestCase):
    def test_pure_vietnamese_routes_to_vieneu(self) -> None:
        samples = [
            "Xin chào, bạn khỏe không?",
            "Hôm nay trời đẹp quá!",
            "ĐÂY LÀ CÂU VIẾT HOA CÓ DẤU TIẾNG VIỆT.",
            "Ăn quả nhớ kẻ trồng cây.",
            "Ước mơ lớn cần nỗ lực bền bỉ.",
            "Tỷ lệ thành công rất cao.",
        ]
        for text in samples:
            with self.subTest(text=text):
                self.assertTrue(server.contains_vietnamese(text))
                self.assertEqual(server.resolve_tts_engine("auto", text), "vieneu")

    def test_decomposed_nfd_vietnamese_routes_to_vieneu(self) -> None:
        nfd_text = unicodedata.normalize("NFD", "Tiếng Việt chuẩn Unicode")
        self.assertTrue(server.contains_vietnamese(nfd_text))
        self.assertEqual(server.resolve_tts_engine("auto", nfd_text), "vieneu")

    def test_vietnamese_english_code_switching_routes_to_vieneu(self) -> None:
        samples = [
            "Hôm nay mình refactor codebase và deploy API lên production.",
            "Fix bug ở hàm parse_json giúp mình với.",
            "Pull request này đã pass CI trên Windows chưa?",
            "Mình đang dùng Live Agent để summarize tài liệu C++20.",
        ]
        for text in samples:
            with self.subTest(text=text):
                self.assertTrue(server.contains_vietnamese(text))
                self.assertEqual(server.resolve_tts_engine("auto", text), "vieneu")

    def test_pure_english_routes_to_kokoro(self) -> None:
        samples = [
            "Hello world! How are you today?",
            "Please summarize this C++20 pull request and highlight any memory leaks.",
            "HTTP 503 Service Unavailable - run setup-voice.ps1 to install dependencies.",
            "Numbers 12345 and symbols !@#$%^&*() work fine.",
        ]
        for text in samples:
            with self.subTest(text=text):
                self.assertFalse(server.contains_vietnamese(text))
                self.assertEqual(server.resolve_tts_engine("auto", text), "kokoro")

    def test_explicit_model_overrides_routing(self) -> None:
        self.assertEqual(server.resolve_tts_engine("kokoro", "Xin chào thế giới"), "kokoro")
        self.assertEqual(server.resolve_tts_engine("kokoro-v1", "Xin chào"), "kokoro")
        self.assertEqual(server.resolve_tts_engine("vieneu", "Hello world"), "vieneu")
        self.assertEqual(server.resolve_tts_engine("vieneu-v3", "Hello world"), "vieneu")
        self.assertEqual(server.resolve_tts_engine("tts-1", "Hello world"), "kokoro")
        self.assertEqual(server.resolve_tts_engine("tts-1-hd", "Chào buổi sáng"), "vieneu")

    def test_unknown_model_raises_bad_request(self) -> None:
        with self.assertRaises(server.BadRequestError):
            server.resolve_tts_engine("unknown-engine", "Hello")


class TestWavEncoding(unittest.TestCase):
    def _parse_wav(self, wav_bytes: bytes) -> tuple[int, int, int, tuple[int, ...]]:
        with wave.open(io.BytesIO(wav_bytes), "rb") as wf:
            channels = wf.getnchannels()
            sampwidth = wf.getsampwidth()
            framerate = wf.getframerate()
            frames = wf.readframes(wf.getnframes())
        count = len(frames) // 2
        samples = struct.unpack(f"<{count}h", frames) if count else ()
        return channels, sampwidth, framerate, samples

    def test_encode_float_samples_with_clipping_and_nan(self) -> None:
        floats = [-1.0, -0.5, 0.0, 0.5, 1.0, 2.5, -3.0, math.nan, math.inf]
        wav_bytes = server.encode_pcm16_wav(floats, sample_rate=24000)

        self.assertTrue(wav_bytes.startswith(b"RIFF"))
        self.assertEqual(wav_bytes[8:12], b"WAVE")

        channels, sampwidth, framerate, decoded = self._parse_wav(wav_bytes)
        self.assertEqual(channels, 1)
        self.assertEqual(sampwidth, 2)
        self.assertEqual(framerate, 24000)
        self.assertEqual(
            decoded,
            (-32767, -16384, 0, 16384, 32767, 32767, -32767, 0, 0),
        )

    def test_encode_int16_samples(self) -> None:
        ints = [-32768, -1000, 0, 1000, 32767]
        wav_bytes = server.encode_pcm16_wav(ints, sample_rate=16000)
        channels, sampwidth, framerate, decoded = self._parse_wav(wav_bytes)
        self.assertEqual(channels, 1)
        self.assertEqual(sampwidth, 2)
        self.assertEqual(framerate, 16000)
        self.assertEqual(decoded, tuple(ints))

    def test_encode_array_float(self) -> None:
        buf = array.array("f", [0.0, 1.0, -1.0])
        wav_bytes = server.encode_pcm16_wav(buf, sample_rate=24000)
        channels, sampwidth, framerate, decoded = self._parse_wav(wav_bytes)
        self.assertEqual((channels, sampwidth, framerate), (1, 2, 24000))
        self.assertEqual(decoded, (0, 32767, -32767))

    def test_encode_empty_samples_produces_valid_wav(self) -> None:
        wav_bytes = server.encode_pcm16_wav([], sample_rate=24000)
        channels, sampwidth, framerate, decoded = self._parse_wav(wav_bytes)
        self.assertEqual((channels, sampwidth, framerate), (1, 2, 24000))
        self.assertEqual(decoded, ())

    def test_encode_passthrough_existing_wav_bytes(self) -> None:
        original = server.encode_pcm16_wav([0.0, 0.25, -0.25], sample_rate=24000)
        passed = server.encode_pcm16_wav(original, sample_rate=24000)
        self.assertEqual(original, passed)

    def test_extract_audio_and_sample_rate_formats(self) -> None:
        samples, sr = server.extract_audio_and_sample_rate(([0.1, 0.2], 22050))
        self.assertEqual((samples, sr), ([0.1, 0.2], 22050))

        samples, sr = server.extract_audio_and_sample_rate((16000, [0.3, 0.4]))
        self.assertEqual((samples, sr), ([0.3, 0.4], 16000))

        samples, sr = server.extract_audio_and_sample_rate(
            {"audio": [0.5], "sample_rate": 48000}
        )
        self.assertEqual((samples, sr), ([0.5], 48000))

        samples, sr = server.extract_audio_and_sample_rate([0.1, -0.1], default_sample_rate=24000)
        self.assertEqual((samples, sr), ([0.1, -0.1], 24000))


class TestSchemasAndHelpers(unittest.TestCase):
    def test_health_response_schema(self) -> None:
        payload = server.HealthResponsePayload(
            status="ok",
            engines={"whisper": True, "kokoro": False, "vieneu": True},
            models_dir="C:/models",
        )
        self.assertEqual(
            payload.to_dict(),
            {
                "status": "ok",
                "engines": {"whisper": True, "kokoro": False, "vieneu": True},
                "models_dir": "C:/models",
            },
        )

    def test_transcription_response_schema(self) -> None:
        payload = server.TranscriptionResponsePayload(text="Hello world")
        self.assertEqual(payload.to_dict(), {"text": "Hello world"})

    def test_speech_request_schema_defaults_and_validation(self) -> None:
        req = server.SpeechRequestPayload.from_dict({"input": "Hello"})
        self.assertEqual(req.model, "auto")
        self.assertEqual(req.voice, "auto")
        self.assertEqual(req.response_format, "wav")
        self.assertEqual(req.speed, 1.0)

        with self.assertRaises(server.BadRequestError):
            server.SpeechRequestPayload.from_dict({"input": "   "})

        with self.assertRaises(server.BadRequestError):
            server.SpeechRequestPayload.from_dict({"input": "Hi", "response_format": "mp3"})

        with self.assertRaises(server.BadRequestError):
            server.SpeechRequestPayload.from_dict({"input": "Hi", "speed": 0.1})

        with self.assertRaises(server.BadRequestError):
            server.SpeechRequestPayload.from_dict({"input": "Hi", "speed": 5.0})

    def test_whisper_helpers(self) -> None:
        self.assertEqual(server.resolve_whisper_model("small"), "small")
        self.assertEqual(server.resolve_whisper_model("base"), "base")
        self.assertEqual(server.resolve_whisper_model(""), "small")
        self.assertEqual(server.resolve_whisper_model("auto"), "small")
        self.assertEqual(server.resolve_whisper_model("whisper-1"), "small")

        self.assertIsNone(server.normalize_whisper_language(None))
        self.assertIsNone(server.normalize_whisper_language(""))
        self.assertIsNone(server.normalize_whisper_language("auto"))
        self.assertIsNone(server.normalize_whisper_language(" AUTO "))
        self.assertEqual(server.normalize_whisper_language("VI"), "vi")

        self.assertEqual(server.normalize_transcription_format("json"), "json")
        self.assertEqual(server.normalize_transcription_format("TEXT"), "text")
        with self.assertRaises(server.BadRequestError):
            server.normalize_transcription_format("srt")

    def test_kokoro_lang_inference(self) -> None:
        self.assertEqual(server.infer_kokoro_lang("af_heart"), "en-us")
        self.assertEqual(server.infer_kokoro_lang("bf_emma"), "en-gb")
        self.assertEqual(server.infer_kokoro_lang("jf_alpha"), "ja")
        self.assertEqual(server.infer_kokoro_lang(""), "en-us")

    def test_cli_arg_parsing(self) -> None:
        with mock.patch.dict(os.environ, {"VOICE_PORT": "31712"}):
            self.assertEqual(server.parse_args([]).port, 31712)
            self.assertEqual(server.parse_args(["--port", "31713"]).port, 31713)
        with mock.patch.dict(os.environ, {"VOICE_PORT": "65536"}):
            defaults = server.parse_args([])
        self.assertEqual(defaults.host, "127.0.0.1")
        self.assertEqual(defaults.port, 31700)
        self.assertIsNone(defaults.models_dir)
        self.assertIsNone(defaults.preload_stt)
        self.assertEqual(server.parse_args(["--preload-stt=base"]).preload_stt, "base")

        custom = server.parse_args(
            ["--host", "0.0.0.0", "--port", "9001", "--models-dir", "D:/voice_models"]
        )
        self.assertEqual(custom.host, "0.0.0.0")
        self.assertEqual(custom.port, 9001)
        self.assertEqual(custom.models_dir, "D:/voice_models")


class TestEngineManagerBehavior(unittest.TestCase):
    def test_cached_whisper_does_not_need_network(self) -> None:
        cached = object()

        def load(name, *, local_files_only=False, **kwargs):
            if not local_files_only:
                raise OSError("network unavailable")
            return cached

        with mock.patch.dict(sys.modules, {"faster_whisper": mock.Mock(WhisperModel=load)}):
            manager = server.VoiceEngineManager()
            self.assertIs(manager.get_whisper_model("small"), cached)

    def test_whisper_downloads_on_cache_miss(self) -> None:
        downloaded = object()

        def load(name, *, local_files_only=False, **kwargs):
            if local_files_only:
                raise FileNotFoundError("no snapshot")
            return downloaded

        with mock.patch.dict(sys.modules, {"faster_whisper": mock.Mock(WhisperModel=load)}):
            manager = server.VoiceEngineManager()
            self.assertIs(manager.get_whisper_model("small"), downloaded)

    def test_cuda_failure_during_decode_replays_audio_on_cpu(self) -> None:
        class Decoder:
            def __init__(self, name, *, device, **kwargs):
                self.device = device

            def transcribe(self, audio, **kwargs):
                def segments():
                    if self.device == "cuda":
                        raise RuntimeError("CUDA out of memory")
                    yield mock.Mock(text="xin chào")
                return segments(), None

        with mock.patch.dict(os.environ, {"LIVE_AGENT_WHISPER_DEVICE": "cuda"}), \
             mock.patch.dict(sys.modules, {"faster_whisper": mock.Mock(WhisperModel=Decoder)}):
            manager = server.VoiceEngineManager()
            wav = server.encode_pcm16_wav([0.1] * 1600, 16000)
            self.assertEqual(manager.transcribe_audio(wav), "xin chào")
            self.assertEqual(manager.get_whisper_model("small").device, "cpu")

    def test_missing_engine_raises_actionable_503_error(self) -> None:
        manager = server.VoiceEngineManager(models_dir=VOICE_DIR / "models")
        with mock.patch.dict(sys.modules, {"faster_whisper": None}):
            with self.assertRaises(server.EngineUnavailableError) as ctx:
                manager.get_whisper_model("small")
            self.assertIn("scripts/setup-voice.ps1", str(ctx.exception))

        with mock.patch.dict(sys.modules, {"kokoro_onnx": None}):
            with self.assertRaises(server.EngineUnavailableError) as ctx:
                manager.get_kokoro_engine()
            self.assertIn("scripts/setup-voice.ps1", str(ctx.exception))

        with mock.patch.dict(sys.modules, {"vieneu": None}):
            with self.assertRaises(server.EngineUnavailableError) as ctx:
                manager.get_vieneu_engine()
            self.assertIn("scripts/setup-voice.ps1", str(ctx.exception))

    def test_thread_safe_lazy_init_loads_once(self) -> None:
        manager = server.VoiceEngineManager(models_dir=VOICE_DIR / "models")
        load_calls = 0

        def fake_load() -> object:
            nonlocal load_calls
            time.sleep(0.03)
            load_calls += 1
            return object()

        results: list[object] = []
        with mock.patch.object(manager, "_load_kokoro_engine", side_effect=fake_load):
            threads = [
                threading.Thread(target=lambda: results.append(manager.get_kokoro_engine()))
                for _ in range(6)
            ]
            for t in threads:
                t.start()
            for t in threads:
                t.join()

        self.assertEqual(load_calls, 1)
        self.assertEqual(len(results), 6)
        self.assertTrue(all(item is results[0] for item in results))

    def test_synthesize_speech_routes_mocked_engines(self) -> None:
        manager = server.VoiceEngineManager(models_dir=VOICE_DIR / "models")

        class FakeKokoro:
            def create(self, text: str, voice: str = "af_heart", speed: float = 1.0, lang: str = "en-us"):
                return ([0.0, 0.5, -0.5], 24000)

        class FakeVieneu:
            sample_rate = 24000

            def get_preset_voice(self, name: str) -> dict[str, str]:
                return {"preset": name}

            def infer(self, text: str, voice=None):
                return [0.25, -0.25, 0.0]

        manager._kokoro_engine = FakeKokoro()
        manager._vieneu_engine = FakeVieneu()

        en_payload = server.SpeechRequestPayload.from_dict(
            {"model": "auto", "input": "Hello Live Agent", "voice": "auto"}
        )
        en_wav, en_engine = manager.synthesize_speech(en_payload)
        self.assertEqual(en_engine, "kokoro")
        self.assertTrue(en_wav.startswith(b"RIFF"))

        vi_payload = server.SpeechRequestPayload.from_dict(
            {"model": "auto", "input": "Xin chào Live Agent, chạy test nhé!", "voice": "default_vn"}
        )
        vi_wav, vi_engine = manager.synthesize_speech(vi_payload)
        self.assertEqual(vi_engine, "vieneu")
        self.assertTrue(vi_wav.startswith(b"RIFF"))

    def test_vieneu_defaults_to_fast_v3nano_mode(self) -> None:
        captured: dict[str, object] = {}

        def fake_vieneu(mode="v3turbo", steps=16, onnx_dir=None, **kwargs):
            captured["mode"] = mode
            captured["steps"] = steps
            captured["onnx_dir"] = onnx_dir
            return object()

        with mock.patch.dict(os.environ, {}, clear=False), \
             mock.patch.dict(sys.modules, {"vieneu": mock.Mock(Vieneu=fake_vieneu)}), \
             mock.patch.object(server, "_resolve_hf_cached_dir", return_value="C:/cached/nano"):
            os.environ.pop("LIVE_AGENT_VIENEU_MODE", None)
            os.environ.pop("LIVE_AGENT_VIENEU_STEPS", None)
            manager = server.VoiceEngineManager(models_dir=VOICE_DIR / "models")
            manager.get_vieneu_engine()

        self.assertEqual(captured["mode"], "v3nano")
        self.assertEqual(captured["steps"], server.DEFAULT_VIENEU_NANO_STEPS)
        self.assertEqual(captured["onnx_dir"], "C:/cached/nano")

    def test_whisper_constrains_chinese_misdetection_to_vietnamese(self) -> None:
        seen_languages: list[object] = []

        class FakeWhisper:
            def detect_language(self, audio, vad_filter=False):
                return ("zh", 0.52, [("zh", 0.52), ("vi", 0.38), ("en", 0.04)])

            def transcribe(self, audio, **kwargs):
                seen_languages.append(kwargs.get("language"))
                return (
                    [
                        mock.Mock(text="hư cấu", no_speech_prob=0.85, avg_logprob=-1.5),
                        mock.Mock(text="Xin chào bạn", no_speech_prob=0.1, avg_logprob=-0.2),
                    ],
                    None,
                )

        manager = server.VoiceEngineManager(models_dir=VOICE_DIR / "models")
        manager._whisper_models["small"] = FakeWhisper()
        wav = server.encode_pcm16_wav([0.1] * 1600, 16000)

        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("LIVE_AGENT_WHISPER_ALLOWED_LANGUAGES", None)
            result = manager.transcribe_audio(wav, model="small", language=None)

        self.assertEqual(seen_languages, ["vi"])
        self.assertEqual(result, "Xin chào bạn")

    def test_kokoro_unpronounceable_chunk_returns_empty_wav_and_serializes_calls(self) -> None:
        active = 0
        max_concurrent = 0
        probe_lock = threading.Lock()

        class FakeKokoro:
            def create(self, text: str, voice: str = "af_heart", speed: float = 1.0, lang: str = "en-us"):
                nonlocal active, max_concurrent
                with probe_lock:
                    active += 1
                    max_concurrent = max(max_concurrent, active)
                try:
                    time.sleep(0.02)
                    if text in ("-", "。"):
                        raise ValueError(f"Nothing to synthesize, {text!r} produced no phonemes")
                    return ([0.1, -0.1], 24000)
                finally:
                    with probe_lock:
                        active -= 1

        manager = server.VoiceEngineManager(models_dir=VOICE_DIR / "models")
        manager._kokoro_engine = FakeKokoro()

        silent_dash = manager.synthesize_kokoro("-", voice="af_heart")
        self.assertTrue(silent_dash.startswith(b"RIFF"))
        self.assertEqual(len(silent_dash), 44)

        silent_cjk_dot = manager.synthesize_kokoro("。", voice="af_heart")
        self.assertEqual(len(silent_cjk_dot), 44)

        results: list[bytes] = []
        threads = [
            threading.Thread(target=lambda: results.append(manager.synthesize_kokoro("Hello")))
            for _ in range(4)
        ]
        for t in threads:
            t.start()
        for t in threads:
            t.join()

        self.assertEqual(len(results), 4)
        self.assertEqual(max_concurrent, 1)


@unittest.skipUnless(server._FASTAPI_AVAILABLE, "requires the sidecar environment")
class TestVoiceHTTP(unittest.IsolatedAsyncioTestCase):
    async def test_health_responds_while_whisper_is_busy(self) -> None:
        import httpx

        started = asyncio.Event()
        release = threading.Event()
        loop = asyncio.get_running_loop()

        class SlowEngine(server.VoiceEngineManager):
            def transcribe_audio(self, **kwargs):
                loop.call_soon_threadsafe(started.set)
                return "ok" if release.wait(5) else "blocked"

        app = server.create_app(manager=SlowEngine())
        async with httpx.AsyncClient(transport=httpx.ASGITransport(app=app),
                                     base_url="http://localhost") as client:
            task = asyncio.create_task(client.post(
                "/v1/audio/transcriptions", files={"file": ("test.wav", b"audio")}
            ))
            try:
                await asyncio.wait_for(started.wait(), timeout=8)
                result = await asyncio.wait_for(client.get("/health"), timeout=2)
                self.assertEqual(result.json()["status"], "ok")
            finally:
                release.set()
                response = await task
            self.assertEqual(response.json(), {"text": "ok"})


if __name__ == "__main__":
    unittest.main()
