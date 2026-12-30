"""Summarize JSONL measurements. A comparison requires matched case and repeat IDs."""
import argparse
import json
import re
from collections import defaultdict
from pathlib import Path
from statistics import median

from bench import summary

PATHS = ("native", "sentence", "early")


def word_errors(reference, result):
    a, b = (re.findall(r"\w+", s.casefold()) for s in (reference, result))
    prev = list(range(len(b) + 1))
    for i, x in enumerate(a, 1):
        curr = [i]
        for j, y in enumerate(b, 1):
            curr.append(min(curr[-1] + 1, prev[j] + 1, prev[j - 1] + (x != y)))
        prev = curr
    return prev[-1], len(a)


def paired(rows, paths=PATHS):
    pairs = defaultdict(dict)
    for r in rows:
        key = (r["case"], r["repeat"])
        if r["path"] in pairs[key]:
            raise ValueError(f"duplicate path for {key}")
        pairs[key][r["path"]] = r
    for key, group in pairs.items():
        if set(group) != set(paths):
            raise ValueError(f"incomplete comparison for {key}")
    return list(pairs.values())


def groups(path):
    out = defaultdict(list)
    for line in path.read_text(encoding="utf8").splitlines():
        row = json.loads(line)
        out[row["model"]].append(row)
    return out


def compare(rows):
    paths = ("early", "brief") if any(r["path"] == "brief" for r in rows) else PATHS
    pairs = paired(rows, paths)
    good = [g for g in pairs if all("error" not in r for r in g.values())]
    for group in good:
        for r in group.values():
            if not 0 < r["heard_ms"] <= r["token_ms"] <= r["audio_ms"] <= r["total_ms"]:
                raise ValueError(f"invalid timestamps for {r}")
        if len({r["text"] for r in group.values()}) > 1:
            raise ValueError("unmatched transcripts")
    print("Matched replies", sum(len({r["reply"] for r in g.values()}) == 1
                                  for g in good), "/", len(good))
    for path in paths:
        data = [g[path] for g in good]
        stats = summary([g[path] for g in pairs])
        if data:
            stats.update(heard=round(median(r["heard_ms"] for r in data)),
                         token=round(median(r["token_ms"] for r in data)),
                         vram_mib=round(data[0]["vram"] / 2**20))
            if path != paths[0]:
                delta = [g[path]["audio_ms"] - g[paths[0]]["audio_ms"] for g in good]
                stats.update(delta_ms=round(median(delta)), wins=sum(d < 0 for d in delta),
                             tok_s=round(median(r["tokens_s"] for r in data), 1))
        print(path, stats)


def speech(rows):
    data = [r for r in rows if not r["warmup"]]
    errors, words = map(sum, zip(*(word_errors(r["expected"], r["text"]) for r in data)))
    print(len(data), "turns,", median(r["ms"] for r in data), "ms,", errors, "/", words,
          "word errors,", round(100 * errors / words, 1), "%")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("results", type=Path, nargs="+")
    for path in parser.parse_args().results:
        for model, rows in groups(path).items():
            print(model)
            if "path" in rows[0]:
                compare(rows)
            else:
                speech(rows)
