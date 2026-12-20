#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include "audio_types.hpp"

namespace herorecorder {

struct RecordingPaths {
    std::wstring mainPath;
    std::wstring micPath;
    std::wstring sysPath;
    std::wstring tempMainWav;
    std::wstring tempMicWav;
    std::wstring tempSysWav;
    std::wstring mainExt; // resolved output file extension (e.g. "mp3", "m4a", "wav")
};

struct AppSettings {
    std::wstring savePath{L""};
    std::wstring mode{L"Mic + System Audio"};
    std::wstring format{L"MP3"};
    std::wstring bitrate{L"192k"};
    uint32_t sampleRate{48000}; // 16000, 22050, 32000, 44100, 48000 Hz
    int countdownSeconds{0};
    std::wstring filenamePattern{L"Rec_{type}_{date}_{time}"};
    std::wstring hotkeyRec{L"ctrl+."};
    std::wstring hotkeyPause{L"ctrl+/"};
    std::wstring hotkeyMute{L"ctrl+shift+m"};
    std::wstring hotkeyVolUp{L"ctrl+shift+up"};
    std::wstring hotkeyVolDown{L"ctrl+shift+down"};
    bool enableDenoise{true};
    int denoiseStrength{100}; // 0 to 100% (rnnoise_mix)
    int micBoostDb{0}; // 0 dB to +30 dB
    bool separateTracks{false};
    bool autoOpenLibrary{true};
    bool revealInFolderAfterSave{false};
    bool promptOpenLibrary{true};
    bool playBeeps{true};
    bool announceLevelContinuously{false};
    bool confirmDelete{true};
    std::wstring libraryPlaybackRate{L"1.0x"};
    int micVolume{100};    // 0 to 200%
    int systemVolume{100}; // 0 to 200%
    std::wstring lastMicDevice{L""};
    std::wstring lastSysDevice{L""};
    std::wstring captureScope{L"system"}; // "system" or "apps" (INI key: capture_scope)
    std::vector<std::wstring> captureApps{};
    // Milliseconds added to the microphone while per-app capture is active, so the
    // mic-to-system offset matches full-system loopback (range 0 to 500 ms; 0 disables it).
    // 10 ms is the measured value on the built-in Realtek devices under the current
    // controller (compensated per-app lands about 2 ms from baseline). A wireless headset
    // needs its own measurement.
    int perAppMicDelayMs{10};
    int libraryVolume{70};

    // Updater settings (INI keys: update_manifest_url, update_skipped_version)
    std::wstring updateManifestUrl{L"https://raw.githubusercontent.com/marwan-younis1/HeroRecorder/main/version.json"};
    std::wstring updateSkippedVersion{L""};

    // Legacy fields retained for backwards tolerance / ABI compatibility
    bool skipSilence{false};
    bool normalizeAudio{false};

    // Populated once in plain text if one-time JSON -> INI migration fails
    std::wstring migrationNotice{};

    RecordMode get_record_mode() const noexcept {
        if (mode == L"Mic Only") return RecordMode::MicOnly;
        if (mode == L"System Audio Only" || mode == L"System Only") return RecordMode::SystemOnly;
        return RecordMode::MicAndSystem;
    }

    OutputFormat get_output_format() const noexcept {
        if (format == L"MP3") return OutputFormat::MP3;
        if (format == L"AAC") return OutputFormat::AAC;
        return OutputFormat::WAV;
    }

    static std::wstring get_default_save_path();
    static std::wstring get_preview_dir();
    static std::wstring get_settings_file_path();
    static std::wstring get_legacy_settings_file_path();
    static RecordingPaths resolve_recording_paths(const AppSettings& settings, const std::wstring& customBaseName = L"", bool isPreview = false);
    RecordingPaths resolve_recording_paths(const std::wstring& customBaseName = L"", bool isPreview = false) const {
        return resolve_recording_paths(*this, customBaseName, isPreview);
    }

    bool load(const std::wstring& filePath = L"");
    bool save(const std::wstring& filePath = L"") const;
};

} // namespace herorecorder
