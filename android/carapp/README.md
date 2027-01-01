# Android Auto: a documented experiment, not a feature

**This does not work, and it is not expected to.** It is kept here so the next
person does not spend a day rediscovering why.

## Why it cannot work today

Android Auto shows an app on the car's screen only if the app uses the Android
for Cars App Library **and** declares one of the categories Google supports:
navigation, points of interest, parking, charging, media, messaging, calling and
Internet of Things. Live car diagnostics is not one of them.

The nearest category is IoT, and it does not fit: the app does not control a
device over the network, it reads the car's own bus. An app in a category it
does not belong to is rejected at review, and an app that is not in the
supported set does not appear in the car's launcher at all.

Sideloading the app and turning on Android Auto's developer mode does not change
that. The desktop head unit (DHU) will run it because the DHU runs whatever you
point it at, which is exactly why a green DHU run is not evidence that a real car
would show anything. Google also treats forcing unsupported apps onto the car
screen as a defect, not a trick.

## What is here

- `EgoCarAppService.kt` and `EgoSession.kt`: the smallest Car App Library
  skeleton that would show one line of text, written so the shape of the code is
  visible to whoever reads this next.
- No `build.gradle`, no manifest merge, nothing is added to the existing app's
  build. **None of this has been compiled or run**, here or anywhere: there is no
  Android SDK in the environment this was written in, and no desktop head unit.

## What was built instead

The same data on a screen that does exist: `/obd` on the dashboard, a page sized
for a tablet on the dash (`dashboard/web/obd.html`), and the bridge behind it
(`dashboard/server/obd.py`). That is the supported path, and it is tested.
