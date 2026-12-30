"""Run the MicroPython face engine on CPython and write PNG proof frames.

    python3 tools/simulate.py --outdir /tmp/ego-sim

Every frame is produced by the same ego_face.py the board runs; the only
difference is that the framebuffer comes from the CPU shim instead of `framebuf`.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import ego_face  # noqa: E402
import png  # noqa: E402


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--outdir", default="frames")
    parser.add_argument("--scale", type=int, default=2)
    parser.add_argument("--state", default="IDLE")
    parser.add_argument("--seconds", type=float, default=3.0)
    parser.add_argument("--fps", type=int, default=10)
    args = parser.parse_args()

    os.makedirs(args.outdir, exist_ok=True)
    fb = ego_face.new_framebuffer()
    face = ego_face.Face(seed=7)
    face.set_state(args.state)

    # One PNG per preset, as a sheet-like series of stills.
    written = 0
    for preset in ego_face.EXPRESSIONS:
        ego_face.render_preset(fb, preset[0])
        gray = png.framebuffer_to_gray(fb.buffer, ego_face.WIDTH, ego_face.HEIGHT, args.scale)
        path = os.path.join(args.outdir, "preset_%s.png" % preset[0])
        png.write_gray(path, ego_face.WIDTH * args.scale, ego_face.HEIGHT * args.scale, gray)
        written += 1

    # An animation sequence for one state: the same code path the board runs.
    step = 1000 // args.fps
    frames = int(args.seconds * args.fps)
    lit_total = 0
    for i in range(frames):
        face.render_at(fb, i * step)
        lit_total += sum(bin(b).count("1") for b in fb.buffer)
        if i % max(1, frames // 6) == 0 or i == frames - 1:
            gray = png.framebuffer_to_gray(fb.buffer, ego_face.WIDTH, ego_face.HEIGHT, args.scale)
            path = os.path.join(args.outdir, "anim_%03d.png" % i)
            png.write_gray(path, ego_face.WIDTH * args.scale, ego_face.HEIGHT * args.scale, gray)
            written += 1

    print("wrote %d PNGs to %s" % (written, args.outdir))
    print("state=%s frames=%d mean lit pixels=%d" % (args.state, frames, lit_total // max(1, frames)))


if __name__ == "__main__":
    main()
