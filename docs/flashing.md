# Flashing EGO One

Two different jobs, and mixing them up is the one way to end up with a board
that does not boot:

| What you changed | How to flash |
|---|---|
| Firmware code only (same partition table) | USB **or** `OTA UPDATE <https url>` |
| The partition table (`partitions.csv`) | **USB only, the first time** |

## Why the partition table is USB-only

The partition table lives at a fixed offset in flash and is written by the
bootloader, not by the running application. An `OTA UPDATE` writes an
application image into the slot the *current* table defines. If the new table
makes the slots bigger, an OTA image written under the old table lands in a
layout the new table does not describe: the board boots, finds no valid app
where it expects one, and drops into the bootloader loop.

So after any change to `partitions.csv`:

1. Plug the board in over USB.
2. Flash once with the serial port:

```bash
pip install platformio            # or use the VS Code PlatformIO IDE
pio run -t upload                 # from the repository root, board on USB
pio device monitor                # optional: 115200 baud
```

`pio run -t upload` writes the bootloader, the partition table **and** the
application, which is exactly what is needed. A plain `pio run -t uploadfs`
does not; do not use it.

3. Confirm the board came up: the serial console prints
   `EGO ONE FIRMWARE v1.4.0`, then `[WIFI] connected ip=...` if credentials are
   saved, and `[OTA] ...` only when an update is pending.

After that first serial flash, OTA works normally again, including the 90-second
probation and the automatic rollback.

## If you flashed an OTA image onto the new table by mistake

Nothing is lost: the board is not bricked, it just cannot boot the application.
Flash over USB with `pio run -t upload` and it is back. There is no need to
erase flash (and `pio run -t erase` would also wipe the Wi-Fi credentials and the
pairing token, so avoid it unless you want a factory reset).

## The tables

| File | Layout | App slot |
|---|---|---|
| `partitions.csv` | nvs 20K, otadata 8K, **app0 + app1 1.875 MiB each** | 1.875 MiB (firmware ≈ 56 %) |
| `partitions.default.csv` | stock Arduino-ESP32: nvs 20K, otadata 8K, app0 + app1 1.25 MiB, spiffs 1.375 MiB, coredump 64K | 1.25 MiB (firmware ≈ 83 %) |

To go back to the stock table, copy it over and flash over USB again:

```bash
cp partitions.default.csv partitions.csv
pio run -t upload
```

Going back means the 1.1 MB firmware has to fit in a 1.25 MiB slot again, which
it does today but with little room left. `partitions.default.csv` is kept in the
repository for exactly this.

## What the board needs on the PC side

- A USB data cable (not a charge-only one).
- The USB-serial driver for the board's chip: CP210x (Silicon Labs) for most
  DevKitC clones, CH340/CH9102 for the cheaper ones. Windows needs the driver
  installed; Linux and macOS usually have it.
- If `pio run -t upload` cannot open the port: hold **BOOT** on the board, tap
  **EN**, release **BOOT**, then upload again.

## What is verified and what is not

Verified in this repository: the firmware builds for ESP32 core 2.0.17 with both
tables (`pio run` reports 56.0 % with `partitions.csv`, 83.4 % with the stock
table), and `partitions.csv` parses as a valid table (the build fails loudly if
it does not).

Not verified: nobody has flashed a physical board with this table yet. The first
serial flash is the test — keep the cable handy.
