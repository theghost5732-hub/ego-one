#!/usr/bin/env python3
"""Turn the preview generator's PBM frames into the PNGs under preview/.

    ./tools/preview/preview dump preview/raw
    python3 tools/preview/render_png.py preview/raw preview

Every PNG here comes from a PBM the host build of src/ego_faces.cpp wrote,
so the images are the firmware's own pixels.
"""
import sys
from pathlib import Path

from PIL import Image, ImageOps

SCALE = 6


def load(pbm_path: Path) -> Image.Image:
    """PBM P4 stores lit pixels as 1; the OLED shows them white on black, so
    invert here instead of storing inverted bits in the file."""
    img = Image.open(pbm_path).convert("L")
    return ImageOps.invert(img).point(lambda v: 255 if v > 127 else 0).convert("1")


def save_scaled(img: Image.Image, out: Path, scale: int) -> None:
    out.parent.mkdir(parents=True, exist_ok=True)
    big = img.resize((img.width * scale, img.height * scale), Image.NEAREST)
    big.save(out)


def strip(frames, scale=2, gap=2, bg=40) -> Image.Image:
    if not frames:
        raise SystemExit("no frames for strip")
    w = sum(f.width for f in frames) * scale + gap * (len(frames) - 1)
    h = frames[0].height * scale
    sheet = Image.new("L", (w, h), bg)
    x = 0
    for f in frames:
        sheet.paste(f.resize((f.width * scale, f.height * scale), Image.NEAREST), (x, 0))
        x += f.width * scale + gap
    return sheet


def main() -> None:
    raw = Path(sys.argv[1] if len(sys.argv) > 1 else "preview/raw")
    out = Path(sys.argv[2] if len(sys.argv) > 2 else "preview")

    exp_dir = out / "expressions"
    exp_dir.mkdir(parents=True, exist_ok=True)
    for pbm in sorted((raw / "expressions").glob("*.pbm")):
        img = load(pbm)
        img.save(exp_dir / (pbm.stem + ".png"))
        save_scaled(img, exp_dir / (pbm.stem + "_x%d.png" % SCALE), SCALE)

    state_dir = out / "states"
    state_dir.mkdir(parents=True, exist_ok=True)
    for pbm in sorted((raw / "states").glob("*.pbm")):
        img = load(pbm)
        img.save(state_dir / (pbm.stem + ".png"))
        save_scaled(img, state_dir / (pbm.stem + "_x%d.png" % SCALE), SCALE)

    anim_dir = out / "anim"
    anim_dir.mkdir(parents=True, exist_ok=True)
    for scenario in ("blink", "doubleblink", "saccade", "transition", "wink", "idle", "speech"):
        frames = [load(p) for p in sorted((raw / "anim").glob(scenario + "_*.pbm"))]
        if frames:
            strip(frames).save(anim_dir / (scenario + "_strip.png"))

    print("expressions:", len(list(exp_dir.glob("*.png"))))
    print("states:", len(list(state_dir.glob("*.png"))))
    print("anim strips:", len(list(anim_dir.glob("*.png"))))


if __name__ == "__main__":
    main()
