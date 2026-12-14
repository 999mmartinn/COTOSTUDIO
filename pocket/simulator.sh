#!/bin/bash
set -euo pipefail

cd "$(dirname "$0")"
xcodebuild -version
xcrun --sdk iphonesimulator --show-sdk-version
build=$(mktemp -d "${TMPDIR:-/tmp}/CotoPocket.XXXXXXXX")
echo "Build directory: $build"
cmake -S . -B "$build" -G Xcode \
    -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphonesimulator \
    -DCMAKE_OSX_ARCHITECTURES="$(uname -m)" -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 \
    -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO
cmake --build "$build" --config Release --target CotoPocketProbe --parallel 3 -- -sdk iphonesimulator
app=$(find "$build/CotoPocketProbe_artefacts" -type d -name CotoPocketProbe.app -print -quit)
test -d "$app"
bundle=org.cotostudio.pocket.probe
test "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$app/Info.plist")" = "$bundle"
test "$(/usr/libexec/PlistBuddy -c 'Print :DTPlatformName' "$app/Info.plist")" = iphonesimulator

# Use a compatible pair already installed by Xcode. Never boot or erase a user's device.
pair=$(xcrun simctl list devices available --json | python3 -c '
import json, sys
pairs = [(runtime, d["deviceTypeIdentifier"])
         for runtime, devices in json.load(sys.stdin)["devices"].items()
         if ".iOS-" in runtime for d in devices
         if ".iPhone-" in d.get("deviceTypeIdentifier", "")]
if not pairs:
    sys.exit("No available iPhone simulator. Install an iOS runtime in Xcode.")
print(*max(pairs, key=lambda p: tuple(map(int, p[0].split(".iOS-")[1].split("-")))))
')
read -r runtime model <<< "$pair"
echo "$runtime $model"
device=$(xcrun simctl create CotoPocketProbe "$model" "$runtime")
cleanup() {
    xcrun simctl shutdown "$device" || true
    xcrun simctl delete "$device" || echo "Could not delete simulator $device" >&2
}
trap cleanup EXIT
xcrun simctl bootstatus "$device" -b
xcrun simctl install "$device" "$app"
xcrun simctl launch "$device" "$bundle"
data=$(xcrun simctl get_app_container "$device" "$bundle" data)
report="$data/Documents/probe.txt"
for ((i=0; i<90; ++i)); do
    if [[ -s "$report" ]]; then
        cat "$report"
        echo
        [[ $(cat "$report") == PASS ]] || exit 1
        exit 0
    fi
    sleep 1
done
echo "No probe result after 90 seconds" >&2
exit 1
