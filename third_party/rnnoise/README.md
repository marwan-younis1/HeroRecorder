# RNNoise (Vendored)

This folder contains the C library sources, public header, trained model data,
and BSD-3-Clause licence (`COPYING` / `LICENSE`) vendored from Xiph.Org's
RNNoise repository:

- Upstream repository: https://github.com/xiph/rnnoise
- Pinned upstream commit: `6cbfd53eb348a8d394e0757b4025c6ded34eb2b6` (tag `v0.1.1`)
- Licence: BSD-3-Clause (`COPYING`, also mirrored in `LICENSE`)

Only the files required to compile `rnnoise` as a static C library are kept
(`include/rnnoise.h`, `src/*.c`, `src/*.h`, and `COPYING`). Autotools scripts,
training scripts, examples, and documentation files were omitted. Local MSVC
compatibility change: five C99 stack VLAs in `src/celt_lpc.c` and `src/pitch.c`
are guarded with `#ifdef _MSC_VER` using `_alloca`.

HeroRecorder compiles and links this library statically into `HeroRecorder.exe`
and `HeroRecorderTest.exe`. No external RNNoise or VST2 DLL is required or
distributed. If RNNoise state allocation fails at runtime, HeroRecorder falls
back to its built-in noise gate, announces the fallback in the interface, and
records normally.
