# CotoStudio Pocket engine probe

This standalone target exercises the shared code without the desktop app, plugin
SDKs, collaboration, live audio devices or microphone permission. It runs once.
A successful probe checks the following.

- CotoReverb produces a delayed signal from an impulse at 48 kHz in 128-frame blocks.
- A generated WAV imports as FLAC. The project transfers into a second store with
  the same song SHA-256 and the same audio fingerprint.
- Tracktion opens that copy for editing. A synthetic external plugin descriptor
  survives with its test state and no loaded instance, both on import and after saving and reopening
  the edit offline. All plugin hosts are off.

This is an offline smoke test. The take is in the audio manifest. There is no
playlist playback, physical recording, screen, real plugin or latency measurement.

## iOS Simulator

Use a Mac with Xcode selected, an installed iOS runtime with an available iPhone
simulator, CMake 3.22+ and Python 3. From the repository root run

```sh
git -c url.https://github.com/.insteadOf=git@github.com: submodule update --init --recursive --checkout --depth 1
bash pocket/simulator.sh
```

The script uses the [CMake iOS toolchain](https://cmake.org/cmake/help/latest/manual/cmake-toolchains.7.html#cross-compiling-for-ios-tvos-visionos-or-watchos)
and an unsigned simulator build. It prints the temporary build path, creates a
fresh simulator from an installed device type and runtime, launches the app,
waits for PASS in its Documents folder and shuts down and deletes only that simulator on exit.
The build directory remains for diagnosis. A timeout or any other report fails.

The staging branch contains no simulator workflow. A separate QA branch adds
a single macOS job triggered on creation of that branch. Keep these QA
branches separate from the desktop release branch. The job requires no
signing credentials or uploads.

## Linux validation

Use the desktop Linux build dependencies, Ninja and Xvfb with the same pinned
submodules. From the repository root run

```sh
cmake -S pocket -B build/pocket -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/pocket --target CotoPocketProbe --parallel 2
HOME="$(mktemp -d)" timeout 90 xvfb-run -a build/pocket/CotoPocketProbe_artefacts/Release/CotoPocketProbe
```

Expect PASS and exit status 0. Linux checks only the shared code. Simulator
build, startup and file access must still be verified with Xcode.
