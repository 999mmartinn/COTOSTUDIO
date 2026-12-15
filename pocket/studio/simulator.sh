#!/bin/bash
set -euo pipefail

out=${1:?Pass a new directory for the four PNG files}
mkdir "$out"
out=$(cd "$out" && pwd)
cd "$(dirname "$0")"
xcodebuild -version
xcrun --sdk iphonesimulator --show-sdk-version
build=$(mktemp -d "${TMPDIR:-/tmp}/CotoPocket.XXXXXXXX")
echo "Build directory: $build"
cmake -S . -DPOCKET_SIMULATOR_TEST=ON -B "$build" -G Xcode \
    -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphonesimulator \
    -DCMAKE_OSX_ARCHITECTURES="$(uname -m)" -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 \
    -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO
cmake --build "$build" --config Release --target CotoPocket --parallel 3 -- -sdk iphonesimulator
app=$(find "$build/CotoPocket_artefacts" -type d -name "*.app" -print -quit)
test -d "$app"
bundle=org.cotostudio.pocket.studio
test "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$app/Info.plist")" = "$bundle"
test "$(/usr/libexec/PlistBuddy -c 'Print :DTPlatformName' "$app/Info.plist")" = iphonesimulator

test -n "$(/usr/libexec/PlistBuddy -c 'Print :NSMicrophoneUsageDescription' "$app/Info.plist")"

# Use a compatible pair already installed by Xcode. Never boot or erase a user's device.
pair=$(xcrun simctl list devices available --json | python3 -c '
import json, sys
pairs = [(runtime, d["deviceTypeIdentifier"])
         for runtime, devices in json.load(sys.stdin)["devices"].items()
         if ".iOS-" in runtime for d in devices
         if ".iPhone-" in d.get("deviceTypeIdentifier", "")]
if not pairs:
    sys.exit("No available iPhone simulator. Install an iOS runtime in Xcode.")
preferred = [pair for pair in pairs if pair[1].endswith(".iPhone-13-Pro")]
print(*max(preferred or pairs, key=lambda p: tuple(map(int, p[0].split(".iOS-")[1].split("-")))))
')
read -r runtime model <<< "$pair"
echo "$runtime $model"
device=$(xcrun simctl create CotoPocket "$model" "$runtime")
cleanup() {
    xcrun simctl shutdown "$device" || true
    xcrun simctl delete "$device" || echo "Could not delete simulator $device" >&2
}
trap cleanup EXIT
xcrun simctl bootstatus "$device" -b
xcrun simctl status_bar "$device" override --time 09:41 --batteryLevel 100 || true
xcrun simctl install "$device" "$app"
xcrun simctl launch "$device" "$bundle"
data=$(xcrun simctl get_app_container "$device" "$bundle" data)
results="$data/Documents/PocketTest"
report="$results/result.txt"
for ((i=0; i<90; ++i)); do
    if [[ -s "$report" ]]; then
        cat "$report"
        echo
        [[ $(cat "$report") == PASS ]] || exit 1
        for name in empty ready recording; do
            cp "$results/$name.png" "$out/$name.png"
        done
        # The app leaves the last synthetic frame visible after the test.
        sleep 1
        xcrun simctl io "$device" screenshot "$out/simulator.png"
        python3 - "$out" <<'PYTHON'
import pathlib, struct, sys
folder = pathlib.Path(sys.argv[1])
names = {"empty.png", "ready.png", "recording.png", "simulator.png"}
if {f.name for f in folder.iterdir()} != names:
    sys.exit("Unexpected screenshot files")
files = set()
for name in sorted(names):
    data = (folder / name).read_bytes()
    if not data.startswith(bytes.fromhex("89504e470d0a1a0a")):
        sys.exit("Expected PNG: " + name)
    w, h = struct.unpack(">II", data[16:24])
    if w < 320 or h <= w or data in files:
        sys.exit("Unexpected dimensions or duplicate: " + name)
    print(name, w, h)
    files.add(data)
PYTHON
        exit 0
    fi
    sleep 1
done
echo "No probe result after 90 seconds" >&2
exit 1
