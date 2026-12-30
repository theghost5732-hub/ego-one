"""REPL-tunable settings for the MicroPython face. Edit here, or change at the REPL:

    >>> import config; config.EXPRESSION = "silly"; ego.apply_config()
"""

EXPRESSION = "calm"
STATE = "IDLE"
INTENSITY = 100
FPS = 20
# SSD1306 on the same pins the firmware uses: SDA 21, SCL 22.
I2C_ID = 0
SDA_PIN = 21
SCL_PIN = 22
I2C_FREQ = 400000
OLED_ADDR = 0x3C
# UDP command port, matching the firmware.
UDP_PORT = 4210
# 0.0.0.0 means "no Wi-Fi configured yet"; main.py stays face-only without it.
WIFI_SSID = ""
WIFI_PASSWORD = ""
TOKEN = ""
