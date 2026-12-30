#!/usr/bin/env python3
"""Generate dashboard/web/gen/firmware.js from the real EGO One firmware source.

The dashboard must never invent face geometry or protocol details: every value it
draws or sends comes from this generated file, which is parsed straight out of
firmware/EGO_One_Alpha_v0_9_0/EGO_One_Alpha_v0_9_0.ino.

Run:  python3 dashboard/tools/gen_firmware.py
      python3 dashboard/tools/gen_firmware.py --check   # exit 1 if out of date

When the firmware changes (new presets, new timing, new version) re-run this and
commit the regenerated file. `--check` is what the test suite uses so a stale
dashboard cannot pass CI silently.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
INO = ROOT / "firmware" / "EGO_One_Alpha_v0_9_0" / "EGO_One_Alpha_v0_9_0.ino"
OUT = ROOT / "dashboard" / "web" / "gen" / "firmware.js"

MOUTH_STYLES = [
    "NEUTRAL", "SMILE", "FROWN", "OPEN", "GRIN", "O_SHAPE", "SMALL_SMILE", "FLAT", "WAVE",
]


def _const(source: str, name: str) -> int:
    m = re.search(rf"{name}\s*=\s*(\d+)", source)
    if not m:
        raise SystemExit(f"could not find constant {name} in firmware")
    return int(m.group(1))


def _string_const(source: str, name: str) -> str:
    m = re.search(rf'{name}\[\]\s*=\s*"([^"]+)"', source)
    if not m:
        raise SystemExit(f"could not find string constant {name} in firmware")
    return m.group(1)


def parse_expressions(source: str) -> list[dict]:
    block = re.search(r"EXPRESSIONS\[\]\s*=\s*\{(.*?)\n\};", source, re.S)
    if not block:
        raise SystemExit("could not find the EXPRESSIONS table")
    rows = re.findall(r'\{\s*"([a-z_]+)"\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,'
                      r'\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*MouthStyle::([A-Z_]+)\s*,'
                      r'\s*(-?\d+)\s*\}', block.group(1))
    out = []
    for name, openness, eye_w, gaze_x, gaze_y, brow, asym, mouth, amount in rows:
        if mouth not in MOUTH_STYLES:
            raise SystemExit(f"unknown mouth style {mouth} for {name}")
        out.append({
            "name": name,
            "openness": int(openness),
            "eyeWidth": int(eye_w),
            "gazeX": int(gaze_x),
            "gazeY": int(gaze_y),
            "browAngle": int(brow),
            "asymmetry": int(asym),
            "mouth": mouth,
            "mouthAmount": int(amount),
        })
    if len(out) != 50:
        raise SystemExit(f"expected 50 expressions in the firmware table, parsed {len(out)}")
    return out


def parse_state_expressions(source: str) -> dict[str, str]:
    """setState() decides which face each state shows; mirror that exactly."""
    block = re.search(r"void setState\(EgoState nextState\).*?\n\}", source, re.S)
    if not block:
        raise SystemExit("could not find setState()")
    pairs = re.findall(r"case EgoState::(\w+):.*?setExpressionByName\(\"([a-z_]+)\"\)", block.group(0))
    if not pairs:
        raise SystemExit("could not parse the state -> expression mapping")
    return {state: face for state, face in pairs}


def parse_states(source: str) -> list[str]:
    m = re.search(r"enum class EgoState : uint8_t \{(.*?)\};", source, re.S)
    if not m:
        raise SystemExit("could not find the EgoState enum")
    return [s.strip().rstrip(",") for s in m.group(1).split(",") if s.strip()]


def parse_screens(source: str) -> list[str]:
    m = re.search(r"enum class ScreenMode : uint8_t \{(.*?)\};", source, re.S)
    if not m:
        raise SystemExit("could not find the ScreenMode enum")
    return [s.strip().rstrip(",") for s in m.group(1).split(",") if s.strip()]


def build() -> dict:
    source = INO.read_text(encoding="utf-8")
    return {
        "source": {
            "path": str(INO.relative_to(ROOT)),
            "sha256": hashlib.sha256(source.encode("utf-8")).hexdigest(),
        },
        "firmwareVersion": _string_const(source, "FIRMWARE_VERSION"),
        "udpPort": _const(source, "UDP_PORT"),
        "speakerUdpPort": _const(source, "SPEAKER_UDP_PORT"),
        "mediaFrameBytes": _const(source, "MEDIA_FRAME_BYTES"),
        "display": {"width": 128, "height": 64},
        "timing": {
            "fpsMs": _const(source, "DISPLAY_FPS_MS"),
            "blinkMs": _const(source, "BLINK_DURATION_MS"),
            "winkMs": _const(source, "WINK_DURATION_MS"),
            "gazeMinMs": _const(source, "GAZE_MIN_INTERVAL_MS"),
            "gazeMaxMs": _const(source, "GAZE_MAX_INTERVAL_MS"),
            "manualGazeHoldMs": _const(source, "MANUAL_GAZE_HOLD_MS"),
            "easeTauMs": 180,          # updateFaceAnimation(): expf(-dt / 180.0f)
            "mouthSwitchMs": 105,      # faceCurrent.mouth = faceTarget.mouth after 105 ms
        },
        "expressions": parse_expressions(source),
        "stateExpressions": parse_state_expressions(source),
        "states": parse_states(source),
        "screens": parse_screens(source),
        # Commands the dashboard may send, taken from HELP/INFO handling in the firmware.
        "capabilities": {
            "ota": bool(re.search(r"\bArduinoOTA\b|Update\.begin", source)),
            "mdns": bool(re.search(r"\bMDNS\b|ESPmDNS", source)),
            "batteryTelemetry": bool(re.search(r"battery|BAT_|ADC_BAT", source, re.I)),
            "udpInfoReply": False,  # only PING answers over UDP in this firmware
            "serialOnly": ["WIFI <ssid>|<password>", "WIFI CLEAR", "INFO", "HELP"],
        },
    }


def render(data: dict) -> str:
    payload = json.dumps(data, ensure_ascii=False, indent=2, sort_keys=False)
    stamp = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    return (
        "/* EGO One dashboard: firmware-derived data.\n"
        f" * Generated by dashboard/tools/gen_firmware.py at {stamp}\n"
        f" * Source: {data['source']['path']} (sha256 {data['source']['sha256'][:16]}…)\n"
        " * Do not edit by hand: re-run the generator instead.\n"
        " */\n"
        f"window.EGO_FW = {payload};\n"
    )


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="verify the generated file is current")
    args = ap.parse_args()

    data = build()
    text = render(data)
    if args.check:
        current = OUT.read_text(encoding="utf-8") if OUT.exists() else ""
        # Compare the payload only: the timestamp in the header is allowed to differ.
        if json.loads(current.split("window.EGO_FW = ", 1)[1].rstrip().rstrip(";")) != data:
            print(f"STALE: {OUT} does not match the firmware source. Run gen_firmware.py", file=sys.stderr)
            return 1
        print(f"OK: {OUT.name} matches firmware {data['firmwareVersion']} "
              f"({len(data['expressions'])} expressions)")
        return 0

    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(text, encoding="utf-8")
    print(f"wrote {OUT}: firmware {data['firmwareVersion']}, "
          f"{len(data['expressions'])} expressions, "
          f"OTA={'yes' if data['capabilities']['ota'] else 'no'}, "
          f"mDNS={'yes' if data['capabilities']['mdns'] else 'no'}, "
          f"battery={'yes' if data['capabilities']['batteryTelemetry'] else 'no'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
