# Manufacturing checklist — EGO One

What to do to one device before it leaves the bench, in the order it has to be
done. Every step says **what the command is**, **what happens if it is done
wrong**, and **whether it can be undone**.

Two rules before anything else:

1. **Do the whole list on one test unit first.** Burn it, break it, learn on it.
   Then do the batch. eFuses cannot be un-burned, and a wrong digest is a brick,
   not a support ticket.
2. **Keep one unbranded, unburned board per batch.** It is the only board you
   can use to prove a build still boots when a burned board will not.

Target chips: this firmware is built for **ESP32** today. The plan is
**ESP32-S31**; wherever the S31 differs it is called out, and anything about the
S31 that is not confirmed on this machine is marked *unconfirmed*.

Every irreversible step below is also printed by `tools/manufacturing/preflight.sh`,
which refuses to run one without an explicit confirmation and stops after a
single step.

---

## 0. Inventory (read-only, reversible)

```bash
python3 esptool.py --port /dev/ttyUSB0 chip_id
python3 esptool.py --port /dev/ttyUSB0 flash_id
python3 espefuse.py --port /dev/ttyUSB0 summary
```

Record on the device sheet: chip revision, MAC, flash size, and the full eFuse
summary output. **The summary is also how you confirm the field names** used in
steps 2–5 on your chip revision: if a name below is not in that output, stop and
find the right one before burning. Do not burn a field name you have not seen.

Effect if skipped: you have no record of what the device looked like before it
was modified, so a later failure cannot be attributed. Reversible: n/a.

## 1. Flash the production image and run the on-device self test (reversible)

```bash
python3 esptool.py --port /dev/ttyUSB0 write_flash 0x0 ego-one-<version>.bin
```

Then over serial: `STATUS`, `SELFTEST`, `TEST`, `PING`, and one pairing round
(`PAIR START` on the display, `PAIR CONFIRM <code>`).

Effect if skipped: you burn eFuses into a device whose firmware does not work.
Reversible: yes — reflash.

## 2. Secure Boot v2 (IRREVERSIBLE)

**When:** after step 1 passes, with the *final* signed images already on the
device and booting, and before flash encryption. Never burn the digest first and
hope to match it later.

```bash
# once, offline, on the signing machine — never on a manufacturing PC
espsecure.py generate_signing_key --version 2 --scheme rsa3072 secure_boot_signing_key.pem

# sign the bootloader and the application that will ship
espsecure.py sign_data --version 2 --keyfile secure_boot_signing_key.pem \
    --output bootloader-signed.bin bootloader.bin
espsecure.py sign_data --version 2 --keyfile secure_boot_signing_key.pem \
    --output app-signed.bin ego-one-<version>.bin

# flash the signed images, boot, confirm the board runs
python3 esptool.py --port /dev/ttyUSB0 write_flash 0x1000 bootloader-signed.bin 0x10000 app-signed.bin

# only now, burn the digest of the public key
python3 espefuse.py --port /dev/ttyUSB0 burn_key_digest secure_boot_v2 secure_boot_signing_key.pem
```

**Effect if done wrong:** the ROM bootloader will only start an image signed by
the key whose digest is in eFuse block 2. Burn the digest of a key you then
lose, or of a key whose private half does not match the images you flashed, and
the device boot-loops forever. There is no recovery path in software: the digest
is a one-time-programmable bit field.

**Reversible:** no. This is the step that turns a board into a brick when it is
wrong.

**Revocation:** the ESP32 keeps up to three Secure Boot v2 key digests. Burn the
second and third digest now (from two more keys, held by two people) if the
product is going to live long enough that a key might have to be revoked. A
device with one digest can never revoke.

**ESP32-S31:** Secure Boot v2 with RSA-3072 / ECDSA and three key slots is
documented by Espressif for the S31. The S31 datasheet is marked *pre-release*;
re-read the S31 page on the day you burn and confirm the `burn_key_digest`
arguments for that chip revision.

## 3. Flash encryption (IRREVERSIBLE in release mode)

**When:** after Secure Boot, on the same board, once the firmware boots. Order
matters: with Secure Boot on, an attacker cannot flash their own bootloader, and
flash encryption then protects what is stored.

```bash
# development mode first, on the test unit only
python3 espefuse.py --port /dev/ttyUSB0 burn_efuse FLASH_CRYPT_CNT
# then release mode, which sets the read/write protections and cannot be undone
python3 espefuse.py --port /dev/ttyUSB0 burn_efuse FLASH_CRYPT_CNT
python3 espefuse.py --port /dev/ttyUSB0 burn_efuse DISABLE_DL_DECRYPT
python3 espefuse.py --port /dev/ttyUSB0 burn_efuse DISABLE_DL_ENCRYPT
```

**Effect if done wrong:** with encryption on and the key not backed up, you
cannot read the flash back and you cannot flash a plaintext image again. The
device still runs, but you can never change its firmware except with an image
encrypted with the same key. If the key is lost, the device is a paperweight for
maintenance purposes.

**Reversible:** no in release mode. Development mode leaves the counter bits
re-writable, but everything already written is encrypted with the old key, so
turning it back is destructive in practice.

**What it protects:** the Wi-Fi password and the pairing token in NVS. Without
it, anyone who desolders the flash chip reads them (`SECURITY.md`, "NOT
protected").

## 4. NVS encryption (recoverable)

The device stores the pairing token, the nonce floor and the Wi-Fi credentials in
NVS. With flash encryption on, those bytes are encrypted at rest.

```bash
python3 esptool.py --port /dev/ttyUSB0 write_flash <nvs_keys_offset> nvs_keys.bin
```

**Effect if done wrong:** a lost or mismatched `nvs_keys` partition means the
device comes up unpaired, with no Wi-Fi. That is a support call, not a brick:
erase NVS and pair again.

**Reversible:** yes, at the cost of the stored credentials.

**ESP32-S31:** the S31 also supports NVS keys protected by the HMAC peripheral
(key blocks 4–9), so the NVS key never sits in flash. *Unconfirmed on hardware.*

## 5. Close the debug doors (IRREVERSIBLE)

```bash
# confirm both names in `espefuse.py summary` for your chip revision first
python3 espefuse.py --port /dev/ttyUSB0 burn_efuse JTAG_DISABLE
python3 espefuse.py --port /dev/ttyUSB0 burn_efuse UART_DOWNLOAD_DIS
```

**Effect if done wrong:** with JTAG off, a hardware debugger can no longer read
the chip; with UART download off, `esptool.py` can no longer put the chip in
download mode, so **you can no longer flash that board by wire at all**. OTA is
the only remaining path, and OTA needs the device to be on Wi-Fi and correctly
signed. Burn this last, after everything else has passed, and only on units that
have already taken one successful OTA.

**Reversible:** no.

**Note:** `UART_DOWNLOAD_DIS` is not present on every ESP32 revision. If the
field is absent from the summary, the chip cannot close that door — record it on
the device sheet and treat physical access as full access.

## 6. Keys: who holds what

| Key | Purpose | Where it lives | Who holds it |
| --- | --- | --- | --- |
| Secure Boot signing key (RSA-3072) | signs every firmware image | offline, encrypted, never on a build machine or in git | two custodians, 2-of-2 to use |
| Second and third Secure Boot keys | revocation only | offline, separate locations | one each, two different people |
| Flash encryption key | encrypts the flash | generated on device, never leaves it; back up only if the batch needs field re-flash | production lead |
| Bridge API token / robot token | dashboard ↔ robot | `dashboard/config/`, mode 0600 | the owner |

**The signing key is the product.** Whoever holds it can ship firmware to every
device in the field; whoever loses it can never ship again. Do not keep it on the
machine that flashes boards, do not put it in CI, and do not email it.

## 7. A device comes back for repair

1. Do not flash it and hand it back as trusted. A returned unit is untrusted
   until it has been re-provisioned.
2. Read what you can: `espefuse.py summary` shows whether Secure Boot and flash
   encryption are still on. A unit that reports them off has been tampered with
   or replaced.
3. Erase NVS (`esptool.py erase_region <nvs_offset> <size>`) so the old token and
   Wi-Fi password are gone, then re-pair on the bench.
4. If the unit shows a different key digest, or the case has been opened, retire
   it. Secure Boot protects the firmware, not the hardware: nothing in the
   firmware can prove the microphone is the one you sold.
5. Log the serial number, the reason, and what was wiped on the device sheet.

## 8. Device sheet (one row per unit)

`serial | MAC | chip rev | flash size | secure boot digest (first 8 hex) |
flash encryption on (y/n) | JTAG off (y/n) | UART download off (y/n) | fw
version | OTA tested (y/n) | operator | date`

If a column is empty, the unit is not finished.

## 9. Legal note for a device used by children

Do not store a child's name, school, address, voice recordings or account
credentials on the device. The firmware stores a Wi-Fi password, a pairing token
and a nonce; nothing else. Anything richer belongs on the host, where it can be
deleted, exported and audited. (Egypt PDPL 151/2020 treats a child's data as
sensitive; GDPR Art. 8/9 applies to EU users.)
