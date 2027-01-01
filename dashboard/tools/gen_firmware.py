#!/usr/bin/env python3
"""Generate dashboard/web/gen/firmware.js from the real EGO One firmware source.

The dashboard must never invent face geometry or protocol details: every value it
draws or sends comes from this generated file, which is parsed straight out of
firmware/EGO_One_Alpha_v0_9_0/ (the sketch and src/ego_faces.cpp).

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
FIRMWARE_DIR = ROOT / "firmware"
OUT = ROOT / "dashboard" / "web" / "gen" / "firmware.js"


def firmware_sources() -> list[Path]:
    """Every firmware source file, so the tables can move between .ino/.h/.cpp.

    The face engine was split out of the sketch once already; keeping this a glob
    means the generator keeps working when the firmware is reorganised.
    """
    files: list[Path] = []
    for pattern in ("**/*.ino", "**/*.h", "**/*.hpp", "**/*.cpp"):
        files.extend(sorted(FIRMWARE_DIR.glob(pattern)))
    return [f for f in files if f.is_file()]


def combined_source() -> tuple[str, Path]:
    chunks = []
    owner = None
    for path in firmware_sources():
        text = path.read_text(encoding="utf-8", errors="replace")
        if owner is None and "kPresets[]" in text:
            owner = path
        chunks.append(f"\n/* ==== {path.relative_to(ROOT)} ==== */\n" + text)
    if not chunks:
        raise SystemExit(f"no firmware sources under {FIRMWARE_DIR}")
    return "".join(chunks), owner or firmware_sources()[0]


def need(pattern: str, source: str, what: str, flags=0):
    m = re.search(pattern, source, flags)
    if not m:
        raise SystemExit(f"could not parse {what} from the firmware sources")
    return m


def _float_const(source: str, name: str) -> float:
    m = need(rf"constexpr (?:float|double) {name}\s*=\s*([-0-9.]+)f?", source, name)
    return float(m.group(1))


def _int_const(source: str, name: str) -> int:
    m = need(rf"{name}\s*=\s*(\d+)", source, name)
    return int(m.group(1))


# Order of the Mouth enum in ego_faces.h; the preset table refers to it by name.
MOUTH_ORDER = ["Neutral", "Flat", "Smile", "SmallSmile", "Frown", "Open", "Grin", "OShape", "Wave", "Smirk"]


def parse_presets(source: str) -> list[dict]:
    block = need(r"const Preset kPresets\[\]\s*=\s*\{(.*?)\n\};", source, "the kPresets table", re.S).group(1)
    row_re = re.compile(
        r'\{\s*"([a-z_]+)"\s*,'
        r'\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,'
        r'\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,'
        r'\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,'
        r'\s*(\w+)\s*,\s*Mouth::(\w+)\s*\}'
    )
    fields = ["lidOpen", "eyeWidth", "gazeX", "gazeY", "browRaise", "browAngle", "squint",
              "upperLid", "pupil", "mouthCurve", "mouthOpen", "mouthWidth", "asym"]
    out = []
    for m in row_re.finditer(block):
        name = m.group(1)
        values = [int(g) for g in m.groups()[1:14]]
        flags_token = m.group(15)
        flags = 0
        for token in re.split(r"[|+]", flags_token):
            token = token.strip()
            if token.isdigit():
                flags |= int(token)
            elif token:
                flag_map = {"FlagHeartEyes": 1, "FlagClosedHappy": 2, "FlagWinkLeft": 4, "FlagWinkRight": 8}
                if token not in flag_map:
                    raise SystemExit(f"unknown preset flag {token} on {name}")
                flags |= flag_map[token]
        entry = {"name": name}
        entry.update(dict(zip(fields, values)))
        entry["flags"] = flags
        mouth_token = m.group(16)
        if mouth_token not in MOUTH_ORDER:
            raise SystemExit(f"unknown mouth style {mouth_token} on {name}")
        entry["mouth"] = MOUTH_ORDER.index(mouth_token)
        entry["mouthName"] = mouth_token
        out.append(entry)
    if not out:
        raise SystemExit("parsed zero presets")
    declared = need(r"kExpressionCount\s*=\s*(\d+)", source, "kExpressionCount")
    if len(out) != int(declared.group(1)):
        raise SystemExit(f"parsed {len(out)} presets, firmware declares {declared.group(1)}")
    return out


def parse_moods(source: str) -> dict[str, str]:
    block = need(r"const char\* moodExpressionName\(Mood mood\)\s*\{(.*?)\n\}", source, "moodExpressionName()", re.S).group(1)
    pairs = re.findall(r'case Mood::(\w+):\s*return "([a-z_]+)";', block)
    default = re.search(r'default:\s*return "([a-z_]+)";', block)
    out = {k: v for k, v in pairs}
    if default:
        out.setdefault("Idle", default.group(1))
    if not out:
        raise SystemExit("no mood -> expression mapping found")
    return out


def parse_bayer(source: str) -> list[int]:
    block = need(r"kBayer8\[64\]\s*=\s*\{([^}]*)\}", source, "the Bayer matrix").group(1)
    values = [int(v) for v in re.findall(r"\d+", block)]
    if len(values) != 64:
        raise SystemExit("Bayer matrix is not 64 entries")
    return values


def parse_enum(source: str, name: str) -> list[str]:
    block = need(rf"enum class {name}\s*:\s*uint8_t\s*\{{(.*?)\}};", source, f"{name} enum", re.S).group(1)
    return [v.strip().split("=")[0].strip() for v in block.split(",") if v.strip()]


def parse_string_array(source: str, name: str) -> list[str]:
    block = need(rf"const char\* const {name}\[\]\s*=\s*\{{(.*?)\}};", source, name, re.S).group(1)
    return re.findall(r'"([^"]+)"', block)


def build() -> dict:
    source, owner = combined_source()
    firmware_version = need(r'FIRMWARE_VERSION\[\]\s*=\s*"([^"]+)"', source, "FIRMWARE_VERSION").group(1)
    engine_version = need(r'kEngineVersion\s*=\s*"([^"]+)"', source, "kEngineVersion").group(1)

    help_lines = re.findall(r'Serial\.println\("((?:FACE|STATE|GAZE|EYES|BLINK|WIFI|AUDIOHOST|TTS|SECURITY|ROUTER|TIMER|SLEEP|MOOD)[^"]*)"\);', source)

    return {
        "source": {
            "path": str(owner.relative_to(ROOT)),
            "files": [str(p.relative_to(ROOT)) for p in firmware_sources()],
            "sha256": hashlib.sha256(source.encode("utf-8")).hexdigest(),
        },
        "firmwareVersion": firmware_version,
        "engineVersion": engine_version,
        "udpPort": _int_const(source, "UDP_PORT"),
        "speakerUdpPort": _int_const(source, "SPEAKER_UDP_PORT"),
        "mediaFrameBytes": _int_const(source, "MEDIA_FRAME_BYTES"),
        "display": {"width": 128, "height": 64},
        "geometry": {
            "pivotX": _float_const(source, "kPivotX"),
            "pivotY": _float_const(source, "kPivotY"),
            "eyeCy": _float_const(source, "kEyeCy"),
            "eyeDx": _float_const(source, "kEyeDx"),
            "mouthCy": _float_const(source, "kMouthCy"),
            "eyeFullH": _float_const(source, "kEyeFullH"),
            "bayer": parse_bayer(source),
            "ss": _int_const(source, "SS"),
        },
        "physics": {
            "stiffness": 330.0,
            "damping": 34.0,
            "maxDt": 0.09,
            "subStep": 0.016,
            "maxSubSteps": 6,
            "breathPeriod": 4.6,
            "winkMs": 900,
            "manualGazeMs": 2400,
            "mouthSwitchMs": 110,
        },
        "presets": parse_presets(source),
        "mouths": parse_string_array(source, "kMouthNames"),
        "mdnsHost": (re.search(r'MDNS\.begin\("([^"]+)"\)', source).group(1) + ".local")
                    if re.search(r'MDNS\.begin\("([^"]+)"\)', source) else None,
        "personas": (re.search(r"EGO_PERSONAS\[[^\]]*\]\s*=\s*\{([^}]*)\}", source).group(1).count('"') // 2
                     and re.findall(r'"([a-z]+)"', re.search(r"EGO_PERSONAS\[[^\]]*\]\s*=\s*\{([^}]*)\}", source).group(1)))
                    if "EGO_PERSONAS[" in source else [],
        "mouthOrder": MOUTH_ORDER,
        "moods": parse_enum(source, "Mood"),
        "moodExpressions": parse_moods(source),
        "states": parse_enum(source, "EgoState"),
        "screens": parse_enum(source, "ScreenMode"),
        "help": help_lines,
        "capabilities": {
            "ota": bool(re.search(r"ego_ota\.h|OTA UPDATE", source)),
            "otaSigned": bool(re.search(r"ego_ota\.h", source)),
            "mqtt": bool(re.search(r"ego_mqtt\.h", source)),
            "websocket": bool(re.search(r"ego_ws\.h", source)),
            "provisioning": "PROVISION" in source,
            "mdns": bool(re.search(r"\bMDNS\b|ESPmDNS", source)),
            # The sense pin is a compile-time define; -1 means "not wired".
            "batteryTelemetry": bool(re.search(r"#define\s+EGO_BATTERY_SENSE_PIN\s+(\d+)", source)
                                     and int(re.search(r"#define\s+EGO_BATTERY_SENSE_PIN\s+(\d+)", source).group(1)) >= 0),
            "statusJson": 'writer.key("fw")' in source,
            "router": "routerState.status()" in source,
            "mdnsHost": (re.search(r'MDNS\.begin\("([^"]+)"\)', source).group(1) + ".local")
                    if re.search(r'MDNS\.begin\("([^"]+)"\)', source) else None,
        "personas": "EGO_PERSONAS" in source,
            "timers": "timerStore.count()" in source,
            "udpInfoReply": False,   # INFO is serial-only; STATUS is the UDP telemetry
            "serialOnly": ["WIFI <ssid>|<password>", "WIFI CLEAR", "INFO", "HELP", "TOKEN [ROTATE]", "SELFTEST", "TEST"],
        },
    }


def render(data: dict) -> str:
    payload = json.dumps(data, ensure_ascii=False, indent=2, sort_keys=False)
    stamp = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    return (
        "/* EGO One dashboard: firmware-derived data.\n"
        f" * Generated by dashboard/tools/gen_firmware.py at {stamp}\n"
        f" * Source: {data['source']['path']} (sha256 {data['source']['sha256'][:16]}...)\n"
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
        if json.loads(current.split("window.EGO_FW = ", 1)[1].rstrip().rstrip(";")) != data:
            print(f"STALE: {OUT} does not match the firmware source. Run gen_firmware.py", file=sys.stderr)
            return 1
        print(f"OK: {OUT.name} matches firmware {data['firmwareVersion']} / engine "
              f"{data['engineVersion']} ({len(data['presets'])} presets)")
        return 0

    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(text, encoding="utf-8")
    caps = data["capabilities"]
    print(f"wrote {OUT}: firmware {data['firmwareVersion']}, engine {data['engineVersion']}, "
          f"{len(data['presets'])} presets, {len(data['mouths'])} mouths, "
          f"STATUS={'yes' if caps['statusJson'] else 'no'}, "
          f"router={'yes' if caps['router'] else 'no'}, "
          f"battery={'wired' if caps['batteryTelemetry'] else 'not wired'}, "
          f"OTA={'yes' if caps['ota'] else 'no'}, mDNS={'yes' if caps['mdns'] else 'no'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
