# CotoStudio Pocket recording prototype

This is a standalone JUCE target. The separate offline engine probe in the parent
directory does not launch this interface. The recording target needs the pinned
Tracktion/JUCE checkout, the desktop badge in Resources and CotoStudio.jpg.

## Recording

1. Open a local mono or stereo instrumental with **Abrir base**. Loading a new
   base resets the in-memory take list. Previous files remain in Documents.
2. Connect wired headphones. **Grabar** requests microphone permission and
   starts the base from zero. The first input is recorded dry. There is no live
   microphone monitoring, pitch correction or processing by desktop plugins.
3. Stop with the centre button or let the base play to the end. Use the arrows
   on **Voz seca** to choose a take. **Reproducir** plays the base and selected
   voice together. Stopping resets the playhead.
4. Look in Documents/CotoStudio Pocket/Tomas for mono 24-bit WAVs. The name
   contains a timestamp and UUID. Files keep the .partial.wav suffix until
   a normal stop and successful length, channel and rate checks. A partial can
   be auditioned in the current session if it passes those checks. A prior
   selection is retained after an interruption. File retention is manual.

## Local validation

With the desktop Linux build dependencies, Ninja and Xvfb, from the repo root:

```sh
cmake -S pocket/studio -B build/pocket-studio -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/pocket-studio --target CotoPocket --parallel 2
HOME="$(mktemp -d)" timeout 60 xvfb-run -a "build/pocket-studio/CotoPocket_artefacts/Release/CotoStudio Pocket" --selftest
```

The Linux test prints a scratch directory with generated WAVs and four UI
snapshots. It feeds deterministic buffers into the audio path without opening a
device. Omit --selftest to start the interactive application.

For a separate iOS simulator build on an Apple silicon Mac with Xcode:

```sh
cmake -S pocket/studio -B build/pocket-studio-ios -G Xcode \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphonesimulator \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO
cmake --build build/pocket-studio-ios --config Release --target CotoPocket --parallel 2 -- -sdk iphonesimulator
```

## Prototype limits

- Clips are decoded into RAM, limited to 300 seconds and 28.8 million samples
  across channels at 8–96 kHz. A stereo base at 96 kHz is limited to 150 s.
  Playback uses linear interpolation when rates differ. The mix is hard limited,
  while the WAV contains the microphone input only.
- Capture skips the reported input plus output latency at the start. The
  number of skipped samples is stored in the BWF description. Those samples
  cannot be recovered. The automatic end includes a compensation tail. Manual
  stop closes immediately. Check alignment with a physical loopback before use.
- Space is estimated at the start. A full disk can still cause failed validation.
  Force termination may leave an unfinished header. The app does not recover
  damaged files, reload sessions, or write .cotosong projects yet.
- Verify microphone permissions, routing, interruptions, memory use, timing
  and file access on iOS before relying on this for a real session.

## Simulator-only smoke test

Run `bash pocket/studio/simulator.sh /path/to/new-output-folder` on macOS with
Xcode, an iPhone runtime, CMake and Python 3. This builds a separate unsigned
variant with POCKET_SIMULATOR_TEST enabled and creates a temporary simulator.
The variant starts its synthetic test in the visible application window, checks
control bounds and audio, then holds a simulated recording frame. It never
requests the microphone. The runner checks the usage description in Info.plist.
The script saves three component snapshots and one simulator screenshot to a
new directory, and removes only the simulator that it created. The printed
build directory is retained for diagnostics. A normal build leaves this test off.
