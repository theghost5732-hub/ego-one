# Running the MicroPython face in Wokwi

Wokwi's MicroPython support runs `main.py` on a simulated ESP32 with real
`machine`, `network` and `framebuf` modules, so the face code needs no changes:
only the wiring has to match the firmware's pins (SDA 21, SCL 22, address 0x3C).

## Steps

1. Create a new project at <https://wokwi.com/projects/new> and pick
   **MicroPython on ESP32** (Wokwi's MicroPython tab, not the Arduino tab).
2. Replace `diagram.json` with the file in this folder. It wires a
   `board-esp32-devkit-c-v4` to a `wokwi-ssd1306` on GPIO21/22 with the same
   addresses the firmware uses.
3. Paste these files from the parent directory into the editor:
   `main.py`, `config.py`, `ego_face.py`, `ego_proto.py`, `ssd1306.py`.
4. Press play. The OLED shows the face, and the serial monitor prints
   `EGO One (MicroPython) ready. Try: app.set_expression('silly')`.
5. In the serial monitor, run `import ego; ego.set_expression("love")` (or any
   name from `ego_face.EXPRESSIONS`) to change the face without reflashing.

## What the simulator cannot do

- No Wi-Fi `socket` traffic in the free simulator, so the UDP command channel
  stays idle there. The face, the animation, the REPL tuning and the SSD1306
  driver all run.
- The OLED in Wokwi is the SSD1306 model, same controller as the real panel, so
  what you see is what the panel draws.

## Verified where

The engine itself is verified on CPython: `python3 -m unittest discover -s tests`
and `python3 tools/simulate.py --outdir frames` produce PNGs of the same frames.
The Wokwi project is prepared but was not run here: the simulator needs a browser
session and an account, which the build that produced this folder did not use.
