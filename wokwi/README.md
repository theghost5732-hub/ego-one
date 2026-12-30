# Run EGO One in the Wokwi simulator

This folder lets you run the v0.9.0 firmware in [Wokwi](https://wokwi.com) without a board. It simulates a classic ESP32 DevKit with the 128x64 SSD1306 OLED on the real pins from the firmware (I2C SDA = GPIO 21, SCL = GPIO 22, address 0x3C) and a pushbutton on GPIO 4 standing in for the touch sensor.

The firmware builds with PlatformIO using `espressif32@6.9.0` (Arduino-ESP32 core 2.0.17) and U8g2 2.36.18. That build was run for this folder and passes: 65% flash, 21% RAM. The Wokwi project itself has not been run by the author of this folder, so tell us if the diagram needs a fix.

The sketch now needs two more files next to it: `src/ego_faces.h` and `src/ego_faces.cpp` (the face engine). PlatformIO picks them up automatically through `src_dir`. The sketch includes them with a fallback, so a copy placed next to the sketch also works.

## Option A: Wokwi in VS Code (recommended)

1. Install VS Code, the PlatformIO IDE extension and the Wokwi for VS Code extension (it asks for a free Wokwi licence).
2. Open this `wokwi/` folder in VS Code.
3. Run `pio run` (PlatformIO: Build). This writes `.pio/build/esp32dev/firmware.bin` and `firmware.elf`, which `wokwi.toml` points to.
4. Press F1, run "Wokwi: Start Simulator".

## Option B: wokwi.com in the browser

1. Create a new ESP32 project on wokwi.com.
2. Replace `sketch.ino` with the contents of `firmware/EGO_One_Alpha_v0_9_0/EGO_One_Alpha_v0_9_0.ino`.
3. Add two files from `firmware/EGO_One_Alpha_v0_9_0/src/`: `ego_faces.h` and `ego_faces.cpp` (use the + button in the file explorer, keep the plain names, no folder).
4. Replace `diagram.json` with the one in this folder, and `libraries.txt` with the one in this folder (it adds U8g2).
5. Press Start.

The browser editor compiles with Wokwi's own ESP32 core, which may be newer than the 2.0.17 this firmware targets. If the build complains about the I2S driver calls, use the VS Code route above, which pins the core.

## Wiring used (all from the firmware source)

| Part | Pin |
|---|---|
| SSD1306 OLED SDA | GPIO 21 |
| SSD1306 OLED SCL | GPIO 22 |
| OLED VCC / GND | 3V3 / GND |
| Pushbutton (touch stand-in) | GPIO 4, other side to 3V3, plus a 10k pull-down to GND |

The pull-down is needed because the firmware sets GPIO 4 as a plain `INPUT` and treats HIGH as touched. A real TTP223 drives the pin itself.

## What you can do in the simulator

- See the face and its animation on the OLED: lids closing on a blink, saccades, breathing, and the anti-aliased edges the 1-bit rasterizer produces.
- Open the serial monitor (115200 baud) and type commands. `HELP` lists them. Useful ones: `FACE <name>`, `FACELIST`, `FACEINFO`, `EMOTION <name> [0-100]`, `INTENSITY <0-100>`, `STATE <name>`, `GAZE <x> <y>`, `EYES <open 0-100> <width 16-32>`, `SQUINT <0-100>`, `MOUTH <style> <open 0-100>`, `BLINK`, `BLINK2`, `WINK L`, `SCREEN <FACE/CLOCK/STATUS/MEDIA>`, `INFO`, `PING`.
- `FACEINFO` prints the live face parameters (lid, gaze, brows, mouth, blink), which is the quickest way to see that the animation layer is running.
- Click the pushbutton to test tap handling (short tap changes screen, double tap, long press). A long press tries to start the microphone and prints a "microphone unavailable" message in the serial monitor, because Wi-Fi is not connected and no host is paired.

## What Wokwi cannot simulate here

- **Touch sensor:** a pushbutton replaces the TTP223. Timing is similar, but it is not the real sensor.
- **Microphone (INMP441, I2S on GPIO 32/33/34):** not wired in this diagram. Mic streaming is not exercised.
- **Speaker (GPIO 25 internal DAC):** nothing is wired and Wokwi does not play it. The TTS/speaker path is not exercised.
- **Wi-Fi and the UDP channels (ports 4210 and 4211):** Wokwi gives the ESP32 a virtual Wi-Fi network called `Wokwi-GUEST` (open, no password), so `WIFI Wokwi-GUEST|` in the serial monitor can join it. Reaching the simulated device from your PC (host pairing, remote UDP commands, audio streaming) needs Wokwi's IoT gateway, which is bundled with the VS Code extension. Whether UDP on ports 4210/4211 can be forwarded to the simulation was not tested. Treat those paths as untested here and use the serial monitor instead.
- **Wi-Fi security monitor:** needs real radio frames, so it will not work.
- Real timing, power draw and display contrast on the actual OLED are not simulated.

The author has not confirmed the firmware on the physical board yet, so the simulator is a convenience check, not a substitute.
