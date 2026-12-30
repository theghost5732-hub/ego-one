# Face previews

Every PNG here was produced by the firmware's own face engine:

1. `tools/preview/preview_main.cpp` includes `firmware/EGO_One_Alpha_v0_9_0/src/ego_faces.cpp`, the same file the ESP32 build compiles.
2. It drives the engine (expression, mood, speech level, gaze, blinks) and writes each frame as a PBM at 128x64.
3. `tools/preview/render_png.py` turns those into the PNGs in this folder, at 1x and at 6x.

So the pictures cannot drift from the code: change the engine and the previews change with it.

| Folder | Contents |
|---|---|
| `expressions/` | one PNG per expression, `NN_name.png` (128x64) and `NN_name_x6.png` (768x384) |
| `states/` | the face as each firmware state drives it |
| `anim/` | film strips: blink, double blink, saccade, transition, wink, idle, speech |

Regenerate:

```
make -C tools/preview
./tools/preview/preview dump preview/raw
python3 tools/preview/render_png.py preview/raw preview
```
