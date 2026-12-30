"""Run the local Pipecat adapter on a single spoken question and save its answer."""
import argparse
import asyncio
import json
import wave
from pathlib import Path

import httpx

from bench import MODELS, decode, pipe_turn, warm


async def main(args):
    pcm, rate = decode(args.question.read_bytes())
    clips = []
    async with httpx.AsyncClient(timeout=360, trust_env=False) as client:
        await warm(client, args.model)
        result = await pipe_turn(client, args.model, pcm, rate, args.words,
                                 clips=clips, brief=args.brief)
    if "error" in result:
        raise RuntimeError(result["error"])
    if len({hz for _, hz in clips}) != 1:
        raise ValueError("inconsistent output sample rates")
    with args.answer.open("xb") as out, wave.open(out, "wb") as f:
        f.setparams((1, 2, clips[0][1], 0, "NONE", ""))
        f.writeframes(b"".join(data for data, _ in clips))
    print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("question", type=Path, help="mono PCM16 WAV")
    parser.add_argument("answer", type=Path, help="new WAV file")
    parser.add_argument("--model", choices=MODELS, default="gemma4:e2b-it-qat")
    parser.add_argument("--brief", action="store_true", help="one-sentence monolingual prompt")
    parser.add_argument("--words", type=int, choices=range(0, 15), default=5,
                        help="first phrase length, 0 waits for the sentence")
    asyncio.run(main(parser.parse_args()))
