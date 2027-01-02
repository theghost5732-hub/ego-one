#!/usr/bin/env bash
# Build the EGO One controller APK without Gradle.
#
# Gradle needs Android Studio and a network; this script needs only the Android
# SDK build-tools + a platform android.jar + a JDK, so it also works on a plain
# Linux box (which is how the committed APK was produced).
#
#   ./build_apk.sh
#
# Environment:
#   SDK_DIR        Android SDK root            (default /tmp/sdk or $ANDROID_HOME)
#   BUILD_TOOLS    build-tools version folder  (default $SDK_DIR/build-tools/34.0.0)
#   ANDROID_JAR    platform android.jar        (default $SDK_DIR/platforms/android-35/android.jar)
#   OUT            output directory            (default ./build)
#
# The APK is signed with a debug key, which is what you want for sideloading and
# for the Play Store you would use a release key instead.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
PROJECT="$HERE"
SDK_DIR="${SDK_DIR:-${ANDROID_HOME:-/tmp/sdk}}"
BUILD_TOOLS="${BUILD_TOOLS:-$SDK_DIR/build-tools/34.0.0}"
ANDROID_JAR="${ANDROID_JAR:-$SDK_DIR/platforms/android-35/android.jar}"
OUT="${OUT:-$PROJECT/build}"
MIN_SDK=23
TARGET_SDK=35
VERSION_NAME="1.0.0"
VERSION_CODE=1
APP_ID="com.m19.egoone"

for tool in aapt2 d8 zipalign apksigner; do
  [ -x "$BUILD_TOOLS/$tool" ] || { echo "missing $BUILD_TOOLS/$tool" >&2; exit 1; }
done
[ -f "$ANDROID_JAR" ] || { echo "missing android.jar at $ANDROID_JAR" >&2; exit 1; }
command -v javac >/dev/null || { echo "javac not found" >&2; exit 1; }
command -v keytool >/dev/null || { echo "keytool not found" >&2; exit 1; }

echo "== staging web assets from ../dashboard/web"
rm -rf "$PROJECT/app/src/main/assets/web"
mkdir -p "$PROJECT/app/src/main/assets"
cp -r "$HERE/../dashboard/web" "$PROJECT/app/src/main/assets/web"
find "$PROJECT/app/src/main/assets/web" -name '*.map' -delete

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/res" "$WORK/classes" "$WORK/gen" "$WORK/dex" "$OUT"

echo "== aapt2 compile/link"
# The source manifest has no package attribute (AGP 8 rejects one), but aapt2
# link requires it, so this path adds it to a copy instead of putting it back in
# the file Gradle reads.
sed 's|<manifest xmlns:android="http://schemas.android.com/apk/res/android">|<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="'"$APP_ID"'">|' \
  "$PROJECT/app/src/main/AndroidManifest.xml" > "$WORK/AndroidManifest.xml"
grep -q "package=\"$APP_ID\"" "$WORK/AndroidManifest.xml" || {
  echo "could not add the package attribute to the manifest" >&2; exit 1; }
"$BUILD_TOOLS/aapt2" compile --dir "$PROJECT/app/src/main/res" -o "$WORK/res/resources.zip"
"$BUILD_TOOLS/aapt2" link \
  -o "$WORK/base.apk" \
  -I "$ANDROID_JAR" \
  --manifest "$WORK/AndroidManifest.xml" \
  -R "$WORK/res/resources.zip" \
  -A "$PROJECT/app/src/main/assets" \
  --java "$WORK/gen" \
  --min-sdk-version "$MIN_SDK" \
  --target-sdk-version "$TARGET_SDK" \
  --version-code "$VERSION_CODE" \
  --version-name "$VERSION_NAME" \
  --auto-add-overlay

echo "== javac"
javac -source 8 -target 8 -nowarn -encoding UTF-8 \
  -bootclasspath "$ANDROID_JAR" \
  -d "$WORK/classes" \
  $(find "$PROJECT/app/src/main/java" -name '*.java') \
  $(find "$WORK/gen" -name '*.java')

echo "== d8"
"$BUILD_TOOLS/d8" --lib "$ANDROID_JAR" --min-api "$MIN_SDK" --output "$WORK/dex" \
  $(find "$WORK/classes" -name '*.class')

echo "== package + align + sign"
(cd "$WORK/dex" && zip -q -X "$WORK/base.apk" classes.dex)
"$BUILD_TOOLS/zipalign" -f -p 4 "$WORK/base.apk" "$WORK/aligned.apk"

KEYSTORE="$PROJECT/debug.keystore"
if [ ! -f "$KEYSTORE" ]; then
  echo "== creating debug keystore"
  keytool -genkeypair -v -keystore "$KEYSTORE" -storepass android -keypass android \
    -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
fi

APK="$OUT/ego-one-controller-$VERSION_NAME-debug.apk"
"$BUILD_TOOLS/apksigner" sign \
  --ks "$KEYSTORE" --ks-pass pass:android --key-pass pass:android \
  --ks-key-alias androiddebugkey \
  --v1-signing-enabled true --v2-signing-enabled true \
  --out "$APK" "$WORK/aligned.apk"

echo "== verify"
"$BUILD_TOOLS/apksigner" verify --print-certs "$APK" | head -4
"$BUILD_TOOLS/aapt2" dump badging "$APK" | head -6
echo
echo "APK: $APK ($(du -h "$APK" | cut -f1))"
