# Burnout CRASH! for Windows (static recompilation)

An unofficial native Windows port of the Xbox Live Arcade game **Burnout CRASH!**
(title ID `58410B5D`). The game's Xbox 360 PowerPC code (`DEFAULT.XEX` and
`CRASH.DLL.XEX`) is translated into C++ with
[XenonRecomp](https://github.com/hedge-dev/XenonRecomp) and runs against a
Windows runtime written for it (`runtime/`, grown from the
[Trials HD port](https://github.com/jadekitten/trials-hd-recomp)): Direct3D 12
rendering with shaders translated from Xenos microcode, WASAPI audio, XInput and
keyboard input.

**To build and play it from your own copy of the game, download
`BurnoutCRASH-Installer-<version>.zip` from
[Releases](https://github.com/jadekitten/burnout-crash-recomp/releases), unzip it
and run `Install.bat`** (a guided installer that can also install the build
tools).

> **Legal notice.** This is a fan project. It is not affiliated with or
> endorsed by Criterion Games, Electronic Arts or Microsoft. Burnout CRASH! and
> its trademarks belong to their owners. This repository contains no game code,
> data or assets: you need your own legally obtained copy of the game, and the
> build translates it on your machine. Do not share the generated code (`ppc/`),
> the `BurnoutCrash.exe` you build or the game files. The project's own source is
> under the [MIT license](LICENSE).
>
> The MIT license covers the files in this repository only. It does not cover
> Burnout CRASH!, its code or data, or anything generated from them (such as the
> `ppc/` folder and the `BurnoutCrash.exe` built from your copy of the game), which
> remain the property of their owners. XenonRecomp and FFmpeg are under their
> own licenses.

## Status

Playable at the game's own 30 fps.

**Works**
- Menus, Road Trip, events, vehicle select, races, score breakdown, Crash
  Awards and the CrashWall (your own scores)
- Graphics, including the predicated tiling the game uses
- Sound effects and music
- Achievements (pop-up, list with F9, kept on disk), saved progress
- Keyboard (rebindable in the game with F10) and XInput controllers
- Window and borderless fullscreen, crash reports

**Offline by design.** EA's Autolog servers are gone, so the online parts are
removed: the EA sign-in is skipped, the Autolog Recommends, Challenges and
Leaderboards menu entries are hidden, and the game's Autolog text, banners and
badges are taken out (`runtime/burnout_hooks.cpp`, `runtime/lang_patch.cpp`).
Burnout CRASH! never had downloadable content.

**Known gaps**
- Not every intersection and game mode has been played through.
- Kinect features are absent.
- Needs a CPU with AVX2 and a Direct3D 12 GPU.

`PLAN.md` is the full development log, with what was fixed and how it was
checked.

## Installing

1. Download the installer zip from Releases and unzip it to a short path without
   spaces, for example `C:\Games\BurnoutCRASH-Installer`.
2. Double-click `Install.bat`.
3. If build tools are missing, press **Install missing tools**. It installs
   Visual Studio 2022 Build Tools (C++, clang-cl, CMake), Git for Windows and
   Python from their official sources through winget. You can also use the Get
   it links and press **Check again**.
4. Pick your Burnout CRASH! package (the XBLA package file, usually in
   `58410B5D\000D0000\`) and an install folder, then press **Install**. The
   first build takes 15 to 30 minutes.

The installer unpacks and decrypts your package, translates the game, compiles it
and copies `BurnoutCrash.exe` with the FFmpeg DLLs to the install folder, with
desktop and Start menu shortcuts. It can be run again after an update or a
failure; finished steps are skipped. `work\install.log` has the details.

## Playing

Default keys: Up/W accelerate, Down/S brake and reverse, Left/A and Right/D
steer, Space = A (confirm, detonate the Crashbreaker), Backspace = B, X, Y,
Enter = Start, Escape = Back, Q/E = LB/RB, I/J/K/L = d-pad.

- **F10** opens the Controls screen, where every key can be rebound (saved in
  `userdata\keys.ini`, which can also be edited by hand).
- **F9** opens the achievement list.
- **F8** moves the sound to the next output device (saved as `audio_device` in
  `userdata\settings.ini`).
- **F11** or Alt+Enter toggles borderless fullscreen.

Saves, settings, achievements, the log (`burnout.log`) and crash reports
(`crash_<date>_<time>.txt`) are in the `userdata` folder next to
`BurnoutCrash.exe`.

## Reporting problems

Open an issue with your Windows version, CPU and GPU, what you did, and the
files `userdata\burnout.log` and (after a crash) `userdata\crash_<date>_<time>.txt`.
Please don't attach game files or anything from `ppc/`.

## Developer notes

### Layout

```
game/                 unpacked package (not redistributable, not in this repository)
config/*.toml.in      recompiler config templates (regen.sh fills in 'functions')
config/hints_*.txt    manual case counts for switches switchscan can't bound
config/leaf_*.txt     leaf functions missing from .pdata
ppc/                  generated C++ (regen.sh), not in this repository
runtime/              the Windows runtime (kernel, XAM, memory, files, GPU, window, audio)
runtime/burnout_hooks.cpp   game-specific fixes and the Autolog removal
runtime/lang_patch.cpp      removes Autolog text from the game's LANG files on load
tools/installer/      the installer (WPF, PowerShell)
tools/stfs_extract.py STFS (LIVE/CON/PIRS) package unpacker
tools/xex_image.py    decrypts and decompresses a XEX into a memory image
tools/switchscan/     jump table detector used instead of XenonAnalyse
tools/leafscan.py     finds vtable-only leaf functions missing from .pdata
tools/recomp_patches/ changes made to XenonRecomp (new instructions)
tools/make_release.ps1  builds the installer release zip
```

### Building by hand

From a folder with the game unpacked to `game/` (`python -I tools/stfs_extract.py
<package> game`), XenonRecomp at commit `ddd128b` with
`tools/recomp_patches/xenonrecomp.patch` applied in `XenonRecomp/`, and the
FFmpeg 8.1 LGPL shared build in `thirdparty/ffmpeg/`:

```
tools\build_tools.bat     builds XenonRecomp and SwitchScan into build\recomp
bash regen.sh             translates both modules into ppc/
tools\build.bat           compiles build\game\BurnoutCrash.exe
```

The builds use half the CPU cores at below-normal priority; set `BURNOUT_JOBS`
to change that.

### Debugging options

Set as environment variables: `BURNOUT_LOG=2` (trace output),
`BURNOUT_CAPTURE_EVERY=<s>` (saves the game's own frames to
`userdata\capture_*.bmp`), `BURNOUT_SCRIPT=<s>:<vk>,...` (scripted key presses),
`BURNOUT_UI_LOG=1` (logs UI lookups), `BURNOUT_HEADLESS=1`,
`BURNOUT_DUMP_SHADERS=1`. F12 captures the next frame's resolves to
`userdata\capture\`.
