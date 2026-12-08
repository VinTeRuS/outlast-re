# Outlast for Android

An unofficial Android port of Outlast (2013, Red Barrels). The Windows game (OLGame.exe, Unreal Engine 3) is
statically recompiled from x86 to C and runs natively on arm64, with a small Win32 host, DXVK for Direct3D 9 and SDL2.

**No game files are included.** You need your own copy of Outlast for PC (tested with the GOG version).

## Requirements

- arm64 phone with Android 10 or newer and Vulkan 1.1
- 6 GB RAM or more (8 GB recommended)
- Tested on Pixel 6 (Mali-G78): 25-40 fps at 720p

## Install

1. Install `outlast.apk` from [Releases](../../releases).
2. From your PC install of Outlast, copy these into a folder named `game`:
   - `Binaries/Win32`, `OLGame` and `Engine`
   - an `extra` folder with these DLLs from `Binaries/Win32`: `PhysXCore.dll`, `PhysXCooking.dll`,
     `PhysXExtensions.dll`, `PhysXLoader.dll`, `NxCharacter.dll`, `APEX_Clothing_x86.dll`,
     `APEX_Destructible_x86.dll`, `ApexFramework_x86.dll`, `libogg.dll`, `libvorbis.dll`, `libvorbisfile.dll`;
     plus `msvcr100.dll` and `msvcp100.dll` (32-bit Visual C++ 2010, `C:\Windows\SysWOW64`)
3. Put the `game` folder in `Outlast/` on the phone's storage (or `Android/data/com.outlastre.game/files/`).
4. Start the app and tap **Check again**.

The gear button in the game opens the settings (resolution, upscaling, language). Logs for bug reports:
the **Send logs** button in the settings.

## Building

`tools/` and `src/native/Makefile` build the recompiled game and the native host; `android/build-apk.sh` packs the
APK. The game's executable is needed to build.

## Legal

This project contains no code or data from Outlast. Outlast is a trademark of Red Barrels; this port is not
affiliated with or endorsed by Red Barrels.
