#pragma once

#include <windows.h>
#include <commctrl.h>
#include <string>
#include "../engine/settings.hpp"

namespace herorecorder {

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
