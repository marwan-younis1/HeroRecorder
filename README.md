# HeroRecorder

A Windows audio recorder built for people who use a screen reader.

HeroRecorder records the microphone, the sound coming out of the computer, or
both together, and writes them to one file. Every control announces its name
and its value, every action has a keyboard shortcut, and nothing in the app
depends on seeing the screen.

## Features

- Record the microphone, the system output, or both mixed into one file.
- Per-application capture: record the sound of the applications you choose,
  such as a browser or a media player, instead of everything the computer
  plays.
- A sync offset per source, in milliseconds, so a track that arrives late can
  be lined up with the others. Zero means no adjustment. The value is set from
  a measurement, the way OBS's sync offset works, and should be reset and
  measured again when the audio device changes.
- RNNoise noise suppression.
- Skip silence and loudness normalisation.
- Settings stored in a plain `settings.json`.

## Accessibility

HeroRecorder is designed screen-reader first, for NVDA, JAWS and Narrator.

- Sliders announce their name once and then their value, instead of repeating
  the whole label on every step.
- F1 opens the list of shortcuts.
- The whole app is usable from the keyboard.

## Requirements

Windows 10 or Windows 11, 64-bit.

## Install

Download the latest `HeroRecorder_Setup_vX.Y.Z.exe` from
[Releases](https://github.com/marwan-younis1/HeroRecorder/releases), or take the
portable zip, which runs without installing anything.

## Updates

HeroRecorder can check for a newer version from inside the program and offer to
download it. The check reads one small JSON file from this repository and does
nothing else: it is silent when the machine is offline or the check fails, and
it never delays startup. How it works, and how a release is published, is
described in [docs/UPDATER.md](docs/UPDATER.md).

## Build from source

Requirements: CMake 3.20 or newer and Visual Studio 2022 with the C++ desktop
workload.

```
cmake -S . -B build -A x64
cmake --build build --config Release
```

The executable is written under `build`. `build_and_package.bat` produces the
installer and the portable zip.

## Licence

The HeroRecorder source is MIT licensed, see [LICENSE](LICENSE).

`rnnoise_stereo.dll` is RNNoise, copyright Xiph.Org and contributors, released
under the BSD 3-Clause licence. Its licence text is in
[third_party/rnnoise/LICENSE](third_party/rnnoise/LICENSE), and it must travel
with every copy of the program, installer included.

## Reporting a problem

Open an issue and say which version of HeroRecorder and of Windows you are on,
what you did, and what happened. If it is a screen-reader problem, say which
screen reader and version.
