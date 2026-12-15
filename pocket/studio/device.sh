#!/bin/bash
set -euo pipefail

out=${1:?Pass a new output directory}
mkdir "$out"
out=$(cd "$out" && pwd)
cd "$(dirname "$0")"
xcodebuild -version
xcrun --sdk iphoneos --show-sdk-version
build=$(mktemp -d "${TMPDIR:-/tmp}/CotoDevice.XXXXXXXX")
cmake -S . -B "$build" -G Xcode \
    -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
    -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 \
    -DPOCKET_SIMULATOR_TEST=OFF -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO \
    -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_REQUIRED=NO
cmake --build "$build" --config Release --target CotoPocket --parallel 3 -- \
    -sdk iphoneos CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY=

python3 -I device_ipa.py --build "$build/CotoPocket_artefacts" "$out/CotoStudio-Pocket-unsigned.ipa"
(cd "$out" && shasum -a 256 CotoStudio-Pocket-unsigned.ipa | tee SHA256SUMS)
