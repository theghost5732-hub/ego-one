"""EGO One face, MicroPython edition: SSD1306 + UDP commands + REPL tuning.

Copy this folder to the board (main.py, config.py, ego_face.py, ego_proto.py,
ssd1306.py) and reset. The face starts on the same pins the Arduino firmware uses
(SDA 21, SCL 22) and listens on UDP 4210 with the same command grammar.

Nothing here needs a compile step: change `config.py`, or from the REPL:

    >>> import ego; ego.set_expression("silly")
    >>> ego.set_intensity(50)
    >>> ego.set_state("THINKING")
    >>> ego.info()
"""

import sys
import time

try:
    import machine
except ImportError:  # CPython: hardware modules are absent, the engine still imports
    machine = None

import config
import ego_face
import ego_proto
import ssd1306


class EgoApp:
    def __init__(self, display=None, face=None):
        self.display = display
        self.fb = ego_face.new_framebuffer()
        self.face = face or ego_face.Face(seed=int(time.ticks_ms()) if hasattr(time, "ticks_ms") else 12345)
        self.binding = ego_proto.HostBinding()
        self.socket = None
        self.running = False
        self.frames = 0
        self.apply_config()

    # --- configuration -------------------------------------------------
    def apply_config(self):
        if self.face.set_expression_by_name(config.EXPRESSION):
            self.face.current = dict(self.face.target)
        self.face.set_intensity(config.INTENSITY)
        self.face.set_state(config.STATE)

    def set_expression(self, name):
        if not self.face.set_expression_by_name(name):
            print("unknown expression:", name)
            return False
        print("expression ->", name)
        return True

    def set_intensity(self, value):
        self.face.set_intensity(int(value))
        print("intensity ->", self.face.intensity)

    def set_state(self, state):
        if state not in ego_proto.STATES:
            print("unknown state:", state)
            return False
        self.face.set_state(state)
        print("state ->", state)
        return True

    def info(self):
        print("state=%s expression=%s intensity=%d frames=%d paired=%s token=%s" % (
            self.face.state, ego_face.EXPRESSIONS[self.face.expression][0],
            self.face.intensity, self.frames, self.binding.paired,
            "yes" if self.binding.token else "no"))

    # --- network -------------------------------------------------------
    def start_network(self):
        if machine is None or not config.WIFI_SSID:
            return False
        import network
        station = network.WLAN(network.STA_IF)
        station.active(True)
        if not station.isconnected():
            station.connect(config.WIFI_SSID, config.WIFI_PASSWORD)
            for _ in range(100):
                if station.isconnected():
                    break
                time.sleep_ms(100)
        if not station.isconnected():
            print("wifi: not connected")
            return False
        import socket
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.socket.bind(("0.0.0.0", config.UDP_PORT))
        self.socket.setblocking(False)
        print("wifi: %s, udp %d" % (station.ifconfig()[0], config.UDP_PORT))
        return True

    def handle_udp(self):
        if not self.socket:
            return
        try:
            data, source = self.socket.recvfrom(128)
        except OSError:
            return
        text = data.decode().strip()
        allowed, result = self.binding.authorize(source[0], text)
        if not allowed:
            print("[NET] dropped (%s): %s" % (result, text[:40]))
            return
        reply = self.dispatch(result)
        if reply:
            self.socket.sendto(reply.encode(), source)

    def dispatch(self, cmd):
        """Apply one parsed command. Returns a reply string or None."""
        kind = cmd["cmd"]
        if kind == "FACE":
            self.set_expression(cmd["name"])
        elif kind == "EMOTION":
            self.set_expression(cmd["name"])
            self.set_intensity(cmd["intensity"])
        elif kind == "INTENSITY":
            self.set_intensity(cmd["value"])
        elif kind == "GAZE":
            self.face.set_gaze(cmd["x"], cmd["y"])
        elif kind == "LEVEL":
            self.face.set_level(cmd["value"])
        elif kind == "STATE":
            self.set_state(cmd["name"])
        elif kind == "AUDIOHOST":
            error = self.binding.claim(cmd["ip"], cmd["port"], cmd.get("token", ""))
            if error:
                print(error)
            else:
                print("paired with %s:%d" % (cmd["ip"], cmd["port"]))
        elif kind == "AUDIOHOST_RELEASE":
            self.binding.release()
            print("pairing released")
        elif kind == "PING":
            return ego_proto.pong("0.0.0.0", sec=False)
        elif kind == "INFO":
            self.info()
        elif kind == "HELP":
            print("FACE <name> | EMOTION <name> [0-100] | INTENSITY <0-100> | "
                  "GAZE <x> <y> | LEVEL <0-100> | STATE <NAME> | SCREEN <NAME> | PING | INFO")
        else:
            # Audio and the security monitor are firmware features this port does
            # not implement; say so instead of pretending.
            print("not supported in the MicroPython port:", kind)
        return None

    # --- loop ----------------------------------------------------------
    def step(self, now_ms):
        self.face.render_at(self.fb, now_ms)
        if self.display is not None:
            self.display.buffer[:] = self.fb.buffer if hasattr(self.fb, "buffer") else bytes(self.fb.pages)
            self.display.show()
        self.frames += 1

    def run(self, seconds=None):
        self.running = True
        started = time.ticks_ms() if hasattr(time, "ticks_ms") else int(time.time() * 1000)
        period = max(5, 1000 // max(1, config.FPS))
        while self.running:
            now = (time.ticks_ms() if hasattr(time, "ticks_ms") else int(time.time() * 1000)) - started
            self.step(now)
            self.handle_udp()
            if seconds is not None and now >= seconds * 1000:
                break
            time.sleep_ms(period)


def boot():
    i2c = machine.I2C(config.I2C_ID, scl=machine.Pin(config.SCL_PIN), sda=machine.Pin(config.SDA_PIN),
                      freq=config.I2C_FREQ)
    display = ssd1306.SSD1306(i2c, config.OLED_ADDR)
    app = EgoApp(display=display)
    app.start_network()
    print("EGO One (MicroPython) ready. Try: app.set_expression('silly')")
    app.run()


if __name__ == "__main__":
    boot()
