#pragma once

#include <windows.h>
#include <commctrl.h>
#include <string>
#include <vector>
#include <deque>
#include <memory>
#include <mutex>
#include <condition_variable>
#include "../engine/audio_types.hpp"
#include "../engine/settings.hpp"
#include "../engine/audio_device_manager.hpp"
#include "../engine/audio_pipeline.hpp"
#include "../engine/media_player.hpp"
#include "../engine/sound_manager.hpp"
#include "../engine/update_checker.hpp"
#include "settings_dialog.hpp"

namespace herorecorder {

class AppWindow {
public:
    AppWindow();
    ~AppWindow();

    bool create(HINSTANCE hInstance, int nCmdShow);
    int run();

    void on_seek_changed(int posMs);
    void on_seek_interactive(int posMs);
    void update_seek_time_label(int curMs, int totalMs);
    void set_user_dragging_seek(bool dragging) { isUserDraggingSeek_ = dragging; }
    void on_play_selected();
    void on_play_pause_clicked();
    void on_stop_playback();
    void on_open_folder();
    void on_show_in_folder();
    void on_share_selected();
    void on_delete_selected();
    void copy_selected_recording_file();
    void show_library_context_menu(int x, int y);
    NativeMediaPlayer& player() noexcept { return player_; }

private:
    static LRESULT CALLBACK StaticWindowProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT WindowProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void create_controls();
    void create_fonts();
    void apply_fonts();
    void update_layout();
    int s(int dip) const noexcept { return MulDiv(dip, static_cast<int>(dpi_), 96); }
    void refresh_devices();
    void sync_ui_from_settings();
    void sync_settings_from_ui();
    void update_denoise_availability_ui();
    void refresh_capture_apps_list();
    void update_capture_apps_layout();
    void on_capture_scope_changed();

    void on_record_clicked();
    void on_pause_clicked();
    void on_stop_clicked();
    void on_preview_clicked();
    void on_settings_clicked(int initialTab = 0);
    void on_library_clicked();
    void on_toggle_mic_mute();
    void on_adjust_mic_volume(int delta);
    void show_shortcuts_help_dialog();
    void on_timer_tick();
    void start_update_check(bool isManual);
    void maybe_show_pending_auto_update_prompt();
    void show_update_prompt();
    void start_update_download(const UpdateAsset& asset, bool isInstaller);
    void show_download_finished_prompt(const UpdateDownloadResult& res, bool isInstaller);

    // Countdown & Recording
    void start_countdown_or_record();
    void start_recording_now();
    void start_preview();
    void stop_preview();

    // Library operations
    void refresh_recordings_list();
    void on_volume_changed(int vol);
    void update_playback_ui_visibility(bool isVisible);

    void register_hotkeys();
    void unregister_hotkeys();
    void shutdown_subsystems();
    void set_status(const std::wstring& status, const std::wstring& speechText = L"", bool quiet = false);
    void set_button_label(HWND hBtn, const wchar_t* label);

    HINSTANCE hInstance_{nullptr};
    HWND hWnd_{nullptr};
    UINT dpi_{96};

    // Main Panel Controls
    HWND hLblMode_{nullptr};
    HWND hComboMode_{nullptr};
    HWND hLblMic_{nullptr};
    HWND hComboMic_{nullptr};
    HWND hLblMicVolStatic_{nullptr};
    HWND hSliderMicVol_{nullptr};
    HWND hLblMicVol_{nullptr};

    HWND hLblSys_{nullptr};
    HWND hComboSys_{nullptr};
    HWND hLblSysVolStatic_{nullptr};
    HWND hSliderSysVol_{nullptr};
    HWND hLblSysVol_{nullptr};

    HWND hBtnRefreshDev_{nullptr};
    HWND hLblCapture_{nullptr};
    HWND hComboCapture_{nullptr};
    HWND hListCaptureApps_{nullptr};
    HWND hLblDenoiseStatic_{nullptr};
    HWND hLblDenoiseStrengthStatic_{nullptr};
    std::vector<CaptureAppRow> captureAppRows_;
    bool populatingCaptureApps_{false};
    bool isCaptureAppsExpanded_{false};

    HWND hChkDenoise_{nullptr};
    HWND hSliderDenoise_{nullptr};
    HWND hLblDenoise_{nullptr};

    HWND hLblTimer_{nullptr};
    HWND hLblStatus_{nullptr};
    HWND hLblVuLevel_{nullptr};
    HWND hLiveRegion_{nullptr};

    HWND hBtnPreview_{nullptr};
    HWND hBtnRecord_{nullptr};
    HWND hBtnPause_{nullptr};

    // Library Panel Controls
    HWND hLblLibraryHeader_{nullptr};
    HWND hListRecordings_{nullptr};
    HWND hLblSeek_{nullptr};
    HWND hSliderSeek_{nullptr};
    HWND hLblSeekTime_{nullptr};
    HWND hSliderVol_{nullptr};
    HWND hBtnPlay_{nullptr};
    HWND hBtnStopAudio_{nullptr};
    HWND hLblVol_{nullptr};

    HMENU hMenuBar_{nullptr};

    // GDI Resources
    HFONT hFontMain_{nullptr};
    HFONT hFontSection_{nullptr};
    HFONT hFontLarge_{nullptr};
    HFONT hFontStatus_{nullptr};
    HFONT hFontHeader_{nullptr};
    HFONT hFontSubtitle_{nullptr};
    HBRUSH hBrushBg_{nullptr};
    HBRUSH hBrushHeader_{nullptr};
    HBRUSH hBrushCard_{nullptr};
    HBRUSH hBrushWell_{nullptr};
    HBRUSH hBrushBorder_{nullptr};
    HBRUSH hBrushMeterBg_{nullptr};
    HPEN hPenBorder_{nullptr};

    // Subsystems
    AudioDeviceManager deviceManager_;
    AudioPipeline pipeline_;
    AppSettings settings_;
    NativeMediaPlayer player_;
    struct StopWorkerCompletion {
        std::mutex mtx;
        std::condition_variable cv;
        bool done{false};
    };

    std::thread stopWorkerThread_;
    std::shared_ptr<StopWorkerCompletion> stopWorkerCompletion_;

    // Updater background state (shared_ptr ensures detached workers never touch destroyed AppWindow)
    struct UpdaterSharedState {
        std::mutex mtx;
        bool alive{true};
        HWND hwnd{nullptr};
        bool updateCheckRunning{false};
        bool updateDownloadRunning{false};
        UpdateCheckResult lastUpdateResult;
        bool lastUpdateWasManual{false};
        UpdateDownloadResult lastDownloadResult;
        bool lastDownloadWasInstaller{false};
    };
    std::shared_ptr<UpdaterSharedState> updaterState_{std::make_shared<UpdaterSharedState>()};
    std::shared_ptr<std::atomic<bool>> aliveFlag_{std::make_shared<std::atomic<bool>>(true)};
    bool hasPendingUpdate_{false};
    bool pendingUpdateRequired_{false};
    UpdateManifest pendingUpdate_;
    bool autoUpdateChecked_{false};
    bool pendingAutoUpdatePrompt_{false};
    bool autoUpdatePromptShown_{false};

    std::vector<AudioDevice> micDevices_;
    std::vector<AudioDevice> sysDevices_;

    // Telemetry & States
    std::mutex lastFinishedPathMutex_;
    std::wstring lastFinishedPath_;
    std::mutex stateEventsMutex_;
    std::deque<std::pair<EngineState, std::wstring>> pendingStateEvents_;
    std::wstring pendingDisconnectMessage_;
    std::wstring currentStatusText_{L"READY"};
    bool isLibraryOpen_{false};
    bool isPlaybackUiVisible_{false};
    bool isUserDraggingSeek_{false};
    int countdownValue_{0};
    bool isCountingDown_{false};
    std::chrono::steady_clock::time_point lastCountdownTick_{};
    std::atomic<bool> isPreviewing_{false};
    bool isStopping_{false};
    bool isShuttingDown_{false};
    int previewSecondsLeft_{0};
    int recSeconds_{0};
    bool isMicMuted_{false};
    int preMuteMicVolume_{100};
    float lastAnnouncedMicDb_{-100.0f};
    float lastAnnouncedSysDb_{-100.0f};
    std::chrono::steady_clock::time_point lastVuAnnounceTime_{};
    std::wstring lastTimerText_;
    std::wstring lastVuLevelText_;
    std::wstring lastAnnouncedVuText_;
    int lastSeekPos_{-1};
};

} // namespace herorecorder
