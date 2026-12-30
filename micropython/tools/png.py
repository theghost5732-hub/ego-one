"""Tiny pure-Python PNG writer (8-bit grayscale, uncompressed deflate blocks).

Used by the simulator to prove what the face engine draws without pulling in any
dependency, so the same script runs on a laptop and on a board.
"""
import struct
import zlib


def write_gray(path, width, height, pixels):
    raw = bytearray()
    for row in range(height):
        raw.append(0)  # filter: none
        raw.extend(pixels[row * width:(row + 1) * width])
    compressed = zlib.compress(bytes(raw), 1)
    out = bytearray(b"\x89PNG\r\n\x1a\n")

    def chunk(kind, data):
        out.extend(struct.pack(">I", len(data)))
        body = kind + data
        out.extend(body)
        out.extend(struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF))

    chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0))
    chunk(b"IDAT", compressed)
    chunk(b"IEND", b"")
    with open(path, "wb") as handle:
        handle.write(out)
    return len(out)


def framebuffer_to_gray(buffer, width, height, scale=1):
    out = bytearray(width * scale * height * scale)
    stride = width * scale
    for y in range(height):
        for x in range(width):
            if buffer[(y // 8) * width + x] & (1 << (y % 8)):
                for sy in range(scale):
                    base = (y * scale + sy) * stride + x * scale
                    for sx in range(scale):
                        out[base + sx] = 255
    return out
