# Signed OTA for EGO One

The firmware accepts an update only when all of these hold:

1. the URL is `https://`;
2. `<url>.manifest` parses and names a size, a SHA-256 and an RSA-2048 signature;
3. the streamed image matches that size and that SHA-256;
4. the signature verifies against `EGO_OTA_PUBLIC_KEY` in the sketch;
5. `Update.end()` succeeds.

Any failure calls `Update.abort()`, so nothing bootable is written and the
running image keeps running.

After a successful write the device reboots into the new image **on probation**:
it must receive `OTA CONFIRM` within 90 s, otherwise the boot partition is
switched back to the previous one and the device restarts. The pending flag is
stored in NVS, so a power cut during probation also rolls back.

## One-time key setup

```bash
mkdir -p ~/.ego
openssl genrsa -out ~/.ego/ota-private.pem 2048
openssl rsa -in ~/.ego/ota-private.pem -pubout -out ~/.ego/ota-public.pem
```

Paste the contents of `~/.ego/ota-public.pem` into `EGO_OTA_PUBLIC_KEY` in
`firmware/EGO_One_Alpha_v0_9_0/EGO_One_Alpha_v0_9_0.ino` and rebuild.

**The private key never goes into this repository.** Keep it in `~/.ego/` (or a
signing machine); if it leaks, anyone can sign an image the robot will accept.
The public key shipped in the sketch today is a development key: replace it
before you ship a robot you care about.

## Publishing an update

`sign.py` refuses to sign with a key whose public half is not the
`EGO_OTA_PUBLIC_KEY` compiled into the sketch: a manifest signed with the wrong
key is a silent failure (the robot downloads the image, the signature check
fails, and it keeps its old firmware). Pass `--sketch <file>` to check against
another sketch, or `--allow-foreign-key` when you are only testing the format.

```bash
pio run                       # build firmware.bin
python3 tools/ota/sign.py --image .pio/build/esp32dev/firmware.bin \
    --version 1.2.0 --key ~/.ego/ota-private.pem
# upload firmware.bin and firmware.bin.manifest to the same https directory
```

Then, from the paired host:

```
OTA UPDATE https://example.com/ego/firmware.bin
```

The device prints `[OTA] <version> verified and written`, reboots, and shows the
probation message on the serial console. Confirm it with `OTA CONFIRM` (from the
host, after you have seen the face come up). `OTA STATUS` returns the state as
JSON.

## What is verified and what is not

Verified in `tests/test_ota.cpp` (native, AddressSanitizer/UBSan): manifest
parsing against malformed and oversized input, size and hash enforcement,
stream-overrun rejection, and the signature path end to end with a real
RSA-2048 key made by openssl (good signature, flipped byte, foreign key,
modified image). The rollback timer is unit-tested including a `millis()` wrap.

Not verified: the flash write, the reboot, and `esp_ota_set_boot_partition()`
have never run on a physical board. Treat the first real OTA as a test with a
USB cable within reach.
