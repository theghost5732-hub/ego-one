#!/usr/bin/env python3
"""Generate the EGO One icon set (PWA + Android launcher) with no image libraries.

Draws the face mark (two pill eyes, one smile arc) in champagne gold on black,
supersampled 4x and box-filtered down, then writes plain PNGs with zlib.

    python3 dashboard/tools/make_icons.py
"""

from __future__ import annotations

import math
import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WEB_ICONS = ROOT / "dashboard" / "web" / "icons"
ANDROID_RES = ROOT / "android" / "app" / "src" / "main" / "res"

GOLD = (240, 216, 148)
GOLD_DIM = (201, 162, 77)
INK = (7, 6, 10)
SS = 4  # supersample factor


def _png(path: Path, pixels, size):
    raw = bytearray()
    for y in range(size):
        raw.append(0)
        for x in range(size):
            r, g, b = pixels[y * size + x]
            raw += bytes((r, g, b))
    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))
    header = struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)
    blob = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(blob)


def render(size: int):
    """Supersampled draw of the mark, returns list of (r,g,b) at final size."""
    n = size * SS
    buf = [INK] * (n * n)

    def px(x, y, color):
        if 0 <= x < n and 0 <= y < n:
            buf[y * n + x] = color

    def rrect(x0, y0, x1, y1, radius, color, filled=True, thickness=0):
        for y in range(int(y0), int(y1)):
            for x in range(int(x0), int(x1)):
                dx = min(x - x0, x1 - x)
                dy = min(y - y0, y1 - y)
                d = min(dx, dy)
                if d < radius:
                    cx = x0 + radius if x < x0 + radius else x1 - radius
                    cy = y0 + radius if y < y0 + radius else y1 - radius
                    dist = math.hypot(x - cx, y - cy)
                    if dist > radius:
                        continue
                    edge = radius - dist
                else:
                    edge = d
                if filled:
                    if thickness and edge > thickness:
                        continue
                    px(x, y, color)

    def arc(cx, cy, rx, ry, a0, a1, color, width):
        steps = int((a1 - a0) * max(rx, ry) * 3)
        for i in range(steps + 1):
            a = a0 + (a1 - a0) * i / steps
            for w in range(width):
                r = 1 - w / width
                x = cx + (rx - w) * math.cos(a)
                y = cy + (ry - w) * math.sin(a)
                px(int(round(x)), int(round(y)), color)

    margin = n * 0.055
    # outer frame
    rrect(margin, margin, n - margin, n - margin, n * 0.20, GOLD_DIM, True, n * 0.012)
    # inner plate
    pad = n * 0.115
    rrect(pad, pad, n - pad, n - pad, n * 0.15, (17, 14, 21), True)

    # face: two pill eyes + smile (the EGO mark, same proportions as the firmware)
    eye_w, eye_h = n * 0.185, n * 0.30
    eye_y = n * 0.355
    left_x = n * 0.255
    right_x = n * 0.560
    rrect(left_x, eye_y, left_x + eye_w, eye_y + eye_h, eye_w / 2, GOLD, True)
    rrect(right_x, eye_y, right_x + eye_w, eye_y + eye_h, eye_w / 2, GOLD, True)

    # pupils (dark) for a warmer mark
    pupil = n * 0.052
    for cx in (left_x + eye_w / 2, right_x + eye_w / 2):
        cy = eye_y + eye_h * 0.52
        for y in range(int(cy - pupil), int(cy + pupil) + 1):
            for x in range(int(cx - pupil), int(cx + pupil) + 1):
                if math.hypot(x - cx, y - cy) <= pupil:
                    px(x, y, (14, 11, 18))

    arc(n * 0.5, n * 0.665, n * 0.135, n * 0.085, 0.35, math.pi - 0.35, GOLD, int(n * 0.022))

    # box downsample
    out = []
    for y in range(size):
        for x in range(size):
            r = g = b = 0
            for dy in range(SS):
                for dx in range(SS):
                    pr, pg, pb = buf[(y * SS + dy) * n + (x * SS + dx)]
                    r += pr; g += pg; b += pb
            total = SS * SS
            out.append((r // total, g // total, b // total))
    return out


def main():
    web_sizes = [48, 72, 96, 144, 192, 512]
    for size in web_sizes:
        pixels = render(size)
        _png(WEB_ICONS / f"icon-{size}.png", pixels, size)
    # maskable icon: same art, full bleed
    _png(WEB_ICONS / "icon-maskable-512.png", render(512), 512)

    android = {
        "mipmap-mdpi": 48, "mipmap-hdpi": 72, "mipmap-xhdpi": 96,
        "mipmap-xxhdpi": 144, "mipmap-xxxhdpi": 192,
    }
    for folder, size in android.items():
        _png(ANDROID_RES / folder / "ic_launcher.png", render(size), size)
        _png(ANDROID_RES / folder / "ic_launcher_round.png", render(size), size)
    print(f"wrote {len(web_sizes) + 1} web icons and {len(android) * 2} android icons")


if __name__ == "__main__":
    main()
