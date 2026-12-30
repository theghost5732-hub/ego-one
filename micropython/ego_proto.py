"""EGO One wire protocol in MicroPython: command grammar, pairing, UDP packets.

Same grammar and the same auth rules as the firmware and the Rust/C ports. No
allocation tricks: it is meant to run at REPL speed on an ESP32 and in CPython.
"""

UDP_PORT = 4210
SPEAKER_UDP_PORT = 4211
FIRMWARE_VERSION = "0.9.0"
MAX_COMMAND_LEN = 127
MAX_TOKEN_LEN = 23

STATES = ("BOOTING", "IDLE", "LISTENING", "THINKING", "SPEAKING", "FOCUS", "MUSIC",
          "OFFLINE", "ERROR")
SCREENS = ("FACE", "CLOCK", "STATUS", "MEDIA")

MIC_MAGIC = b"EGA1"
SPEAKER_MAGIC = b"EGT1"
MIC_SAMPLES_PER_PACKET = 160
SPEAKER_SAMPLES_PER_PACKET = 320


class ProtoError(ValueError):
    pass


def _two_ints(text):
    parts = text.split(" ")
    if len(parts) != 2:
        return None
    try:
        x, y = int(parts[0]), int(parts[1])
    except ValueError:
        return None
    return (max(-8, min(8, x)), max(-6, min(6, y)))


def _is_ipv4(text):
    parts = text.split(".")
    if len(parts) != 4:
        return False
    for part in parts:
        if not part or len(part) > 3 or not part.isdigit():
            return False
        if int(part) > 255:
            return False
    return True


def parse_host_command(text):
    """Parse one host command into a dict: {"cmd": NAME, ...args}."""
    if not text:
        raise ProtoError("ERR empty command")
    if len(text) > MAX_COMMAND_LEN:
        raise ProtoError("ERR command too long")

    exact = {
        "AUDIOHOST RELEASE": "AUDIOHOST_RELEASE",
        "AUDIO START": "AUDIO_START",
        "AUDIO STOP": "AUDIO_STOP",
        "TTS START": "TTS_START",
        "TTS END": "TTS_END",
        "TTS ABORT": "TTS_ABORT",
        "SECURITY ON": "SECURITY_ON",
        "SECURITY OFF": "SECURITY_OFF",
        "SECURITY STATUS": "SECURITY_STATUS",
        "SECURITY RESET": "SECURITY_RESET",
        "PING": "PING",
        "INFO": "INFO",
        "HELP": "HELP",
    }
    if text in exact:
        return {"cmd": exact[text]}

    if text.startswith("FACE "):
        return {"cmd": "FACE", "name": text[5:]}
    if text.startswith("EMOTION "):
        parts = text[8:].split()
        if not parts:
            raise ProtoError("ERR unknown emotion")
        intensity = 100
        if len(parts) > 1:
            try:
                intensity = int(parts[1])
            except ValueError:
                raise ProtoError("ERR unknown emotion")
        return {"cmd": "EMOTION", "name": parts[0], "intensity": max(0, min(100, intensity))}
    if text.startswith("INTENSITY "):
        try:
            return {"cmd": "INTENSITY", "value": max(0, min(100, int(text[10:])))}
        except ValueError:
            raise ProtoError("ERR use INTENSITY <0-100>")
    if text.startswith("GAZE "):
        pair = _two_ints(text[5:])
        if pair is None:
            raise ProtoError("ERR use GAZE <x -8..8> <y -6..6>")
        return {"cmd": "GAZE", "x": pair[0], "y": pair[1]}
    if text.startswith("LEVEL "):
        try:
            return {"cmd": "LEVEL", "value": max(0, min(100, int(text[6:])))}
        except ValueError:
            raise ProtoError("ERR use LEVEL <0-100>")
    if text.startswith("STATE "):
        name = text[6:].strip()
        if name not in STATES:
            raise ProtoError("ERR unknown state")
        return {"cmd": "STATE", "name": name}
    if text.startswith("SCREEN "):
        name = text[7:].strip()
        if name not in SCREENS:
            raise ProtoError("ERR unknown screen")
        return {"cmd": "SCREEN", "name": name}
    if text.startswith("AUDIOHOST "):
        parts = text[10:].split()
        if len(parts) < 2 or not _is_ipv4(parts[0]):
            raise ProtoError("ERR use AUDIOHOST <IPv4> <port> [token]")
        try:
            port = int(parts[1])
        except ValueError:
            raise ProtoError("ERR use AUDIOHOST <IPv4> <port> [token]")
        if not 1 <= port <= 65535:
            raise ProtoError("ERR use AUDIOHOST <IPv4> <port> [token]")
        token = parts[2] if len(parts) > 2 else ""
        if len(token) > MAX_TOKEN_LEN:
            raise ProtoError("ERR use AUDIOHOST <IPv4> <port> [token]")
        return {"cmd": "AUDIOHOST", "ip": parts[0], "port": port, "token": token}
    if text.startswith("SECURITY THRESHOLD "):
        try:
            value = int(text[19:])
        except ValueError:
            raise ProtoError("ERR threshold range is 1..100")
        if not 1 <= value <= 100:
            raise ProtoError("ERR threshold range is 1..100")
        return {"cmd": "SECURITY_THRESHOLD", "value": value}
    raise ProtoError("ERR unknown command; send HELP")


def parse_serial_command(text):
    if text.startswith("WIFI "):
        rest = text[5:]
        if rest == "CLEAR":
            return {"cmd": "WIFI_CLEAR"}
        if "|" not in rest:
            raise ProtoError("ERR use WIFI <ssid>|<password> (password min 8 chars)")
        ssid, password = rest.split("|", 1)
        if not ssid or len(password) < 8:
            raise ProtoError("ERR use WIFI <ssid>|<password> (password min 8 chars)")
        return {"cmd": "WIFI", "ssid": ssid, "password": password}
    return parse_host_command(text)


def format_command(cmd):
    kind = cmd["cmd"]
    if kind == "FACE":
        return "FACE " + cmd["name"]
    if kind == "EMOTION":
        return "EMOTION %s %d" % (cmd["name"], cmd["intensity"])
    if kind == "INTENSITY":
        return "INTENSITY %d" % cmd["value"]
    if kind == "GAZE":
        return "GAZE %d %d" % (cmd["x"], cmd["y"])
    if kind == "LEVEL":
        return "LEVEL %d" % cmd["value"]
    if kind == "STATE":
        return "STATE " + cmd["name"]
    if kind == "SCREEN":
        return "SCREEN " + cmd["name"]
    if kind == "AUDIOHOST":
        base = "AUDIOHOST %s %d" % (cmd["ip"], cmd["port"])
        return base + (" " + cmd["token"] if cmd.get("token") else "")
    if kind == "SECURITY_THRESHOLD":
        return "SECURITY THRESHOLD %d" % cmd["value"]
    return kind.replace("_", " ")


class HostBinding:
    """Pairing state: the first AUDIOHOST claim binds an IP, optionally a token."""

    def __init__(self):
        self.paired = False
        self.ip = ""
        self.port = UDP_PORT
        self.token = ""

    def authorize(self, source_ip, text):
        """Return (True, command) or (False, reason)."""
        if self.paired and source_ip != self.ip and text != "PING":
            return (False, "unpaired sender")
        command = text
        if self.token:
            if text.startswith("AUTH "):
                rest = text[5:]
                if " " not in rest:
                    return (False, "bad token")
                token, command = rest.split(" ", 1)
                if token != self.token:
                    return (False, "bad token")
            elif text.startswith("AUDIOHOST ") or text == "PING":
                command = text
            else:
                return (False, "missing AUTH prefix")
        try:
            return (True, parse_host_command(command))
        except ProtoError as exc:
            return (False, str(exc))

    def claim(self, ip, port, token="", speaker_active=False):
        if speaker_active:
            return "ERR cannot re-pair during speaker playback"
        if self.token and token != self.token:
            return "ERR token mismatch"
        if not _is_ipv4(ip) or not 1 <= port <= 65535:
            return "ERR use AUDIOHOST <IPv4> <port> [token]"
        self.paired = True
        self.ip = ip
        self.port = port
        self.token = token or ""
        return None

    def release(self):
        self.paired = False
        self.ip = ""
        self.port = UDP_PORT
        self.token = ""


def mic_encode(sequence, samples):
    count = len(samples)
    out = bytearray(8 + count * 2)
    out[0:4] = MIC_MAGIC
    out[4] = sequence & 0xFF
    out[5] = (sequence >> 8) & 0xFF
    out[6] = count & 0xFF
    out[7] = (count >> 8) & 0xFF
    for i, sample in enumerate(samples):
        value = sample & 0xFFFF
        out[8 + i * 2] = value & 0xFF
        out[9 + i * 2] = (value >> 8) & 0xFF
    return bytes(out)


def mic_decode(data):
    if len(data) < 9:
        raise ProtoError("packet too short")
    if data[0:4] != MIC_MAGIC:
        raise ProtoError("bad magic")
    sequence = data[4] | (data[5] << 8)
    count = data[6] | (data[7] << 8)
    if count * 2 > len(data) - 8 or count > MIC_SAMPLES_PER_PACKET:
        raise ProtoError("length mismatch")
    samples = []
    for i in range(count):
        value = data[8 + i * 2] | (data[9 + i * 2] << 8)
        samples.append(value - 65536 if value >= 32768 else value)
    return sequence, samples


def speaker_encode(sequence, samples):
    count = len(samples)
    out = bytearray(8 + count)
    out[0:4] = SPEAKER_MAGIC
    out[4] = sequence & 0xFF
    out[5] = (sequence >> 8) & 0xFF
    out[6] = count & 0xFF
    out[7] = (count >> 8) & 0xFF
    out[8:] = bytes(samples)
    return bytes(out)


def speaker_decode(data):
    if len(data) < 9:
        raise ProtoError("packet too short")
    if data[0:4] != SPEAKER_MAGIC:
        raise ProtoError("bad magic")
    sequence = data[4] | (data[5] << 8)
    count = data[6] | (data[7] << 8)
    if count > len(data) - 8 or count > SPEAKER_SAMPLES_PER_PACKET:
        raise ProtoError("length mismatch")
    return sequence, data[8:8 + count]


def pong(ip, mic=False, spk=False, sec=False):
    return "PONG EGO_ONE %s %s MIC=%d SPK=%d SEC=%d" % (
        FIRMWARE_VERSION, ip, 1 if mic else 0, 1 if spk else 0, 1 if sec else 0)
