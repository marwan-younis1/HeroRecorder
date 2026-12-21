#include "settings_dialog.hpp"
#include "../engine/sound_manager.hpp"
#include "../engine/capture_selection.hpp"
#include "../engine/process_loopback_capture.hpp"
#include <windowsx.h>
#include <shlobj.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <wrl/client.h>
#include <algorithm>
#include <cwctype>
#include <sstream>
#include <iostream>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <oleacc.h>
#include <dwmapi.h>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "msimg32.lib")
#pragma comment(lib, "oleacc.lib")

namespace herorecorder {

namespace {

// Unified Dark Modern Color Palette (matches Main Window)
constexpr COLORREF kDlgBg             = RGB(11, 18, 30);    // #0B121E Canvas
constexpr COLORREF kDlgHeader         = RGB(17, 28, 49);    // #111C31 Header bar
constexpr COLORREF kDlgCard           = RGB(15, 23, 42);    // #0F172A Card surface
constexpr COLORREF kDlgWell           = RGB(9, 16, 29);     // #09101D Inset list surface
constexpr COLORREF kDlgRowAlt         = RGB(16, 26, 45);    // #101A2D Alternating list row
constexpr COLORREF kDlgBorder         = RGB(38, 53, 79);    // #26354F Card border
constexpr COLORREF kDlgDivider        = RGB(30, 41, 59);    // #1E293B Internal divider
constexpr COLORREF kDlgText           = RGB(241, 245, 249); // #F1F5F9 Primary text
constexpr COLORREF kDlgSection        = RGB(203, 213, 225); // #CBD5E1 Bold section heading
constexpr COLORREF kDlgMuted          = RGB(148, 163, 184); // #94A3B8 Secondary label
constexpr COLORREF kDlgCyan           = RGB(56, 189, 248);  // #38BDF8 Focus ring
constexpr COLORREF kDlgBtnBlue        = RGB(37, 99, 235);   // #2563EB Primary Save button
constexpr COLORREF kDlgBtnSlate       = RGB(30, 41, 59);    // #1E293B Secondary button
constexpr COLORREF kDlgBtnSlateBorder = RGB(71, 85, 105);   // #475569 Secondary border

UINT query_dlg_dpi(HWND hWnd) {
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (hUser32 && hWnd) {
        using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
        auto fn = reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(hUser32, "GetDpiForWindow"));
        if (fn) {
            UINT d = fn(hWnd);
            if (d >= 72) return d;
        }
    }
    HDC hdc = GetDC(hWnd);
    UINT d = hdc ? static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX)) : 96;
    if (hdc) ReleaseDC(hWnd, hdc);
    return (d >= 72) ? d : 96;
}

void adjust_dlg_rect_for_dpi(RECT* rc, DWORD style, BOOL hasMenu, DWORD exStyle, UINT dpi) {
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (hUser32) {
        using AdjustWindowRectExForDpiFn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
        auto fn = reinterpret_cast<AdjustWindowRectExForDpiFn>(
            GetProcAddress(hUser32, "AdjustWindowRectExForDpi"));
        if (fn && fn(rc, style, hasMenu, exStyle, dpi)) {
            return;
        }
    }
    AdjustWindowRectEx(rc, style, hasMenu, exStyle);
}

struct PageCardSpec {
    int y;
    int h;
    const wchar_t* title;
};

constexpr int kPageHeights[5] = { 384, 404, 266, 172, 380 };

struct DialogContext {
    AppSettings* settings{nullptr};
    UINT dpi{96};
    int s(int dip) const noexcept { return MulDiv(dip, static_cast<int>(dpi), 96); }
    HWND hDlg{nullptr};
    HWND hTab{nullptr};
    HWND hPageGeneral{nullptr};
    HWND hPageAudio{nullptr};
    HWND hPageLibrary{nullptr};
    HWND hPageHotkeys{nullptr};
    HWND hPageCaptureApps{nullptr};
    HWND hBtnCancel{nullptr};
    HWND hBtnSave{nullptr};

    // General Page
    HWND hEditPath{nullptr};
    HWND hEditCount{nullptr};
    HWND hSpinCount{nullptr};
    HWND hEditPattern{nullptr};
    HWND hChkAutoLib{nullptr};
    HWND hChkReveal{nullptr};
    HWND hChkPromptLib{nullptr};
    HWND hChkBeeps{nullptr};
    HWND hChkAnnounceLevel{nullptr};

    // Audio Page
    HWND hComboFmt{nullptr};
    HWND hLblBit{nullptr};
    HWND hComboBit{nullptr};
    HWND hLblSr{nullptr};
    HWND hComboSr{nullptr};
    HWND hChkSep{nullptr};
    HWND hSliderMicVol{nullptr};
    HWND hLblMicVolVal{nullptr};
    HWND hSliderSysVol{nullptr};
    HWND hLblSysVolVal{nullptr};
    HWND hChkDenoise{nullptr};
    HWND hSliderDenoise{nullptr};
    HWND hLblDenoiseVal{nullptr};
    HWND hEditBoost{nullptr};
    HWND hSpinBoost{nullptr};
    HWND hChkSilence{nullptr};
    HWND hChkNormalize{nullptr};

    // Library Page
    HWND hComboRate{nullptr};
    HWND hChkConfirmDel{nullptr};

    // Shortcuts Page
    HWND hEditHkRec{nullptr};
    HWND hEditHkPause{nullptr};

    // Capture Apps Page
    HWND hLblAppsStatus{nullptr};
    HWND hListApps{nullptr};
    HWND hBtnRefreshApps{nullptr};
    HWND hEditMicDelay{nullptr};
    HWND hSpinMicDelay{nullptr};
    HWND hHintMicDelay{nullptr};
    std::vector<CaptureAppRow> captureAppRows;
    bool perAppSupported{false};
    bool populatingAppsList{false};
    bool announcedUnavailable{false};

    // Cached GDI resources
    HFONT hTitleFont{nullptr};
    HFONT hSubFont{nullptr};
    HFONT hSectionFont{nullptr};
    HFONT hBodyFont{nullptr};
    HFONT hBoldFont{nullptr};
    HBRUSH hPageBrush{nullptr};
    HBRUSH hDlgBrush{nullptr};
    HBRUSH hHeaderBrush{nullptr};
    HPEN hBorderPen{nullptr};

    std::wstring tempRecKey;
    std::wstring tempPauseKey;
    bool saved{false};
    bool running{true};
};

constexpr wchar_t kSettingsDlgClassName[] = L"HeroSettingsDlgClass";
constexpr wchar_t kSettingsPageClassName[] = L"HeroSettingsPageClass";

// Control IDs
constexpr int IDC_TAB_MAIN          = 3001;
constexpr int IDC_BTN_SAVE          = 3002;
constexpr int IDC_BTN_CANCEL        = 3003;

// General Page
constexpr int IDC_EDIT_PATH         = 3101;
constexpr int IDC_BTN_BROWSE        = 3102;
constexpr int IDC_SPIN_COUNT        = 3103;
constexpr int IDC_EDIT_COUNT        = 3104;
constexpr int IDC_EDIT_PATTERN      = 3105;
constexpr int IDC_CHK_AUTO_LIB      = 3106;
constexpr int IDC_CHK_REVEAL        = 3107;
constexpr int IDC_CHK_PROMPT_LIB    = 3108;
constexpr int IDC_CHK_BEEPS         = 3109;
constexpr int IDC_CHK_ANNOUNCE_LEVEL = 3110;

// Audio Page
constexpr int IDC_COMBO_FMT         = 3201;
constexpr int IDC_COMBO_BIT         = 3202;
constexpr int IDC_CHK_SEP           = 3203;
constexpr int IDC_CHK_DENOISE       = 3204;
constexpr int IDC_SLIDER_DENOISE    = 3205;
constexpr int IDC_CHK_SILENCE       = 3206;
constexpr int IDC_CHK_NORMALIZE     = 3207;
constexpr int IDC_EDIT_BOOST        = 3208;
constexpr int IDC_SPIN_BOOST        = 3209;
constexpr int IDC_COMBO_SR          = 3210;
constexpr int IDC_SLIDER_MIC_VOL    = 3211;
constexpr int IDC_SLIDER_SYS_VOL    = 3212;

std::wstring format_volume_label(int vol) {
    if (vol > 100) {
        return std::to_wstring(vol) + L"% (Boost)";
    }
    return std::to_wstring(vol) + L"%";
}

// Library Page
constexpr int IDC_COMBO_RATE        = 3301;
constexpr int IDC_CHK_CONFIRM_DEL   = 3302;

// Hotkeys Page
constexpr int IDC_EDIT_HK_REC       = 3401;
constexpr int IDC_BTN_SET_REC       = 3402;
constexpr int IDC_BTN_CLR_REC       = 3403;
constexpr int IDC_EDIT_HK_PAUSE     = 3404;
constexpr int IDC_BTN_SET_PAUSE     = 3405;
constexpr int IDC_BTN_CLR_PAUSE     = 3406;

// Capture Apps Page
constexpr int IDC_LIST_CAPTURE_APPS = 3501;
constexpr int IDC_BTN_REFRESH_APPS  = 3502;
constexpr int IDC_EDIT_MIC_DELAY    = 3503;
constexpr int IDC_SPIN_MIC_DELAY    = 3504;

std::wstring normalize_match_token(const std::wstring& s) {
    size_t start = 0;
    size_t end = s.size();
    while (start < end && (std::iswspace(s[start]) || s[start] == L'"')) ++start;
    while (end > start && (std::iswspace(s[end - 1]) || s[end - 1] == L'"')) --end;
    std::wstring out;
    out.reserve(end - start);
    for (size_t i = start; i < end; ++i) {
        out.push_back(static_cast<wchar_t>(std::towlower(s[i])));
    }
    return out;
}

bool row_matches_selection_list(const CaptureAppRow& row, const std::vector<std::wstring>& selected) {
    if (selected.empty()) return false;
    std::wstring normPath = normalize_match_token(row.exePath);
    std::wstring normName = normalize_match_token(row.exeName);
    std::wstring pidStr = std::to_wstring(row.processId);

    for (const auto& entry : selected) {
        std::wstring tok = normalize_match_token(entry);
        if (tok.empty()) continue;
        if (!normPath.empty() && tok == normPath) return true;
        if (tok.find(L'\\') == std::wstring::npos && tok.find(L'/') == std::wstring::npos) {
            if (!normName.empty() && tok == normName) return true;
            if (row.processId != 0 && tok == pidStr) return true;
        }
    }
    return false;
}

std::vector<CaptureAppRow> enumerate_audio_session_apps_impl() {
    using Microsoft::WRL::ComPtr;
    std::vector<CaptureAppRow> rows;

    // Map PID -> visible top-level window title, plus exeName -> title fallback
    // for multi-process apps (Chrome/Brave/Edge/Electron) whose audio session PID
    // belongs to a child utility process rather than the browser window process.
    struct TitleMaps {
        std::unordered_map<DWORD, std::wstring> byPid;
        std::unordered_map<std::wstring, std::wstring> byExeLower;
    } titleMaps;
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        if (!IsWindowVisible(hwnd)) return TRUE;
        if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
        int len = GetWindowTextLengthW(hwnd);
        if (len <= 0) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == 0) return TRUE;
        auto* maps = reinterpret_cast<TitleMaps*>(lp);
        std::wstring title(static_cast<size_t>(len) + 1, L'\0');
        int copied = GetWindowTextW(hwnd, title.data(), len + 1);
        if (copied <= 0) return TRUE;
        title.resize(static_cast<size_t>(copied));
        if (maps->byPid.find(pid) == maps->byPid.end()) {
            maps->byPid[pid] = title;
        }
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hProc) {
            wchar_t pathBuf[MAX_PATH * 4]{};
            DWORD bufLen = static_cast<DWORD>(std::size(pathBuf));
            if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &bufLen) && bufLen > 0) {
                std::wstring full(pathBuf, bufLen);
                size_t slash = full.find_last_of(L"\\/");
                std::wstring exeLower = normalize_match_token(
                    (slash != std::wstring::npos) ? full.substr(slash + 1) : full);
                if (!exeLower.empty() && maps->byExeLower.find(exeLower) == maps->byExeLower.end()) {
                    maps->byExeLower[exeLower] = std::move(title);
                }
            }
            CloseHandle(hProc);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&titleMaps));

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(enumerator.GetAddressOf()))) || !enumerator) {
        return rows;
    }

    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.GetAddressOf())) || !collection) {
        return rows;
    }

    UINT devCount = 0;
    if (FAILED(collection->GetCount(&devCount))) return rows;

    const DWORD selfPid = GetCurrentProcessId();
    std::unordered_set<uint32_t> seenPids;

    for (UINT d = 0; d < devCount; ++d) {
        ComPtr<IMMDevice> dev;
        if (FAILED(collection->Item(d, dev.GetAddressOf())) || !dev) continue;

        ComPtr<IAudioSessionManager2> mgr;
        if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                 reinterpret_cast<void**>(mgr.GetAddressOf()))) || !mgr) {
            continue;
        }

        ComPtr<IAudioSessionEnumerator> senum;
        if (FAILED(mgr->GetSessionEnumerator(senum.GetAddressOf())) || !senum) continue;

        int sessCount = 0;
        if (FAILED(senum->GetCount(&sessCount)) || sessCount <= 0) continue;

        for (int i = 0; i < sessCount; ++i) {
            ComPtr<IAudioSessionControl> ctrl;
            if (FAILED(senum->GetSession(i, ctrl.GetAddressOf())) || !ctrl) continue;

            ComPtr<IAudioSessionControl2> ctrl2;
            if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;

            DWORD pid = 0;
            if (FAILED(ctrl2->GetProcessId(&pid)) || pid == 0 || pid == selfPid) continue;
            if (!seenPids.insert(static_cast<uint32_t>(pid)).second) continue;

            CaptureAppRow row;
            row.processId = static_cast<uint32_t>(pid);

            HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (hProc) {
                wchar_t pathBuf[MAX_PATH * 4]{};
                DWORD bufLen = static_cast<DWORD>(std::size(pathBuf));
                if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &bufLen) && bufLen > 0) {
                    row.exePath.assign(pathBuf, bufLen);
                    size_t slash = row.exePath.find_last_of(L"\\/");
                    row.exeName = (slash != std::wstring::npos) ? row.exePath.substr(slash + 1) : row.exePath;
                }
                CloseHandle(hProc);
            }

            std::wstring winTitle;
            auto titleIt = titleMaps.byPid.find(pid);
            if (titleIt != titleMaps.byPid.end() && !titleIt->second.empty()) {
                winTitle = titleIt->second;
            } else if (!row.exeName.empty()) {
                auto exeIt = titleMaps.byExeLower.find(normalize_match_token(row.exeName));
                if (exeIt != titleMaps.byExeLower.end() && !exeIt->second.empty()) {
                    winTitle = exeIt->second;
                }
            }

            if (!winTitle.empty()) {
                if (!row.exeName.empty()) {
                    row.label = winTitle + L" (" + row.exeName + L")";
                } else {
                    row.label = winTitle;
                }
            } else if (!row.exeName.empty()) {
                row.label = row.exeName;
            } else {
                LPWSTR disp = nullptr;
                if (SUCCEEDED(ctrl2->GetDisplayName(&disp)) && disp) {
                    row.label = disp;
                    CoTaskMemFree(disp);
                }
            }
            if (row.label.empty()) {
                row.label = L"Process " + std::to_wstring(pid);
            }

            rows.push_back(std::move(row));
        }
    }

    return rows;
}

size_t count_checked_apps(const DialogContext* ctx) {
    if (!ctx) return 0;
    size_t n = 0;
    for (const auto& r : ctx->captureAppRows) {
        if (r.checked) ++n;
    }
    return n;
}

void update_capture_apps_status(DialogContext* ctx) {
    if (!ctx || !ctx->hLblAppsStatus) return;
    if (!ctx->perAppSupported) {
        SetWindowTextW(ctx->hLblAppsStatus, per_app_unavailable_message());
        return;
    }
    size_t checked = count_checked_apps(ctx);
    if (ctx->captureAppRows.empty()) {
        SetWindowTextW(ctx->hLblAppsStatus, L"No running audio apps, system audio.");
    } else if (checked == 0) {
        SetWindowTextW(ctx->hLblAppsStatus, L"None ticked, system audio.");
    } else {
        std::wstring msg = std::to_wstring(checked) + L" of " + std::to_wstring(kMaxPerAppClients) +
                           L" selected.";
        SetWindowTextW(ctx->hLblAppsStatus, msg.c_str());
    }
}

void populate_capture_apps_list(DialogContext* ctx, const std::vector<std::wstring>& selectedEntries) {
    if (!ctx || !ctx->hListApps) return;
    ctx->populatingAppsList = true;
    ListView_DeleteAllItems(ctx->hListApps);
    ctx->captureAppRows = enumerate_audio_session_apps();

    size_t checkedSoFar = 0;
    for (size_t i = 0; i < ctx->captureAppRows.size(); ++i) {
        auto& row = ctx->captureAppRows[i];
        if (ctx->perAppSupported && checkedSoFar < kMaxPerAppClients &&
            capture_app_row_matches(row, selectedEntries)) {
            row.checked = true;
            ++checkedSoFar;
        } else {
            row.checked = false;
        }

        LVITEMW lvi{};
        lvi.mask = LVIF_TEXT;
        lvi.iItem = static_cast<int>(i);
        lvi.pszText = row.label.data();
        ListView_InsertItem(ctx->hListApps, &lvi);
        std::wstring procCol = !row.exeName.empty()
            ? row.exeName
            : (row.processId != 0 ? (L"PID " + std::to_wstring(row.processId)) : L"");
        ListView_SetItemText(ctx->hListApps, static_cast<int>(i), 1, procCol.data());
        ListView_SetCheckState(ctx->hListApps, static_cast<int>(i), row.checked ? TRUE : FALSE);
    }

    if (!ctx->captureAppRows.empty()) {
        ListView_SetItemState(ctx->hListApps, 0, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
    }
    ctx->populatingAppsList = false;
    update_capture_apps_status(ctx);
}

void announce_capture_apps_page_open(DialogContext* ctx) {
    if (!ctx) return;
    if (!ctx->perAppSupported) {
        if (!ctx->announcedUnavailable) {
            ctx->announcedUnavailable = true;
            AccessibilityManager::instance().speak(per_app_unavailable_message(), ctx->hDlg);
        }
        return;
    }
    size_t checked = count_checked_apps(ctx);
    if (ctx->captureAppRows.empty()) {
        AccessibilityManager::instance().speak(
            L"Capture apps, none running, system audio.",
            ctx->hDlg);
    } else if (checked == 0) {
        AccessibilityManager::instance().speak(
            L"Capture apps, none ticked, system audio.",
            ctx->hDlg);
    } else {
        std::wstring msg = L"Capture apps, " + std::to_wstring(checked) +
                           (checked == 1 ? L" app ticked." : L" apps ticked.");
        AccessibilityManager::instance().speak(msg, ctx->hDlg);
    }
}

struct KeyCaptureState {
    bool running{true};
    std::wstring capturedKey;
};

static LRESULT CALLBACK KeyCaptureSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                               UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    auto* state = reinterpret_cast<KeyCaptureState*>(dwRefData);
    if (state) {
        if (uMsg == WM_CLOSE) {
            state->capturedKey.clear();
            state->running = false;
            PostMessageW(hWnd, WM_NULL, 0, 0);
            return 0;
        }
        if (uMsg == WM_COMMAND && LOWORD(wParam) == IDCANCEL) {
            state->capturedKey.clear();
            state->running = false;
            PostMessageW(hWnd, WM_NULL, 0, 0);
            return 0;
        }
    }
    if (uMsg == WM_NCDESTROY) {
        RemoveWindowSubclass(hWnd, KeyCaptureSubclassProc, uIdSubclass);
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

std::wstring show_key_capture_dialog(HWND parentHwnd) {
    KeyCaptureState state;

    HWND hKeyDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"#32770", L"Capture Shortcut",
                                  WS_POPUP | WS_VISIBLE | WS_CAPTION | WS_SYSMENU,
                                  CW_USEDEFAULT, CW_USEDEFAULT, 380, 160,
                                  parentHwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hKeyDlg) return L"";

    SetWindowSubclass(hKeyDlg, KeyCaptureSubclassProc, 1, reinterpret_cast<DWORD_PTR>(&state));

    HFONT hFont = CreateFontW(16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, L"Segoe UI");

    HWND hPrompt = CreateWindowExW(0, L"STATIC", L"Shortcut key:",
                                  WS_CHILD | WS_VISIBLE | SS_CENTER,
                                  20, 20, 320, 45, hKeyDlg, nullptr, nullptr, nullptr);
    SendMessageW(hPrompt, WM_SETFONT, (WPARAM)hFont, TRUE);

    HWND hBtnCancel = CreateWindowExW(0, L"BUTTON", L"&Cancel",
                                      WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                      140, 75, 80, 30, hKeyDlg, (HMENU)IDCANCEL, nullptr, nullptr);
    SendMessageW(hBtnCancel, WM_SETFONT, (WPARAM)hFont, TRUE);
    AccessibilityManager::instance().set_accessible_name(hBtnCancel, L"Cancel");

    HWND hPrevFocus = GetFocus();
    EnableWindow(parentHwnd, FALSE);
    SetFocus(hKeyDlg);
    AccessibilityManager::instance().speak(L"Listening for shortcut", hKeyDlg);

    MSG msg{};
    while (state.running) {
        BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
        if (gm == 0) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        if (gm < 0) break;
        if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
            int vk = static_cast<int>(msg.wParam);
            if (vk != VK_CONTROL && vk != VK_SHIFT && vk != VK_MENU && vk != VK_LWIN && vk != VK_RWIN) {
                std::vector<std::wstring> parts;
                if (GetKeyState(VK_CONTROL) & 0x8000) parts.push_back(L"ctrl");
                if (GetKeyState(VK_MENU) & 0x8000) parts.push_back(L"alt");
                if (GetKeyState(VK_SHIFT) & 0x8000) parts.push_back(L"shift");

                std::wstring keyStr;
                if (vk >= VK_F1 && vk <= VK_F24) {
                    keyStr = L"f" + std::to_wstring(vk - VK_F1 + 1);
                } else if (vk == VK_OEM_PERIOD) keyStr = L".";
                else if (vk == VK_OEM_2) keyStr = L"/";
                else if (vk == VK_OEM_COMMA) keyStr = L",";
                else if (vk == VK_OEM_MINUS) keyStr = L"-";
                else if (vk == VK_OEM_PLUS) keyStr = L"=";
                else if (vk == VK_SPACE) keyStr = L"space";
                else if (vk == VK_RETURN) keyStr = L"enter";
                else if (vk == VK_UP) keyStr = L"up";
                else if (vk == VK_DOWN) keyStr = L"down";
                else if (vk == VK_LEFT) keyStr = L"left";
                else if (vk == VK_RIGHT) keyStr = L"right";
                else if (vk >= 'A' && vk <= 'Z') {
                    keyStr = static_cast<wchar_t>(towlower(static_cast<wchar_t>(vk)));
                } else if (vk >= '0' && vk <= '9') {
                    keyStr = static_cast<wchar_t>(vk);
                }

                if (!keyStr.empty()) {
                    parts.push_back(keyStr);
                    std::wstring full;
                    for (size_t i = 0; i < parts.size(); ++i) {
                        if (i > 0) full += L"+";
                        full += parts[i];
                    }
                    state.capturedKey = full;
                    state.running = false;
                    break;
                }
            }
        }

        if (msg.message == WM_CLOSE || (msg.message == WM_COMMAND && LOWORD(msg.wParam) == IDCANCEL)) {
            state.capturedKey.clear();
            state.running = false;
            break;
        }

        if (!IsDialogMessageW(hKeyDlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    EnableWindow(parentHwnd, TRUE);
    if (hPrevFocus && IsWindow(hPrevFocus) && IsWindowVisible(hPrevFocus) && IsWindowEnabled(hPrevFocus)) {
        SetFocus(hPrevFocus);
    } else {
        SetFocus(parentHwnd);
    }
    RemoveWindowSubclass(hKeyDlg, KeyCaptureSubclassProc, 1);
    DestroyWindow(hKeyDlg);
    DeleteObject(hFont);
    return state.capturedKey;
}

static LRESULT CALLBACK VolumeSliderSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                                 UINT_PTR uIdSubclass, DWORD_PTR /*dwRefData*/) {
    switch (uMsg) {
    case WM_GETDLGCODE:
        // Intercept arrows for precise 1-step control while allowing Tab navigation
        return DLGC_WANTARROWS;

    case WM_KEYDOWN: {
        int curPos = (int)SendMessageW(hWnd, TBM_GETPOS, 0, 0);
        int minVal = (int)SendMessageW(hWnd, TBM_GETRANGEMIN, 0, 0);
        int maxVal = (int)SendMessageW(hWnd, TBM_GETRANGEMAX, 0, 0);
        int newPos = curPos;

        if (wParam == VK_LEFT || wParam == VK_DOWN) {
            newPos = std::max(minVal, curPos - 1);
        } else if (wParam == VK_RIGHT || wParam == VK_UP) {
            newPos = std::min(maxVal, curPos + 1);
        } else if (wParam == VK_PRIOR) {
            newPos = std::min(maxVal, curPos + 10);
        } else if (wParam == VK_NEXT) {
            newPos = std::max(minVal, curPos - 10);
        } else if (wParam == VK_HOME) {
            newPos = minVal;
        } else if (wParam == VK_END) {
            newPos = maxVal;
        } else {
            break;
        }

        if (newPos != curPos) {
            SendMessageW(GetParent(hWnd), WM_HSCROLL, MAKEWPARAM(TB_THUMBPOSITION, newPos), (LPARAM)hWnd);
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        SetCapture(hWnd);
        RECT rc;
        GetClientRect(hWnd, &rc);
        int mouseX = GET_X_LPARAM(lParam);
        int channelWidth = rc.right - 20;
        if (channelWidth > 0) {
            float ratio = std::clamp(static_cast<float>(mouseX - 10) / static_cast<float>(channelWidth), 0.0f, 1.0f);
            int minVal = (int)SendMessageW(hWnd, TBM_GETRANGEMIN, 0, 0);
            int maxVal = (int)SendMessageW(hWnd, TBM_GETRANGEMAX, 0, 0);
            int curPos = (int)SendMessageW(hWnd, TBM_GETPOS, 0, 0);
            int newPos = std::clamp(minVal + static_cast<int>(std::round(ratio * (maxVal - minVal))), minVal, maxVal);
            if (newPos != curPos) {
                SendMessageW(GetParent(hWnd), WM_HSCROLL, MAKEWPARAM(TB_THUMBTRACK, newPos), (LPARAM)hWnd);
            }
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        if ((wParam & MK_LBUTTON) && GetCapture() == hWnd) {
            RECT rc;
            GetClientRect(hWnd, &rc);
            int mouseX = GET_X_LPARAM(lParam);
            int channelWidth = rc.right - 20;
            if (channelWidth > 0) {
                float ratio = std::clamp(static_cast<float>(mouseX - 10) / static_cast<float>(channelWidth), 0.0f, 1.0f);
                int minVal = (int)SendMessageW(hWnd, TBM_GETRANGEMIN, 0, 0);
                int maxVal = (int)SendMessageW(hWnd, TBM_GETRANGEMAX, 0, 0);
                int curPos = (int)SendMessageW(hWnd, TBM_GETPOS, 0, 0);
                int newPos = std::clamp(minVal + static_cast<int>(std::round(ratio * (maxVal - minVal))), minVal, maxVal);
                if (newPos != curPos) {
                    SendMessageW(GetParent(hWnd), WM_HSCROLL, MAKEWPARAM(TB_THUMBTRACK, newPos), (LPARAM)hWnd);
                }
            }
            return 0;
        }
        break;
    }

    case WM_LBUTTONUP: {
        if (GetCapture() == hWnd) {
            ReleaseCapture();
            return 0;
        }
        break;
    }

    case WM_MOUSEWHEEL: {
        short zDelta = GET_WHEEL_DELTA_WPARAM(wParam);
        int cur = (int)SendMessageW(hWnd, TBM_GETPOS, 0, 0);
        int minVal = (int)SendMessageW(hWnd, TBM_GETRANGEMIN, 0, 0);
        int maxVal = (int)SendMessageW(hWnd, TBM_GETRANGEMAX, 0, 0);
        int step = (zDelta > 0) ? 2 : -2;
        int newPos = std::clamp(cur + step, minVal, maxVal);
        if (newPos != cur) {
            SendMessageW(GetParent(hWnd), WM_HSCROLL, MAKEWPARAM(TB_THUMBPOSITION, newPos), (LPARAM)hWnd);
        }
        return 0;
    }

    case WM_NCDESTROY:
        RemoveWindowSubclass(hWnd, VolumeSliderSubclassProc, uIdSubclass);
        break;
    }

    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

void draw_dlg_button(const DialogContext* ctx, LPDRAWITEMSTRUCT lpDrawItem, bool onCardSurface) {
    if (!ctx || !lpDrawItem) return;
    HDC hdc = lpDrawItem->hDC;
    RECT rc = lpDrawItem->rcItem;
    bool isPressed = (lpDrawItem->itemState & ODS_SELECTED) != 0;
    bool isDisabled = (lpDrawItem->itemState & ODS_DISABLED) != 0;
    bool hasFocus = (lpDrawItem->itemState & ODS_FOCUS) != 0;

    bool isPrimary = (lpDrawItem->CtlID == IDC_BTN_SAVE);
    COLORREF bgCol = isPrimary ? (isPressed ? RGB(29, 78, 216) : kDlgBtnBlue)
                               : (isPressed ? RGB(51, 65, 85) : kDlgBtnSlate);
    COLORREF borderCol = isPrimary ? RGB(96, 165, 250) : kDlgBtnSlateBorder;
    COLORREF textCol = isPrimary ? RGB(255, 255, 255) : kDlgText;

    if (isDisabled) {
        bgCol = RGB(30, 41, 59);
        borderCol = RGB(51, 65, 85);
        textCol = RGB(100, 116, 139);
    }

    FillRect(hdc, &rc, onCardSurface ? ctx->hPageBrush : ctx->hDlgBrush);

    int radius = ctx->s(6);
    HBRUSH btnBrush = CreateSolidBrush(bgCol);
    HPEN btnPen = CreatePen(PS_SOLID, 1, borderCol);
    HGDIOBJ ob = SelectObject(hdc, btnBrush);
    HGDIOBJ op = SelectObject(hdc, btnPen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(btnBrush);
    DeleteObject(btnPen);

    if (hasFocus && !isDisabled) {
        int pad = std::max(2, ctx->s(2));
        HPEN innerPen = CreatePen(PS_SOLID, 1, kDlgBg);
        HGDIOBJ p1 = SelectObject(hdc, innerPen);
        HGDIOBJ b1 = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        RoundRect(hdc, rc.left + pad, rc.top + pad, rc.right - pad, rc.bottom - pad,
                  std::max(3, radius - 2), std::max(3, radius - 2));
        SelectObject(hdc, p1);
        DeleteObject(innerPen);

        HPEN focusPen = CreatePen(PS_SOLID, std::max(2, ctx->s(2)), kDlgCyan);
        HGDIOBJ p2 = SelectObject(hdc, focusPen);
        RoundRect(hdc, rc.left + 1, rc.top + 1, rc.right - 1, rc.bottom - 1,
                  std::max(3, radius - 1), std::max(3, radius - 1));
        SelectObject(hdc, b1);
        SelectObject(hdc, p2);
        DeleteObject(focusPen);
    }

    wchar_t text[128]{};
    GetWindowTextW(lpDrawItem->hwndItem, text, 128);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, textCol);
    HGDIOBJ oldFont = SelectObject(hdc, isPrimary ? ctx->hBoldFont : ctx->hBodyFont);
    RECT textRc = rc;
    if (isPressed && !isDisabled) OffsetRect(&textRc, 0, 1);
    DrawTextW(hdc, text, -1, &textRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, oldFont);
}

void resize_dialog_for_tab(DialogContext* ctx, int tabIdx) {
    if (!ctx || !ctx->hDlg) return;
    int idx = std::clamp(tabIdx, 0, 4);
    int pageH = kPageHeights[idx];
    int tabH = 34 + pageH;
    int btnY = 104 + pageH + 14;
    int clientH = btnY + 36 + 16;

    if (ctx->hTab) {
        SetWindowPos(ctx->hTab, nullptr, ctx->s(20), ctx->s(70), ctx->s(660), ctx->s(tabH),
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    HWND pages[5] = { ctx->hPageGeneral, ctx->hPageAudio, ctx->hPageLibrary, ctx->hPageHotkeys, ctx->hPageCaptureApps };
    for (int i = 0; i < 5; ++i) {
        if (pages[i]) {
            SetWindowPos(pages[i], nullptr, ctx->s(24), ctx->s(102), ctx->s(652), ctx->s(kPageHeights[i]),
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    if (ctx->hBtnCancel) {
        SetWindowPos(ctx->hBtnCancel, nullptr, ctx->s(432), ctx->s(btnY), ctx->s(112), ctx->s(36),
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (ctx->hBtnSave) {
        SetWindowPos(ctx->hBtnSave, nullptr, ctx->s(554), ctx->s(btnY), ctx->s(126), ctx->s(36),
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }

    RECT targetRc{ 0, 0, ctx->s(700), ctx->s(clientH) };
    DWORD style = static_cast<DWORD>(GetWindowLongW(ctx->hDlg, GWL_STYLE));
    DWORD exStyle = static_cast<DWORD>(GetWindowLongW(ctx->hDlg, GWL_EXSTYLE));
    adjust_dlg_rect_for_dpi(&targetRc, style, FALSE, exStyle, ctx->dpi);
    SetWindowPos(ctx->hDlg, nullptr, 0, 0,
                 targetRc.right - targetRc.left, targetRc.bottom - targetRc.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void switch_tab(DialogContext* ctx, int tabIdx) {
    if (!ctx) return;

    resize_dialog_for_tab(ctx, tabIdx);

    ShowWindow(ctx->hPageGeneral,     tabIdx == 0 ? SW_SHOW : SW_HIDE);
    ShowWindow(ctx->hPageAudio,       tabIdx == 1 ? SW_SHOW : SW_HIDE);
    ShowWindow(ctx->hPageLibrary,     tabIdx == 2 ? SW_SHOW : SW_HIDE);
    ShowWindow(ctx->hPageHotkeys,     tabIdx == 3 ? SW_SHOW : SW_HIDE);
    ShowWindow(ctx->hPageCaptureApps, tabIdx == 4 ? SW_SHOW : SW_HIDE);

    HWND active = (tabIdx == 0) ? ctx->hPageGeneral :
                  (tabIdx == 1) ? ctx->hPageAudio :
                  (tabIdx == 2) ? ctx->hPageLibrary :
                  (tabIdx == 3) ? ctx->hPageHotkeys : ctx->hPageCaptureApps;
    SetWindowPos(active, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);

    InvalidateRect(active, nullptr, TRUE);
    UpdateWindow(active);
    InvalidateRect(ctx->hDlg, nullptr, TRUE);
    UpdateWindow(ctx->hDlg);

    if (tabIdx == SettingsDialog::kTabCaptureApps) {
        announce_capture_apps_page_open(ctx);
    }
}

LRESULT CALLBACK PageProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* ctx = reinterpret_cast<DialogContext*>(GetWindowLongPtrW(GetParent(hWnd), GWLP_USERDATA));
    switch (msg) {
    case WM_COMMAND:
        return SendMessageW(GetParent(hWnd), msg, wParam, lParam);

    case WM_NOTIFY:
        return SendMessageW(GetParent(hWnd), msg, wParam, lParam);

    case WM_HSCROLL:
        return SendMessageW(GetParent(hWnd), msg, wParam, lParam);

    case WM_DRAWITEM: {
        auto* lp = reinterpret_cast<LPDRAWITEMSTRUCT>(lParam);
        if (ctx && lp) {
            draw_dlg_button(ctx, lp, true);
            return TRUE;
        }
        break;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);
        RECT rc{};
        GetClientRect(hWnd, &rc);
        if (ctx && ctx->hDlgBrush) {
            FillRect(hdc, &rc, ctx->hDlgBrush);

            static const PageCardSpec kGeneralCards[] = {
                { 6,   148, L"STORAGE & NAMING" },
                { 164, 122, L"AFTER SAVE" },
                { 296, 82,  L"ALERTS" }
            };
            static const PageCardSpec kAudioCards[] = {
                { 6,   104, L"OUTPUT FORMAT & SAMPLE RATE" },
                { 120, 102, L"AUDIO LEVELS (0 - 200%)" },
                { 232, 166, L"VOICE PROCESSING & POST-PROCESSING" }
            };
            static const PageCardSpec kLibraryCards[] = {
                { 6,   102, L"PLAYBACK DEFAULTS" },
                { 118, 142, L"KEYBOARD FLOW" }
            };
            static const PageCardSpec kHotkeyCards[] = {
                { 6,   160, L"GLOBAL HOTKEYS" }
            };
            static const PageCardSpec kCaptureCards[] = {
                { 6,   266, L"CAPTURE APPS (SYSTEM AUDIO)" },
                { 282, 92,  L"PER-APP SYNC DELAY" }
            };

            const PageCardSpec* cards = nullptr;
            size_t count = 0;
            if (hWnd == ctx->hPageGeneral)          { cards = kGeneralCards; count = std::size(kGeneralCards); }
            else if (hWnd == ctx->hPageAudio)       { cards = kAudioCards;   count = std::size(kAudioCards); }
            else if (hWnd == ctx->hPageLibrary)     { cards = kLibraryCards; count = std::size(kLibraryCards); }
            else if (hWnd == ctx->hPageHotkeys)     { cards = kHotkeyCards;  count = std::size(kHotkeyCards); }
            else if (hWnd == ctx->hPageCaptureApps) { cards = kCaptureCards; count = std::size(kCaptureCards); }

            SetBkMode(hdc, TRANSPARENT);
            HGDIOBJ oldFont = SelectObject(hdc, ctx->hSectionFont);
            HPEN divPen = CreatePen(PS_SOLID, 1, kDlgDivider);
            int radius = ctx->s(10);

            for (size_t i = 0; i < count; ++i) {
                int l = ctx->s(4);
                int r = ctx->s(648);
                int t = ctx->s(cards[i].y);
                int b = ctx->s(cards[i].y + cards[i].h);

                HGDIOBJ ob = SelectObject(hdc, ctx->hPageBrush);
                HGDIOBJ op = SelectObject(hdc, ctx->hBorderPen);
                RoundRect(hdc, l, t, r, b, radius, radius);
                SelectObject(hdc, ob);
                SelectObject(hdc, op);

                SetTextColor(hdc, kDlgSection);
                TextOutW(hdc, ctx->s(20), ctx->s(cards[i].y + 8),
                         cards[i].title, static_cast<int>(wcslen(cards[i].title)));

                op = SelectObject(hdc, divPen);
                MoveToEx(hdc, ctx->s(20), ctx->s(cards[i].y + 28), nullptr);
                LineTo(hdc, ctx->s(632), ctx->s(cards[i].y + 28));
                SelectObject(hdc, op);
            }

            DeleteObject(divPen);
            SelectObject(hdc, oldFont);
        }
        EndPaint(hWnd, &ps);
        return 0;
    }

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC hdc = (HDC)wParam;
        HWND hCtl = (HWND)lParam;
        SetBkColor(hdc, kDlgCard);
        bool isValueOrCheck = ctx && (
            hCtl == ctx->hLblMicVolVal || hCtl == ctx->hLblSysVolVal || hCtl == ctx->hLblDenoiseVal ||
            hCtl == ctx->hChkAutoLib || hCtl == ctx->hChkReveal || hCtl == ctx->hChkPromptLib ||
            hCtl == ctx->hChkBeeps || hCtl == ctx->hChkAnnounceLevel || hCtl == ctx->hChkSep ||
            hCtl == ctx->hChkDenoise || hCtl == ctx->hChkSilence || hCtl == ctx->hChkNormalize ||
            hCtl == ctx->hChkConfirmDel || hCtl == ctx->hLblAppsStatus);
        SetTextColor(hdc, isValueOrCheck ? kDlgText : kDlgMuted);
        return (INT_PTR)(ctx && ctx->hPageBrush ? ctx->hPageBrush : GetStockObject(NULL_BRUSH));
    }

    default:
        break;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

LRESULT CALLBACK SettingsWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DialogContext* ctx = reinterpret_cast<DialogContext*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));

    switch (msg) {
    case WM_DRAWITEM: {
        auto* lp = reinterpret_cast<LPDRAWITEMSTRUCT>(lParam);
        if (ctx && lp) {
            draw_dlg_button(ctx, lp, false);
            return TRUE;
        }
        break;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);

        RECT rcClient;
        GetClientRect(hWnd, &rcClient);
        if (ctx && ctx->hDlgBrush) {
            FillRect(hdc, &rcClient, ctx->hDlgBrush);

            // Clean dark header bar matching Main Window
            RECT hdrRc{ 0, 0, rcClient.right, ctx->s(58) };
            FillRect(hdc, &hdrRc, ctx->hHeaderBrush);
            HGDIOBJ op = SelectObject(hdc, ctx->hBorderPen);
            MoveToEx(hdc, 0, ctx->s(58), nullptr);
            LineTo(hdc, rcClient.right, ctx->s(58));
            SelectObject(hdc, op);

            SetBkMode(hdc, TRANSPARENT);
            HGDIOBJ hOldFont = SelectObject(hdc, ctx->hTitleFont);
            SetTextColor(hdc, RGB(248, 250, 252));
            TextOutW(hdc, ctx->s(20), ctx->s(8), L"Preferences", 11);

            SelectObject(hdc, ctx->hSubFont);
            SetTextColor(hdc, kDlgMuted);
            TextOutW(hdc, ctx->s(21), ctx->s(35), L"Configure recording, audio, library, shortcuts, and capture apps.", 65);

            SelectObject(hdc, hOldFont);
        }

        EndPaint(hWnd, &ps);
        return 0;
    }

    case WM_NOTIFY: {
        auto* nmhdr = reinterpret_cast<NMHDR*>(lParam);
        if (nmhdr && nmhdr->idFrom == IDC_TAB_MAIN && nmhdr->code == TCN_SELCHANGE) {
            if (ctx && ctx->hTab) {
                int curTab = TabCtrl_GetCurSel(ctx->hTab);
                switch_tab(ctx, curTab);
            }
            return 0;
        }
        if (ctx && nmhdr && nmhdr->idFrom == IDC_LIST_CAPTURE_APPS && nmhdr->code == NM_CUSTOMDRAW) {
            auto* lvcd = reinterpret_cast<LPNMLVCUSTOMDRAW>(lParam);
            if (lvcd->nmcd.dwDrawStage == CDDS_PREPAINT) {
                return CDRF_NOTIFYITEMDRAW;
            }
            if (lvcd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                bool selected = (ListView_GetItemState(ctx->hListApps, static_cast<int>(lvcd->nmcd.dwItemSpec), LVIS_SELECTED) & LVIS_SELECTED) != 0;
                if (selected) {
                    lvcd->clrTextBk = kDlgBtnBlue;
                    lvcd->clrText = RGB(255, 255, 255);
                } else {
                    lvcd->clrTextBk = ((lvcd->nmcd.dwItemSpec % 2) == 1) ? kDlgRowAlt : kDlgWell;
                    lvcd->clrText = kDlgText;
                }
                return CDRF_NEWFONT;
            }
            return CDRF_DODEFAULT;
        }
        if (ctx && nmhdr && nmhdr->idFrom == IDC_LIST_CAPTURE_APPS && !ctx->populatingAppsList) {
            if (nmhdr->code == LVN_ITEMCHANGING) {
                auto* pnm = reinterpret_cast<NMLISTVIEW*>(lParam);
                if (pnm && (pnm->uChanged & LVIF_STATE)) {
                    int oldCheck = ((pnm->uOldState & LVIS_STATEIMAGEMASK) >> 12);
                    int newCheck = ((pnm->uNewState & LVIS_STATEIMAGEMASK) >> 12);
                    if (oldCheck != newCheck && (newCheck == 1 || newCheck == 2)) {
                        if (!ctx->perAppSupported) {
                            return TRUE;
                        }
                        if (oldCheck == 1 && newCheck == 2 && count_checked_apps(ctx) >= kMaxPerAppClients) {
                            AccessibilityManager::instance().speak(
                                L"Six apps selected, the maximum.",
                                ctx->hDlg);
                            return TRUE;
                        }
                    }
                }
                return FALSE;
            }
            if (nmhdr->code == LVN_ITEMCHANGED) {
                auto* pnm = reinterpret_cast<NMLISTVIEW*>(lParam);
                if (pnm && (pnm->uChanged & LVIF_STATE)) {
                    int oldCheck = ((pnm->uOldState & LVIS_STATEIMAGEMASK) >> 12);
                    int newCheck = ((pnm->uNewState & LVIS_STATEIMAGEMASK) >> 12);
                    if (oldCheck != newCheck && (newCheck == 1 || newCheck == 2) &&
                        pnm->iItem >= 0 && static_cast<size_t>(pnm->iItem) < ctx->captureAppRows.size()) {
                        bool nowChecked = (newCheck == 2);
                        ctx->captureAppRows[static_cast<size_t>(pnm->iItem)].checked = nowChecked;
                        update_capture_apps_status(ctx);
                        std::wstring toggleMsg = ctx->captureAppRows[static_cast<size_t>(pnm->iItem)].label +
                                                 (nowChecked ? L", checked" : L", not checked");
                        AccessibilityManager::instance().speak(toggleMsg, ctx->hDlg);
                    }
                }
                return 0;
            }
        }
        break;
    }

    case WM_HSCROLL: {
        if (AccessibilityManager::instance().is_programmatic_slider_update()) {
            return 0;
        }
        HWND hScroll = (HWND)lParam;
        WORD sbCode = LOWORD(wParam);
        auto read_slider_pos = [&](HWND hSlider, int minV, int maxV) -> int {
            int p = (sbCode == TB_THUMBPOSITION || sbCode == TB_THUMBTRACK)
                ? static_cast<int>(static_cast<short>(HIWORD(wParam)))
                : static_cast<int>(SendMessageW(hSlider, TBM_GETPOS, 0, 0));
            return std::clamp(p, minV, maxV);
        };
        if (ctx && hScroll == ctx->hSliderMicVol) {
            int pos = read_slider_pos(ctx->hSliderMicVol, 0, 200);
            std::wstring valStr = format_volume_label(pos);
            SetWindowTextW(ctx->hLblMicVolVal, valStr.c_str());
            std::wstring accVal = format_acc_percent_value(pos);
            std::wstring speech = (pos > 100)
                ? (L"Mic volume " + std::to_wstring(pos) + L" percent boost")
                : (L"Mic volume " + std::to_wstring(pos) + L" percent");
            AccessibilityManager::instance().announce_slider_value(
                ctx->hSliderMicVol, ctx->hLblMicVolVal, accVal, speech, ctx->hDlg);
            SendMessageW(ctx->hSliderMicVol, TBM_SETPOS, TRUE, pos);
        } else if (ctx && hScroll == ctx->hSliderSysVol) {
            int pos = read_slider_pos(ctx->hSliderSysVol, 0, 200);
            std::wstring valStr = format_volume_label(pos);
            SetWindowTextW(ctx->hLblSysVolVal, valStr.c_str());
            std::wstring accVal = format_acc_percent_value(pos);
            std::wstring speech = (pos > 100)
                ? (L"System volume " + std::to_wstring(pos) + L" percent boost")
                : (L"System volume " + std::to_wstring(pos) + L" percent");
            AccessibilityManager::instance().announce_slider_value(
                ctx->hSliderSysVol, ctx->hLblSysVolVal, accVal, speech, ctx->hDlg);
            SendMessageW(ctx->hSliderSysVol, TBM_SETPOS, TRUE, pos);
        } else if (ctx && hScroll == ctx->hSliderDenoise) {
            int pos = read_slider_pos(ctx->hSliderDenoise, 0, 100);
            std::wstring txt = std::to_wstring(pos) + L"%";
            SetWindowTextW(ctx->hLblDenoiseVal, txt.c_str());
            std::wstring accVal = format_acc_percent_value(pos);
            AccessibilityManager::instance().announce_slider_value(
                ctx->hSliderDenoise, ctx->hLblDenoiseVal, accVal,
                L"Denoise strength " + std::to_wstring(pos) + L" percent", ctx->hDlg);
            SendMessageW(ctx->hSliderDenoise, TBM_SETPOS, TRUE, pos);
        }
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (!ctx) break;

        if (id == IDC_BTN_CANCEL) {
            ctx->running = false;
            PostMessageW(hWnd, WM_NULL, 0, 0);
            return 0;
        }

        if (id == IDC_CHK_DENOISE) {
            BOOL checked = (SendMessageW(ctx->hChkDenoise, BM_GETCHECK, 0, 0) == BST_CHECKED);
            EnableWindow(ctx->hSliderDenoise, checked);
            return 0;
        }

        if (id == IDC_BTN_SET_REC) {
            std::wstring captured = show_key_capture_dialog(hWnd);
            if (!captured.empty()) {
                ctx->tempRecKey = captured;
                SetWindowTextW(ctx->hEditHkRec, captured.c_str());
                NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, ctx->hEditHkRec, OBJID_CLIENT, CHILDID_SELF);
            }
            return 0;
        }

        if (id == IDC_BTN_CLR_REC) {
            ctx->tempRecKey = L"None";
            SetWindowTextW(ctx->hEditHkRec, L"None");
            NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, ctx->hEditHkRec, OBJID_CLIENT, CHILDID_SELF);
            return 0;
        }

        if (id == IDC_BTN_SET_PAUSE) {
            std::wstring captured = show_key_capture_dialog(hWnd);
            if (!captured.empty()) {
                ctx->tempPauseKey = captured;
                SetWindowTextW(ctx->hEditHkPause, captured.c_str());
                NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, ctx->hEditHkPause, OBJID_CLIENT, CHILDID_SELF);
            }
            return 0;
        }

        if (id == IDC_BTN_CLR_PAUSE) {
            ctx->tempPauseKey = L"None";
            SetWindowTextW(ctx->hEditHkPause, L"None");
            NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, ctx->hEditHkPause, OBJID_CLIENT, CHILDID_SELF);
            return 0;
        }

        if (id == IDC_EDIT_COUNT && HIWORD(wParam) == EN_CHANGE && ctx->hSpinCount) {
            wchar_t buf[32]{};
            GetWindowTextW(ctx->hEditCount, buf, 32);
            int val = std::clamp(_wtoi(buf), 0, 10);
            std::wstring accVal = format_acc_seconds_value(val);
            AccessibilityManager::instance().set_accessible_value(ctx->hSpinCount, accVal);
            NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, ctx->hSpinCount, OBJID_CLIENT, CHILDID_SELF);
            return 0;
        }

        if (id == IDC_EDIT_BOOST && HIWORD(wParam) == EN_CHANGE && ctx->hSpinBoost) {
            wchar_t buf[32]{};
            GetWindowTextW(ctx->hEditBoost, buf, 32);
            int val = std::clamp(_wtoi(buf), 0, 30);
            std::wstring accVal = format_acc_db_value(val);
            AccessibilityManager::instance().set_accessible_value(ctx->hSpinBoost, accVal);
            AccessibilityManager::instance().set_accessible_value(ctx->hEditBoost, accVal);
            HWND hNotify = (GetFocus() == ctx->hEditBoost) ? ctx->hEditBoost : ctx->hSpinBoost;
            NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, hNotify, OBJID_CLIENT, CHILDID_SELF);
            return 0;
        }

        if (id == IDC_EDIT_MIC_DELAY && HIWORD(wParam) == EN_CHANGE && ctx->hSpinMicDelay) {
            wchar_t buf[32]{};
            GetWindowTextW(ctx->hEditMicDelay, buf, 32);
            int val = std::clamp(_wtoi(buf), 0, 500);
            std::wstring accVal = std::to_wstring(val) + L" milliseconds";
            AccessibilityManager::instance().set_accessible_value(ctx->hSpinMicDelay, accVal);
            AccessibilityManager::instance().set_accessible_value(ctx->hEditMicDelay, accVal);
            HWND hNotify = (GetFocus() == ctx->hEditMicDelay) ? ctx->hEditMicDelay : ctx->hSpinMicDelay;
            NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, hNotify, OBJID_CLIENT, CHILDID_SELF);
            return 0;
        }

        if (id == IDC_BTN_REFRESH_APPS) {
            std::vector<std::wstring> currentSel;
            for (const auto& r : ctx->captureAppRows) {
                if (r.checked) {
                    std::wstring entry = !r.exePath.empty() ? r.exePath : (!r.exeName.empty() ? r.exeName : (r.processId != 0 ? std::to_wstring(r.processId) : L""));
                    if (!entry.empty()) currentSel.push_back(std::move(entry));
                }
            }
            populate_capture_apps_list(ctx, currentSel);
            AccessibilityManager::instance().speak(
                L"App list refreshed. " + std::to_wstring(ctx->captureAppRows.size()) + L" running.",
                ctx->hDlg);
            return 0;
        }

        if (id == IDC_COMBO_RATE && HIWORD(wParam) == CBN_SELCHANGE) {
            wchar_t rateBuf[32]{};
            GetWindowTextW(ctx->hComboRate, rateBuf, 32);
            AccessibilityManager::instance().set_accessible_value(
                ctx->hComboRate, format_acc_speed_value(rateBuf));
            NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, ctx->hComboRate, OBJID_CLIENT, CHILDID_SELF);
            return 0;
        }

        if (id == IDC_COMBO_FMT && HIWORD(wParam) == CBN_SELCHANGE) {
            wchar_t fmtBuf[64];
            GetWindowTextW(ctx->hComboFmt, fmtBuf, 64);
            bool isMp3 = (wcscmp(fmtBuf, L"MP3") == 0 || wcscmp(fmtBuf, L"AAC") == 0);
            ShowWindow(ctx->hLblBit, isMp3 ? SW_SHOW : SW_HIDE);
            ShowWindow(ctx->hComboBit, isMp3 ? SW_SHOW : SW_HIDE);
            return 0;
        }

        if (id == IDC_BTN_BROWSE) {
            BROWSEINFOW bi{};
            bi.hwndOwner = hWnd;
            bi.lpszTitle = L"Select Save Folder";
            bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
            if (pidl) {
                wchar_t selPath[MAX_PATH];
                if (SHGetPathFromIDListW(pidl, selPath)) {
                    SetWindowTextW(ctx->hEditPath, selPath);
                }
                CoTaskMemFree(pidl);
            }
            return 0;
        }

        if (id == IDC_BTN_SAVE) {
            if (ctx->tempRecKey == ctx->tempPauseKey && !ctx->tempRecKey.empty() && ctx->tempRecKey != L"None") {
                MessageBoxW(hWnd, L"Hotkeys cannot be the same!", L"Conflict", MB_ICONWARNING | MB_OK);
                return 0;
            }

            wchar_t buf[MAX_PATH];
            GetWindowTextW(ctx->hEditPath, buf, MAX_PATH);
            ctx->settings->savePath = buf;

            GetWindowTextW(ctx->hEditCount, buf, MAX_PATH);
            ctx->settings->countdownSeconds = std::clamp(_wtoi(buf), 0, 10);

            GetWindowTextW(ctx->hEditPattern, buf, MAX_PATH);
            ctx->settings->filenamePattern = buf;

            ctx->settings->autoOpenLibrary = (SendMessageW(ctx->hChkAutoLib, BM_GETCHECK, 0, 0) == BST_CHECKED);
            ctx->settings->revealInFolderAfterSave = (SendMessageW(ctx->hChkReveal, BM_GETCHECK, 0, 0) == BST_CHECKED);
            ctx->settings->promptOpenLibrary = (SendMessageW(ctx->hChkPromptLib, BM_GETCHECK, 0, 0) == BST_CHECKED);
            ctx->settings->playBeeps = (SendMessageW(ctx->hChkBeeps, BM_GETCHECK, 0, 0) == BST_CHECKED);
            ctx->settings->announceLevelContinuously = (SendMessageW(ctx->hChkAnnounceLevel, BM_GETCHECK, 0, 0) == BST_CHECKED);

            GetWindowTextW(ctx->hComboFmt, buf, MAX_PATH);
            ctx->settings->format = buf;

            GetWindowTextW(ctx->hComboBit, buf, MAX_PATH);
            ctx->settings->bitrate = buf;

            GetWindowTextW(ctx->hComboSr, buf, MAX_PATH);
            int parsedSr = _wtoi(buf);
            if (parsedSr >= 16000 && parsedSr <= 48000) {
                ctx->settings->sampleRate = static_cast<uint32_t>(parsedSr);
            } else {
                ctx->settings->sampleRate = 48000;
            }

            ctx->settings->separateTracks = (SendMessageW(ctx->hChkSep, BM_GETCHECK, 0, 0) == BST_CHECKED);
            ctx->settings->micVolume = std::clamp((int)SendMessageW(ctx->hSliderMicVol, TBM_GETPOS, 0, 0), 0, 200);
            ctx->settings->systemVolume = std::clamp((int)SendMessageW(ctx->hSliderSysVol, TBM_GETPOS, 0, 0), 0, 200);
            ctx->settings->enableDenoise = (SendMessageW(ctx->hChkDenoise, BM_GETCHECK, 0, 0) == BST_CHECKED);
            ctx->settings->denoiseStrength = (int)SendMessageW(ctx->hSliderDenoise, TBM_GETPOS, 0, 0);

            GetWindowTextW(ctx->hEditBoost, buf, MAX_PATH);
            ctx->settings->micBoostDb = std::clamp(_wtoi(buf), 0, 30);
            ctx->settings->skipSilence = (SendMessageW(ctx->hChkSilence, BM_GETCHECK, 0, 0) == BST_CHECKED);
            ctx->settings->normalizeAudio = (SendMessageW(ctx->hChkNormalize, BM_GETCHECK, 0, 0) == BST_CHECKED);

            GetWindowTextW(ctx->hComboRate, buf, MAX_PATH);
            ctx->settings->libraryPlaybackRate = buf;
            ctx->settings->confirmDelete = (SendMessageW(ctx->hChkConfirmDel, BM_GETCHECK, 0, 0) == BST_CHECKED);

            ctx->settings->hotkeyRec = ctx->tempRecKey;
            ctx->settings->hotkeyPause = ctx->tempPauseKey;

            // Capture Apps Page
            if (ctx->hEditMicDelay) {
                GetWindowTextW(ctx->hEditMicDelay, buf, MAX_PATH);
                ctx->settings->perAppMicDelayMs = std::clamp(_wtoi(buf), 0, 500);
            }
            if (ctx->perAppSupported) {
                ctx->settings->captureApps.clear();
                for (const auto& r : ctx->captureAppRows) {
                    if (r.checked && ctx->settings->captureApps.size() < kMaxPerAppClients) {
                        std::wstring entry = !r.exePath.empty() ? r.exePath : (!r.exeName.empty() ? r.exeName : (r.processId != 0 ? std::to_wstring(r.processId) : L""));
                        if (!entry.empty()) {
                            ctx->settings->captureApps.push_back(std::move(entry));
                        }
                    }
                }
            }

            ctx->settings->save();
            ctx->saved = true;
            ctx->running = false;
            PostMessageW(hWnd, WM_NULL, 0, 0);
            return 0;
        }
        break;
    }

    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wParam;
        SetTextColor(hdc, RGB(226, 232, 240));
        SetBkColor(hdc, RGB(11, 18, 30));
        return (INT_PTR)(ctx && ctx->hDlgBrush ? ctx->hDlgBrush : GetStockObject(NULL_BRUSH));
    }

    case WM_CLOSE:
        if (ctx) ctx->running = false;
        PostMessageW(hWnd, WM_NULL, 0, 0);
        return 0;

    default:
        break;
    }

    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

} // namespace

bool capture_app_row_matches(const CaptureAppRow& row, const std::vector<std::wstring>& selected) {
    return row_matches_selection_list(row, selected);
}

std::vector<CaptureAppRow> enumerate_audio_session_apps() {
    return enumerate_audio_session_apps_impl();
}

bool SettingsDialog::show(HWND parentHwnd, AppSettings& settings, int initialTab) {
    DialogContext ctx;
    ctx.settings = &settings;
    ctx.dpi = query_dlg_dpi(parentHwnd);
    ctx.tempRecKey = settings.hotkeyRec;
    ctx.tempPauseKey = settings.hotkeyPause;
    ctx.perAppSupported = is_process_loopback_runtime_supported();
    ctx.hPageBrush = CreateSolidBrush(kDlgCard);
    ctx.hDlgBrush = CreateSolidBrush(kDlgBg);
    ctx.hHeaderBrush = CreateSolidBrush(kDlgHeader);
    ctx.hBorderPen = CreatePen(PS_SOLID, 1, kDlgBorder);

    static bool s_classesRegistered = false;
    if (!s_classesRegistered) {
        WNDCLASSEXW pcx{};
        pcx.cbSize = sizeof(WNDCLASSEXW);
        pcx.lpfnWndProc = PageProc;
        pcx.hInstance = GetModuleHandleW(nullptr);
        pcx.hbrBackground = CreateSolidBrush(kDlgBg);
        pcx.lpszClassName = kSettingsPageClassName;
        RegisterClassExW(&pcx);

        WNDCLASSEXW dcx{};
        dcx.cbSize = sizeof(WNDCLASSEXW);
        dcx.lpfnWndProc = SettingsWndProc;
        dcx.hInstance = GetModuleHandleW(nullptr);
        dcx.hbrBackground = CreateSolidBrush(kDlgBg);
        dcx.lpszClassName = kSettingsDlgClassName;
        RegisterClassExW(&dcx);

        s_classesRegistered = true;
    }

    int startTab = std::clamp(initialTab, 0, SettingsDialog::kTabCaptureApps);
    const DWORD dlgStyle = WS_POPUP | WS_VISIBLE | WS_CAPTION | WS_SYSMENU;
    const DWORD dlgExStyle = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    RECT initRc{ 0, 0, ctx.s(700), ctx.s(kPageHeights[startTab] + 170) };
    adjust_dlg_rect_for_dpi(&initRc, dlgStyle, FALSE, dlgExStyle, ctx.dpi);

    HWND hDlg = CreateWindowExW(dlgExStyle, kSettingsDlgClassName, L"Preferences",
                                dlgStyle,
                                CW_USEDEFAULT, CW_USEDEFAULT,
                                initRc.right - initRc.left, initRc.bottom - initRc.top,
                                parentHwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hDlg) {
        if (ctx.hPageBrush) DeleteObject(ctx.hPageBrush);
        if (ctx.hDlgBrush) DeleteObject(ctx.hDlgBrush);
        if (ctx.hHeaderBrush) DeleteObject(ctx.hHeaderBrush);
        if (ctx.hBorderPen) DeleteObject(ctx.hBorderPen);
        return false;
    }

    ctx.hDlg = hDlg;
    ctx.dpi = query_dlg_dpi(hDlg);
    SetWindowLongPtrW(hDlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&ctx));

    BOOL darkTitle = TRUE;
    DwmSetWindowAttribute(hDlg, 20, &darkTitle, sizeof(darkTitle));

    const int d = static_cast<int>(ctx.dpi);
    ctx.hTitleFont = CreateFontW(-MulDiv(16, d, 72), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH, L"Segoe UI");
    ctx.hSubFont = CreateFontW(-MulDiv(9, d, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH, L"Segoe UI");
    ctx.hSectionFont = CreateFontW(-MulDiv(10, d, 72), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                   DEFAULT_PITCH, L"Segoe UI");
    ctx.hBodyFont = CreateFontW(-MulDiv(10, d, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, L"Segoe UI");
    ctx.hBoldFont = CreateFontW(-MulDiv(10, d, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, L"Segoe UI");
    auto s = [&ctx](int dip) { return ctx.s(dip); };

    // Tab Control
    ctx.hTab = CreateWindowExW(0, WC_TABCONTROLW, L"",
                               WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP,
                               s(20), s(70), s(660), s(34 + kPageHeights[startTab]),
                               hDlg, (HMENU)IDC_TAB_MAIN, GetModuleHandleW(nullptr), nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hTab, L"Settings categories");

    TCITEMW tie{};
    tie.mask = TCIF_TEXT;
    tie.pszText = (LPWSTR)L"General";
    TabCtrl_InsertItem(ctx.hTab, 0, &tie);
    tie.pszText = (LPWSTR)L"Audio";
    TabCtrl_InsertItem(ctx.hTab, 1, &tie);
    tie.pszText = (LPWSTR)L"Library";
    TabCtrl_InsertItem(ctx.hTab, 2, &tie);
    tie.pszText = (LPWSTR)L"Shortcuts";
    TabCtrl_InsertItem(ctx.hTab, 3, &tie);
    tie.pszText = (LPWSTR)L"Capt&ure apps";
    TabCtrl_InsertItem(ctx.hTab, 4, &tie);

    // -------------------------------------------------------------
    // Page 1: General (pageH = 384)
    // -------------------------------------------------------------
    ctx.hPageGeneral = CreateWindowExW(WS_EX_CONTROLPARENT, kSettingsPageClassName, L"",
                                       WS_CHILD | WS_VISIBLE,
                                       s(24), s(102), s(652), s(kPageHeights[0]),
                                       hDlg, nullptr, GetModuleHandleW(nullptr), nullptr);

    // Card 1: Storage & Naming
    CreateWindowExW(0, L"STATIC", L"Save &folder:", WS_CHILD | WS_VISIBLE,
                    s(20), s(40), s(120), s(20), ctx.hPageGeneral, nullptr, nullptr, nullptr);
    std::wstring displaySavePath = settings.savePath.empty() ? AppSettings::get_default_save_path() : settings.savePath;
    ctx.hEditPath = CreateWindowExW(0, L"EDIT", displaySavePath.c_str(),
                                    WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL | ES_READONLY,
                                    s(146), s(37), s(384), s(26), ctx.hPageGeneral, (HMENU)IDC_EDIT_PATH, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hEditPath, L"Save folder");
    HWND hBtnBrowse = CreateWindowExW(0, L"BUTTON", L"&Browse",
                                      WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                      s(540), s(36), s(92), s(28), ctx.hPageGeneral, (HMENU)IDC_BTN_BROWSE, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnBrowse, L"Browse for save folder");

    CreateWindowExW(0, L"STATIC", L"Count&down (sec):", WS_CHILD | WS_VISIBLE,
                    s(20), s(74), s(120), s(20), ctx.hPageGeneral, nullptr, nullptr, nullptr);
    ctx.hEditCount = CreateWindowExW(0, L"EDIT", std::to_wstring(settings.countdownSeconds).c_str(),
                                     WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_NUMBER,
                                     s(146), s(71), s(80), s(26), ctx.hPageGeneral, (HMENU)IDC_EDIT_COUNT, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hEditCount, L"Countdown seconds");
    ctx.hSpinCount = CreateWindowExW(0, UPDOWN_CLASSW, L"",
                                      WS_CHILD | WS_VISIBLE | UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS,
                                      0, 0, 0, 0, ctx.hPageGeneral, (HMENU)IDC_SPIN_COUNT, nullptr, nullptr);
    SendMessageW(ctx.hSpinCount, UDM_SETBUDDY, (WPARAM)ctx.hEditCount, 0);
    SendMessageW(ctx.hSpinCount, UDM_SETRANGE32, 0, 10);
    SendMessageW(ctx.hSpinCount, UDM_SETPOS32, 0, std::clamp(settings.countdownSeconds, 0, 10));
    AccessibilityManager::instance().set_accessible_name(ctx.hSpinCount, L"Countdown");
    AccessibilityManager::instance().set_accessible_role(ctx.hSpinCount, ROLE_SYSTEM_SPINBUTTON);
    AccessibilityManager::instance().set_accessible_value(ctx.hSpinCount, format_acc_seconds_value(settings.countdownSeconds));

    CreateWindowExW(0, L"STATIC", L"Filename &pattern:", WS_CHILD | WS_VISIBLE,
                    s(20), s(108), s(120), s(20), ctx.hPageGeneral, nullptr, nullptr, nullptr);
    ctx.hEditPattern = CreateWindowExW(0, L"EDIT", settings.filenamePattern.c_str(),
                                       WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
                                       s(146), s(105), s(486), s(26), ctx.hPageGeneral, (HMENU)IDC_EDIT_PATTERN, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hEditPattern, L"Filename pattern");
    CreateWindowExW(0, L"STATIC", L"Available tokens: {title}, {date}, {time}, {type}",
                    WS_CHILD | WS_VISIBLE,
                    s(146), s(133), s(486), s(18), ctx.hPageGeneral, nullptr, nullptr, nullptr);

    // Card 2: After Save
    ctx.hChkAutoLib = CreateWindowExW(0, L"BUTTON", L"&Open the library automatically after a successful save",
                                      WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                      s(20), s(198), s(612), s(24), ctx.hPageGeneral, (HMENU)IDC_CHK_AUTO_LIB, nullptr, nullptr);
    SendMessageW(ctx.hChkAutoLib, BM_SETCHECK, settings.autoOpenLibrary ? BST_CHECKED : BST_UNCHECKED, 0);
    AccessibilityManager::instance().set_accessible_name(ctx.hChkAutoLib, L"Open the library automatically after a successful save");

    ctx.hChkReveal = CreateWindowExW(0, L"BUTTON", L"&Reveal the new file in Explorer after saving",
                                     WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                     s(20), s(226), s(612), s(24), ctx.hPageGeneral, (HMENU)IDC_CHK_REVEAL, nullptr, nullptr);
    SendMessageW(ctx.hChkReveal, BM_SETCHECK, settings.revealInFolderAfterSave ? BST_CHECKED : BST_UNCHECKED, 0);
    AccessibilityManager::instance().set_accessible_name(ctx.hChkReveal, L"Reveal the new file in Explorer after saving");

    ctx.hChkPromptLib = CreateWindowExW(0, L"BUTTON", L"Pro&mpt to open library if neither of the above are checked",
                                        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                        s(20), s(254), s(612), s(24), ctx.hPageGeneral, (HMENU)IDC_CHK_PROMPT_LIB, nullptr, nullptr);
    SendMessageW(ctx.hChkPromptLib, BM_SETCHECK, settings.promptOpenLibrary ? BST_CHECKED : BST_UNCHECKED, 0);
    AccessibilityManager::instance().set_accessible_name(ctx.hChkPromptLib, L"Prompt to open library if neither of the above are checked");

    // Card 3: Alerts
    ctx.hChkBeeps = CreateWindowExW(0, L"BUTTON", L"Play feedbac&k beeps for start, stop, pause, and resume",
                                    WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                    s(20), s(328), s(612), s(24), ctx.hPageGeneral, (HMENU)IDC_CHK_BEEPS, nullptr, nullptr);
    SendMessageW(ctx.hChkBeeps, BM_SETCHECK, settings.playBeeps ? BST_CHECKED : BST_UNCHECKED, 0);
    AccessibilityManager::instance().set_accessible_name(ctx.hChkBeeps, L"Play feedback beeps for start, stop, pause, and resume");

    ctx.hChkAnnounceLevel = CreateWindowExW(0, L"BUTTON", L"&Announce level continuously while recording",
                                            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                            s(20), s(352), s(612), s(24), ctx.hPageGeneral, (HMENU)IDC_CHK_ANNOUNCE_LEVEL, nullptr, nullptr);
    SendMessageW(ctx.hChkAnnounceLevel, BM_SETCHECK, settings.announceLevelContinuously ? BST_CHECKED : BST_UNCHECKED, 0);
    AccessibilityManager::instance().set_accessible_name(ctx.hChkAnnounceLevel, L"Announce level continuously while recording");

    // -------------------------------------------------------------
    // Page 2: Audio (pageH = 404)
    // -------------------------------------------------------------
    ctx.hPageAudio = CreateWindowExW(WS_EX_CONTROLPARENT, kSettingsPageClassName, L"",
                                     WS_CHILD,
                                     s(24), s(102), s(652), s(kPageHeights[1]),
                                     hDlg, nullptr, GetModuleHandleW(nullptr), nullptr);

    // Card 1: Output Format & Sample Rate (wide Sample rate combo so "48000 Hz" never clips)
    CreateWindowExW(0, L"STATIC", L"&Format:", WS_CHILD | WS_VISIBLE,
                    s(20), s(40), s(60), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);
    ctx.hComboFmt = CreateWindowExW(0, L"COMBOBOX", L"",
                                    WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP,
                                    s(84), s(36), s(96), s(150), ctx.hPageAudio, (HMENU)IDC_COMBO_FMT, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hComboFmt, L"Output format");
    SendMessageW(ctx.hComboFmt, CB_ADDSTRING, 0, (LPARAM)L"MP3");
    SendMessageW(ctx.hComboFmt, CB_ADDSTRING, 0, (LPARAM)L"WAV");
    SendMessageW(ctx.hComboFmt, CB_ADDSTRING, 0, (LPARAM)L"AAC");
    SendMessageW(ctx.hComboFmt, CB_SELECTSTRING, -1, (LPARAM)settings.format.c_str());

    ctx.hLblSr = CreateWindowExW(0, L"STATIC", L"Sample &rate:", WS_CHILD | WS_VISIBLE,
                                 s(194), s(40), s(92), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);
    ctx.hComboSr = CreateWindowExW(0, L"COMBOBOX", L"",
                                   WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP,
                                   s(290), s(36), s(136), s(180), ctx.hPageAudio, (HMENU)IDC_COMBO_SR, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hComboSr, L"Sample rate");
    SendMessageW(ctx.hComboSr, CB_ADDSTRING, 0, (LPARAM)L"16000 Hz");
    SendMessageW(ctx.hComboSr, CB_ADDSTRING, 0, (LPARAM)L"22050 Hz");
    SendMessageW(ctx.hComboSr, CB_ADDSTRING, 0, (LPARAM)L"32000 Hz");
    SendMessageW(ctx.hComboSr, CB_ADDSTRING, 0, (LPARAM)L"44100 Hz");
    SendMessageW(ctx.hComboSr, CB_ADDSTRING, 0, (LPARAM)L"48000 Hz");

    std::wstring srStr = std::to_wstring(settings.sampleRate) + L" Hz";
    if (SendMessageW(ctx.hComboSr, CB_SELECTSTRING, -1, (LPARAM)srStr.c_str()) == CB_ERR) {
        SendMessageW(ctx.hComboSr, CB_SETCURSEL, 4, 0); // Default 48000
    }

    ctx.hLblBit = CreateWindowExW(0, L"STATIC", L"&Bitrate:", WS_CHILD | WS_VISIBLE,
                                  s(440), s(40), s(58), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);
    ctx.hComboBit = CreateWindowExW(0, L"COMBOBOX", L"",
                                    WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP,
                                    s(502), s(36), s(130), s(150), ctx.hPageAudio, (HMENU)IDC_COMBO_BIT, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hComboBit, L"Bitrate");
    SendMessageW(ctx.hComboBit, CB_ADDSTRING, 0, (LPARAM)L"128k");
    SendMessageW(ctx.hComboBit, CB_ADDSTRING, 0, (LPARAM)L"192k");
    SendMessageW(ctx.hComboBit, CB_ADDSTRING, 0, (LPARAM)L"256k");
    SendMessageW(ctx.hComboBit, CB_ADDSTRING, 0, (LPARAM)L"320k");
    SendMessageW(ctx.hComboBit, CB_SELECTSTRING, -1, (LPARAM)(settings.bitrate.empty() ? L"192k" : settings.bitrate.c_str()));

    ctx.hChkSep = CreateWindowExW(0, L"BUTTON", L"Also save separate mic and system &tracks when both are recorded",
                                  WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                  s(20), s(74), s(612), s(24), ctx.hPageAudio, (HMENU)IDC_CHK_SEP, nullptr, nullptr);
    SendMessageW(ctx.hChkSep, BM_SETCHECK, settings.separateTracks ? BST_CHECKED : BST_UNCHECKED, 0);
    AccessibilityManager::instance().set_accessible_name(ctx.hChkSep, L"Also save separate mic and system tracks when both are recorded");

    // Card 2: Audio Levels (aligned slider column)
    CreateWindowExW(0, L"STATIC", L"&Mic Volume:", WS_CHILD | WS_VISIBLE,
                    s(20), s(154), s(114), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);
    ctx.hSliderMicVol = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ,
                                        s(140), s(150), s(392), s(26), ctx.hPageAudio, (HMENU)IDC_SLIDER_MIC_VOL, nullptr, nullptr);
    SendMessageW(ctx.hSliderMicVol, TBM_SETRANGE, TRUE, MAKELPARAM(0, 200));
    SendMessageW(ctx.hSliderMicVol, TBM_SETTICFREQ, 10, 0);
    SendMessageW(ctx.hSliderMicVol, TBM_SETLINESIZE, 0, 1);
    SendMessageW(ctx.hSliderMicVol, TBM_SETPAGESIZE, 0, 10);
    SendMessageW(ctx.hSliderMicVol, TBM_SETPOS, TRUE, settings.micVolume);
    SetWindowSubclass(ctx.hSliderMicVol, VolumeSliderSubclassProc, 201, 0);

    ctx.hLblMicVolVal = CreateWindowExW(0, L"STATIC", format_volume_label(settings.micVolume).c_str(),
                                        WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                        s(538), s(154), s(94), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);

    CreateWindowExW(0, L"STATIC", L"S&ystem Volume:", WS_CHILD | WS_VISIBLE,
                    s(20), s(188), s(114), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);
    ctx.hSliderSysVol = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ,
                                        s(140), s(184), s(392), s(26), ctx.hPageAudio, (HMENU)IDC_SLIDER_SYS_VOL, nullptr, nullptr);
    SendMessageW(ctx.hSliderSysVol, TBM_SETRANGE, TRUE, MAKELPARAM(0, 200));
    SendMessageW(ctx.hSliderSysVol, TBM_SETTICFREQ, 10, 0);
    SendMessageW(ctx.hSliderSysVol, TBM_SETLINESIZE, 0, 1);
    SendMessageW(ctx.hSliderSysVol, TBM_SETPAGESIZE, 0, 10);
    SendMessageW(ctx.hSliderSysVol, TBM_SETPOS, TRUE, settings.systemVolume);
    SetWindowSubclass(ctx.hSliderSysVol, VolumeSliderSubclassProc, 202, 0);

    ctx.hLblSysVolVal = CreateWindowExW(0, L"STATIC", format_volume_label(settings.systemVolume).c_str(),
                                        WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                        s(538), s(188), s(94), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);

    // Card 3: Voice Processing & Post-Processing
    ctx.hChkDenoise = CreateWindowExW(0, L"BUTTON", L"&Enable win-rnnoise neural voice cleanup on the microphone track",
                                      WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                      s(20), s(264), s(612), s(24), ctx.hPageAudio, (HMENU)IDC_CHK_DENOISE, nullptr, nullptr);
    SendMessageW(ctx.hChkDenoise, BM_SETCHECK, settings.enableDenoise ? BST_CHECKED : BST_UNCHECKED, 0);
    AccessibilityManager::instance().set_accessible_name(ctx.hChkDenoise, L"Enable win-rnnoise neural voice cleanup on the microphone track");

    CreateWindowExW(0, L"STATIC", L"&Denoise:", WS_CHILD | WS_VISIBLE,
                    s(20), s(296), s(114), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);
    ctx.hSliderDenoise = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ | TBS_NOTICKS,
                                         s(140), s(292), s(392), s(26), ctx.hPageAudio, (HMENU)IDC_SLIDER_DENOISE, nullptr, nullptr);
    SendMessageW(ctx.hSliderDenoise, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
    SendMessageW(ctx.hSliderDenoise, TBM_SETLINESIZE, 0, 1);
    SendMessageW(ctx.hSliderDenoise, TBM_SETPAGESIZE, 0, 10);
    SendMessageW(ctx.hSliderDenoise, TBM_SETPOS, TRUE, settings.denoiseStrength);
    SetWindowSubclass(ctx.hSliderDenoise, VolumeSliderSubclassProc, 203, 0);
    EnableWindow(ctx.hSliderDenoise, settings.enableDenoise ? TRUE : FALSE);

    ctx.hLblDenoiseVal = CreateWindowExW(0, L"STATIC", (std::to_wstring(settings.denoiseStrength) + L"%").c_str(),
                                         WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                         s(538), s(296), s(94), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);

    CreateWindowExW(0, L"STATIC", L"Mic &gain boost (dB):", WS_CHILD | WS_VISIBLE,
                    s(20), s(332), s(144), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);
    ctx.hEditBoost = CreateWindowExW(0, L"EDIT", std::to_wstring(settings.micBoostDb).c_str(),
                                     WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_NUMBER,
                                     s(170), s(328), s(76), s(26), ctx.hPageAudio, (HMENU)IDC_EDIT_BOOST, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hEditBoost, L"Mic gain boost");
    AccessibilityManager::instance().set_accessible_value(ctx.hEditBoost, format_acc_db_value(settings.micBoostDb));
    ctx.hSpinBoost = CreateWindowExW(0, UPDOWN_CLASSW, L"",
                                      WS_CHILD | WS_VISIBLE | UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS,
                                      0, 0, 0, 0, ctx.hPageAudio, (HMENU)IDC_SPIN_BOOST, nullptr, nullptr);
    SendMessageW(ctx.hSpinBoost, UDM_SETBUDDY, (WPARAM)ctx.hEditBoost, 0);
    SendMessageW(ctx.hSpinBoost, UDM_SETRANGE32, 0, 30);
    SendMessageW(ctx.hSpinBoost, UDM_SETPOS32, 0, std::clamp(settings.micBoostDb, 0, 30));
    AccessibilityManager::instance().set_accessible_name(ctx.hSpinBoost, L"Mic gain boost");
    AccessibilityManager::instance().set_accessible_role(ctx.hSpinBoost, ROLE_SYSTEM_SPINBUTTON);
    AccessibilityManager::instance().set_accessible_value(ctx.hSpinBoost, format_acc_db_value(settings.micBoostDb));

    CreateWindowExW(0, L"STATIC", L"100% is normal. 101% - 200% adds gain boost.",
                    WS_CHILD | WS_VISIBLE,
                    s(260), s(332), s(372), s(20), ctx.hPageAudio, nullptr, nullptr, nullptr);

    ctx.hChkSilence = CreateWindowExW(0, L"BUTTON", L"Sk&ip silent segments during post-processing",
                                      WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                      s(20), s(364), s(304), s(24), ctx.hPageAudio, (HMENU)IDC_CHK_SILENCE, nullptr, nullptr);
    SendMessageW(ctx.hChkSilence, BM_SETCHECK, settings.skipSilence ? BST_CHECKED : BST_UNCHECKED, 0);
    AccessibilityManager::instance().set_accessible_name(ctx.hChkSilence, L"Skip silent segments during post-processing");

    ctx.hChkNormalize = CreateWindowExW(0, L"BUTTON", L"&Normalize audio peak level (-1 dBFS)",
                                        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                        s(332), s(364), s(300), s(24), ctx.hPageAudio, (HMENU)IDC_CHK_NORMALIZE, nullptr, nullptr);
    SendMessageW(ctx.hChkNormalize, BM_SETCHECK, settings.normalizeAudio ? BST_CHECKED : BST_UNCHECKED, 0);
    AccessibilityManager::instance().set_accessible_name(ctx.hChkNormalize, L"Normalize audio peak level (-1 dBFS)");

    AccessibilityManager::instance().set_accessible_name(ctx.hSliderMicVol, L"Mic volume");
    AccessibilityManager::instance().set_accessible_role(ctx.hSliderMicVol, ROLE_SYSTEM_SLIDER);
    AccessibilityManager::instance().set_accessible_value(ctx.hSliderMicVol, format_acc_percent_value(settings.micVolume));
    AccessibilityManager::instance().set_accessible_name(ctx.hSliderSysVol, L"System volume");
    AccessibilityManager::instance().set_accessible_role(ctx.hSliderSysVol, ROLE_SYSTEM_SLIDER);
    AccessibilityManager::instance().set_accessible_value(ctx.hSliderSysVol, format_acc_percent_value(settings.systemVolume));
    AccessibilityManager::instance().set_accessible_name(ctx.hSliderDenoise, L"Denoise strength");
    AccessibilityManager::instance().set_accessible_role(ctx.hSliderDenoise, ROLE_SYSTEM_SLIDER);
    AccessibilityManager::instance().set_accessible_value(ctx.hSliderDenoise, format_acc_percent_value(settings.denoiseStrength));

    // -------------------------------------------------------------
    // Page 3: Library (pageH = 266)
    // -------------------------------------------------------------
    ctx.hPageLibrary = CreateWindowExW(WS_EX_CONTROLPARENT, kSettingsPageClassName, L"",
                                       WS_CHILD,
                                       s(24), s(102), s(652), s(kPageHeights[2]),
                                       hDlg, nullptr, GetModuleHandleW(nullptr), nullptr);

    // Card 1: Playback Defaults
    CreateWindowExW(0, L"STATIC", L"&Default speed:", WS_CHILD | WS_VISIBLE,
                    s(20), s(40), s(116), s(20), ctx.hPageLibrary, nullptr, nullptr, nullptr);
    ctx.hComboRate = CreateWindowExW(0, L"COMBOBOX", L"",
                                     WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP,
                                     s(142), s(36), s(130), s(160), ctx.hPageLibrary, (HMENU)IDC_COMBO_RATE, nullptr, nullptr);
    SendMessageW(ctx.hComboRate, CB_ADDSTRING, 0, (LPARAM)L"0.5x");
    SendMessageW(ctx.hComboRate, CB_ADDSTRING, 0, (LPARAM)L"0.75x");
    SendMessageW(ctx.hComboRate, CB_ADDSTRING, 0, (LPARAM)L"1.0x");
    SendMessageW(ctx.hComboRate, CB_ADDSTRING, 0, (LPARAM)L"1.25x");
    SendMessageW(ctx.hComboRate, CB_ADDSTRING, 0, (LPARAM)L"1.5x");
    SendMessageW(ctx.hComboRate, CB_ADDSTRING, 0, (LPARAM)L"2.0x");
    std::wstring initRate = settings.libraryPlaybackRate.empty() ? L"1.0x" : settings.libraryPlaybackRate;
    SendMessageW(ctx.hComboRate, CB_SELECTSTRING, -1, (LPARAM)initRate.c_str());
    AccessibilityManager::instance().set_accessible_name(ctx.hComboRate, L"Playback speed");
    AccessibilityManager::instance().set_accessible_value(ctx.hComboRate, format_acc_speed_value(initRate));

    ctx.hChkConfirmDel = CreateWindowExW(0, L"BUTTON", L"Con&firm before permanently deleting recordings",
                                         WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                         s(20), s(74), s(612), s(24), ctx.hPageLibrary, (HMENU)IDC_CHK_CONFIRM_DEL, nullptr, nullptr);
    SendMessageW(ctx.hChkConfirmDel, BM_SETCHECK, settings.confirmDelete ? BST_CHECKED : BST_UNCHECKED, 0);
    AccessibilityManager::instance().set_accessible_name(ctx.hChkConfirmDel, L"Confirm before permanently deleting recordings");

    // Card 2: Keyboard Flow (two aligned columns: key + action, one shortcut per line)
    struct ShortcutRow { const wchar_t* key; const wchar_t* desc; };
    static const ShortcutRow kLibShortcuts[] = {
        { L"Enter / Space", L"Play or pause selected recording" },
        { L"Escape",        L"Close library panel and return to main window" },
        { L"Delete",        L"Remove selected recording" },
        { L"Ctrl + C",      L"Copy file path to clipboard" }
    };
    std::vector<HWND> boldKeyLabels;
    for (size_t i = 0; i < std::size(kLibShortcuts); ++i) {
        int rowY = 152 + static_cast<int>(i) * 26;
        HWND hKey = CreateWindowExW(0, L"STATIC", kLibShortcuts[i].key, WS_CHILD | WS_VISIBLE,
                                    s(20), s(rowY), s(130), s(20), ctx.hPageLibrary, nullptr, nullptr, nullptr);
        CreateWindowExW(0, L"STATIC", kLibShortcuts[i].desc, WS_CHILD | WS_VISIBLE,
                        s(158), s(rowY), s(474), s(20), ctx.hPageLibrary, nullptr, nullptr, nullptr);
        boldKeyLabels.push_back(hKey);
    }

    // -------------------------------------------------------------
    // Page 4: Shortcuts (pageH = 172)
    // -------------------------------------------------------------
    ctx.hPageHotkeys = CreateWindowExW(WS_EX_CONTROLPARENT, kSettingsPageClassName, L"",
                                       WS_CHILD,
                                       s(24), s(102), s(652), s(kPageHeights[3]),
                                       hDlg, nullptr, GetModuleHandleW(nullptr), nullptr);

    CreateWindowExW(0, L"STATIC", L"St&art / Stop:", WS_CHILD | WS_VISIBLE,
                    s(20), s(44), s(124), s(20), ctx.hPageHotkeys, nullptr, nullptr, nullptr);
    ctx.hEditHkRec = CreateWindowExW(0, L"EDIT", ctx.tempRecKey.c_str(),
                                     WS_CHILD | WS_VISIBLE | WS_BORDER | ES_READONLY | WS_TABSTOP,
                                     s(150), s(40), s(326), s(28), ctx.hPageHotkeys, (HMENU)IDC_EDIT_HK_REC, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hEditHkRec, L"Start or Stop global hotkey");
    HWND hBtnSetRec = CreateWindowExW(0, L"BUTTON", L"S&et",
                                      WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                      s(486), s(40), s(66), s(28), ctx.hPageHotkeys, (HMENU)IDC_BTN_SET_REC, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnSetRec, L"Set Start or Stop hotkey");
    HWND hBtnClrRec = CreateWindowExW(0, L"BUTTON", L"&X",
                                      WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                      s(560), s(40), s(72), s(28), ctx.hPageHotkeys, (HMENU)IDC_BTN_CLR_REC, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnClrRec, L"Clear Start or Stop hotkey");

    CreateWindowExW(0, L"STATIC", L"&Pause / Resume:", WS_CHILD | WS_VISIBLE,
                    s(20), s(84), s(124), s(20), ctx.hPageHotkeys, nullptr, nullptr, nullptr);
    ctx.hEditHkPause = CreateWindowExW(0, L"EDIT", ctx.tempPauseKey.c_str(),
                                       WS_CHILD | WS_VISIBLE | WS_BORDER | ES_READONLY | WS_TABSTOP,
                                       s(150), s(80), s(326), s(28), ctx.hPageHotkeys, (HMENU)IDC_EDIT_HK_PAUSE, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hEditHkPause, L"Pause or Resume global hotkey");
    HWND hBtnSetPause = CreateWindowExW(0, L"BUTTON", L"Se&t",
                                        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                        s(486), s(80), s(66), s(28), ctx.hPageHotkeys, (HMENU)IDC_BTN_SET_PAUSE, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnSetPause, L"Set Pause or Resume hotkey");
    HWND hBtnClrPause = CreateWindowExW(0, L"BUTTON", L"Clear (&Z)",
                                        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                        s(560), s(80), s(72), s(28), ctx.hPageHotkeys, (HMENU)IDC_BTN_CLR_PAUSE, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnClrPause, L"Clear Pause or Resume hotkey");

    CreateWindowExW(0, L"STATIC", L"Keep shortcuts distinct to avoid accidental actions.",
                    WS_CHILD | WS_VISIBLE,
                    s(150), s(122), s(482), s(20), ctx.hPageHotkeys, nullptr, nullptr, nullptr);

    // -------------------------------------------------------------
    // Page 5: Capture Apps (pageH = 380)
    // -------------------------------------------------------------
    ctx.hPageCaptureApps = CreateWindowExW(WS_EX_CONTROLPARENT, kSettingsPageClassName, L"",
                                           WS_CHILD,
                                           s(24), s(102), s(652), s(kPageHeights[4]),
                                           hDlg, nullptr, GetModuleHandleW(nullptr), nullptr);

    ctx.hLblAppsStatus = CreateWindowExW(0, L"STATIC", L"",
                                         WS_CHILD | WS_VISIBLE,
                                         s(20), s(38), s(476), s(22), ctx.hPageCaptureApps, nullptr, nullptr, nullptr);

    ctx.hBtnRefreshApps = CreateWindowExW(0, L"BUTTON", L"&Refresh list",
                                          WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                          s(504), s(34), s(128), s(28), ctx.hPageCaptureApps,
                                          (HMENU)IDC_BTN_REFRESH_APPS, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(ctx.hBtnRefreshApps, L"Refresh running apps list");

    CreateWindowExW(0, L"STATIC", L"Selected &apps",
                    WS_CHILD | WS_VISIBLE,
                    s(20), s(66), s(140), s(20), ctx.hPageCaptureApps, nullptr, nullptr, nullptr);

    ctx.hListApps = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                    WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP |
                                    LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                    s(20), s(90), s(612), s(170), ctx.hPageCaptureApps,
                                    (HMENU)IDC_LIST_CAPTURE_APPS, GetModuleHandleW(nullptr), nullptr);
    ListView_SetExtendedListViewStyle(
        ctx.hListApps, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetBkColor(ctx.hListApps, kDlgWell);
    ListView_SetTextBkColor(ctx.hListApps, kDlgWell);
    ListView_SetTextColor(ctx.hListApps, kDlgText);
    {
        LVCOLUMNW lvc{};
        lvc.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        lvc.iSubItem = 0;
        lvc.pszText = const_cast<wchar_t*>(L"Application");
        lvc.cx = s(404);
        ListView_InsertColumn(ctx.hListApps, 0, &lvc);

        lvc.iSubItem = 1;
        lvc.pszText = const_cast<wchar_t*>(L"Process");
        lvc.cx = s(180);
        ListView_InsertColumn(ctx.hListApps, 1, &lvc);
    }
    if (ctx.perAppSupported) {
        AccessibilityManager::instance().set_accessible_name(ctx.hListApps, L"Capture apps");
    } else {
        AccessibilityManager::instance().set_accessible_name(
            ctx.hListApps, L"Capture apps list, unavailable on this Windows version");
        EnableWindow(ctx.hListApps, FALSE);
        EnableWindow(ctx.hBtnRefreshApps, FALSE);
    }
    populate_capture_apps_list(&ctx, settings.captureApps);

    // Card 2: Per-App Sync Delay
    CreateWindowExW(0, L"STATIC", L"Microphone &delay while capturing apps (ms):",
                    WS_CHILD | WS_VISIBLE,
                    s(20), s(316), s(316), s(20), ctx.hPageCaptureApps, nullptr, nullptr, nullptr);
    int clampedDelay = std::clamp(settings.perAppMicDelayMs, 0, 500);
    ctx.hEditMicDelay = CreateWindowExW(0, L"EDIT", std::to_wstring(clampedDelay).c_str(),
                                        WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER | WS_TABSTOP,
                                        s(344), s(312), s(84), s(26), ctx.hPageCaptureApps,
                                        (HMENU)IDC_EDIT_MIC_DELAY, nullptr, nullptr);
    ctx.hSpinMicDelay = CreateWindowExW(0, UPDOWN_CLASSW, nullptr,
                                        WS_CHILD | WS_VISIBLE | UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS,
                                        0, 0, 0, 0, ctx.hPageCaptureApps,
                                        (HMENU)IDC_SPIN_MIC_DELAY, nullptr, nullptr);
    SendMessageW(ctx.hSpinMicDelay, UDM_SETBUDDY, (WPARAM)ctx.hEditMicDelay, 0);
    SendMessageW(ctx.hSpinMicDelay, UDM_SETRANGE32, 0, 500);
    SendMessageW(ctx.hSpinMicDelay, UDM_SETPOS32, 0, clampedDelay);
    AccessibilityManager::instance().set_accessible_name(
        ctx.hEditMicDelay,
        L"Microphone delay while capturing apps");
    AccessibilityManager::instance().set_accessible_name(
        ctx.hSpinMicDelay,
        L"Microphone delay while capturing apps");
    std::wstring delayAccVal = std::to_wstring(clampedDelay) + L" milliseconds";
    AccessibilityManager::instance().set_accessible_value(ctx.hEditMicDelay, delayAccVal);
    AccessibilityManager::instance().set_accessible_value(ctx.hSpinMicDelay, delayAccVal);

    ctx.hHintMicDelay = CreateWindowExW(0, L"STATIC",
                                        L"0 turns it off",
                                        WS_CHILD | WS_VISIBLE,
                                        s(20), s(344), s(612), s(20), ctx.hPageCaptureApps, nullptr, nullptr, nullptr);

    // Save & Cancel Buttons on Main Dialog (positioned dynamically per tab by resize_dialog_for_tab)
    HWND hBtnCancel = CreateWindowExW(0, L"BUTTON", L"&Cancel", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                      s(432), s(500), s(112), s(36), hDlg, (HMENU)IDC_BTN_CANCEL, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnCancel, L"Cancel");
    ctx.hBtnCancel = hBtnCancel;

    HWND hBtnSave = CreateWindowExW(0, L"BUTTON", L"&Save Settings", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                    s(554), s(500), s(126), s(36), hDlg, (HMENU)IDC_BTN_SAVE, nullptr, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnSave, L"Save Settings");
    ctx.hBtnSave = hBtnSave;

    // Apply DPI-scaled Segoe UI font to EVERY child control across the dialog and all 5 pages
    auto apply_font_to_children = [](HWND parent, HFONT font) {
        EnumChildWindows(parent, [](HWND child, LPARAM lp) -> BOOL {
            SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(lp), TRUE);
            return TRUE;
        }, reinterpret_cast<LPARAM>(font));
    };
    apply_font_to_children(hDlg, ctx.hBodyFont);
    for (HWND hKey : boldKeyLabels) {
        SendMessageW(hKey, WM_SETFONT, reinterpret_cast<WPARAM>(ctx.hBoldFont), TRUE);
    }

    // Always show keyboard focus rectangles and mnemonic underlines
    SendMessageW(hDlg, WM_UPDATEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0);

    bool isMp3 = (settings.format == L"MP3" || settings.format == L"AAC" || settings.format.empty());
    ShowWindow(ctx.hLblBit, isMp3 ? SW_SHOW : SW_HIDE);
    ShowWindow(ctx.hComboBit, isMp3 ? SW_SHOW : SW_HIDE);

    auto get_tab_controls = [&](int tabIdx) -> std::vector<HWND> {
        std::vector<HWND> ctrls;
        if (tabIdx == 0) {
            ctrls = { ctx.hEditPath, hBtnBrowse, ctx.hEditCount, ctx.hEditPattern,
                      ctx.hChkAutoLib, ctx.hChkReveal, ctx.hChkPromptLib, ctx.hChkBeeps, ctx.hChkAnnounceLevel };
        } else if (tabIdx == 1) {
            ctrls.push_back(ctx.hComboFmt);
            ctrls.push_back(ctx.hComboSr);
            if (IsWindowVisible(ctx.hComboBit)) ctrls.push_back(ctx.hComboBit);
            ctrls.push_back(ctx.hChkSep);
            ctrls.push_back(ctx.hSliderMicVol);
            ctrls.push_back(ctx.hSliderSysVol);
            ctrls.push_back(ctx.hChkDenoise);
            if (IsWindowEnabled(ctx.hSliderDenoise)) ctrls.push_back(ctx.hSliderDenoise);
            ctrls.push_back(ctx.hEditBoost);
            ctrls.push_back(ctx.hChkSilence);
            ctrls.push_back(ctx.hChkNormalize);
        } else if (tabIdx == 2) {
            ctrls = { ctx.hComboRate, ctx.hChkConfirmDel };
        } else if (tabIdx == 3) {
            ctrls = { ctx.hEditHkRec, hBtnSetRec, hBtnClrRec,
                      ctx.hEditHkPause, hBtnSetPause, hBtnClrPause };
        } else if (tabIdx == 4) {
            if (IsWindowEnabled(ctx.hListApps)) ctrls.push_back(ctx.hListApps);
            if (IsWindowEnabled(ctx.hBtnRefreshApps)) ctrls.push_back(ctx.hBtnRefreshApps);
            ctrls.push_back(ctx.hEditMicDelay);
        }
        return ctrls;
    };

    HWND hPrevFocus = GetFocus();
    EnableWindow(parentHwnd, FALSE);
    ShowWindow(hDlg, SW_SHOW);
    TabCtrl_SetCurSel(ctx.hTab, startTab);
    switch_tab(&ctx, startTab);
    if (startTab == SettingsDialog::kTabCaptureApps) {
        if (IsWindowEnabled(ctx.hListApps)) {
            SetFocus(ctx.hListApps);
        } else {
            SetFocus(ctx.hEditMicDelay);
        }
    } else {
        SetFocus(ctx.hTab);
    }

    MSG msg{};
    while (ctx.running) {
        BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
        if (gm == 0) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        if (gm < 0) break;

        if (msg.message == WM_KEYDOWN && (msg.wParam == VK_ESCAPE || msg.wParam == VK_RETURN)) {
            HWND hFocus = GetFocus();
            if (hFocus) {
                wchar_t cls[32]{};
                GetClassNameW(hFocus, cls, 32);
                HWND hCombo = nullptr;
                if (_wcsicmp(cls, L"ComboBox") == 0) {
                    hCombo = hFocus;
                } else {
                    HWND hParent = GetParent(hFocus);
                    if (hParent) {
                        GetClassNameW(hParent, cls, 32);
                        if (_wcsicmp(cls, L"ComboBox") == 0) {
                            hCombo = hParent;
                        }
                    }
                }
                if (hCombo && SendMessageW(hCombo, CB_GETDROPPEDSTATE, 0, 0) != 0) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                    continue;
                }
            }
        }

        if (msg.message == WM_SYSKEYDOWN && (msg.wParam == 'U' || msg.wParam == 'u')) {
            TabCtrl_SetCurSel(ctx.hTab, SettingsDialog::kTabCaptureApps);
            switch_tab(&ctx, SettingsDialog::kTabCaptureApps);
            if (IsWindowEnabled(ctx.hListApps)) {
                SetFocus(ctx.hListApps);
            } else {
                SetFocus(ctx.hEditMicDelay);
            }
            continue;
        }
        if (msg.message == WM_KEYDOWN) {
            if (msg.wParam == VK_ESCAPE) {
                break;
            }
            if (msg.wParam == VK_SPACE) {
                HWND hCurFocus = GetFocus();
                if (hCurFocus) {
                    int ctlId = GetDlgCtrlID(hCurFocus);
                    if (ctlId == IDC_BTN_SAVE || ctlId == IDC_BTN_CANCEL || ctlId == IDC_BTN_BROWSE ||
                        ctlId == IDC_BTN_SET_REC || ctlId == IDC_BTN_CLR_REC ||
                        ctlId == IDC_BTN_SET_PAUSE || ctlId == IDC_BTN_CLR_PAUSE ||
                        ctlId == IDC_BTN_REFRESH_APPS) {
                        SendMessageW(hDlg, WM_COMMAND, MAKEWPARAM(ctlId, BN_CLICKED), (LPARAM)hCurFocus);
                        continue;
                    }
                }
            }
            if (msg.wParam == VK_RETURN) {
                HWND hCurFocus = GetFocus();
                if (hCurFocus) {
                    int ctlId = GetDlgCtrlID(hCurFocus);
                    if (ctlId == IDC_LIST_CAPTURE_APPS) {
                        // Enter does not close the dialog from inside the Capture apps list.
                        continue;
                    } else if (ctlId == IDC_BTN_CANCEL) {
                        ctx.running = false;
                        break;
                    } else if (ctlId == IDC_BTN_BROWSE || ctlId == IDC_BTN_SET_REC || ctlId == IDC_BTN_CLR_REC ||
                               ctlId == IDC_BTN_SET_PAUSE || ctlId == IDC_BTN_CLR_PAUSE ||
                               ctlId == IDC_BTN_REFRESH_APPS) {
                        SendMessageW(hDlg, WM_COMMAND, MAKEWPARAM(ctlId, BN_CLICKED), (LPARAM)hCurFocus);
                        continue;
                    } else {
                        // Enter anywhere else in Settings saves settings immediately and closes!
                        SendMessageW(hDlg, WM_COMMAND, MAKEWPARAM(IDC_BTN_SAVE, BN_CLICKED), (LPARAM)hBtnSave);
                        continue;
                    }
                } else {
                    SendMessageW(hDlg, WM_COMMAND, MAKEWPARAM(IDC_BTN_SAVE, BN_CLICKED), (LPARAM)hBtnSave);
                    continue;
                }
            }
            if (msg.wParam == VK_TAB) {
                bool shiftPressed = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                HWND hCurFocus = GetFocus();
                int curTab = TabCtrl_GetCurSel(ctx.hTab);
                std::vector<HWND> tabCtrls = get_tab_controls(curTab);

                // Check if current focus is TabControl
                if (hCurFocus == ctx.hTab) {
                    if (!shiftPressed) {
                        if (!tabCtrls.empty()) {
                            SetFocus(tabCtrls.front());
                        } else {
                            SetFocus(hBtnCancel);
                        }
                    } else {
                        SetFocus(hBtnSave);
                    }
                    continue;
                }
                // Check if focus is Cancel button
                else if (hCurFocus == hBtnCancel) {
                    if (!shiftPressed) {
                        SetFocus(hBtnSave);
                    } else {
                        if (!tabCtrls.empty()) {
                            SetFocus(tabCtrls.back());
                        } else {
                            SetFocus(ctx.hTab);
                        }
                    }
                    continue;
                }
                // Check if focus is Save button
                else if (hCurFocus == hBtnSave) {
                    if (!shiftPressed) {
                        SetFocus(ctx.hTab);
                    } else {
                        SetFocus(hBtnCancel);
                    }
                    continue;
                }
                // Check if focus is inside active tab page
                else {
                    HWND hTarget = hCurFocus;
                    auto it = std::find(tabCtrls.begin(), tabCtrls.end(), hTarget);
                    while (hTarget && hTarget != hDlg && it == tabCtrls.end()) {
                        hTarget = GetParent(hTarget);
                        if (hTarget) {
                            it = std::find(tabCtrls.begin(), tabCtrls.end(), hTarget);
                        }
                    }

                    if (it != tabCtrls.end()) {
                        size_t idx = std::distance(tabCtrls.begin(), it);
                        if (!shiftPressed) {
                            if (idx + 1 < tabCtrls.size()) {
                                SetFocus(tabCtrls[idx + 1]);
                            } else {
                                SetFocus(hBtnCancel);
                            }
                        } else {
                            if (idx > 0) {
                                SetFocus(tabCtrls[idx - 1]);
                            } else {
                                SetFocus(ctx.hTab);
                            }
                        }
                        continue;
                    }
                }
            }
        }

        if (!IsDialogMessageW(hDlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    EnableWindow(parentHwnd, TRUE);
    if (hPrevFocus && IsWindow(hPrevFocus) && IsWindowVisible(hPrevFocus) && IsWindowEnabled(hPrevFocus)) {
        SetFocus(hPrevFocus);
    } else {
        SetFocus(parentHwnd);
    }
    DestroyWindow(hDlg);
    if (ctx.hTitleFont) DeleteObject(ctx.hTitleFont);
    if (ctx.hSubFont) DeleteObject(ctx.hSubFont);
    if (ctx.hSectionFont) DeleteObject(ctx.hSectionFont);
    if (ctx.hBodyFont) DeleteObject(ctx.hBodyFont);
    if (ctx.hBoldFont) DeleteObject(ctx.hBoldFont);
    if (ctx.hPageBrush) DeleteObject(ctx.hPageBrush);
    if (ctx.hDlgBrush) DeleteObject(ctx.hDlgBrush);
    if (ctx.hHeaderBrush) DeleteObject(ctx.hHeaderBrush);
    if (ctx.hBorderPen) DeleteObject(ctx.hBorderPen);
    return ctx.saved;
}

} // namespace herorecorder
