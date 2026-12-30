# Grimhour

A first-person shooter for Wear OS watches, played by tilting your wrist. Built on open-source engine code and the
free [Freedoom](https://freedoom.github.io/) game data, and developed on a Samsung Galaxy Watch 4.

![Title, play, taking damage, and a switch](docs/play.png)

- Tilt to move and turn, with a guided calibration that measures your own wrist
- Menus, HUD, map and results screen redrawn for a round display
- The rim flashes red and the watch buzzes when you are hurt; a heartbeat quickens as health runs out
- Doors open as you walk into them; switches show a USE button
- Progress is saved whenever you leave the app

## Controls

| Action | Control |
|---|---|
| Move | Tilt the far edge down / up |
| Turn | Tilt the right / left side down |
| Fire | Touch and hold |
| Fire, hands-free | Pinch thumb and finger of the watch hand (experimental, off until set up in Controls) |
| Back or pause | Swipe right from the left edge, or the watch's back button |
| Doors | Walk into them |
| Switches, lifts | Tap USE when it appears, or flick your wrist |
| Change weapon | Circle a finger around the edge, or turn the bezel |
| Map | Map icon at the top. The game stands still; drag to look around, pinch, tap + and -, circle the edge or turn the bezel to zoom, double-tap to centre on yourself. Close with the X or the Back button |
| Pause | Pause icon at the top, or the watch's Back button |
| Menus | Circle the edge, turn the bezel or swipe to move; tap to choose |

How to play, an illustrated guide, opens before your first level and stays in the main and pause menus.

![How to play](docs/help.png)

The position you hold when play starts or resumes is neutral. Secret doors do not open by themselves or show USE:
tap the bottom of the screen, or flick, to try a wall. There is no jumping, as in the original.

![Main menu, pause menu, controls and map](docs/menus.png)

## Calibration

The first level you play offers a short calibration, also at Pause > Controls > Calibrate.

![The calibration steps](docs/calibration.png)

1. **Hold still.** Your natural wobble sets the dead zone.
2. **Tilt each way** as far as is comfortable and hold. Each direction gets its own range, and whichever way you
   tilt for "forward" becomes forward.
3. **Try it**, then keep it or redo it.

Pause > Controls also has sensitivity, turn speed and dead zone sliders (5 is the calibrated value), inverted
directions, turning with your body, automatic doors and the flick.

**Pinch to fire** listens for the short jolt that thumb and finger send through the wrist (above about 15 Hz, where
steering has little energy). Setting it up measures five of your pinches. It is not Samsung's Universal gestures feature, whose
pinches are not passed on to apps, and it works on any watch with an accelerometer. While it is on, the low-health heartbeat is
heard and seen but does not vibrate, because that would drown the pinches.

## Build

Needs JDK 17 or newer and the Android SDK with platform 35, build-tools 34, NDK 27.2.12479018 and CMake 3.22.1.

    export ANDROID_HOME=~/Library/Android/sdk
    ./gradlew assembleRelease testReleaseUnitTest

The APK is written to `app/build/outputs/apk/release/app-release.apk`, signed with a throwaway key for installing over adb.

For Google Play, `./gradlew bundlePlay` writes `app/build/outputs/bundle/play/app-play.aab`. It is signed with the
upload key named in `~/.grimhour/upload.properties` (or the file in `$GRIMHOUR_UPLOAD`). Never commit that key.
Raise `versionCode` in `app/build.gradle` for every upload. Store text and pictures are in `store/`.

## Install on the watch

1. Settings > About watch > Software information: tap Software version until developer mode is on.
2. Developer options: turn on ADB debugging and Wireless debugging. Use the same Wi-Fi network as the computer.
3. Install:

       ./deploy.sh pair IP:PAIRING_PORT    # once; "Pair new device" on the watch shows these
       ./deploy.sh IP:PORT                 # the port on the main Wireless debugging screen

Needs Wear OS 3 (API 30) or newer. Developed for the Galaxy Watch 4; other watches are untested.

**Your own game file:** Freedoom is replaced by a `doom.wad`, `doom1.wad` or `doom2.wad` pushed to the watch:

    adb push doom.wad /sdcard/Android/data/com.grimhour/files/

Level names, messages and story text stay Freedoom's in that case; the engine's original texts were removed.

## How it works

| Path | What it is |
|---|---|
| `app/src/main/cpp/engine/` | The Doom engine (doomgeneric), with raised map limits and hooks for the watch |
| `app/src/main/cpp/watch.c` | Everything the port adds: input, calibration, doors, drawing, sound mixing. No Android code |
| `app/src/main/cpp/jni.c` | Bridge to Android: engine thread, screen, audio output |
| `app/src/main/java/` | Sensors, touch, vibration and saved settings |
| `hosttest/` | Runs the real engine on a PC with a fake clock, for tests and screenshots |

Steering uses only the direction of gravity from Android's game rotation vector (gyroscope and accelerometer
combined), so it does not drift and works from any resting angle.

## Tests

`./gradlew testReleaseUnitTest` covers the tilt maths. The game itself is tested on Linux with gcc and CMake:

    cmake -S app/src/main/cpp -B /tmp/hosttest -DCMAKE_C_FLAGS="-g -fsanitize=address"
    cmake --build /tmp/hosttest -j
    mkdir -p /tmp/run && cd /tmp/run
    export ASAN_OPTIONS=detect_leaks=0
    /tmp/hosttest/hosttest /path/to/repo/app/src/main/assets/freedoom1.wad shots .        # plays through, checks, saves frames
    /tmp/hosttest/hosttest /path/to/repo/app/src/main/assets/freedoom1.wad map 1 1 1500   # wanders one map

## Known limits

- Sound effects only, no music.
- Leaving the app during a level overwrites the last save slot with an autosave. Load game starts on it.
- `app/sideload.keystore` is a throwaway debug key, kept here so builds from any machine can update each other.
  Never publish with it.

## Licences

- Engine and port: GPL-2.0, see [LICENSE](LICENSE). Based on [doomgeneric](https://github.com/ozkl/doomgeneric).
- Game data: Freedoom 0.13.0, see [FREEDOOM-COPYING.txt](FREEDOOM-COPYING.txt) and [FREEDOOM-CREDITS.txt](FREEDOOM-CREDITS.txt).
- Lettering: Bungee, SIL Open Font License, see [BUNGEE-OFL.txt](BUNGEE-OFL.txt), drawn with
  [stb_truetype](https://github.com/nothings/stb) (public domain).

The engine descends from the source code id Software released under the GPL. Grimhour is an independent project, not
affiliated with or endorsed by id Software, ZeniMax, Bethesda or the Freedoom project. Doom is a trademark of its owner.

Privacy: Grimhour collects nothing. See [PRIVACY.md](PRIVACY.md).
