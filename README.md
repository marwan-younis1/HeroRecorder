# HeroRecorder

A Windows audio recorder for people who work with a screen reader.

HeroRecorder records the microphone, the sound coming out of the computer, or
both at once, and writes them to one file. It is written in C++20 against
Win32, WASAPI and Windows Media Foundation, and accessibility is treated as the
main requirement rather than an afterthought: every control has an accessible
name and a mnemonic, every state change is announced once and only once, and
the whole program is usable from the keyboard.

## Features

- **Sample-accurate dual capture.** Microphone and system audio are captured
  together, event-driven through WASAPI, with the capture threads running at
  MMCSS "Pro Audio" priority.
- **Clock sync and drift compensation.** A QPC-anchored timeline keeps the two
  streams aligned: hardware-referenced silence frames are synthesised in
  system-only mode, and adaptive resampling keeps mic and system together in
  mic + system mode.
- **Lock-free ring buffers.** The real-time capture threads do no heap
  allocation and no disk I/O.
- **Resampling and surround downmix.** Hermite cubic interpolation and channel
  conversion for mono, stereo, 5.1 and 7.1 inputs at 16 kHz to 48 kHz.
- **WAV, MP3 and AAC output.** PCM WAV is written as it records; Windows Media
  Foundation converts to MP3 or AAC (`.m4a`) afterwards. Mic and system tracks
  can also be written as separate files.
- **Skip silence and normalise.** Optional silence trimming (below -45 dBFS,
  with a 200 ms hangover) and peak normalisation to -1.0 dBFS.
- **Gain, mic boost and a soft limiter.** 0 to 200 percent trackbars for
  microphone and system volume, 0 to 30 dB microphone boost, and a tanh-based
  soft limiter.
- **AI denoise.** Neural voice noise suppression with adjustable strength, and
  an automatic fallback to a built-in noise gate when the denoise DLL is not
  present. See [Licence and third-party code](#licence-and-third-party-code):
  the DLL is not distributed with this repository.
- **Recordings library.** A built-in panel with seekbar, volume, playback rate
  from 0.5x to 2.0x, reveal in Explorer, copy and Windows share.
- **Device hotplug.** Device lists follow plugging, unplugging and default
  device changes.

## Accessibility

- One speech path per message: NVDA direct speech when NVDA is running,
  otherwise UI Automation notifications, otherwise a live region. Never two
  paths for the same message, with a 1500 ms deduplication window.
- MSAA and UI Automation accessible names on every owner-drawn button, set
  before first focus and updated when state changes.
- Unique Alt+letter mnemonics on every control in the main window, the library,
  the settings dialog and the help dialogs.
- Sliders announce their value only, such as "50 percent" or "150 percent
  boost", without repeating the control name, and only once per change.
- Passive VU announcements are off by default and can be turned on in
  Preferences, General, Alerts.
- F1 opens the Keyboard Shortcuts and Accessibility dialog.

## Keyboard shortcuts

Global hotkeys work while the window is minimised and are configurable in
Preferences:

- `Ctrl + .` start or stop recording
- `Ctrl + /` pause or resume
- `Ctrl + Shift + M` mute or unmute the microphone
- `Ctrl + Shift + Up` / `Ctrl + Shift + Down` microphone volume, plus or minus
  10 percent

In the main window:

- `F1` keyboard shortcuts and accessibility help
- `Ctrl + L` recordings library, `Ctrl + ,` preferences
- `Alt + F` file menu, `Alt + H` help menu
- `Alt + M` recording mode, `Alt + I` microphone device, `Alt + S` system
  device
- `Alt + V` microphone volume, `Alt + Y` system volume, `Alt + R` refresh
  devices
- `Alt + D` AI denoise, `Alt + G` denoise strength
- `Alt + P` preview, `Alt + T` start or stop, `Alt + U` pause or resume

In the recordings library:

- `Alt + O` focus the list, `Enter` or `Space` play or pause
- `Left` and `Right` seek back or forward five seconds
- `Alt + A` play or pause, `Alt + B` stop playback
- `Alt + K` seekbar, `Alt + E` playback volume
- `Ctrl + C` copy the recording file, `Delete` delete it, `Escape` close the
  panel

## Requirements

Windows 10 or Windows 11, 64-bit.

## Install

Two builds are published for each version:

- **Installer**: `HeroRecorder_Setup_vX.Y.Z.exe`, built with Inno Setup, which
  adds Start Menu and optional desktop shortcuts.
- **Portable**: `HeroRecorder_Portable_vX.Y.Z.zip`, unpack anywhere and run
  `HeroRecorder.exe`. Settings live in `%APPDATA%\HeroRecorder`.

## Updates

HeroRecorder can check for a newer version from inside the program and offer to
download it. The check reads one small JSON file from this repository, is
silent when the machine is offline or the check fails, and never delays
startup. The format and the rules are in
[docs/UPDATER.md](docs/UPDATER.md).

## Build from source

You need CMake, Visual Studio 2022 with the C++ desktop workload, and Ninja.
From a Visual Studio 2022 Developer Command Prompt (x64):

```bat
cmake -S . -B build_v3 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build_v3
```

`build_and_package.bat` builds the release binaries, runs the test suite and
produces the installer and the portable zip in `dist\`.

The automated test suite covers the accessibility formatting and speech
deduplication, the ring buffers, resampling and surround downmix, WAV writing
and asynchronous disk I/O, Media Foundation encoding, silence skipping and
normalisation, timeline sync and drift compensation, device enumeration and
hotplug, denoise and its fallback, settings persistence, filename collision
handling, and a live dual-stream recording:

```bat
.\build_v3\HeroRecorderTest.exe
```

## Licence and third-party code

HeroRecorder's own source is Copyright (c) 2026 Marwan Younis, licensed under
the MIT License, see [LICENSE](LICENSE).

HeroRecorder's denoise stage is built on Xiph.Org's RNNoise, which is
BSD-3-Clause. The program loads it from a separate `rnnoise_stereo.dll`, a
prebuilt win-rnnoise VST2 plugin. That plugin is **not** distributed here,
because its redistribution terms are not settled: the win-rnnoise plugin is
GPLv3, and VST2 builds also carry Steinberg VST2 SDK terms that have not been
confirmed. Shipping it inside an MIT-licensed program, or inside a release
asset, would misstate what a user is allowed to do with it.

Nothing is lost by leaving it out: without the DLL, HeroRecorder falls back to
its built-in noise gate, says so in the interface, and records normally. If you
want the neural denoise, build or install win-rnnoise yourself under its own
licence and put `rnnoise_stereo.dll` next to `HeroRecorder.exe`.

## Reporting a problem

Open an issue and say which version of HeroRecorder and of Windows you are
running, what you did, and what happened. For a screen-reader problem, say
which screen reader and version.
