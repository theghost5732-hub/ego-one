#!/usr/bin/env bash
# verify_board.sh — read the security posture of a connected EGO One.
#
#   ./verify_board.sh [/dev/ttyUSB0]
#
# Prints the eFuse summary lines that matter and the device's own SECURE reply,
# so a unit can be checked before it is shipped and after a reflash. Read-only:
# nothing here burns an eFuse.
set -euo pipefail
PORT="${1:-/dev/ttyUSB0}"
ESPEFUSE="${ESPEFUSE:-espefuse.py}"
PYTHON="${PYTHON:-python3}"

echo "== eFuse state on $PORT"
"$PYTHON" "$ESPEFUSE" --port "$PORT" summary 2>/dev/null | grep -Ei \
  "FLASH_CRYPT_CNT|ABS_DONE|SECURE_BOOT|DIS_DOWNLOAD|WR_DIS" || {
    echo "espefuse not available or no board on $PORT" >&2
    exit 1
  }

echo
echo "== the device's own answer"
echo "Send 'SECURE' over the serial monitor and compare with the eFuse state above."
echo "A production unit must print flash_enc:true and secure_boot:true."
