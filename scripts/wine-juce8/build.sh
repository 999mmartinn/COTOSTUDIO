#!/usr/bin/env bash
# Builds the dxgi/dcomp shims that let JUCE 8.0.x plug-ins paint and close under Wine.
# Usage: build.sh OUTPUT_DIR   (needs clang, lld and Wine's headers and import libraries)
set -euo pipefail
src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
out=${1:?output directory}
lib=/usr/lib/wine/x86_64-windows
flags=(--target=x86_64-w64-windows-gnu -O2 -Wall -nostdlib -nostdinc -fno-builtin
    -I/usr/include/wine/windows -I/usr/include/wine/msvcrt -isystem "$(clang -print-resource-dir)/include"
    -shared -fuse-ld=lld -Wl,--entry,DllMain)
mkdir -p -- "$out"
clang "${flags[@]}" -o "$out/dxgi.dll" "$src/dxgi.c" "$src/dxgi.def" "$lib/libkernel32.a" "$lib/libuser32.a" "$lib/libdxguid.a" "$lib/libuuid.a"
clang "${flags[@]}" -o "$out/dcomp.dll" "$src/dcomp.c" "$src/dcomp.def" "$lib/libkernel32.a"
