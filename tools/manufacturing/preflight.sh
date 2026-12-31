#!/usr/bin/env bash
# preflight.sh — read-only inventory, then the irreversible steps one at a time.
#
#   ./preflight.sh                      inventory only, changes nothing
#   ./preflight.sh --list               print every step with its risk
#   ./preflight.sh --apply 3            run step 3, after an explicit confirmation
#
# Nothing here runs a burn by accident: every step that changes an eFuse needs
# both --apply <n> and the exact word CONFIRM typed at the prompt. The script
# runs one step and exits, so nobody can chain two irreversible steps by
# pasting a block of text.
#
# MIT, copyright Mohamed Rabia. Part of M19 Robotics.

set -euo pipefail

PORT="${EGO_PORT:-/dev/ttyUSB0}"
CHIP="${EGO_CHIP:-esp32}"
ESPTOOL="${ESPTOOL:-python3 esptool.py}"
ESPEFUSE="${ESPEFUSE:-python3 espefuse.py}"
FIRMWARE="${FIRMWARE:-}"
SIGNKEY="${SIGNKEY:-}"

step_name() {
  case "$1" in
    1) echo "flash the production image (reversible)";;
    2) echo "sign the bootloader and app (reversible)";;
    3) echo "burn the Secure Boot v2 key digest (IRREVERSIBLE: wrong digest = brick)";;
    4) echo "enable flash encryption, release mode (IRREVERSIBLE)";;
    5) echo "disable JTAG (IRREVERSIBLE)";;
    6) echo "disable UART download (IRREVERSIBLE: no wire flashing afterwards)";;
    7) echo "erase NVS before a repair return (recoverable)";;
    *) echo "unknown step";;
  esac
}

step_command() {
  case "$1" in
    1) echo "$ESPTOOL --chip $CHIP --port $PORT write_flash 0x0 ${FIRMWARE:-<image>.bin}";;
    2) echo "espsecure.py sign_data --version 2 --keyfile ${SIGNKEY:-<key>.pem} --output <out>.bin <in>.bin";;
    3) echo "$ESPEFUSE --chip $CHIP --port $PORT burn_key_digest secure_boot_v2 ${SIGNKEY:-<key>.pem}";;
    4) echo "$ESPEFUSE --chip $CHIP --port $PORT burn_efuse FLASH_CRYPT_CNT && $ESPEFUSE --chip $CHIP --port $PORT burn_efuse DISABLE_DL_DECRYPT DISABLE_DL_ENCRYPT";;
    5) echo "$ESPEFUSE --chip $CHIP --port $PORT burn_efuse JTAG_DISABLE";;
    6) echo "$ESPEFUSE --chip $CHIP --port $PORT burn_efuse UART_DOWNLOAD_DIS";;
    7) echo "$ESPTOOL --chip $CHIP --port $PORT erase_region <nvs_offset> <nvs_size>";;
    *) echo "nothing";;
  esac
}

irreversible() {
  case "$1" in 3|4|5|6) return 0;; *) return 1;; esac
}

inventory() {
  echo "== inventory (read-only) =="
  echo "port : $PORT"
  echo "chip : $CHIP"
  echo
  echo "-- chip --"
  $ESPTOOL --chip "$CHIP" --port "$PORT" chip_id || echo "  chip_id failed: is the board in download mode?"
  echo
  echo "-- flash --"
  $ESPTOOL --chip "$CHIP" --port "$PORT" flash_id || true
  echo
  echo "-- eFuse --"
  $ESPEFUSE --chip "$CHIP" --port "$PORT" summary || {
    echo "  summary failed. Stop here: the field names used below must appear in this output."
    return 1
  }
  echo
  echo "Record all of the above on the device sheet before continuing."
  echo "If a field name in --list is not in the summary above, do not burn it."
}

list_steps() {
  echo "== steps =="
  local i
  for i in 1 2 3 4 5 6 7; do
    if irreversible "$i"; then
      printf '%s. [IRREVERSIBLE] %s\n   %s\n' "$i" "$(step_name "$i")" "$(step_command "$i")"
    else
      printf '%s. [reversible]   %s\n   %s\n' "$i" "$(step_name "$i")" "$(step_command "$i")"
    fi
  done
  echo
  echo "Read docs/manufacturing-checklist.md for what happens if each one is wrong."
}

apply_step() {
  local n="$1"
  if ! [[ "$n" =~ ^[1-7]$ ]]; then
    echo "step must be 1..7" >&2
    exit 2
  fi
  local cmd
  cmd="$(step_command "$n")"
  echo "step $n: $(step_name "$n")"
  echo "command:"
  echo "  $cmd"
  echo
  if irreversible "$n"; then
    echo "This step changes an eFuse. It cannot be undone."
    echo "Type CONFIRM to run it, anything else to stop:"
    read -r answer
    if [ "$answer" != "CONFIRM" ]; then
      echo "stopped. nothing was changed."
      exit 1
    fi
    echo "Second check: type the step number ($n) to run step $n:"
    read -r again
    if [ "$again" != "$n" ]; then
      echo "stopped. nothing was changed."
      exit 1
    fi
  else
    echo "Type yes to run it:"
    read -r answer
    if [ "$answer" != "yes" ]; then
      echo "stopped. nothing was changed."
      exit 1
    fi
  fi
  echo
  echo "running: $cmd"
  eval "$cmd"
  echo
  echo "step $n done. Run ./preflight.sh again to see the new eFuse state."
  echo "This script never runs a second step."
}

case "${1:-}" in
  "") inventory; echo; list_steps;;
  --list) list_steps;;
  --apply) shift; apply_step "${1:-}";;
  *) echo "usage: $0 [--list | --apply <1-7>]" >&2; exit 2;;
esac
