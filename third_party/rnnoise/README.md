# RNNoise

`LICENSE` in this folder is the licence of Xiph.Org's RNNoise library:
BSD 3-Clause, Copyright (c) 2007-2017, 2024 Jean-Marc Valin, 2023 Amazon,
2017 Mozilla, 2005-2017 Xiph.Org Foundation, 2003-2004 Mark Borgerding.

HeroRecorder's denoise stage is built on that library. Once the denoiser is
built and linked from Xiph RNNoise directly, the library and this licence travel
together as vendored third-party code.

Earlier builds did not link RNNoise directly: they loaded a prebuilt
win-rnnoise VST2 plugin, `rnnoise_stereo.dll`. That plugin is **not**
distributed in this repository and is not shipped in any release. Its terms are
not settled - the win-rnnoise plugin is GPLv3, and VST2 builds also carry
Steinberg VST2 SDK terms that have not been confirmed - so bundling it inside
an MIT-licensed program would misstate what a user is allowed to do with it.

If RNNoise is not available at runtime, HeroRecorder falls back to its built-in
noise gate, says so in the interface, and records normally.
