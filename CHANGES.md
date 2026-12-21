# HeroRecorder changes

## 3.0.1 - first public release

The version published here. What it does, in the order a user meets it:

- Records the microphone, the system output, or both at once, aligned by a QPC
  timeline with drift compensation.
- Records individual applications as well: a Capture box and a checklist of
  running apps on the main window, with a per-source delay of 10 ms by default
  so the microphone stays in step.
- Writes PCM WAV as it records, then converts to MP3 or AAC through Windows
  Media Foundation. Separate microphone and system tracks are optional.
- Optional silence skipping and peak normalisation, gain, microphone boost and
  a soft limiter.
- Neural denoise on Xiph.Org's RNNoise, with a built-in noise gate as the
  fallback.
- A recordings library with seek, volume, playback rate, reveal in Explorer and
  copy, and an update check that offers a newer version from inside the app.

Changed since the 3.0.0 build: the capture choice moved onto the main window,
per-app delay defaulted to 10 ms, the update dialog opens once per session when
idle, M4A and AAC play back through a Media Foundation fallback, announcements
are shorter, the interface got a DPI-scaling pass, and a code audit went over
lifetimes, races, error handling and buffer bounds. 32 automated tests pass on
this build.

The entries below are the engineering log, newest first.

# HeroRecorder changes

## 3.0.1

- Updater: opens the Update dialog automatically once per session when a new version is found and the app is idle (never during startup, recording, preview, or countdown).
- Screen-reader speech: shortened announcements and visible dialog text to state what changed rather than narrating instructions or shortcuts.
- Stability pass: fixed thread-lifetime, handle/COM cleanup, error-handling, and synchronisation bugs across capture, pipeline, settings, updater, and UI.
- Sync and resampler rework: replaced the drift controller with a PI controller and click-free continuous resampler, added SPSC-safe pause/resume buffer draining, and set the per-app microphone delay default to 10 ms.
- Visual redesign: updated the main window and Preferences dialog with a DPI-aware dark card layout, aligned control grids, a single status pill, a collapsible preview strip, per-tab dialog sizing, and a two-column keyboard shortcuts list.
- Playback and limiting: fixed M4A (AAC) playback in the Recordings Library via Media Foundation decoding, and applied the soft limiter in System-Only mode.

## 3.0.0 - first public release

The first version published here. What it does, in the order a user meets it:

- Records the microphone, the system output, or both at once, and keeps the two
  streams aligned with a QPC timeline and drift compensation.
- Writes PCM WAV as it records, then converts to MP3 or AAC through Windows
  Media Foundation. Separate mic and system tracks are optional.
- Optional silence skipping and peak normalisation.
- Microphone and system gain, microphone boost, and a soft limiter.
- Neural denoise when an RNNoise plugin is available, with a built-in noise gate as the fallback. The plugin is not bundled in this repository, so a build from source uses the gate until one is provided.
- A recordings library with seek, volume, playback rate, reveal in Explorer and
  copy.
- Device hotplug: the device lists follow plugging, unplugging and default
  device changes.
- Screen-reader work throughout: one speech path per message, accessible names
  on owner-drawn controls, mnemonics on every control, sliders that announce
  their value without repeating their name, and an F1 help dialog.
- Built-in update check: runs once in the background after startup (or manually
  from Help > Check for Updates), announces available updates without stealing
  focus so you can press Ctrl+Shift+U to review, downloads with SHA-256 digest
  verification, and never runs anything by itself.

The entries below are the engineering log for this version, newest first.

## Engineering log

- `native/src/ui/settings_dialog.cpp` (`show_key_capture_dialog`): Handled `WM_CLOSE` and `IDCANCEL` via subclassing, pumped messages with `IsDialogMessageW`, set `running = false` on close/Escape, and added support for `VK_OEM_MINUS`, `VK_OEM_PLUS`, and arrow keys (`VK_UP`, `VK_DOWN`, `VK_LEFT`, `VK_RIGHT`).
- `native/src/engine/audio_device_manager.cpp` (`AudioDeviceManager::shutdown`): Moved `notificationClient_` and `enumerator_` to locals under `mutex_` and detached/unregistered outside the lock to eliminate the ABBA deadlock with `OnDefaultDeviceChanged`.
- `native/src/ui/app_window.cpp` (`AppWindow::init` / `AppWindow::WindowProc` `WM_APP_RECORDING_FINISHED`): Posted `WM_APP_RECORDING_FINISHED` with `wParam = 1` from the error state callback and preserved the `ERROR` status instead of setting `SAVED` when `wParam == 1`.
- `native/src/ui/app_window.cpp` (`AppWindow::start_preview`): Checked `pipeline_.start_recording(previewSettings)` before flipping UI state, keeping the Preview/Record buttons intact, announcing `"Unable to start preview"` as `ERROR`, and keeping focus on `hBtnPreview_` on failure.
- `native/src/ui/app_window.cpp` (`AppWindow::start_countdown_or_record`, `AppWindow::on_timer_tick`): Replaced the function-static `lastCountdownTick` with the `lastCountdownTick_` member initialized at countdown start so every countdown's first second is full length.
- `native/src/ui/app_window.cpp` (`AppWindow::on_record_clicked`): Refused to start a new recording or countdown while `pipeline_.state() == EngineState::Stopping`.
- `native/src/engine/audio_pipeline.hpp`, `native/src/engine/audio_pipeline.cpp`, `native/src/ui/app_window.hpp`, `native/src/ui/app_window.cpp` (`AudioPipeline::finalize_sync`, `AppWindow::WindowProc`, `AppWindow::shutdown_subsystems`): Added `AudioPipeline::finalize_sync()`, handled `WM_QUERYENDSESSION` (cancel countdown/preview, join `stopWorkerThread_`, call `finalize_sync()`, save settings), and performed idempotent shutdown in `WM_ENDSESSION` when `wParam != FALSE`.
- `native/src/engine/settings.hpp`, `native/src/engine/settings.cpp` (`AppSettings::filenamePattern`, `AppSettings::resolve_recording_paths`): Changed default `filenamePattern` to `Rec_{type}_{date}_{time}`, fixed empty-pattern fallback before `{type}` append, and added non-throwing `std::error_code` collision suffix loop checking main, mic, sys, and temp WAV paths.
- `native/src/engine/audio_pipeline.cpp` (`AudioPipeline::start_recording`): Replaced duplicated path/date/pattern logic with `AppSettings::resolve_recording_paths`, only calling `get_foreground_window_title_clean()` when `{title}` is in the pattern, and removed unused local helpers.
- `native/src/engine/rnnoise_engine.hpp`, `native/src/engine/audio_pipeline.hpp`, `native/src/engine/audio_pipeline.cpp` (`RnnoiseEngine::initialize`, `RnnoiseEngine::process`, `AudioPipeline::start_recording`): Primed `fifoOut_` when `sampleRate_ != 48000`, made `block48k_` a reusable member buffer, initialized `rnnoise_` only when mic is used and denoise is enabled, recorded `rnnoiseFallbackActive_` on DLL load failure, and shut down `rnnoise_` on abort or early writer-open failure.
- `native/src/engine/audio_pipeline.cpp` (`AudioPipeline::mixer_thread_proc`): Applied `AudioSoftLimiter::limit` to the separate mic track in the mixer loop and shutdown drain loop without altering the mix or sync code.
- `native/src/engine/dsp_filter.hpp` (`AudioSoftLimiter::limit`, `NoiseGateFilter::set_strength`, `NoiseGateFilter::process_stereo_frame`): Returned `0.0f` for NaN inputs in `AudioSoftLimiter::limit` and scaled the noise gate gain smoothing coefficient by `sampleRate_`.
- `native/src/engine/mf_audio_writer.hpp` (`MfAudioWriter::finalize_and_close`, `MfAudioWriter::convert_wav_to_compressed`): Parsed RIFF/WAVE chunks dynamically instead of assuming 44 bytes, used 64-bit offsets/sizes (`_fseeki64`, `uint64_t`) for >4 GB safety, and checked/reported read, write, and `Finalize()` errors.
- `native/src/test_harness.cpp` (`test_default_filename_pattern_and_collision_suffix`): Added unit test covering default `filenamePattern`, empty-pattern fallback, and `" (2)"` / `" (3)"` collision suffix resolution.
- `native/src/engine/rnnoise_engine.hpp`, `native/src/ui/app_window.hpp`, `native/src/ui/app_window.cpp` (`RnnoiseEngine::is_dll_available`, `AppWindow::update_denoise_availability_ui`, `AppWindow::start_recording_now`): Added `update_denoise_availability_ui()` called from `create_controls()` and `sync_ui_from_settings()` to show `"AI &Denoise (Gate)"` and its accessible fallback name when `rnnoise_stereo.dll` is missing, and announced `"RECORDING (Noise gate fallback)"` with the spoken fallback message once on recording start.
- `native/src/ui/app_window.cpp` (`get_listbox_text`, recordings list & preview handlers): Queried `LB_GETTEXTLEN` before `LB_GETTEXT` instead of using a fixed `MAX_PATH` buffer.
- `native/src/ui/app_window.cpp` (`AppWindow::WindowProc` `WM_DRAWITEM`): Restored the previous DC font via `SelectObject(hdc, oldFont)` after `DrawTextW`.
- `native/src/ui/settings_dialog.cpp` (`DialogContext`, `PageProc`, `SettingsWndProc`, `SettingsDialog::show`): Replaced leaked `static HBRUSH` handles with `DialogContext` brushes deleted after `DestroyWindow`, and bypassed `IsDialogMessageW` for `VK_ESCAPE`/`VK_RETURN` when a combobox dropdown is open so Escape closes the dropdown and Enter commits the selection.
- `native/src/engine/media_player.hpp` (`NativeMediaPlayer::open`, `NativeMediaPlayer::is_playing`, `NativeMediaPlayer::current_file`, `NativeMediaPlayer::seek_internal`): Fixed zero-duration inverted clamp in `seek_internal`, updated `is_playing()` to mark `PlayerState::Stopped` on playback completion, cleared `filePath_` on failed `open()`, and returned `current_file()` by value.
- `native/src/engine/audio_device_manager.cpp` (`AudioDeviceManager::on_default_device_changed`, `create_device_info`, `AudioDeviceManager::get_device_by_id`): Handled null `pwstrDeviceId`, verified `var.vt == VT_LPWSTR` before reading `PROPVARIANT`, and skipped non-`DEVICE_STATE_ACTIVE` endpoints in `get_device_by_id`.
- `README.md`: Updated automated test count from 20 to 21.
- `native/src/engine/dsp_filter.hpp` (`NoiseGateFilter::set_sample_rate`, coefficient getters): Added `set_sample_rate(float)` to store the sample rate and recompute attack/release/gain-smoothing coefficients.
- `native/src/engine/rnnoise_engine.hpp` (`RnnoiseEngine::initialize`, `RnnoiseEngine::sample_rate`): Updated `initialize()` to call `fallbackGate_.set_sample_rate(static_cast<float>(sampleRate_))` and added `sample_rate()` getter.
- `native/src/engine/audio_pipeline.hpp`, `native/src/engine/audio_pipeline.cpp` (`AudioPipeline::set_live_denoise`, `AudioPipeline::start_recording`, `AudioPipeline::mixer_thread_proc`, `AudioPipeline::stop_recording`): Tracked `activeSampleRate_` and `rnnoiseInitialized_` under `rnnoiseMutex_` so toggling denoise on mid-recording re-initializes `rnnoise_` at the active target sample rate safely.
- `native/src/test_harness.cpp` (`test_noise_gate_sample_rate_coefficients`): Added unit test verifying `NoiseGateFilter` coefficients differ between 48000 Hz and 44100 Hz and update via `set_sample_rate()`.
- `README.md`: Updated automated test count from 21 to 22.
