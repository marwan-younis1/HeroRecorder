#pragma once

#include <windows.h>
#include <commctrl.h>
#include <cstdint>
#include <string>
#include <vector>
#include "../engine/settings.hpp"

namespace herorecorder {

struct CaptureAppRow {
    uint32_t processId{0};
    std::wstring exePath;
    std::wstring exeName;
    std::wstring label;
    bool checked{false};
};

// Shared running-app enumeration and matching used by both the main window and Settings dialog.
std::vector<CaptureAppRow> enumerate_audio_session_apps();
bool capture_app_row_matches(const CaptureAppRow& row, const std::vector<std::wstring>& selected);

class SettingsDialog {
public:
    static constexpr int kTabGeneral = 0;
    static constexpr int kTabAudio = 1;
    static constexpr int kTabLibrary = 2;
    static constexpr int kTabHotkeys = 3;
    static constexpr int kTabCaptureApps = 4;

    static bool show(HWND parentHwnd, AppSettings& settings, int initialTab = kTabGeneral);

private:
    static INT_PTR CALLBACK DialogProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam);
};

} // namespace herorecorder
