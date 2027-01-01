#!/usr/bin/env bash
# make_release_keystore.sh — create the EGO One Android release keystore.
#
#   ./android/tools/make_release_keystore.sh [output-directory]
#
# The keystore is written OUTSIDE the repository (default ~/.ego-keys), with a
# random password this script never prints. It writes the password to a
# temporary file so it can be stored in Instinct's vault with --password-path,
# then removes it.
#
# What the owner has to keep, forever:
#   * the .p12 file
#   * the password (in the vault, and on paper in a safe)
#
# Losing either one means Play Store updates must go out under a new package
# identity, and an installed app cannot be upgraded in place.
set -euo pipefail

OUT_DIR="${1:-$HOME/.ego-keys}"
ALIAS="ego-one"
DNAME="CN=EGO One, O=M19 Robotics, C=EG"
VALIDITY_DAYS=10000

mkdir -p "$OUT_DIR"
chmod 700 "$OUT_DIR"
KEYSTORE="$OUT_DIR/ego-one-release.p12"
if [ -e "$KEYSTORE" ]; then
  echo "refusing to overwrite $KEYSTORE" >&2
  exit 1
fi

PASS_FILE="$(mktemp)"
trap 'rm -f "$PASS_FILE"' EXIT
chmod 600 "$PASS_FILE"
python3 - "$PASS_FILE" <<'PY'
import secrets, string, sys
alphabet = string.ascii_letters + string.digits
with open(sys.argv[1], "w", encoding="utf-8") as handle:
    handle.write("".join(secrets.choice(alphabet) for _ in range(40)))
PY

printf '%s\n%s\n' "$(cat "$PASS_FILE")" "$(cat "$PASS_FILE")" | \
  keytool -genkeypair \
    -keystore "$KEYSTORE" -storetype PKCS12 -alias "$ALIAS" \
    -keyalg RSA -keysize 3072 -sigalg SHA256withRSA \
    -validity "$VALIDITY_DAYS" -dname "$DNAME" -noprompt

chmod 600 "$KEYSTORE"
printf '%s\n' "$(cat "$PASS_FILE")" | keytool -list -v -keystore "$KEYSTORE" \
  | grep -E "Alias name|Entry type|Valid from|SHA256:|Subject Public Key"

cat <<MSG

Keystore:  $KEYSTORE
Alias:     $ALIAS

Next steps:
  1. Store the password in the vault:
       tools vault create --kind login --name "EGO One Android release keystore" \\
         --fields '{"username":"$ALIAS"}' --password-path $PASS_FILE --sites none
     (that command deletes the file; without it the script's trap does)
  2. Copy android/keystore.properties.example to android/keystore.properties and
     point storeFile at $KEYSTORE.
  3. Build a release APK and check the signer with
       apksigner verify --print-certs <apk>
MSG
