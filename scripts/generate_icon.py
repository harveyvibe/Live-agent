"""Generate a multi-size Windows .ico (PNG-in-ICO) for Snippet with zero external deps.

Creates src/resources/snippet.ico containing 16x16, 32x32, 48x48, and 256x256
RGBA icons: a rounded #8b5cf6 purple badge with a crisp white 'S' glyph.
"""

from __future__ import annotations

import math
import pathlib
import struct
import zlib


def make_png(width: int, height: int, rgba: bytes) -> bytes:
    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw_rows = bytearray()
    stride = width * 4
    for y in range(height):
        raw_rows.append(0)
        raw_rows.extend(rgba[y * stride : (y + 1) * stride])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw_rows), level=9)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def rounded_rect_sdf(px: float, py: float, half_w: float, half_h: float, radius: float) -> float:
    qx = abs(px) - half_w + radius
    qy = abs(py) - half_h + radius
    ox = max(qx, 0.0)
    oy = max(qy, 0.0)
    return math.hypot(ox, oy) + min(max(qx, qy), 0.0) - radius


def dist_to_segment(px: float, py: float, ax: float, ay: float, bx: float, by: float) -> float:
    dx = bx - ax
    dy = by - ay
    denom = dx * dx + dy * dy
    if denom == 0.0:
        return math.hypot(px - ax, py - ay)
    t = max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / denom))
    return math.hypot(px - (ax + t * dx), py - (ay + t * dy))


def s_glyph_sdf(nx: float, ny: float) -> float:
    """Signed distance to a stylized bold 'S' in normalized [-1, 1] coordinates."""
    points = [
        (0.32, -0.34),
        (0.18, -0.46),
        (-0.08, -0.48),
        (-0.28, -0.36),
        (-0.30, -0.16),
        (-0.14, -0.04),
        (0.14, 0.04),
        (0.30, 0.16),
        (0.28, 0.36),
        (0.08, 0.48),
        (-0.18, 0.46),
        (-0.32, 0.34),
    ]
    d = min(
        dist_to_segment(nx, ny, points[i][0], points[i][1], points[i + 1][0], points[i + 1][1])
        for i in range(len(points) - 1)
    )
    return d - 0.135


def clamp01(value: float) -> float:
    return max(0.0, min(1.0, value))


def render_icon(size: int) -> bytes:
    buf = bytearray(size * size * 4)
    aa = 2.0 / size
    for y in range(size):
        ny = ((y + 0.5) / size) * 2.0 - 1.0
        for x in range(size):
            nx = ((x + 0.5) / size) * 2.0 - 1.0
            bg_dist = rounded_rect_sdf(nx, ny, 0.90, 0.90, 0.36)
            bg_alpha = clamp01(0.5 - bg_dist / aa)

            # Subtle vertical gradient (#9f7aea -> #7c3aed) centered around #8b5cf6.
            t = clamp01((ny + 1.0) * 0.5)
            r = 159.0 * (1.0 - t) + 124.0 * t
            g = 122.0 * (1.0 - t) + 58.0 * t
            b = 234.0 * (1.0 - t) + 237.0 * t

            # Soft inner highlight near the top edge.
            highlight = clamp01(1.0 - (ny + 0.85) * 1.4) * 0.14
            r = r + (255.0 - r) * highlight
            g = g + (255.0 - g) * highlight
            b = b + (255.0 - b) * highlight

            fg_dist = s_glyph_sdf(nx, ny)
            fg_alpha = clamp01(0.5 - fg_dist / (aa * 1.2))

            r = r * (1.0 - fg_alpha) + 255.0 * fg_alpha
            g = g * (1.0 - fg_alpha) + 255.0 * fg_alpha
            b = b * (1.0 - fg_alpha) + 255.0 * fg_alpha

            idx = (y * size + x) * 4
            buf[idx] = int(round(clamp01(r / 255.0) * 255))
            buf[idx + 1] = int(round(clamp01(g / 255.0) * 255))
            buf[idx + 2] = int(round(clamp01(b / 255.0) * 255))
            buf[idx + 3] = int(round(bg_alpha * 255))

    return make_png(size, size, bytes(buf))


def write_ico(output_path: pathlib.Path, sizes: list[int]) -> None:
    images = [(size, render_icon(size)) for size in sizes]
    header = struct.pack("<HHH", 0, 1, len(images))
    entries = bytearray()
    offset = 6 + 16 * len(images)
    for size, png in images:
        dim = 0 if size >= 256 else size
        entries.extend(struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(png), offset))
        offset += len(png)

    output_path.parent.mkdir(parents=True, exist_ok=True)
    with output_path.open("wb") as handle:
        handle.write(header)
        handle.write(entries)
        for _, png in images:
            handle.write(png)


if __name__ == "__main__":
    root = pathlib.Path(__file__).resolve().parent.parent
    out = root / "src" / "resources" / "snippet.ico"
    write_ico(out, [16, 32, 48, 256])
    print(f"Generated {out} ({out.stat().st_size} bytes)")
