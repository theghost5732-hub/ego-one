# Signing the Android app (v1.7.0)

Before v1.7.0 the controller APK was signed with the well-known Android debug
key: `android/build_apk.sh` generated a keystore with the password `android`
and the alias `androiddebugkey`, and a built APK sat in `android/dist/`. Anyone
can build an APK with that identity, so the signature proved nothing and Android
would install a replacement over the real app.

EGO-SEC-003 replaces that with a real release key.

## The key

| property | value |
| --- | --- |
| file | `ego-one-release.p12` (PKCS12), kept **outside** the repository |
| alias | `ego-one` |
| algorithm | RSA 3072, SHA256withRSA |
| validity | 10000 days |
| subject | `CN=EGO One, O=M19 Robotics, C=EG` |
| SHA-256 fingerprint | `13:0A:12:D5:66:0B:1A:05:8A:23:41:08:96:18:99:45:22:49:3E:BA:0F:3C:8F:2F:D3:6A:05:E9:D4:04:EA:56` |
| generated | 2027-01-02, expires 2054-05-20 |
| password | in Instinct's vault as **"EGO One Android release keystore"** |
| in CI | repository secrets `EGO_KEYSTORE_B64` (the `.p12`, base64), `EGO_KEYSTORE_PASSWORD`, `EGO_KEY_ALIAS` (`ego-one`), `EGO_KEY_PASSWORD` |

### The first key was retired

The keystore generated for v1.7.0 in December 2026 had the fingerprint
`1F:24:05:16:F8:94:C6:DD:D4:AD:97:68:AD:1C:7A:91:C5:53:46:B0:49:89:42:FC:29:46:F5:14:D8:E6:3B:17`.
That key is **retired and must not be used**: its password was stored only in
the vault and never written anywhere that could be read back, so the keystore
could not be opened again. A key nobody can open signs nothing. Nothing was
ever published under it, so no installed app is affected. An APK carrying that
fingerprint is not a build of this project.

The CI check below compares against the fingerprint in the table, so a build
signed with the retired key fails instead of shipping.

The fingerprint is the value to compare against `apksigner verify --print-certs`
before shipping an APK. If it does not match, the APK was signed by something
else.

Generate a replacement with:

```bash
./android/tools/make_release_keystore.sh ~/.ego-keys
```

The script writes the keystore with a random password it never prints, prints
the certificate fingerprint, and shows the one command that stores the password
in the vault. It refuses to overwrite an existing keystore.

## Losing the key

Android identifies an app by its signing key, not by its name. If the key is
lost:

- a new build can only go out as a **new package identity** (`applicationId`),
  so an installed app cannot be upgraded in place, and
- for Play Store distribution, Play App Signing is the only thing that saves
  you; with a self-managed key, a lost key means a new app.

So: back up the `.p12` and the password separately, and treat both as
production secrets. The keystore is **not** in git, and the password is not in
git either.

## Building a signed release

```bash
cp android/keystore.properties.example android/keystore.properties
# fill in storeFile, storePassword, keyAlias, keyPassword
cd android && ./gradlew assembleRelease
```

or, without a properties file:

```bash
export EGO_KEYSTORE=/home/you/.ego-keys/ego-one-release.p12
export EGO_KEYSTORE_PASSWORD=...      # from the vault
export EGO_KEY_ALIAS=ego-one
export EGO_KEY_PASSWORD=...
cd android && ./gradlew assembleRelease
```

`android/app/build.gradle` has no fallback: a release build without a configured
key fails with a message that names the missing piece, instead of quietly
producing a debug-signed APK.

On GitHub there is nothing to set up on the machine: `.github/workflows/android.yml`
decodes `EGO_KEYSTORE_B64` into a file inside the runner, exports the other three
as environment variables and runs `assembleRelease`. With no secrets it builds a
debug APK instead and says so; it never falls back to the debug key inside
Gradle. The run then verifies the APK before uploading it: the signer's SHA-256
must equal the fingerprint in the table above, and the built `classes.dex` must
carry the 1.7.0 protocol.

Verify what came out:

```bash
$ANDROID_HOME/build-tools/34.0.0/apksigner verify --print-certs \
  android/app/build/outputs/apk/release/app-release.apk
```

The `SHA-256 digest` line must equal the fingerprint above.

## The committed APK

`android/dist/ego-one-controller-1.0.0-release.apk` is the release build from the
`android-apk` workflow, signed with the key in the table above: `apksigner`
reports `CN=EGO One, O=M19 Robotics, C=EG` and the SHA-256 above. The
debug-signed APK that used to sit here is gone on purpose: Android will install a
debug build over the real one, so keeping both is a trap.

## What is not verified

The APK is built and signed by CI, and the run checks two things before it
uploads anything: the signer's SHA-256 equals the fingerprint above, and the
built `classes.dex` carries the 1.7.0 protocol (`AUTH2 a1`, `EPOCH=`, a 1045-byte
media frame). What no run can show is the phone: nobody has installed this APK on
a device or commanded a robot with it. That is still open and is listed in
`docs/hardware-verification.md`.
