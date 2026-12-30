"""Measure the MicroPython port against the C++ engine, pixel by pixel.

    python3 tools/parity2.py --frames /tmp/cpp_frames [--limit N]

For every preset the C++ engine's frame is compared with the frame this port
draws at the same point in the animation (seed 1, 180 updates of 33 ms). The
number reported is differing *pixels* (bits), out of 8192, plus a frame-level
match count.
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import ego_face2  # noqa: E402


def bits_differing(a, b):
    return sum(bin(x ^ y).count("1") for x, y in zip(a, b))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--frames", default="/tmp/cpp_frames")
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()

    count = args.limit or len(ego_face2.PRESETS)
    exact = 0
    worst = (0, "")
    total_diff = 0
    rows = []
    for i in range(count):
        engine = ego_face2.Engine(0, 1)
        engine.set_expression(i)
        engine.set_intensity(100)
        t = 0
        for _ in range(180):
            t += 33
            engine.update(t)
        ours = engine.render(t)

        name = ego_face2.PRESETS[i][0]
        path = os.path.join(args.frames, "%02d_%s.xbm" % (i, name))
        with open(path, "rb") as handle:
            theirs = handle.read()
        diff = bits_differing(ours, theirs)
        total_diff += diff
        if diff == 0:
            exact += 1
        if diff > worst[0]:
            worst = (diff, name)
        rows.append((i, name, diff))

    print("presets compared: %d  pixel-identical frames: %d  differing frames: %d"
          % (count, exact, count - exact))
    print("total differing pixels: %d  mean per frame: %.2f of 8192"
          % (total_diff, total_diff / float(count)))
    print("worst preset: %s (%d pixels)" % (worst[1], worst[0]))
    for row in rows:
        if row[2]:
            print("  %02d %-15s %d pixels" % row)


if __name__ == "__main__":
    main()
