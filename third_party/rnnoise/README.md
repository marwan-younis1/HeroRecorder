# RNNoise

`LICENSE` in this folder is the licence of Xiph.Org's RNNoise library:
BSD 3-Clause, Copyright (c) 2007-2017, 2024 Jean-Marc Valin, 2023 Amazon,
2017 Mozilla, 2005-2017 Xiph.Org Foundation, 2003-2004 Mark Borgerding.

HeroRecorder's denoise stage is built on RNNoise. The program does not link it
directly: it loads a separate `rnnoise_stereo.dll`, a prebuilt win-rnnoise
VST2 plugin.

**That DLL is not part of this repository and is not shipped in any release.**
Its redistribution terms are not settled - the win-rnnoise plugin is GPLv3, and
VST2 builds also carry Steinberg VST2 SDK terms that have not been confirmed -
so distributing it inside this MIT-licensed program would misstate what a user
is allowed to do with it.

Without the DLL, HeroRecorder falls back to its built-in noise gate and records
normally; it says so in the interface when denoise is engaged. Anyone who wants
the neural denoise can build or install win-rnnoise under its own licence and
place `rnnoise_stereo.dll` next to `HeroRecorder.exe`.
