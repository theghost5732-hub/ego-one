"""OBD-II data for the bridge.

The robot does the talking to the car; this module does the three things a
screen and a log need:

  * the PID and DTC tables, read out of the firmware source instead of copied,
    so the bridge can never describe a PID the firmware does not read;
  * decoding of the device's ``OBD STATUS`` JSON into values with units, ages
    and range flags;
  * a rolling JSONL record of what the car was doing.

Nothing here opens a port or a serial line: the bridge passes the decoded
snapshot to the dashboard, and the tests pass it dictionaries.
"""

from __future__ import annotations

import json
import re
import time
from pathlib import Path

FIRMWARE_SOURCE = (
    Path(__file__).resolve().parents[2]
    / "firmware"
    / "EGO_One_Alpha_v0_9_0"
    / "ego_obd.cpp"
)

# {0x0C, "rpm", "rpm", 2, 600.0f, 4000.0f},
_PID_RE = re.compile(
    r'\{\s*0x([0-9A-Fa-f]{2})\s*,\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*(\d)\s*,\s*'
    r'(-?\d+(?:\.\d+)?)f?\s*,\s*(-?\d+(?:\.\d+)?)f?\s*\}'
)
# {"P0300", "random or multiple cylinder misfire"},
_DTC_RE = re.compile(r'\{\s*"([PCBU][0-9A-F]{4})"\s*,\s*"([^"]+)"\s*\}')

STALE_AFTER_S = 10.0


class Tables:
    def __init__(self, pids: dict, dtcs: dict, source: str):
        self.pids = pids      # name -> {pid, unit, bytes, low, high}
        self.dtcs = dtcs      # code -> text
        self.source = source

    def __len__(self):
        return len(self.pids)


def load_tables(path: Path | str | None = None) -> Tables:
    """Reads the PID and DTC tables out of the firmware, not a copy of them."""
    source = Path(path) if path else FIRMWARE_SOURCE
    text = source.read_text(encoding="utf-8")
    pids = {}
    for match in _PID_RE.finditer(text):
        pid = int(match.group(1), 16)
        name = match.group(2)
        pids[name] = {
            "pid": pid,
            "unit": match.group(3),
            "bytes": int(match.group(4)),
            "low": float(match.group(5)),
            "high": float(match.group(6)),
        }
    dtcs = {m.group(1): m.group(2) for m in _DTC_RE.finditer(text)}
    return Tables(pids, dtcs, str(source))


def describe(code: str, tables: Tables) -> str:
    return tables.dtcs.get(code, "no description in the bridge table")


class ObdState:
    """The last thing the car said, with the age of every value."""

    def __init__(self, tables: Tables, keep: int = 240):
        self.tables = tables
        self.keep = keep
        self.values = {}          # name -> {"value": float, "at": float, "unit": str}
        self.mil = None
        self.dtc_count = None
        self.dtcs = []            # [{"code","text","at"}]
        self.state = "off"
        self.streaming = False
        self.timeouts = 0
        self.answers = 0
        self.updated_at = 0.0
        self.history = []         # rolling [(t, {name: value})]

    # ------------------------------------------------------------- ingest
    def ingest_status(self, payload: dict, now: float | None = None) -> bool:
        """Takes the device's OBD STATUS JSON. False when it is not one."""
        if not isinstance(payload, dict):
            return False
        if "pids" not in payload and "state" not in payload:
            return False
        now = time.time() if now is None else now
        self.state = str(payload.get("state") or "unknown")
        self.streaming = bool(payload.get("streaming"))
        try:
            self.timeouts = int(payload.get("timeouts") or 0)
            self.answers = int(payload.get("answers") or 0)
        except (TypeError, ValueError):
            pass
        if payload.get("mil") is not None:
            self.mil = bool(payload.get("mil"))
        if payload.get("dtcs") is not None:
            try:
                self.dtc_count = int(payload.get("dtcs"))
            except (TypeError, ValueError):
                pass
        pids = payload.get("pids")
        if isinstance(pids, list):
            for item in pids:
                if not isinstance(item, dict):
                    continue
                name = item.get("p")
                if name not in self.tables.pids:
                    continue    # a PID the firmware no longer reads
                try:
                    value = float(item.get("v")) / 10.0
                except (TypeError, ValueError):
                    continue
                self.values[name] = {
                    "value": value,
                    "at": now - float(item.get("age_s") or 0),
                    "unit": item.get("u") or self.tables.pids[name]["unit"],
                }
            if pids:
                self.history.append(
                    (now, {k: v["value"] for k, v in self.values.items()})
                )
                if len(self.history) > self.keep:
                    del self.history[: len(self.history) - self.keep]
        self.updated_at = now
        return True

    def ingest_dtcs(self, codes, now: float | None = None) -> list:
        """Adds codes from a DTC read, without duplicating the ones already known."""
        now = time.time() if now is None else now
        added = []
        known = {entry["code"] for entry in self.dtcs}
        for code in codes or []:
            code = str(code).strip().upper()
            if not code or code in known:
                continue
            entry = {"code": code, "text": describe(code, self.tables), "at": now}
            self.dtcs.append(entry)
            known.add(code)
            added.append(entry)
        return added

    def clear_dtcs(self):
        self.dtcs = []
        self.dtc_count = 0
        self.mil = False

    # ----------------------------------------------------------- snapshot
    def snapshot(self, now: float | None = None) -> dict:
        now = time.time() if now is None else now
        readings = []
        alerts = []
        for name, spec in self.tables.pids.items():
            entry = self.values.get(name)
            if entry is None:
                continue
            age = max(0.0, now - entry["at"])
            out_of_range = not (spec["low"] <= entry["value"] <= spec["high"])
            item = {
                "name": name,
                "unit": entry["unit"],
                "value": round(entry["value"], 2),
                "age_s": round(age, 1),
                "stale": age > STALE_AFTER_S,
                "low": spec["low"],
                "high": spec["high"],
                "alert": out_of_range,
            }
            readings.append(item)
            if out_of_range and not item["stale"]:
                alerts.append(
                    {
                        "name": name,
                        "value": item["value"],
                        "unit": item["unit"],
                        "low": spec["low"],
                        "high": spec["high"],
                        "text": f"{name.replace('_', ' ')} reads {item['value']} "
                        f"{item['unit']}, outside {spec['low']}-{spec['high']}",
                    }
                )
        readings.sort(key=lambda r: r["name"])
        return {
            "state": self.state,
            "streaming": self.streaming,
            "answers": self.answers,
            "timeouts": self.timeouts,
            "mil": self.mil,
            "dtc_count": self.dtc_count,
            "readings": readings,
            "alerts": alerts,
            "dtcs": list(self.dtcs),
            "updated_age_s": round(max(0.0, now - self.updated_at), 1)
            if self.updated_at
            else None,
            "pid_count": len(self.tables.pids),
            "dtc_table_size": len(self.tables.dtcs),
        }


class ObdLog:
    """Append-only JSONL of the snapshots, so a drive can be read back later."""

    def __init__(self, path: Path | str | None = None, keep_lines: int = 20000):
        self.path = Path(path) if path else None
        self.keep_lines = keep_lines
        self.lines = []

    def record(self, snapshot: dict, now: float | None = None) -> dict:
        entry = {
            "t": round(time.time() if now is None else now, 3),
            "state": snapshot.get("state"),
            "mil": snapshot.get("mil"),
            "dtcs": [d["code"] for d in snapshot.get("dtcs") or []],
            "values": {r["name"]: r["value"] for r in snapshot.get("readings") or []},
            "alerts": [a["name"] for a in snapshot.get("alerts") or []],
        }
        self.lines.append(entry)
        if len(self.lines) > self.keep_lines:
            del self.lines[: len(self.lines) - self.keep_lines]
        if self.path is not None:
            try:
                with self.path.open("a", encoding="utf-8") as handle:
                    handle.write(json.dumps(entry, ensure_ascii=False) + "\n")
            except OSError:
                pass
        return entry

    def tail(self, count: int = 200) -> list:
        if count <= 0:
            return []
        return self.lines[-count:]
