# Production hardening: flash encryption, NVS encryption, secure boot

The firmware in this repository is built with the Arduino core 2.0.17. That
core **cannot** enable flash encryption, NVS encryption or secure boot, and no
amount of configuration in this repository changes that. This page says exactly
why, what a production unit needs instead, how the keys are made and kept, and
what is still unverified.

The honest one-line summary: **a unit built the way CI builds it stores the
Wi-Fi password and the pairing token in plaintext NVS, and anyone with the
device and a flash dump can read them.** Until a unit is built through the path
below, treat a lost robot as a leaked Wi-Fi password (that sentence is also in
SECURITY.md).

## Why the Arduino core cannot do it

- **Flash encryption needs a bootloader built for it.** On the ESP32 the ROM
  decrypts the second-stage bootloader with the key in eFuse, and the
  bootloader must itself decrypt the app and the data partitions. Arduino
  2.0.17 ships a prebuilt bootloader compiled without
  `CONFIG_SECURE_FLASH_ENC_ENABLED`. Encrypting an Arduino build with
  `esptool.py --encrypt` produces a device that will not boot: the bootloader
  reads ciphertext as if it were code.
- **NVS encryption needs a `nvs_keys` partition and a secure NVS init.**
  Arduino's `Preferences` calls `nvs_flash_init()`, not
  `nvs_flash_secure_init_partition()`, and the Arduino partition table has no
  `nvs_keys` partition. There is no library hook to add one.
- **Secure boot needs signed images.** The Arduino build produces unsigned
  binaries; a secure-boot device refuses to boot them.

The firmware does not pretend otherwise: `SECURE` prints what the chip actually
has switched on, and `STATUS` carries `flash_enc` and `secure_boot`. On a
stock build both are `false`.

## What a production build is

ESP-IDF, with the Arduino core as a managed component, so the sketch keeps
using Arduino APIs while the project gets IDF's security configuration.
`tools/production/` holds the templates:

| file | what it is |
| --- | --- |
| `sdkconfig.defaults` | the security options, with the reasoning inline |
| `partitions.csv` | 4 MB table with `nvs`, `otadata` and `nvs_keys` flagged `encrypted` |
| `CMakeLists.txt`, `main/*` | the project skeleton that pulls `espressif/arduino-esp32: 2.0.17` |
| `verify_board.sh` | read-only eFuse check for a connected unit |

```bash
# once, on a trusted machine with the ESP-IDF toolchain installed
mkdir -p ~/ego-prod && cp -r tools/production/* ~/ego-prod/
cp -r firmware/EGO_One_Alpha_v0_9_0/* ~/ego-prod/main/
# rename the sketch so the component build sees it
mv ~/ego-prod/main/EGO_One_Alpha_v0_9_0.ino ~/ego-prod/main/sketch.ino.cpp
cd ~/ego-prod && idf.py set-target esp32 && idf.py build
```

Those templates have **not** been built or flashed here: there is no ESP-IDF
toolchain and no board in this environment. They are the documented path, not a
verified one (see `docs/hardware-verification.md`).

## The keys, and how to make them

Three secrets, three different lifetimes. None of them belongs in this
repository, in CI, or in a chat message.

### 1. Flash encryption key (one per device, or one per batch)

```bash
espsecure.py generate_flash_encryption_key keys/flash_encryption_key.bin
```

- 32 random bytes, generated on an offline machine.
- **Back it up before the first boot.** In release mode the eFuse bit makes the
  device refuse plaintext re-flashing; without the key you cannot decrypt the
  flash, re-sign an image, or recover the NVS contents. Two copies, two
  physical places, never on the build machine.
- The same key may be used for a batch (the ESP32 has one key slot); per-device
  keys are stronger but mean keeping one backup per unit.
- Burn with `idf.py flash` in development mode first. `FLASH_CRYPT_CNT` is only
  burned once a unit has passed every check, and burning it is **irreversible**.

### 2. NVS encryption keys (per device, made on the device)

With `CONFIG_NVS_ENCRYPTION=y` and an `nvs_keys` partition, IDF generates the
NVS key on the first boot and stores it in the `nvs_keys` partition, which is
itself encrypted by the flash encryption key. Nothing has to be generated or
backed up by hand, and nothing leaves the device.

Consequence worth knowing: **losing the flash encryption key loses the pairing
token**, so the robot has to be re-paired (`PAIR START` / `PAIR CONFIRM`). That
is the intended failure mode.

### 3. Secure boot signing key (per product line)

```bash
espsecure.py generate_signing_key --version 2 keys/ego-one-secure-boot-v2.pem
```

- RSA-3072, generated offline, private key never on a networked build machine.
- The public key digest goes into eFuse. Up to three revocable slots exist, so a
  key can be rotated once per slot; when the slots are gone, the chip can no
  longer take a new signing key.
- `CONFIG_SECURE_BOOT_SIGNING_KEY` in `sdkconfig.defaults` points at the key
  path; on a CI runner that path must not exist, and a release build therefore
  cannot be produced by CI at all. That is deliberate: **CI builds unsigned
  artifacts, a human signs the release.**
- Losing the signing key means no further signed firmware for that chip family.
  Back it up like the flash key.

## Order of operations for a new batch

1. Dry run on one sacrificial board in development mode: build, flash, pair,
   run `SECURE`, confirm `flash_enc:true` and `secure_boot:true`.
2. Reflash the production bootloader and app signed with the secure boot key.
3. Burn the secure boot digest (`espsecure.py` / `espefuse.py`), then
   `FLASH_CRYPT_CNT` for release mode.
4. `tools/production/verify_board.sh /dev/ttyUSB0` and the device's own
   `SECURE` reply must agree.
5. Write the unit's key-backup row into the offline ledger (device id, key file
   hash, date). Never the key itself in the repository.

## What is still true after all this

- **A device with the keys burned can never be reflashed in plaintext.** That is
  the point, and it also means a mistake is expensive: keep one development
  board that never gets the release-mode burn.
- **Flash encryption protects data at rest, not a running device.** Anyone who
  can attach a debugger or read RAM while the robot runs sees the token.
- **The pairing token is still the root of everything** (commands, the audio
  session, the audit chain). Rotate it with `TOKEN ROTATE` if a unit is lost,
  and remember that the old token's audit chain cannot be recomputed.
- **None of this has been executed on hardware in this repository.** The
  options, the partition table and the scripts follow the ESP-IDF documentation;
  the first real run has to be done by someone with a board, and until then this
  page is a plan, not a result.
