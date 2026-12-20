#pragma once

#include <windows.h>
#include <commctrl.h>
#include <string>
#include "../engine/settings.hpp"

namespace herorecorder {

class SettingsDialog {
public:
    static bool show(HWND parentHwnd, AppSettings& settings);

private:
    static INT_PTR CALLBACK DialogProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam);
};

} // namespace herorecorder
