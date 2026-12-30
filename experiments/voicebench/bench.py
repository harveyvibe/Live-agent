"""Matched one-turn replays on the Live Agent and Pipecat pipelines."""
import argparse
import asyncio
import io
import json
import os
import re
import statistics
import subprocess
import time
import wave
from pathlib import Path

import httpx

ROOT = Path(__file__).resolve().parents[2]
CACHE = ROOT / ".cache" / "voicebench"
NATIVE = ROOT / "build/windows-mingw-release/voice_bench.exe"
SYSTEM = (ROOT / "prompts/voice.md").read_text(encoding="utf8").rstrip("\n")
PORT = int(os.getenv("VOICE_PORT", "31708"))
SIDE = f"http://127.0.0.1:{PORT}/v1/audio"
OLLAMA = "http://127.0.0.1:11434/api"
MODELS = ["qwen3:0.6b", "qwen3:1.7b", "gemma3:1b", "gemma4:e2b-it-qat"]
CASES = {
    "vi1": "Thủ đô của Việt Nam là thành phố nào?",
    "en1": "What is the capital of France?",
    "vi2": "Một tuần có bao nhiêu ngày?",
    "en2": "How many minutes are in an hour?",
    "vi3": "Mặt trời mọc ở hướng nào?",
    "en3": "What planet do we live on?",
}


def summary(rows):
    good = [r for r in rows if "error" not in r]
    return dict(ok=len(good), failed=len(rows) - len(good), **{
        k: round(statistics.median(r[k] for r in good)) if good else None
        for k in ("audio_ms", "total_ms")
    })


def chat_request(model, text="", lang=None, *, brief=False):
    system = SYSTEM
    if brief:
        system = ("Trả lời trực tiếp bằng đúng một câu ngắn, chỉ dùng tiếng Việt. "
                  "Không nhắc lại câu hỏi." if lang == "vi" else
                  "Answer directly in one short sentence in English only. "
                  "Do not repeat the question.")
    if lang == "en":
        text += "\n(Reply in English.)"
    return dict(model=model, stream=True, think=False, keep_alive="5m",
                messages=[dict(role="system", content=system), dict(role="user", content=text)],
                options=dict(num_ctx=4096, num_predict=220 if text else 1, temperature=0, num_gpu=99))


class Splitter:
    def __init__(self, words):
        self.words = words
        self.buf = ""

    def feed(self, delta, final=False):
        self.buf += delta
        while self.buf:
            end = re.search(r"[.!?]+(?=\s)|\n", self.buf)
            if self.words and not end:
                end = re.search(r"[,;:](?=\s)", self.buf)
                words = list(re.finditer(r"\S+(?=\s)", self.buf))
                if not end and len(words) >= self.words:
                    end = words[self.words - 1]
            if not end and not final:
                break
            pos = end.end() if end else len(self.buf)
            phrase, self.buf = self.buf[:pos].strip(), self.buf[pos:].lstrip()
            if any(c.isalnum() for c in phrase):
                self.words = 0
                yield phrase


def chunks(deltas, words):
    splitter = Splitter(words)
    for delta in deltas:
        yield from splitter.feed(delta)
    yield from splitter.feed("", final=True)


def decode(wav):
    with wave.open(io.BytesIO(wav)) as f:
        if f.getnchannels() != 1 or f.getsampwidth() != 2 or not f.getnframes():
            raise ValueError("expected mono PCM16")
        return f.readframes(f.getnframes()), f.getframerate()


async def speak(client, text, lang):
    res = await client.post(SIDE + "/speech", json=dict(
        model="piper", voice=lang, input=text, response_format="wav", speed=1.0))
    return res.raise_for_status().content


async def hear(client, wav):
    res = await client.post(SIDE + "/transcriptions", data={"model": "zipformer"},
                            files={"file": ("test.wav", wav, "audio/wav")})
    return res.raise_for_status().json()["text"].strip()


async def fixtures(client):
    CACHE.mkdir(exist_ok=True, parents=True)
    inputs = {}
    for key, prompt in CASES.items():
        path = CACHE / (key + ".wav")
        if not path.exists():
            path.write_bytes(await speak(client, prompt, key[:2]))
        wav = path.read_bytes()
        pcm, rate = decode(wav)
        path.with_suffix(".pcm").write_bytes(pcm)
        print(key, await hear(client, wav), flush=True)
        inputs[key] = (pcm, rate)
    return inputs


async def warm(client, model):
    body = chat_request(model)
    body["stream"] = False
    res = await client.post(OLLAMA + "/chat", json=body)
    res.raise_for_status()


async def pipe_turn(client, model, pcm, rate, words, *, clips=None, brief=False):
    from pipecat.frames.frames import (
        InputAudioRawFrame, LLMFullResponseEndFrame, LLMTextFrame,
        TranscriptionFrame, TTSAudioRawFrame,
    )
    from pipecat.pipeline.pipeline import Pipeline
    from pipecat.pipeline.worker import PipelineWorker
    from pipecat.processors.frame_processor import FrameProcessor
    from pipecat.workers.runner import WorkerRunner

    row = dict(clips=0, reply="")
    splitter = Splitter(words)

    def elapsed():
        return (time.perf_counter() - start) * 1000

    class Stage(FrameProcessor):
        async def process_frame(self, frame, direction):
            await super().process_frame(frame, direction)
            try:
                await self.handle(frame, direction)
            except Exception as exc:
                row["error"] = str(exc)
                await worker.stop_when_done()

    class Recognize(Stage):
        async def handle(self, frame, direction):
            if not isinstance(frame, InputAudioRawFrame):
                return await self.push_frame(frame, direction)
            buf = io.BytesIO()
            with wave.open(buf, "wb") as f:
                f.setparams((1, 2, frame.sample_rate, 0, "NONE", ""))
                f.writeframes(frame.audio)
            text, _ = await asyncio.gather(hear(client, buf.getvalue()), warm(client, model))
            if not text:
                raise ValueError("empty transcript")
            row.update(text=text, heard_ms=elapsed())
            await self.push_frame(TranscriptionFrame(text=text, user_id="test", timestamp=""))

    class Chat(Stage):
        async def handle(self, frame, direction):
            if not isinstance(frame, TranscriptionFrame):
                return await self.push_frame(frame, direction)
            # In these single-turn cases accented transcripts are Vietnamese.
            row["lang"] = "en" if frame.text.isascii() else "vi"
            body = chat_request(model, frame.text, row["lang"], brief=brief)
            async with client.stream("POST", OLLAMA + "/chat", json=body) as res:
                res.raise_for_status()
                async for line in res.aiter_lines():
                    part = json.loads(line)
                    if "error" in part:
                        raise RuntimeError(part["error"])
                    delta = part["message"]["content"]
                    if delta:
                        row.setdefault("token_ms", elapsed())
                        row["reply"] += delta
                        await self.push_frame(LLMTextFrame(text=delta))
                    if part["done"]:
                        row["tokens"] = part["eval_count"]
                        row["tokens_s"] = part["eval_count"] * 1e9 / part["eval_duration"]
                        await self.push_frame(LLMFullResponseEndFrame())
                        return
                raise RuntimeError("incomplete Ollama stream")

    class Synthesize(Stage):
        async def handle(self, frame, direction):
            end = isinstance(frame, LLMFullResponseEndFrame)
            if not end and not isinstance(frame, LLMTextFrame):
                return await self.push_frame(frame, direction)
            for text in splitter.feed("" if end else frame.text, final=end):
                wav = await speak(client, text, row["lang"])
                data, hz = decode(wav)
                await self.push_frame(TTSAudioRawFrame(audio=data, sample_rate=hz, num_channels=1))
            if end:
                await self.push_frame(frame)

    class Sink(Stage):
        async def handle(self, frame, direction):
            if isinstance(frame, TTSAudioRawFrame):
                row.setdefault("audio_ms", elapsed())
                row["clips"] += 1
                if clips is not None:
                    clips.append((frame.audio, frame.sample_rate))
            elif isinstance(frame, LLMFullResponseEndFrame):
                row["total_ms"] = elapsed()
                if not row["clips"]:
                    row["error"] = "no audio"
                await worker.stop_when_done()
            else:
                await self.push_frame(frame, direction)

    worker = PipelineWorker(Pipeline([Recognize(), Chat(), Synthesize(), Sink()]),
                            enable_rtvi=False, idle_timeout_secs=None)
    runner = WorkerRunner(handle_sigint=False)
    await runner.add_workers(worker)
    start = 0.0

    @worker.event_handler("on_pipeline_started")
    async def replay(worker, frame):
        nonlocal start
        start = time.perf_counter()
        await worker.queue_frame(InputAudioRawFrame(audio=pcm, sample_rate=rate, num_channels=1))

    await asyncio.wait_for(runner.run(), timeout=180)
    if "total_ms" not in row:
        row.setdefault("error", "pipeline ended early")
    return row


def native_turn(model, case, rate):
    proc = subprocess.run([NATIVE, model, CACHE / (case + ".pcm"), str(rate)],
                          env={**os.environ, "VOICE_PORT": str(PORT)}, check=True,
                          capture_output=True, timeout=180)
    return json.loads(proc.stdout)


async def run(args):
    async with httpx.AsyncClient(timeout=360, trust_env=False) as client:
        inputs = await fixtures(client)
        for model in args.models:
            start = time.perf_counter()
            await warm(client, model)
            load_ms = round((time.perf_counter() - start) * 1000)
            info = (await client.get(OLLAMA + "/ps")).json()["models"]
            active = next(m for m in info if m["name"] == model)
            print(model, load_ms, active["size_vram"], flush=True)
            paths = ["early", "brief"] if args.prompt_test else ["native", "sentence", "early"]
            for i in range(args.repeat):
                for j, case in enumerate(args.cases):
                    pcm, rate = inputs[case]
                    offset = (i + j) % len(paths)
                    for path in paths[offset:] + paths[:offset]:
                        if path == "native":
                            row = native_turn(model, case, rate)
                        else:
                            row = await pipe_turn(client, model, pcm, rate,
                                                  0 if path == "sentence" else 5,
                                                  brief=path == "brief")
                        row.update(model=model, case=case, path=path, repeat=i, load_ms=load_ms,
                                   vram=active["size_vram"], digest=active["digest"])
                        print(case, path, round(row.get("audio_ms", 0)), row.get("error", ""),
                              row["reply"][:90], flush=True)
                        with args.output.open("a", encoding="utf8") as f:
                            print(json.dumps(row, ensure_ascii=False), file=f)
                        if "error" in row:
                            print("Failed turn recorded", flush=True)
            res = await client.post(OLLAMA + "/generate", json={"model": model, "keep_alive": 0})
            res.raise_for_status()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--models", nargs="+", default=MODELS)
    parser.add_argument("--cases", nargs="+", choices=CASES, default=list(CASES))
    parser.add_argument("--repeat", type=int, default=2)
    parser.add_argument("--prompt-test", action="store_true",
                        help="compare two prompts on the same early Pipecat pipeline")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        parser.error("use a fresh output file")
    asyncio.run(run(args))

