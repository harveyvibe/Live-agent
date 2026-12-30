"""Time transcription on the same files, excluding each engine's first request."""
import argparse
import asyncio
import json
import time

import httpx

from bench import CACHE, CASES, SIDE, fixtures


async def main(output):
    async with httpx.AsyncClient(trust_env=False, timeout=240) as client:
        await fixtures(client)
        with open(output, "x", encoding="utf8") as out:
            for model in ("zipformer", "tiny", "base"):
                for i, case in enumerate(["vi1"] + list(CASES) * 2):
                    wav = (CACHE / (case + ".wav")).read_bytes()
                    start = time.perf_counter()
                    r = await client.post(SIDE + "/transcriptions", data={"model": model},
                                          files={"file": ("test.wav", wav, "audio/wav")})
                    ms = round((time.perf_counter() - start) * 1000)
                    if not r.is_success:
                        raise RuntimeError(r.text)
                    row = dict(model=model, case=case, warmup=i == 0, ms=ms,
                               text=r.json()["text"], expected=CASES[case])
                    print(json.dumps(row, ensure_ascii=False), file=out, flush=True)
                    print(model, case, ms, row["text"], flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("output")
    asyncio.run(main(parser.parse_args().output))
