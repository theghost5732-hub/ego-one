# EGO One controller (Android)

> **`dist/` now holds a debug APK that speaks the 1.7.0 protocol. It is not the
> release.**
>
> It was built by the `android-apk` workflow from commit 08e4c9f, and the run
> checked the built `classes.dex` rather than trusting the source: the `AUTH2 a1`
> frame with the boot epoch (`EPOCH=`) is there, and `sendMedia` allocates the
> 1045-byte frame (`const/16 v10, #int 1045`) instead of the old 1037. The APK
> that was here before was built from the 1.5.2 tree: firmware 1.7.0 refused
> every command it sent and dropped every display frame, so a phone running it
> looked like a robot that does nothing. If you have a copy of that one, throw
> it away.
>
> What has still **not** happened: nobody has installed this APK on a phone or
> commanded a robot with it. Do that once before treating it as working.
>
> It is signed with the Android debug key, so its signature proves nothing; a
> release build needs the four secrets described in "Build on a GitHub runner"
> below. See "What is NOT protected" in `../SECURITY.md`.

The dashboard from `../dashboard/web`, bundled in a WebView, with a native UDP bridge
so the phone can talk to the robot on its own, with no PC in the middle.

```
android/
  app/src/main/java/com/m19/egoone/MainActivity.java    WebView host
  app/src/main/java/com/m19/egoone/NativeBridge.java    UDP: ping/send/media/discover
  app/src/main/assets/web/                              copied from ../dashboard/web at build time
  build_apk.sh                                          builds a signed APK without Gradle
  dist/ego-one-controller-1.0.0-debug.apk               the built artifact
```

## Build on a GitHub runner

`.github/workflows/android.yml` builds the APK on a GitHub runner (JDK 17,
platform 35, build-tools 34.0.0, Gradle 8.7 for AGP 8.5.2). It runs on any push
that touches `android/` or `dashboard/web/`, and by hand from the Actions tab.

A **signed release** build needs four repository secrets:

| secret | value |
| --- | --- |
| `EGO_KEYSTORE_B64` | `base64 -w0 ego-one-release.p12` — the whole keystore, one line |
| `EGO_KEYSTORE_PASSWORD` | the keystore password (vault: "EGO One Android release keystore") |
| `EGO_KEY_ALIAS` | `ego-one` |
| `EGO_KEY_PASSWORD` | the same password (a PKCS12 key has one password) |

With them, the run checks that the signing certificate's SHA-256 is the
fingerprint in `../docs/release-signing.md` before it uploads anything. Without
them it builds a **debug** APK and says so in the run summary and in a warning
annotation; that artifact is not the release.

Every run also checks the built `classes.dex`: the `AUTH2 ` and `EPOCH=` strings
must be there and the media frame must be allocated at 1045 bytes, not the old
1037. That is how a rebuilt APK is shown to speak the 1.7.0 protocol rather than
assumed to.

## Build

Android Studio (normal path):

1. Open `android/` in Android Studio, let it sync (AGP 8.5, needs JDK 17).
2. Run, or Build > Build APK. `stageWebAssets` copies `../dashboard/web` into the assets first.

Without Gradle (how `dist/` was produced, needs only build-tools + a platform + a JDK):

```
SDK_DIR=/path/to/android-sdk ./build_apk.sh
# -> build/ego-one-controller-1.0.0-debug.apk
```

`SDK_DIR` needs `build-tools/34.0.0` (aapt2, d8, zipalign, apksigner) and
`platforms/android-35/android.jar`. The script signs with a debug key it generates
on first run, then prints `apksigner verify` and `aapt2 dump badging` output.

## How the page talks to the robot

`app.js` checks for `window.EgoNative`; when it exists it uses four async calls
instead of the host bridge:

| Method | Returns (via `takeResults()`) |
| --- | --- |
| `pingAsync(host, port, token)` | `{ok, raw, rtt_ms, from}` |
| `sendAsync(host, port, token, command)` | `{ok, sent}` |
| `mediaAsync(host, port, type, xbmBase64)` | `{ok, bytes}` |
| `discoverAsync(port, seconds)` | `{ok, devices:[{ip, version, raw}]}` |

Each call returns an id immediately and the Java side does the socket work on a
thread pool, so the UI never blocks on a socket timeout. `takeResults()` drains
finished calls; the page polls it every 100 ms while something is pending.

Without a bridge there is no serial link, so the Wi-Fi, OTA and full-telemetry
panels show their "needs the bridge" state instead of pretending.

## Status

* **Built and signed:** `dist/ego-one-controller-1.0.0-debug.apk` (113 KB), debug key,
  `aapt2 dump badging` shows package `com.m19.egoone`, minSdk 23, targetSdk 35.
* **Verified:** the APK contains `classes.dex` with `MainActivity` and `NativeBridge`,
  the 14 web assets, resources and icons; `apksigner verify` passes.
* **Verified in a browser:** the native code path (stub `EgoNative`, same method names
  and JSON shapes) drives the UI to `متصل` and sends `FACE`, `STATE` and a MEDIA frame
  (`dashboard/tests/native_mode_check.mjs`).
* **Not verified:** the APK has not been installed on a real phone or emulator. There
  was no device and no KVM in the build environment, so installation, the WebView
  rendering on Android, and UDP from the phone to the robot are untested on hardware.

## Signing

The debug APK under `android/dist/` is signed with the Android debug key: it is
a development artifact and proves nothing. A release build needs the real
keystore, which lives outside this repository:

    ./android/tools/make_release_keystore.sh ~/.ego-keys
    cp android/keystore.properties.example android/keystore.properties   # then fill it in
    cd android && ./gradlew assembleRelease

`android/app/build.gradle` fails a release build that has no key configured
rather than falling back to the debug key. The fingerprint to check with
`apksigner verify --print-certs`, and what losing the key costs, are in
`docs/release-signing.md`.
