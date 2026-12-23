# GHWoR static recompilation on Android ARM64

The experimental Android host builds your Xbox 360 executable into
`libghwor.so` and launches it with the data on your local disc image.
It uses the ReXGlue Xenos Vulkan renderer, SDL3 audio and SDL3 gamepads.
The desktop launcher and mods are outside this build.

## Try the debug APK

Use an ARM64 device with Android 13 (API 33) or later and a compatible
Vulkan driver. Allow room for the ISO on the device. The tested disc image
is 7,838,695,424 bytes. From the repository root with a device connected,
run these commands after building the APK.

```sh
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
adb push assets/GHWoR.iso /sdcard/Download/GHWoR.iso
adb logcat -s GHWOR
```

Open **GHWoR** and choose the local ISO in Downloads each time you start
the app. The picker grants read access to that file. No all-files access
is needed. The provider must supply a regular file that supports memory
mapping. Download cloud files to local storage first.

To skip the picker, place `GHWoR.iso` directly in the app's external
files directory, normally `/sdcard/Android/data/com.p4z8n1vr.ghwor/files/`.
If `homebrew-iso-path.txt` or `iso-path.txt` exists there, the app runs
the corresponding diagnostic instead. Move those files aside to launch
the game. Only the standalone diagnostic APK declares all-files access.

Connect an SDL-compatible controller. The game sees a guitar with the
GH3 layout. Touch controls are unavailable. Android Back requests exit.
The game keeps its user and cache files separate from the runtime tests.

## Check startup

These log messages mark separate steps in a successful launch.

```text
GHWoR loaded title=41560883 entry=822CB0A0, disc data readable
GHWoR main thread started
GHWoR first guest frame presented
```

The loader checks the disc format, the size and CRC32 of `default.xex`,
file bounds, the title ID and the compiled function map. It reads the asset
index through the game's filesystem before starting the main thread.
The last message means Vulkan presented guest output. Gameplay, input
and audio timing still need on-device verification.

## Build locally

Use Linux x86-64 with the submodules initialized. Build the ReXGlue host CLI
at `thirdparty/rexglue-sdk/out/linux-amd64/Release/rexglue` and the Android
SDK libraries at `thirdparty/rexglue-sdk/out/android-arm64` first. The app also
uses the SDK headers generated in `out/build/android-arm64/include` under the SDK.
Use the Android SDK, NDK and CMake versions in `android/app/build.gradle.kts`.

Put [the supported executable](../../assets/README.md) from the same disc
in `assets/default.xex`. Rebuild the SDK's Android base library to include
the read-only document descriptor support. Run from the repository root.

```sh
cmake --build thirdparty/rexglue-sdk/out/build/android-arm64 --target rexbase -j2
python3 android/homebrew/generate.py
cd android
./gradlew -PghworRecomp=true :app:assembleDebug
```

CMake checks the executable digest before running ReXGlue with
`android/ghwor_manifest.toml`. Both platforms use `ghwor_analysis.toml` and
`ghwor_functions_auto.toml`. Six polling loops share their addresses in
`hooks/thread_waits.toml`. Android checks for shutdown inside these loops
and sleeps briefly during long waits to avoid tying up CPU cores.
The Android sources go to `generated/android`, separate
from `generated/default`. The generated symbols stay local to their library
so that the homebrew test in `libmain.so` keeps its own entry point.

The output is `android/app/build/outputs/apk/debug/app-debug.apk`. Keep the
APK and generated code local. The APK contains code derived from your copy
of the game. The original XEX and disc files stay outside the APK.

## Run the runtime tests

Cancel the picker to run the built-in homebrew and function registration
tests. Check `adb logcat -s GHWOR` for the following line on the supported
build.

```text
PASS GHWOR ARM64 mappings=27329 entry=822CB0A0 leaf=825E78F0
```

The test uses three 76-byte records to check indexing and big-endian loads.
The success dialog also reports the result after the other runtime tests pass.
Omit `-PghworRecomp=true` to build the original homebrew tests without the game.
