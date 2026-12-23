# Game files

Put the files of your own copy of **Guitar Hero: Warriors of Rock (Xbox 360)** here, so that this file exists:

```
assets/default.xex
```

For the [Android ARM64 port](../docs/technical/android-recomp.md), keep the
matching disc image as `assets/GHWoR.iso` and copy it to the device. The
build uses `assets/default.xex` and the app reads the ISO directly.

For the desktop build, the whole disc content goes in this folder. Extract it from your disc or ISO with
[extract-xiso](https://github.com/XboxDev/extract-xiso/releases).

The build needs `default.xex` (the code is recompiled from it); the game needs everything else.
The expected executable has CRC32 `62201F03` (10,006,528 bytes, title ID `41560883`); `GHWoRRecomp.exe`
warns at startup if yours is different.

Git ignores the game files in this folder.
