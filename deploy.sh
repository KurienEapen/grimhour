#!/bin/bash
# Installs Wrist Doom on the watch and starts it. Needs adb (brew install android-platform-tools).
#   ./deploy.sh pair IP:PAIRING_PORT    once, then type the code shown on the watch
#   ./deploy.sh IP:PORT                 connect, install, run, and follow the game's log
set -e
cd "$(dirname "$0")"
if [ "$1" = pair ]; then exec adb pair "$2"; fi
[ -n "$1" ] || { sed -n 2,4p "$0"; exit 1; }
apk=app/build/outputs/apk/release/app-release.apk
[ -f "$apk" ] || apk=wristdoom.apk
[ -f "$apk" ] || { echo "No APK yet. Build one with: ./gradlew assembleRelease"; exit 1; }
adb connect "$1"
adb -s "$1" install -r "$apk"
adb -s "$1" logcat -c
adb -s "$1" shell am start -n com.wristdoom/.MainActivity
echo "Running. Ctrl-C stops the log, not the game."
adb -s "$1" logcat -s WristDoom:V AndroidRuntime:E DEBUG:F
