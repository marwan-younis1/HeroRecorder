#include "app_window.hpp"
#include "settings_dialog.hpp"
#include "../engine/capture_selection.hpp"
#include "../engine/process_loopback_capture.hpp"
#include <dwmapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <algorithm>
#include <filesystem>

#include <oleacc.h>
#include <shobjidl.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Storage.h>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "msimg32.lib")
#pragma comment(lib, "oleacc.lib")
#pragma comment(lib, "windowsapp.lib")

namespace fs = std::filesystem;

#include <windowsx.h>

namespace herorecorder {

namespace {

constexpr wchar_t kWindowClassName[] = L"HeroRecorder.Native.MainWnd";
constexpr UINT_PTR kTimerId = 1001;
constexpr UINT_PTR kPreStartTimerId = 1002;
constexpr UINT_PTR kPreResumeTimerId = 1003;
constexpr UINT_PTR kPreviewTimerId = 1004;
constexpr UINT_PTR kUpdatePromptTimerId = 1005;
constexpr UINT WM_APP_RECORDING_FINISHED = WM_USER + 101;
constexpr UINT WM_APP_PREVIEW_FINISHED = WM_USER + 102;
constexpr UINT WM_APP_DEVICE_CHANGED = WM_USER + 103;
constexpr UINT WM_APP_PIPELINE_STATE = WM_USER + 104;
constexpr UINT WM_APP_UPDATE_CHECK_DONE = WM_USER + 105;
constexpr UINT WM_APP_UPDATE_DOWNLOAD_PROGRESS = WM_USER + 106;
constexpr UINT WM_APP_UPDATE_DOWNLOAD_DONE = WM_USER + 107;

// Dark Modern Color Palette
constexpr COLORREF kColorBg = RGB(11, 18, 30);            // #0B121E Deep background
constexpr COLORREF kColorCard = RGB(15, 23, 42);          // #0F172A Card background
constexpr COLORREF kColorBorder = RGB(51, 65, 85);        // #334155 Subtle border
constexpr COLORREF kColorText = RGB(226, 232, 240);       // #E2E8F0 Main text
constexpr COLORREF kColorMuted = RGB(148, 163, 184);      // #94A3B8 Secondary label
constexpr COLORREF kColorCyan = RGB(56, 189, 248);        // #38BDF8 Cyan status
constexpr COLORREF kColorBtnBlue = RGB(59, 130, 246);     // #3B82F6 Preview blue
constexpr COLORREF kColorBtnRed = RGB(239, 68, 68);       // #EF4444 Record red
constexpr COLORREF kColorBtnAmber = RGB(245, 158, 11);    // #F59E0B Pause amber
constexpr COLORREF kColorBtnSlate = RGB(30, 41, 59);      // #1E293B Default button
constexpr COLORREF kColorBtnSlateBorder = RGB(51, 65, 85);// #334155 Button border

constexpr int IDC_BTN_PREVIEW    = 2003;
constexpr int IDC_BTN_RECORD     = 2004;
constexpr int IDC_BTN_PAUSE      = 2005;

constexpr int IDC_COMBO_MODE     = 2006;
constexpr int IDC_COMBO_MIC      = 2007;
constexpr int IDC_SLIDER_MIC_VOL = 2008;
constexpr int IDC_COMBO_SYS      = 2009;
constexpr int IDC_SLIDER_SYS_VOL = 2010;
constexpr int IDC_CHK_DENOISE    = 2011;
constexpr int IDC_SLIDER_DENOISE = 2012;
constexpr int IDC_BTN_REFRESH_DEV = 2013;
constexpr int IDC_COMBO_CAPTURE   = 2014;
constexpr int IDC_LIST_CAPTURE_APPS_MAIN = 2015;

// Library Panel IDs
constexpr int IDC_LIST_RECS      = 2101;
constexpr int IDC_SLIDER_SEEK    = 2102;
constexpr int IDC_SLIDER_VOL     = 2103;
constexpr int IDC_BTN_PLAY       = 2104;
constexpr int IDC_BTN_STOP_AUDIO = 2105;
constexpr int IDC_BTN_FOLDER     = 2106;
constexpr int IDC_BTN_DELETE     = 2107;

// Menu Bar IDs
constexpr int IDC_MENU_LIB        = 2201;
constexpr int IDC_MENU_SETTINGS   = 2202;
constexpr int IDC_MENU_EXIT       = 2203;
constexpr int IDC_MENU_ABOUT      = 2204;
constexpr int IDC_MENU_HELP_KEYS  = 2205;
constexpr int IDC_MENU_CAPTURE_APPS = 2206;
constexpr int IDC_MENU_CHECK_UPDATES = 2207;

// Hotkey parser helper
bool parse_hotkey_string(const std::wstring& str, UINT& outModifiers, UINT& outVk) {
    outModifiers = 0;
    outVk = 0;
    if (str.empty() || str == L"None" || str == L"none") return false;

    std::wstring s = str;
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);

    if (s.find(L"ctrl") != std::wstring::npos || s.find(L"control") != std::wstring::npos) outModifiers |= MOD_CONTROL;
    if (s.find(L"alt") != std::wstring::npos) outModifiers |= MOD_ALT;
    if (s.find(L"shift") != std::wstring::npos) outModifiers |= MOD_SHIFT;
    if (s.find(L"win") != std::wstring::npos) outModifiers |= MOD_WIN;

    size_t lastPlus = s.find_last_of(L"+");
    std::wstring keyName = (lastPlus != std::wstring::npos) ? s.substr(lastPlus + 1) : s;

    keyName.erase(0, keyName.find_first_not_of(L" \t"));
    keyName.erase(keyName.find_last_not_of(L" \t") + 1);

    if (keyName == L".") outVk = VK_OEM_PERIOD;
    else if (keyName == L"/") outVk = VK_OEM_2;
    else if (keyName == L",") outVk = VK_OEM_COMMA;
    else if (keyName == L"-") outVk = VK_OEM_MINUS;
    else if (keyName == L"=") outVk = VK_OEM_PLUS;
    else if (keyName == L"space") outVk = VK_SPACE;
    else if (keyName == L"enter") outVk = VK_RETURN;
    else if (keyName == L"esc" || keyName == L"escape") outVk = VK_ESCAPE;
    else if (keyName == L"up") outVk = VK_UP;
    else if (keyName == L"down") outVk = VK_DOWN;
    else if (keyName == L"left") outVk = VK_LEFT;
    else if (keyName == L"right") outVk = VK_RIGHT;
    else if (keyName.length() >= 2 && keyName[0] == L'f') {
        int fNum = _wtoi(keyName.substr(1).c_str());
        if (fNum >= 1 && fNum <= 24) outVk = VK_F1 + (fNum - 1);
    } else if (keyName.length() == 1) {
        wchar_t c = keyName[0];
        if (c >= L'a' && c <= L'z') outVk = 'A' + (c - L'a');
        else if (c >= L'0' && c <= L'9') outVk = '0' + (c - L'0');
    }

    return outVk != 0;
}

std::wstring format_volume_label(int vol) {
    if (vol > 100) {
        return std::to_wstring(vol) + L"% (Boost)";
    }
    return std::to_wstring(vol) + L"%";
}

std::wstring get_listbox_text(HWND hList, int index) {
    if (!hList || index == LB_ERR) return L"";
    LRESULT len = SendMessageW(hList, LB_GETTEXTLEN, index, 0);
    if (len == LB_ERR || len <= 0) return L"";
    std::wstring text(static_cast<size_t>(len), L'\0');
    LRESULT copied = SendMessageW(hList, LB_GETTEXT, index, reinterpret_cast<LPARAM>(text.data()));
    if (copied == LB_ERR) return L"";
    text.resize(static_cast<size_t>(copied));
    return text;
}

} // namespace

AppWindow::AppWindow() = default;

AppWindow::~AppWindow() {
    if (stopWorkerThread_.joinable()) {
        stopWorkerThread_.join();
    }
    unregister_hotkeys();
    AccessibilityManager::instance().shutdown();

    if (hPenBorder_) DeleteObject(hPenBorder_);
    if (hFontMain_) DeleteObject(hFontMain_);
    if (hFontLarge_) DeleteObject(hFontLarge_);
    if (hFontStatus_) DeleteObject(hFontStatus_);
    if (hFontHeader_) DeleteObject(hFontHeader_);
    if (hFontSubtitle_) DeleteObject(hFontSubtitle_);
    if (hBrushBg_) DeleteObject(hBrushBg_);
    if (hBrushCard_) DeleteObject(hBrushCard_);
    if (hBrushBorder_) DeleteObject(hBrushBorder_);
    if (hBrushMeterBg_) DeleteObject(hBrushMeterBg_);
}

bool AppWindow::create(HINSTANCE hInstance, int nCmdShow) {
    hInstance_ = hInstance;

    INITCOMMONCONTROLSEX icex{sizeof(icex), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&icex);

    AccessibilityManager::instance().initialize();
    settings_.load();

    deviceManager_.initialize();
    pipeline_.initialize(&deviceManager_);

    // Register Window Class
    WNDCLASSEXW wcex{};
    wcex.cbSize = sizeof(WNDCLASSEXW);
    wcex.style = CS_HREDRAW | CS_VREDRAW;
    wcex.lpfnWndProc = StaticWindowProc;
    wcex.hInstance = hInstance;
    wcex.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wcex.hbrBackground = nullptr;
    wcex.lpszClassName = kWindowClassName;

    RegisterClassExW(&wcex);

    hBrushBg_ = CreateSolidBrush(kColorBg);
    hBrushCard_ = CreateSolidBrush(kColorCard);
    hBrushBorder_ = CreateSolidBrush(kColorBorder);
    hBrushMeterBg_ = CreateSolidBrush(RGB(15, 23, 42));
    hPenBorder_ = CreatePen(PS_SOLID, 1, kColorBorder);

    hFontMain_ = CreateFontW(15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH, L"Segoe UI");

    hFontLarge_ = CreateFontW(54, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, L"Consolas");

    hFontStatus_ = CreateFontW(16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH, L"Segoe UI");

    hFontHeader_ = CreateFontW(28, 0, 0, 0, FW_EXTRABOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH, L"Segoe UI");

    hFontSubtitle_ = CreateFontW(14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH, L"Segoe UI");

    hWnd_ = CreateWindowExW(WS_EX_CONTROLPARENT, kWindowClassName, L"HeroRecorder",
                            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                            CW_USEDEFAULT, CW_USEDEFAULT, 980, 565,
                            nullptr, nullptr, hInstance, this);

    if (!hWnd_) return false;

    // Create Menu Bar (File and Help)
    hMenuBar_ = CreateMenu();
    HMENU hFileMenu = CreatePopupMenu();
    AppendMenuW(hFileMenu, MF_STRING, IDC_MENU_LIB, L"&Library\tCtrl+L");
    AppendMenuW(hFileMenu, MF_STRING, IDC_MENU_SETTINGS, L"&Preferences...\tCtrl+,");
    AppendMenuW(hFileMenu, MF_STRING, IDC_MENU_CAPTURE_APPS, L"Capture &Apps...\tCtrl+Shift+A");
    AppendMenuW(hFileMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hFileMenu, MF_STRING, IDC_MENU_EXIT, L"E&xit\tAlt+F4");
    AppendMenuW(hMenuBar_, MF_POPUP, (UINT_PTR)hFileMenu, L"&File");

    HMENU hHelpMenu = CreatePopupMenu();
    AppendMenuW(hHelpMenu, MF_STRING, IDC_MENU_HELP_KEYS, L"&Keyboard Shortcuts...\tF1");
    AppendMenuW(hHelpMenu, MF_STRING, IDC_MENU_CHECK_UPDATES, L"Check for &Updates");
    AppendMenuW(hHelpMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hHelpMenu, MF_STRING, IDC_MENU_ABOUT, L"&About HeroRecorder...");
    AppendMenuW(hMenuBar_, MF_POPUP, (UINT_PTR)hHelpMenu, L"&Help");

    SetMenu(hWnd_, hMenuBar_);

    BOOL darkTitle = TRUE;
    DwmSetWindowAttribute(hWnd_, 20, &darkTitle, sizeof(darkTitle));

    create_controls();
    refresh_devices();
    sync_ui_from_settings();
    register_hotkeys();

    if (updaterState_) {
        std::lock_guard<std::mutex> lock(updaterState_->mtx);
        updaterState_->hwnd = hWnd_;
    }

    auto alive = aliveFlag_;
    HWND hwndLocal = hWnd_;
    deviceManager_.set_device_change_callback([alive, hwndLocal](bool isCapture, const std::wstring& newDefaultId) {
        (void)newDefaultId;
        if (alive->load(std::memory_order_acquire) && hwndLocal && IsWindow(hwndLocal)) {
            PostMessageW(hwndLocal, WM_APP_DEVICE_CHANGED, isCapture ? 1 : 0, 0);
        }
    });

    pipeline_.set_state_callback([this, alive, hwndLocal](EngineState state, const std::wstring& msg) {
        if (!alive->load(std::memory_order_acquire)) return;
        if (state == EngineState::Error || state == EngineState::Stopping) {
            {
                std::lock_guard<std::mutex> lock(stateEventsMutex_);
                pendingStateEvents_.emplace_back(state, msg);
            }
            if (hwndLocal && IsWindow(hwndLocal)) {
                PostMessageW(hwndLocal, WM_APP_PIPELINE_STATE, 0, 0);
            }
        }
    });

    pipeline_.set_finished_callback([this, alive, hwndLocal](const std::wstring& outPath) {
        if (!alive->load(std::memory_order_acquire)) return;
        {
            std::lock_guard<std::mutex> lock(lastFinishedPathMutex_);
            lastFinishedPath_ = outPath;
        }
        if (hwndLocal && IsWindow(hwndLocal)) {
            if (isPreviewing_.load(std::memory_order_acquire)) {
                PostMessageW(hwndLocal, WM_APP_PREVIEW_FINISHED, 0, 0);
            } else {
                PostMessageW(hwndLocal, WM_APP_RECORDING_FINISHED, 0, 0);
            }
        }
    });

    SetTimer(hWnd_, kTimerId, 40, nullptr);

    ShowWindow(hWnd_, nCmdShow);
    UpdateWindow(hWnd_);

    if (!settings_.migrationNotice.empty()) {
        std::wstring notice = std::move(settings_.migrationNotice);
        settings_.migrationNotice.clear();
        set_status(L"READY", notice);
    } else {
        set_status(L"READY", L"HeroRecorder ready");
    }

    // Start one-time background update check after window and live region exist.
    start_update_check(false);
    return true;
}

int AppWindow::run() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN) {
            bool ctrlPressed = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shiftPressed = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            bool altPressed = (GetKeyState(VK_MENU) & 0x8000) != 0;

            if (msg.wParam == VK_F1 && !ctrlPressed && !shiftPressed && !altPressed) {
                show_shortcuts_help_dialog();
                continue;
            }
            if (ctrlPressed && !shiftPressed && !altPressed && (msg.wParam == 'L' || msg.wParam == 'l')) {
                on_library_clicked();
                continue;
            } else if (ctrlPressed && !shiftPressed && !altPressed && msg.wParam == VK_OEM_COMMA) {
                on_settings_clicked();
                continue;
            } else if (ctrlPressed && shiftPressed && !altPressed && (msg.wParam == 'A' || msg.wParam == 'a')) {
                on_settings_clicked(SettingsDialog::kTabCaptureApps);
                continue;
            } else if (ctrlPressed && shiftPressed && !altPressed && (msg.wParam == 'U' || msg.wParam == 'u')) {
                if (pipeline_.state() == EngineState::Idle && !isPreviewing_ && !isCountingDown_ && hasPendingUpdate_) {
                    show_update_prompt();
                }
                continue;
            }

            HWND focus = GetFocus();
            if (focus) {
                int id = GetDlgCtrlID(focus);
                if (id == IDC_LIST_RECS) {
                    if (msg.wParam == VK_RETURN) {
                        if (altPressed) {
                            on_show_in_folder();
                        } else {
                            on_play_selected();
                        }
                        continue;
                    } else if (msg.wParam == VK_SPACE) {
                        on_play_pause_clicked();
                        continue;
                    } else if (msg.wParam == VK_DELETE) {
                        on_delete_selected();
                        continue;
                    } else if (msg.wParam == 'C' || msg.wParam == 'c') {
                        if (ctrlPressed && shiftPressed) {
                            on_share_selected();
                            continue;
                        } else if (ctrlPressed && !shiftPressed) {
                            copy_selected_recording_file();
                            continue;
                        }
                    } else if (msg.wParam == VK_LEFT) {
                        if (player_.get_duration() > 0) {
                            int cur = player_.get_position();
                            on_seek_changed(std::max(0, cur - 5000));
                            continue;
                        }
                    } else if (msg.wParam == VK_RIGHT) {
                        if (player_.get_duration() > 0) {
                            int cur = player_.get_position();
                            int dur = player_.get_duration();
                            on_seek_changed(std::min(dur, cur + 5000));
                            continue;
                        }
                    }
                } else {
                    if (msg.wParam == VK_RETURN || msg.wParam == VK_SPACE) {
                        if (id == IDC_BTN_RECORD) {
                            on_record_clicked();
                            continue;
                        } else if (id == IDC_BTN_PAUSE) {
                            on_pause_clicked();
                            continue;
                        } else if (id == IDC_BTN_PREVIEW) {
                            on_preview_clicked();
                            continue;
                        } else if (id == IDC_BTN_PLAY) {
                            on_play_pause_clicked();
                            continue;
                        } else if (id == IDC_BTN_STOP_AUDIO) {
                            on_stop_playback();
                            continue;
                        } else if (id == IDC_BTN_FOLDER) {
                            on_open_folder();
                            continue;
                        } else if (id == IDC_BTN_DELETE) {
                            on_delete_selected();
                            continue;
                        } else if (id == IDC_BTN_REFRESH_DEV) {
                            refresh_devices();
                            if (settings_.captureScope == L"apps") {
                                refresh_capture_apps_list();
                            }
                            AccessibilityManager::instance().speak(L"Audio devices refreshed", hWnd_);
                            continue;
                        }
                    }
                }
            }

            if (msg.wParam == VK_ESCAPE) {
                if (isLibraryOpen_) {
                    on_library_clicked();
                    continue;
                }
            }
        }

        if (!IsDialogMessageW(hWnd_, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK AppWindow::StaticWindowProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    AppWindow* pThis = nullptr;
    if (msg == WM_NCCREATE) {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*>(lParam);
        pThis = reinterpret_cast<AppWindow*>(createStruct->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(pThis));
        pThis->hWnd_ = hWnd;
    } else {
        pThis = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    }

    if (pThis) {
        return pThis->WindowProc(hWnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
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
            // Send WM_HSCROLL first so PROPID_ACC_VALUE is updated before TBM_SETPOS fires EVENT_OBJECT_VALUECHANGE once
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

static LRESULT CALLBACK SeekbarSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                            UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    auto* app = reinterpret_cast<AppWindow*>(dwRefData);
    if (!app) return DefSubclassProc(hWnd, uMsg, wParam, lParam);

    switch (uMsg) {
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS;

    case WM_LBUTTONDOWN: {
        SetCapture(hWnd);
        app->set_user_dragging_seek(true);
        RECT rc;
        GetClientRect(hWnd, &rc);
        int mouseX = GET_X_LPARAM(lParam);
        int channelWidth = rc.right - 20;
        if (channelWidth > 0) {
            float ratio = std::clamp(static_cast<float>(mouseX - 10) / static_cast<float>(channelWidth), 0.0f, 1.0f);
            int minVal = (int)SendMessageW(hWnd, TBM_GETRANGEMIN, 0, 0);
            int maxVal = (int)SendMessageW(hWnd, TBM_GETRANGEMAX, 0, 0);
            int curPos = (int)SendMessageW(hWnd, TBM_GETPOS, 0, 0);
            int newPos = minVal + static_cast<int>(ratio * (maxVal - minVal));
            if (newPos != curPos) {
                app->on_seek_interactive(newPos);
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
                int newPos = minVal + static_cast<int>(ratio * (maxVal - minVal));
                if (newPos != curPos) {
                    app->on_seek_interactive(newPos);
                }
            }
            return 0;
        }
        break;
    }
    case WM_LBUTTONUP: {
        if (GetCapture() == hWnd) {
            ReleaseCapture();
            app->set_user_dragging_seek(false);
            return 0;
        }
        break;
    }
    case WM_CAPTURECHANGED: {
        app->set_user_dragging_seek(false);
        return 0;
    }
    case WM_KEYDOWN: {
        int curPos = (int)SendMessageW(hWnd, TBM_GETPOS, 0, 0);
        int maxVal = (int)SendMessageW(hWnd, TBM_GETRANGEMAX, 0, 0);
        int newPos = curPos;
        if (wParam == VK_LEFT || wParam == VK_DOWN) {
            newPos = std::max(0, curPos - 5000); // 5s backward
        } else if (wParam == VK_RIGHT || wParam == VK_UP) {
            newPos = std::min(maxVal, curPos + 5000); // 5s forward
        } else if (wParam == VK_HOME) {
            newPos = 0;
        } else if (wParam == VK_END) {
            newPos = maxVal;
        } else if (wParam == VK_PRIOR) {
            newPos = std::max(0, curPos - 10000); // 10s backward
        } else if (wParam == VK_NEXT) {
            newPos = std::min(maxVal, curPos + 10000); // 10s forward
        } else {
            break;
        }
        if (newPos != curPos) {
            app->on_seek_changed(newPos);
        }
        return 0;
    }
    case WM_NCDESTROY:
        RemoveWindowSubclass(hWnd, SeekbarSubclassProc, uIdSubclass);
        break;
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

static LRESULT CALLBACK ListBoxSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                            UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    auto* app = reinterpret_cast<AppWindow*>(dwRefData);
    if (!app) return DefSubclassProc(hWnd, uMsg, wParam, lParam);

    switch (uMsg) {
    case WM_RBUTTONDOWN: {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        LRESULT itemIdx = SendMessageW(hWnd, LB_ITEMFROMPOINT, 0, MAKELPARAM(pt.x, pt.y));
        if (HIWORD(itemIdx) == 0) {
            SendMessageW(hWnd, LB_SETCURSEL, LOWORD(itemIdx), 0);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        LRESULT itemIdx = SendMessageW(hWnd, LB_ITEMFROMPOINT, 0, MAKELPARAM(pt.x, pt.y));
        if (HIWORD(itemIdx) == 0) {
            SendMessageW(hWnd, LB_SETCURSEL, LOWORD(itemIdx), 0);
        }
        POINT screenPt = pt;
        ClientToScreen(hWnd, &screenPt);
        app->show_library_context_menu(screenPt.x, screenPt.y);
        return 0;
    }
    case WM_CONTEXTMENU: {
        int sel = (int)SendMessageW(hWnd, LB_GETCURSEL, 0, 0);
        if (sel != LB_ERR) {
            RECT rcItem;
            SendMessageW(hWnd, LB_GETITEMRECT, sel, (LPARAM)&rcItem);
            POINT pt{ rcItem.left + 30, rcItem.top + 10 };
            ClientToScreen(hWnd, &pt);
            app->show_library_context_menu(pt.x, pt.y);
            return 0;
        }
        break;
    }
    case WM_KEYDOWN: {
        bool ctrlPressed = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shiftPressed = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        bool altPressed = (GetKeyState(VK_MENU) & 0x8000) != 0;

        if (wParam == VK_RETURN) {
            if (altPressed) {
                app->on_show_in_folder();
            } else {
                app->on_play_selected();
            }
            return 0;
        } else if (wParam == VK_SPACE) {
            app->on_play_pause_clicked();
            return 0;
        } else if (wParam == VK_DELETE) {
            app->on_delete_selected();
            return 0;
        } else if (wParam == VK_LEFT) {
            if (app->player().get_duration() > 0) {
                int cur = app->player().get_position();
                app->on_seek_changed(std::max(0, cur - 5000));
                return 0;
            }
        } else if (wParam == VK_RIGHT) {
            if (app->player().get_duration() > 0) {
                int cur = app->player().get_position();
                int dur = app->player().get_duration();
                app->on_seek_changed(std::min(dur, cur + 5000));
                return 0;
            }
        } else if (wParam == 'C' || wParam == 'c') {
            if (ctrlPressed && shiftPressed) {
                app->on_share_selected();
                return 0;
            } else if (ctrlPressed) {
                app->copy_selected_recording_file();
                return 0;
            }
        }
        break;
    }
    case WM_NCDESTROY:
        RemoveWindowSubclass(hWnd, ListBoxSubclassProc, uIdSubclass);
        break;
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

void AppWindow::create_controls() {
    // -------------------------------------------------------------
    // Audio Sources and Levels GroupBox Controls
    // -------------------------------------------------------------
    // Mode Selection
    CreateWindowExW(0, L"STATIC", L"&Mode:", WS_CHILD | WS_VISIBLE,
                    35, 140, 55, 22, hWnd_, nullptr, hInstance_, nullptr);
    hComboMode_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                  95, 136, 830, 180, hWnd_, (HMENU)IDC_COMBO_MODE, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hComboMode_, L"Recording mode");
    SendMessageW(hComboMode_, CB_ADDSTRING, 0, (LPARAM)L"Mic + System Audio");
    SendMessageW(hComboMode_, CB_ADDSTRING, 0, (LPARAM)L"Mic Only");
    SendMessageW(hComboMode_, CB_ADDSTRING, 0, (LPARAM)L"System Audio Only");

    // Microphone Row
    CreateWindowExW(0, L"STATIC", L"M&ic:", WS_CHILD | WS_VISIBLE,
                    35, 175, 55, 22, hWnd_, nullptr, hInstance_, nullptr);
    hComboMic_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                 95, 171, 305, 180, hWnd_, (HMENU)IDC_COMBO_MIC, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hComboMic_, L"Microphone device");

    CreateWindowExW(0, L"STATIC", L"Mic &Vol:", WS_CHILD | WS_VISIBLE,
                    406, 175, 56, 22, hWnd_, nullptr, hInstance_, nullptr);
    hSliderMicVol_ = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ,
                                     465, 172, 345, 24, hWnd_, (HMENU)IDC_SLIDER_MIC_VOL, hInstance_, nullptr);
    SendMessageW(hSliderMicVol_, TBM_SETRANGE, TRUE, MAKELPARAM(0, 200));
    SendMessageW(hSliderMicVol_, TBM_SETTICFREQ, 10, 0);
    SendMessageW(hSliderMicVol_, TBM_SETLINESIZE, 0, 1);
    SendMessageW(hSliderMicVol_, TBM_SETPAGESIZE, 0, 10);
    SendMessageW(hSliderMicVol_, TBM_SETPOS, TRUE, settings_.micVolume);
    SetWindowSubclass(hSliderMicVol_, VolumeSliderSubclassProc, 101, 0);
    AccessibilityManager::instance().set_accessible_name(hSliderMicVol_, L"Mic volume");
    AccessibilityManager::instance().set_accessible_role(hSliderMicVol_, ROLE_SYSTEM_SLIDER);
    AccessibilityManager::instance().set_accessible_value(hSliderMicVol_, format_acc_percent_value(settings_.micVolume));

    hLblMicVol_ = CreateWindowExW(0, L"STATIC", format_volume_label(settings_.micVolume).c_str(), WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                  815, 174, 110, 22, hWnd_, nullptr, hInstance_, nullptr);

    // System Row
    CreateWindowExW(0, L"STATIC", L"&System:", WS_CHILD | WS_VISIBLE,
                    35, 210, 55, 22, hWnd_, nullptr, hInstance_, nullptr);
    hComboSys_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                 95, 206, 305, 180, hWnd_, (HMENU)IDC_COMBO_SYS, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hComboSys_, L"System audio device");

    CreateWindowExW(0, L"STATIC", L"S&ys Vol:", WS_CHILD | WS_VISIBLE,
                    406, 210, 56, 22, hWnd_, nullptr, hInstance_, nullptr);
    hSliderSysVol_ = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ,
                                     465, 207, 345, 24, hWnd_, (HMENU)IDC_SLIDER_SYS_VOL, hInstance_, nullptr);
    SendMessageW(hSliderSysVol_, TBM_SETRANGE, TRUE, MAKELPARAM(0, 200));
    SendMessageW(hSliderSysVol_, TBM_SETTICFREQ, 10, 0);
    SendMessageW(hSliderSysVol_, TBM_SETLINESIZE, 0, 1);
    SendMessageW(hSliderSysVol_, TBM_SETPAGESIZE, 0, 10);
    SendMessageW(hSliderSysVol_, TBM_SETPOS, TRUE, settings_.systemVolume);
    SetWindowSubclass(hSliderSysVol_, VolumeSliderSubclassProc, 102, 0);
    AccessibilityManager::instance().set_accessible_name(hSliderSysVol_, L"System volume");
    AccessibilityManager::instance().set_accessible_role(hSliderSysVol_, ROLE_SYSTEM_SLIDER);
    AccessibilityManager::instance().set_accessible_value(hSliderSysVol_, format_acc_percent_value(settings_.systemVolume));

    hLblSysVol_ = CreateWindowExW(0, L"STATIC", format_volume_label(settings_.systemVolume).c_str(), WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                  815, 209, 110, 22, hWnd_, nullptr, hInstance_, nullptr);

    // Refresh Devices + Capture Scope Row
    hBtnRefreshDev_ = CreateWindowExW(0, L"BUTTON", L"&Refresh Devices", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                      95, 240, 150, 28, hWnd_, (HMENU)IDC_BTN_REFRESH_DEV, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnRefreshDev_, L"Refresh Devices");

    hLblCapture_ = CreateWindowExW(0, L"STATIC", L"&Capture:", WS_CHILD | WS_VISIBLE,
                                   260, 244, 66, 22, hWnd_, nullptr, hInstance_, nullptr);
    hComboCapture_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                     330, 240, 220, 120, hWnd_, (HMENU)IDC_COMBO_CAPTURE, hInstance_, nullptr);
    SendMessageW(hComboCapture_, CB_ADDSTRING, 0, (LPARAM)L"All system audio");
    SendMessageW(hComboCapture_, CB_ADDSTRING, 0, (LPARAM)L"Specific apps");
    SendMessageW(hComboCapture_, CB_SETCURSEL, (settings_.captureScope == L"apps") ? 1 : 0, 0);
    AccessibilityManager::instance().set_accessible_name(hComboCapture_, L"Capture");

    hListCaptureApps_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                        WS_CHILD | WS_TABSTOP |
                                        LVS_REPORT | LVS_SINGLESEL | LVS_NOCOLUMNHEADER | LVS_SHOWSELALWAYS,
                                        95, 274, 830, 96, hWnd_,
                                        (HMENU)IDC_LIST_CAPTURE_APPS_MAIN, hInstance_, nullptr);
    ListView_SetExtendedListViewStyle(hListCaptureApps_, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT);
    {
        LVCOLUMNW lvc{};
        lvc.mask = LVCF_WIDTH;
        lvc.cx = 800;
        ListView_InsertColumn(hListCaptureApps_, 0, &lvc);
    }
    if (is_process_loopback_runtime_supported()) {
        AccessibilityManager::instance().set_accessible_name(hListCaptureApps_, L"Specific apps");
    } else {
        AccessibilityManager::instance().set_accessible_name(
            hListCaptureApps_, L"Specific apps list, unavailable on this Windows version");
    }

    // Denoise Row
    hLblDenoiseStatic_ = CreateWindowExW(0, L"STATIC", L"Denoise:", WS_CHILD | WS_VISIBLE,
                    35, 276, 55, 22, hWnd_, nullptr, hInstance_, nullptr);
    hChkDenoise_ = CreateWindowExW(0, L"BUTTON", L"AI &Denoise", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                   95, 275, 110, 24, hWnd_, (HMENU)IDC_CHK_DENOISE, hInstance_, nullptr);
    SendMessageW(hChkDenoise_, BM_SETCHECK, settings_.enableDenoise ? BST_CHECKED : BST_UNCHECKED, 0);
    update_denoise_availability_ui();

    hLblDenoiseStrengthStatic_ = CreateWindowExW(0, L"STATIC", L"Stren&gth:", WS_CHILD | WS_VISIBLE,
                    210, 277, 65, 22, hWnd_, nullptr, hInstance_, nullptr);
    hSliderDenoise_ = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ | TBS_NOTICKS,
                                      278, 275, 532, 24, hWnd_, (HMENU)IDC_SLIDER_DENOISE, hInstance_, nullptr);
    SendMessageW(hSliderDenoise_, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
    SendMessageW(hSliderDenoise_, TBM_SETLINESIZE, 0, 1);
    SendMessageW(hSliderDenoise_, TBM_SETPAGESIZE, 0, 10);
    SendMessageW(hSliderDenoise_, TBM_SETPOS, TRUE, settings_.denoiseStrength);
    SetWindowSubclass(hSliderDenoise_, VolumeSliderSubclassProc, 103, 0);
    AccessibilityManager::instance().set_accessible_name(hSliderDenoise_, L"Denoise strength");
    AccessibilityManager::instance().set_accessible_role(hSliderDenoise_, ROLE_SYSTEM_SLIDER);
    AccessibilityManager::instance().set_accessible_value(hSliderDenoise_, format_acc_percent_value(settings_.denoiseStrength));

    hLblDenoise_ = CreateWindowExW(0, L"STATIC", L"100%", WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                   815, 276, 110, 22, hWnd_, nullptr, hInstance_, nullptr);

    // -------------------------------------------------------------
    // Center Status Display (Big Timer & Status)
    // -------------------------------------------------------------
    hLblTimer_ = CreateWindowExW(0, L"STATIC", L"00:00:00", WS_CHILD | WS_VISIBLE | SS_CENTER,
                                 20, 318, 920, 58, hWnd_, nullptr, hInstance_, nullptr);

    hLblStatus_ = CreateWindowExW(0, L"EDIT", L"READY", WS_CHILD | WS_VISIBLE | ES_CENTER | ES_READONLY | WS_TABSTOP,
                                  20, 382, 920, 26, hWnd_, nullptr, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hLblStatus_, L"Status");

    hLblVuLevel_ = CreateWindowExW(0, L"STATIC", L"Level: Idle", WS_CHILD | WS_VISIBLE | SS_CENTER,
                                   20, 412, 920, 20, hWnd_, nullptr, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hLblVuLevel_, L"Level: Idle");
    AccessibilityManager::instance().set_live_region(hLblVuLevel_, settings_.announceLevelContinuously ? 1 : 0);

    hLiveRegion_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD,
                                   0, 0, 1, 1, hWnd_, nullptr, hInstance_, nullptr);
    AccessibilityManager::instance().set_live_region_hwnd(hLiveRegion_);

    // -------------------------------------------------------------
    // Bottom Action Buttons: Preview (160px) and Start / Stop (750px)
    // -------------------------------------------------------------
    hBtnPreview_ = CreateWindowExW(0, L"BUTTON", L"&Preview", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                   20, 458, 160, 44, hWnd_, (HMENU)IDC_BTN_PREVIEW, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnPreview_, L"Preview");

    hBtnRecord_ = CreateWindowExW(0, L"BUTTON", L"S&tart", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                  190, 458, 750, 44, hWnd_, (HMENU)IDC_BTN_RECORD, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnRecord_, L"Start");

    hBtnPause_ = CreateWindowExW(0, L"BUTTON", L"Pa&use", WS_CHILD | BS_OWNERDRAW | WS_TABSTOP,
                                 800, 458, 140, 44, hWnd_, (HMENU)IDC_BTN_PAUSE, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnPause_, L"Pause");

    // -------------------------------------------------------------
    // Library Panel Controls (Hidden until Library is opened)
    // -------------------------------------------------------------
    hLblLibraryHeader_ = CreateWindowExW(0, L"STATIC", L"REC&ORDINGS", WS_CHILD,
                                         970, 20, 380, 25, hWnd_, nullptr, hInstance_, nullptr);

    hListRecordings_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                       WS_CHILD | LBS_NOTIFY | LBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP,
                                       970, 50, 380, 218, hWnd_, (HMENU)IDC_LIST_RECS, hInstance_, nullptr);
    SetWindowSubclass(hListRecordings_, ListBoxSubclassProc, 2, reinterpret_cast<DWORD_PTR>(this));
    AccessibilityManager::instance().set_accessible_name(hListRecordings_, L"Recordings list");

    hBtnPlay_ = CreateWindowExW(0, L"BUTTON", L"Pl&ay", WS_CHILD | BS_OWNERDRAW | WS_TABSTOP,
                                970, 278, 380, 40, hWnd_, (HMENU)IDC_BTN_PLAY, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnPlay_, L"Play");

    hBtnStopAudio_ = CreateWindowExW(0, L"BUTTON", L"Stop Play&back", WS_CHILD | BS_OWNERDRAW | WS_TABSTOP,
                                     1165, 278, 185, 40, hWnd_, (HMENU)IDC_BTN_STOP_AUDIO, hInstance_, nullptr);
    AccessibilityManager::instance().set_accessible_name(hBtnStopAudio_, L"Stop playback");

    hLblSeek_ = CreateWindowExW(0, L"STATIC", L"See&k:", WS_CHILD,
                                970, 328, 45, 20, hWnd_, nullptr, hInstance_, nullptr);

    hSliderSeek_ = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                   WS_CHILD | WS_TABSTOP | TBS_HORZ | TBS_NOTICKS,
                                   1018, 326, 332, 24, hWnd_, (HMENU)IDC_SLIDER_SEEK, hInstance_, nullptr);
    SendMessageW(hSliderSeek_, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
    SendMessageW(hSliderSeek_, TBM_SETLINESIZE, 0, 1000);
    SendMessageW(hSliderSeek_, TBM_SETPAGESIZE, 0, 5000);
    SetWindowSubclass(hSliderSeek_, SeekbarSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this));
    AccessibilityManager::instance().set_accessible_name(hSliderSeek_, L"Seek position");
    AccessibilityManager::instance().set_accessible_role(hSliderSeek_, ROLE_SYSTEM_SLIDER);
    AccessibilityManager::instance().set_accessible_value(hSliderSeek_, format_acc_seek_value(0, 0));

    hLblSeekTime_ = CreateWindowExW(0, L"STATIC", L"00:00 / 00:00",
                                    WS_CHILD | SS_RIGHT,
                                    970, 354, 380, 20, hWnd_, nullptr, hInstance_, nullptr);

    hLblVol_ = CreateWindowExW(0, L"STATIC", L"Volum&e: 70%", WS_CHILD,
                               970, 388, 380, 20, hWnd_, nullptr, hInstance_, nullptr);

    hSliderVol_ = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                  WS_CHILD | WS_TABSTOP | TBS_HORZ | TBS_NOTICKS,
                                  970, 412, 380, 24, hWnd_, (HMENU)IDC_SLIDER_VOL, hInstance_, nullptr);
    SendMessageW(hSliderVol_, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
    SendMessageW(hSliderVol_, TBM_SETLINESIZE, 0, 1);
    SendMessageW(hSliderVol_, TBM_SETPAGESIZE, 0, 10);
    SendMessageW(hSliderVol_, TBM_SETPOS, TRUE, settings_.libraryVolume);
    SetWindowSubclass(hSliderVol_, VolumeSliderSubclassProc, 104, 0);
    AccessibilityManager::instance().set_accessible_name(hSliderVol_, L"Playback volume");
    AccessibilityManager::instance().set_accessible_role(hSliderVol_, ROLE_SYSTEM_SLIDER);
    AccessibilityManager::instance().set_accessible_value(hSliderVol_, format_acc_percent_value(settings_.libraryVolume));

    // Apply Fonts
    HWND allStandard[] = { hComboMode_, hComboMic_, hComboSys_, hLblCapture_, hComboCapture_,
                           hListCaptureApps_, hLblDenoiseStatic_, hLblDenoiseStrengthStatic_,
                           hChkDenoise_, hLblMicVol_, hLblSysVol_, hLblDenoise_, hLblVuLevel_,
                           hListRecordings_, hLblVol_, hLblSeekTime_ };
    for (HWND c : allStandard) {
        SendMessageW(c, WM_SETFONT, (WPARAM)hFontMain_, TRUE);
    }
    SendMessageW(hLblTimer_, WM_SETFONT, (WPARAM)hFontLarge_, TRUE);
    SendMessageW(hLblStatus_, WM_SETFONT, (WPARAM)hFontStatus_, TRUE);
}

void AppWindow::refresh_devices() {
    micDevices_ = deviceManager_.get_capture_devices();
    sysDevices_ = deviceManager_.get_render_devices();

    SendMessageW(hComboMic_, CB_RESETCONTENT, 0, 0);
    SendMessageW(hComboSys_, CB_RESETCONTENT, 0, 0);

    SendMessageW(hComboMic_, CB_ADDSTRING, 0, (LPARAM)L"None (Disabled)");
    int selectMicIdx = 0;
    for (size_t i = 0; i < micDevices_.size(); ++i) {
        std::wstring label = micDevices_[i].name + (micDevices_[i].isDefault ? L" (Default)" : L"");
        SendMessageW(hComboMic_, CB_ADDSTRING, 0, (LPARAM)label.c_str());
        if (micDevices_[i].id == settings_.lastMicDevice || micDevices_[i].name == settings_.lastMicDevice) {
            selectMicIdx = static_cast<int>(i + 1);
        }
    }
    SendMessageW(hComboMic_, CB_SETCURSEL, selectMicIdx, 0);

    SendMessageW(hComboSys_, CB_ADDSTRING, 0, (LPARAM)L"None (Disabled)");
    int selectSysIdx = 0;
    for (size_t i = 0; i < sysDevices_.size(); ++i) {
        std::wstring label = sysDevices_[i].name + L" (Loopback)" + (sysDevices_[i].isDefault ? L" (Default)" : L"");
        SendMessageW(hComboSys_, CB_ADDSTRING, 0, (LPARAM)label.c_str());
        if (sysDevices_[i].id == settings_.lastSysDevice || sysDevices_[i].name == settings_.lastSysDevice) {
            selectSysIdx = static_cast<int>(i + 1);
        }
    }
    SendMessageW(hComboSys_, CB_SETCURSEL, selectSysIdx, 0);
}

void AppWindow::update_denoise_availability_ui() {
    if (!hChkDenoise_) return;
    if (RnnoiseEngine::is_dll_available()) {
        SetWindowTextW(hChkDenoise_, L"AI &Denoise");
        AccessibilityManager::instance().set_accessible_name(hChkDenoise_, L"AI Denoise");
    } else {
        SetWindowTextW(hChkDenoise_, L"AI &Denoise (Gate)");
        AccessibilityManager::instance().set_accessible_name(
            hChkDenoise_, L"AI Denoise, RNNoise DLL missing, using noise gate fallback");
    }
}

void AppWindow::refresh_capture_apps_list() {
    if (!hListCaptureApps_) return;
    populatingCaptureApps_ = true;
    ListView_DeleteAllItems(hListCaptureApps_);
    captureAppRows_ = enumerate_audio_session_apps();

    const bool supported = is_process_loopback_runtime_supported();
    size_t checkedSoFar = 0;
    for (size_t i = 0; i < captureAppRows_.size(); ++i) {
        auto& row = captureAppRows_[i];
        if (supported && checkedSoFar < kMaxPerAppClients &&
            capture_app_row_matches(row, settings_.captureApps)) {
            row.checked = true;
            ++checkedSoFar;
        } else {
            row.checked = false;
        }

        LVITEMW lvi{};
        lvi.mask = LVIF_TEXT;
        lvi.iItem = static_cast<int>(i);
        lvi.pszText = row.label.data();
        ListView_InsertItem(hListCaptureApps_, &lvi);
        ListView_SetCheckState(hListCaptureApps_, static_cast<int>(i), row.checked ? TRUE : FALSE);
    }

    if (!captureAppRows_.empty()) {
        ListView_SetItemState(hListCaptureApps_, 0, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
    }
    populatingCaptureApps_ = false;
}

void AppWindow::update_capture_apps_layout() {
    if (!hWnd_ || !hListCaptureApps_) return;
    const bool showList = (settings_.captureScope == L"apps");
    isCaptureAppsExpanded_ = showList;
    ShowWindow(hListCaptureApps_, showList ? SW_SHOW : SW_HIDE);

    const int dy = showList ? 104 : 0;
    if (hLblDenoiseStatic_)         SetWindowPos(hLblDenoiseStatic_, nullptr, 35, 276 + dy, 55, 22, SWP_NOZORDER);
    if (hChkDenoise_)               SetWindowPos(hChkDenoise_, nullptr, 95, 275 + dy, 110, 24, SWP_NOZORDER);
    if (hLblDenoiseStrengthStatic_) SetWindowPos(hLblDenoiseStrengthStatic_, nullptr, 210, 277 + dy, 65, 22, SWP_NOZORDER);
    if (hSliderDenoise_)            SetWindowPos(hSliderDenoise_, nullptr, 278, 275 + dy, 532, 24, SWP_NOZORDER);
    if (hLblDenoise_)               SetWindowPos(hLblDenoise_, nullptr, 815, 276 + dy, 110, 22, SWP_NOZORDER);
    if (hLblTimer_)                 SetWindowPos(hLblTimer_, nullptr, 20, 318 + dy, 920, 58, SWP_NOZORDER);
    if (hLblStatus_)                SetWindowPos(hLblStatus_, nullptr, 20, 382 + dy, 920, 26, SWP_NOZORDER);
    if (hLblVuLevel_)               SetWindowPos(hLblVuLevel_, nullptr, 20, 412 + dy, 920, 20, SWP_NOZORDER);
    if (hBtnPreview_)               SetWindowPos(hBtnPreview_, nullptr, 20, 458 + dy, 160, 44, SWP_NOZORDER);
    if (hBtnRecord_) {
        bool recActive = pipeline_.is_recording() || pipeline_.is_paused();
        SetWindowPos(hBtnRecord_, nullptr, 190, 458 + dy, recActive ? 600 : 750, 44, SWP_NOZORDER);
    }
    if (hBtnPause_)                 SetWindowPos(hBtnPause_, nullptr, 800, 458 + dy, 140, 44, SWP_NOZORDER);

    RECT rc{};
    GetWindowRect(hWnd_, &rc);
    int curW = rc.right - rc.left;
    int targetH = 565 + dy;
    if ((rc.bottom - rc.top) != targetH) {
        SetWindowPos(hWnd_, nullptr, 0, 0, curW, targetH, SWP_NOMOVE | SWP_NOZORDER);
    }
    InvalidateRect(hWnd_, nullptr, TRUE);
}

void AppWindow::on_capture_scope_changed() {
    if (!hComboCapture_) return;
    int sel = (int)SendMessageW(hComboCapture_, CB_GETCURSEL, 0, 0);
    if (sel == 1) {
        settings_.captureScope = L"apps";
        settings_.save();
        refresh_capture_apps_list();
        update_capture_apps_layout();

        if (!is_process_loopback_runtime_supported()) {
            AccessibilityManager::instance().speak(per_app_unavailable_message(), hWnd_);
            return;
        }
        size_t ticked = 0;
        for (const auto& r : captureAppRows_) {
            if (r.checked) ++ticked;
        }
        if (ticked == 0) {
            AccessibilityManager::instance().speak(
                L"Specific apps, none ticked, system audio.", hWnd_);
        } else {
            AccessibilityManager::instance().speak(
                L"Specific apps, " + std::to_wstring(ticked) +
                (ticked == 1 ? L" app ticked." : L" apps ticked."), hWnd_);
        }
    } else {
        settings_.captureScope = L"system";
        settings_.save();
        update_capture_apps_layout();
        AccessibilityManager::instance().speak(L"All system audio.", hWnd_);
    }
}

void AppWindow::sync_ui_from_settings() {
    update_denoise_availability_ui();
    bool hasMic = (settings_.mode != L"System Audio Only" && settings_.mode != L"System Only");
    bool hasSys = (settings_.mode != L"Mic Only");

    if (settings_.mode == L"Mic Only") {
        SendMessageW(hComboMode_, CB_SETCURSEL, 1, 0);
    } else if (settings_.mode == L"System Audio Only" || settings_.mode == L"System Only") {
        SendMessageW(hComboMode_, CB_SETCURSEL, 2, 0);
    } else {
        SendMessageW(hComboMode_, CB_SETCURSEL, 0, 0);
    }

    EnableWindow(hComboMic_, hasMic);
    EnableWindow(hSliderMicVol_, hasMic);
    EnableWindow(hComboSys_, hasSys);
    EnableWindow(hSliderSysVol_, hasSys);
    if (hComboCapture_) {
        SendMessageW(hComboCapture_, CB_SETCURSEL, (settings_.captureScope == L"apps") ? 1 : 0, 0);
        EnableWindow(hComboCapture_, hasSys);
    }
    refresh_capture_apps_list();
    if (hListCaptureApps_) {
        EnableWindow(hListCaptureApps_, hasSys && is_process_loopback_runtime_supported());
    }
    update_capture_apps_layout();

    {
        AccessibilityManager::ScopedSliderGuard guard;
        SendMessageW(hSliderMicVol_, TBM_SETPOS, TRUE, settings_.micVolume);
        std::wstring micValStr = format_volume_label(settings_.micVolume);
        SetWindowTextW(hLblMicVol_, micValStr.c_str());
        AccessibilityManager::instance().set_accessible_value(
            hSliderMicVol_, format_acc_percent_value(settings_.micVolume));

        SendMessageW(hSliderSysVol_, TBM_SETPOS, TRUE, settings_.systemVolume);
        std::wstring sysValStr = format_volume_label(settings_.systemVolume);
        SetWindowTextW(hLblSysVol_, sysValStr.c_str());
        AccessibilityManager::instance().set_accessible_value(
            hSliderSysVol_, format_acc_percent_value(settings_.systemVolume));

        SendMessageW(hChkDenoise_, BM_SETCHECK, settings_.enableDenoise ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(hSliderDenoise_, TBM_SETPOS, TRUE, settings_.denoiseStrength);
        std::wstring denoiseValStr = std::to_wstring(settings_.denoiseStrength) + L"%";
        SetWindowTextW(hLblDenoise_, denoiseValStr.c_str());
        AccessibilityManager::instance().set_accessible_value(
            hSliderDenoise_, format_acc_percent_value(settings_.denoiseStrength));
        EnableWindow(hChkDenoise_, hasMic);
        EnableWindow(hSliderDenoise_, hasMic && settings_.enableDenoise);

        SendMessageW(hSliderVol_, TBM_SETPOS, TRUE, settings_.libraryVolume);
        std::wstring libVolStr = L"Volum&e: " + std::to_wstring(settings_.libraryVolume) + L"%";
        SetWindowTextW(hLblVol_, libVolStr.c_str());
        AccessibilityManager::instance().set_accessible_value(
            hSliderVol_, format_acc_percent_value(settings_.libraryVolume));
    }
    player_.set_volume(settings_.libraryVolume);
}

void AppWindow::sync_settings_from_ui() {
    int modeIdx = (int)SendMessageW(hComboMode_, CB_GETCURSEL, 0, 0);
    if (modeIdx == 1) settings_.mode = L"Mic Only";
    else if (modeIdx == 2) settings_.mode = L"System Audio Only";
    else settings_.mode = L"Mic + System Audio";

    int micIdx = (int)SendMessageW(hComboMic_, CB_GETCURSEL, 0, 0);
    if (micIdx > 0 && (micIdx - 1) < (int)micDevices_.size()) {
        settings_.lastMicDevice = micDevices_[micIdx - 1].id;
    } else {
        settings_.lastMicDevice.clear();
    }

    int sysIdx = (int)SendMessageW(hComboSys_, CB_GETCURSEL, 0, 0);
    if (sysIdx > 0 && (sysIdx - 1) < (int)sysDevices_.size()) {
        settings_.lastSysDevice = sysDevices_[sysIdx - 1].id;
    } else {
        settings_.lastSysDevice.clear();
    }

    settings_.micVolume = (int)SendMessageW(hSliderMicVol_, TBM_GETPOS, 0, 0);
    settings_.systemVolume = (int)SendMessageW(hSliderSysVol_, TBM_GETPOS, 0, 0);
    if (hComboCapture_) {
        int capIdx = (int)SendMessageW(hComboCapture_, CB_GETCURSEL, 0, 0);
        settings_.captureScope = (capIdx == 1) ? L"apps" : L"system";
    }
    settings_.enableDenoise = (SendMessageW(hChkDenoise_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    settings_.denoiseStrength = (int)SendMessageW(hSliderDenoise_, TBM_GETPOS, 0, 0);

    settings_.save();
}

void AppWindow::register_hotkeys() {
    unregister_hotkeys();

    struct HotkeyEntry { int id; const std::wstring& key; };
    HotkeyEntry entries[] = {
        { 101, settings_.hotkeyRec },
        { 102, settings_.hotkeyPause },
        { 104, settings_.hotkeyMute },
        { 105, settings_.hotkeyVolDown },
        { 106, settings_.hotkeyVolUp }
    };
    for (const auto& e : entries) {
        UINT mod = 0, vk = 0;
        if (parse_hotkey_string(e.key, mod, vk)) {
            RegisterHotKey(hWnd_, e.id, mod, vk);
        }
    }
}

void AppWindow::unregister_hotkeys() {
    for (int id = 101; id <= 106; ++id) {
        UnregisterHotKey(hWnd_, id);
    }
}

void AppWindow::shutdown_subsystems() {
    if (isShuttingDown_) return;
    isShuttingDown_ = true;
    isStopping_ = false;
    if (aliveFlag_) {
        aliveFlag_->store(false, std::memory_order_release);
    }
    if (updaterState_) {
        std::lock_guard<std::mutex> lock(updaterState_->mtx);
        updaterState_->alive = false;
        updaterState_->hwnd = nullptr;
    }
    isCountingDown_ = false;
    isPreviewing_.store(false, std::memory_order_release);
    if (hWnd_) {
        KillTimer(hWnd_, kTimerId);
        KillTimer(hWnd_, kPreStartTimerId);
        KillTimer(hWnd_, kPreResumeTimerId);
        KillTimer(hWnd_, kPreviewTimerId);
        KillTimer(hWnd_, kUpdatePromptTimerId);
    }
    if (stopWorkerThread_.joinable()) {
        stopWorkerThread_.join();
    }
    sync_settings_from_ui();
    pipeline_.shutdown();
    deviceManager_.shutdown();
    player_.close();
}

void AppWindow::set_button_label(HWND hBtn, const wchar_t* label) {
    if (!hBtn || !label) return;
    wchar_t curText[128]{};
    GetWindowTextW(hBtn, curText, 128);
    if (wcscmp(curText, label) != 0) {
        SetWindowTextW(hBtn, label);
    }
    AccessibilityManager::instance().set_accessible_name(hBtn, strip_mnemonic(label));
}

void AppWindow::set_status(const std::wstring& status, const std::wstring& speechText, bool quiet) {
    bool statusChanged = (currentStatusText_ != status);
    currentStatusText_ = status;
    if (statusChanged) {
        SetWindowTextW(hLblStatus_, status.c_str());
        std::wstring title = L"HeroRecorder (" + status + L")";
        SetWindowTextW(hWnd_, title.c_str());
    }
    if (!quiet && GetFocus() != hLblStatus_) {
        AccessibilityManager::instance().speak(speechText.empty() ? status : speechText, hWnd_);
    }
    InvalidateRect(hWnd_, nullptr, FALSE);
}

void AppWindow::on_record_clicked() {
    if (isPreviewing_) {
        stop_preview();
        return;
    }

    if (isCountingDown_) {
        isCountingDown_ = false;
        KillTimer(hWnd_, kPreStartTimerId);
        set_status(L"READY", L"Countdown cancelled");
        set_button_label(hBtnRecord_, L"S&tart");
        SetWindowTextW(hLblTimer_, L"00:00:00");
        SetFocus(hBtnRecord_);
        InvalidateRect(hBtnRecord_, nullptr, TRUE);
        return;
    }

    if (pipeline_.state() == EngineState::Stopping) {
        set_status(L"FINALIZING...", L"Still saving the previous recording");
        return;
    }

    if (pipeline_.is_recording() || pipeline_.is_paused()) {
        on_stop_clicked();
        return;
    }

    start_countdown_or_record();
}

void AppWindow::start_countdown_or_record() {
    sync_settings_from_ui();

    if (settings_.countdownSeconds > 0) {
        isCountingDown_ = true;
        countdownValue_ = settings_.countdownSeconds;
        lastCountdownTick_ = std::chrono::steady_clock::now();
        set_button_label(hBtnRecord_, L"Can&cel");
        set_status(L"GET READY", L"Get ready");
        if (settings_.playBeeps) SoundManager::play_countdown(countdownValue_);
        SetWindowTextW(hLblTimer_, std::to_wstring(countdownValue_).c_str());
        InvalidateRect(hBtnRecord_, nullptr, TRUE);
    } else {
        if (settings_.playBeeps) SoundManager::play_start();
        set_status(L"GET READY", L"Get ready");
        SetTimer(hWnd_, kPreStartTimerId, 220, nullptr);
    }
}

void AppWindow::start_recording_now() {
    isCountingDown_ = false;
    pendingDisconnectMessage_.clear();
    set_status(L"INITIALIZING...", L"", true);

    if (pipeline_.start_recording(settings_)) {
        set_button_label(hBtnRecord_, L"S&top");
        ShowWindow(hBtnPause_, SW_SHOW);
        set_button_label(hBtnPause_, L"Pa&use");
        int btnY = 458 + (isCaptureAppsExpanded_ ? 104 : 0);
        SetWindowPos(hBtnRecord_, nullptr, 190, btnY, 600, 44, SWP_NOZORDER);
        SetWindowPos(hBtnPause_, nullptr, 800, btnY, 140, 44, SWP_NOZORDER | SWP_SHOWWINDOW);

        EnableWindow(hComboMode_, FALSE);
        EnableWindow(hComboMic_, FALSE);
        EnableWindow(hSliderMicVol_, FALSE);
        EnableWindow(hComboSys_, FALSE);
        EnableWindow(hSliderSysVol_, FALSE);
        if (hComboCapture_) EnableWindow(hComboCapture_, FALSE);
        if (hListCaptureApps_) EnableWindow(hListCaptureApps_, FALSE);
        EnableWindow(hChkDenoise_, FALSE);
        EnableWindow(hSliderDenoise_, FALSE);
        EnableWindow(hBtnPreview_, FALSE);
        SetFocus(hBtnRecord_);

        recSeconds_ = 0;
        SetWindowTextW(hLblTimer_, L"00:00:00");
        if (pipeline_.did_encoder_fallback() && pipeline_.is_rnnoise_fallback()) {
            set_status(L"RECORDING (WAV / Gate fallback)",
                       L"Recording started. " + pipeline_.encoder_fallback_message() +
                       L". RNNoise DLL missing, using noise gate fallback");
        } else if (pipeline_.did_encoder_fallback()) {
            set_status(L"RECORDING (WAV fallback)",
                       L"Recording started. " + pipeline_.encoder_fallback_message());
        } else if (pipeline_.is_rnnoise_fallback()) {
            set_status(L"RECORDING (Noise gate fallback)",
                       L"Recording started. RNNoise DLL missing, using noise gate fallback");
        } else {
            set_status(L"RECORDING", L"Recording started");
        }
    } else {
        set_button_label(hBtnRecord_, L"S&tart");
        ShowWindow(hBtnPause_, SW_HIDE);
        int btnY = 458 + (isCaptureAppsExpanded_ ? 104 : 0);
        SetWindowPos(hBtnRecord_, nullptr, 190, btnY, 750, 44, SWP_NOZORDER);
        SetFocus(hBtnRecord_);
        set_status(L"ERROR", L"Unable to start recording");
    }
    InvalidateRect(hBtnRecord_, nullptr, TRUE);
}

void AppWindow::on_pause_clicked() {
    if (pipeline_.is_recording()) {
        if (pipeline_.pause_recording()) {
            set_button_label(hBtnPause_, L"Res&ume");
            set_status(L"PAUSED", L"Paused");
            if (settings_.playBeeps) SoundManager::play_pause();
            InvalidateRect(hBtnPause_, nullptr, TRUE);
        }
    } else if (pipeline_.is_paused()) {
        if (settings_.playBeeps) SoundManager::play_resume();
        set_status(L"GET READY", L"Resuming recording");
        SetTimer(hWnd_, kPreResumeTimerId, 220, nullptr);
    } else {
        if (settings_.playBeeps) SoundManager::play_beep(400, 60);
        AccessibilityManager::instance().speak(L"Not recording", hWnd_);
    }
}

void AppWindow::on_stop_clicked() {
    if (isStopping_) return;
    isStopping_ = true;
    set_status(L"FINALIZING...", L"Stopping recording");
    HWND curFocus = GetFocus();
    if (curFocus == hBtnRecord_ || curFocus == hBtnPause_) {
        SetFocus(hWnd_);
    }
    ShowWindow(hBtnPause_, SW_HIDE);
    int btnY = 458 + (isCaptureAppsExpanded_ ? 104 : 0);
    SetWindowPos(hBtnRecord_, nullptr, 190, btnY, 750, 44, SWP_NOZORDER);
    EnableWindow(hBtnRecord_, FALSE);
    set_button_label(hBtnRecord_, L"Stopping...");
    InvalidateRect(hBtnRecord_, nullptr, TRUE);
    UpdateWindow(hWnd_);

    if (settings_.playBeeps) SoundManager::play_stop();

    if (stopWorkerThread_.joinable()) {
        stopWorkerThread_.join();
    }
    auto completion = std::make_shared<StopWorkerCompletion>();
    stopWorkerCompletion_ = completion;
    stopWorkerThread_ = std::thread([this, completion]() {
        pipeline_.stop_recording();
        {
            std::lock_guard<std::mutex> lock(completion->mtx);
            completion->done = true;
        }
        completion->cv.notify_all();
    });
}

void AppWindow::on_preview_clicked() {
    if (pipeline_.is_recording() || pipeline_.is_paused()) return;

    if (isPreviewing_) {
        stop_preview();
        return;
    }

    start_preview();
}

void AppWindow::start_preview() {
    sync_settings_from_ui();

    // Release any previously playing preview file and delete old preview files
    std::wstring previewDir = AppSettings::get_preview_dir();
    player_.stop();
    player_.close();
    {
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(fs::path(previewDir), fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            std::error_code rmEc;
            if (entry.is_regular_file(rmEc) && !rmEc) {
                fs::remove(entry.path(), rmEc);
            }
        }
    }

    // Start 3-second recording in dedicated preview directory
    AppSettings previewSettings = settings_;
    previewSettings.savePath = previewDir;
    previewSettings.separateTracks = false;
    previewSettings.filenamePattern = L"preview_test";
    previewSettings.countdownSeconds = 0;
    previewSettings.playBeeps = false;

    isPreviewing_.store(true, std::memory_order_release);
    if (!pipeline_.start_recording(previewSettings)) {
        isPreviewing_.store(false, std::memory_order_release);
        set_status(L"ERROR", L"Unable to start preview");
        SetFocus(hBtnPreview_);
        return;
    }

    previewSecondsLeft_ = 3;

    EnableWindow(hBtnPreview_, TRUE);
    set_button_label(hBtnPreview_, L"S&top");
    EnableWindow(hBtnRecord_, FALSE);

    set_status(L"PREVIEWING", L"Recording 3 second audio preview");
    SetWindowTextW(hLblTimer_, L"03");
    SetTimer(hWnd_, kPreviewTimerId, 1000, nullptr);
}

void AppWindow::stop_preview() {
    KillTimer(hWnd_, kPreviewTimerId);
    if (pipeline_.is_recording()) {
        pipeline_.stop_recording();
    }
    isPreviewing_ = false;
    EnableWindow(hBtnPreview_, TRUE);
    set_button_label(hBtnPreview_, L"&Preview");
    EnableWindow(hBtnRecord_, TRUE);
    SetWindowTextW(hLblTimer_, L"00:00:00");
    SetFocus(hBtnPreview_);
    set_status(L"READY", L"Preview finished");
    InvalidateRect(hBtnPreview_, nullptr, TRUE);
    InvalidateRect(hBtnRecord_, nullptr, TRUE);
}

void AppWindow::on_settings_clicked(int initialTab) {
    if (pipeline_.is_recording() || pipeline_.is_paused() || isPreviewing_ || isCountingDown_) {
        AccessibilityManager::instance().speak(L"Recording in progress.", hWnd_);
        return;
    }
    HWND hPrevFocus = GetFocus();
    if (SettingsDialog::show(hWnd_, settings_, initialTab)) {
        sync_ui_from_settings();
        register_hotkeys();
        AccessibilityManager::instance().set_live_region(
            hLblVuLevel_, settings_.announceLevelContinuously ? 1 : 0);
        if (player_.state() != PlayerState::Stopped) {
            float speed = 1.0f;
            if (!settings_.libraryPlaybackRate.empty()) {
                try {
                    speed = std::stof(settings_.libraryPlaybackRate);
                } catch (...) {
                    speed = 1.0f;
                }
            }
            player_.set_speed(speed);
        }
        set_status(L"READY", L"Settings saved");
    }
    if (hPrevFocus && IsWindow(hPrevFocus) && IsWindowVisible(hPrevFocus) && IsWindowEnabled(hPrevFocus)) {
        SetFocus(hPrevFocus);
    } else {
        SetFocus(hBtnRecord_);
    }
}

void AppWindow::on_library_clicked() {
    isLibraryOpen_ = !isLibraryOpen_;
    RECT rc;
    GetWindowRect(hWnd_, &rc);

    int targetWidth = isLibraryOpen_ ? 1380 : 980;
    SetWindowPos(hWnd_, nullptr, rc.left, rc.top, targetWidth, rc.bottom - rc.top, SWP_NOZORDER | SWP_NOMOVE);

    int showCmd = isLibraryOpen_ ? SW_SHOW : SW_HIDE;
    ShowWindow(hLblLibraryHeader_, showCmd);
    ShowWindow(hListRecordings_, showCmd);
    ShowWindow(hBtnPlay_, showCmd);
    ShowWindow(hLblVol_, showCmd);
    ShowWindow(hSliderVol_, showCmd);

    if (hMenuBar_) {
        CheckMenuItem(hMenuBar_, IDC_MENU_LIB, isLibraryOpen_ ? MF_CHECKED : MF_UNCHECKED);
    }

    if (isLibraryOpen_) {
        refresh_recordings_list();
        update_playback_ui_visibility(player_.is_playing() || player_.state() == PlayerState::Paused);
        SetFocus(hListRecordings_);
        AccessibilityManager::instance().speak(L"Recordings Library opened", hWnd_);
    } else {
        {
            AccessibilityManager::ScopedSliderGuard guard;
            player_.stop();
            SendMessageW(hSliderSeek_, TBM_SETPOS, TRUE, 0);
            update_seek_time_label(0, player_.get_duration());
        }
        update_playback_ui_visibility(false);
        SetFocus(hBtnRecord_);
        AccessibilityManager::instance().speak(L"Recordings Library closed", hWnd_);
    }

    InvalidateRect(hWnd_, nullptr, TRUE);
    UpdateWindow(hWnd_);
}

void AppWindow::update_playback_ui_visibility(bool isVisible) {
    isPlaybackUiVisible_ = isVisible;
    bool show = (isLibraryOpen_ && isVisible);
    if (!show) {
        HWND curFocus = GetFocus();
        if (curFocus == hSliderSeek_ || curFocus == hBtnStopAudio_) {
            SetFocus(isLibraryOpen_ ? hListRecordings_ : hBtnRecord_);
        }
    }
    int showCmd = show ? SW_SHOW : SW_HIDE;
    ShowWindow(hLblSeek_, showCmd);
    ShowWindow(hSliderSeek_, showCmd);
    ShowWindow(hLblSeekTime_, showCmd);
    ShowWindow(hBtnStopAudio_, showCmd);

    if (!isVisible) {
        set_button_label(hBtnPlay_, L"Pl&ay");
        SetWindowPos(hBtnPlay_, nullptr, 970, 278, 380, 40, SWP_NOZORDER);
    } else {
        SetWindowPos(hBtnPlay_, nullptr, 970, 278, 185, 40, SWP_NOZORDER);
        SetWindowPos(hBtnStopAudio_, nullptr, 1165, 278, 185, 40, SWP_NOZORDER | SWP_SHOWWINDOW);
    }
    InvalidateRect(hBtnPlay_, nullptr, TRUE);
    InvalidateRect(hBtnStopAudio_, nullptr, TRUE);
}

void AppWindow::refresh_recordings_list() {
    SendMessageW(hListRecordings_, LB_RESETCONTENT, 0, 0);
    std::wstring savePath = settings_.savePath.empty() ? AppSettings::get_default_save_path() : settings_.savePath;

    std::error_code ec;
    if (!fs::exists(savePath, ec) || ec) return;

    auto normalize_dir = [](const fs::path& p) -> std::wstring {
        std::error_code nec;
        fs::path norm = fs::weakly_canonical(p, nec);
        std::wstring s = (nec ? p : norm).wstring();
        std::transform(s.begin(), s.end(), s.begin(), ::towlower);
        while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) {
            s.pop_back();
        }
        return s;
    };
    std::wstring previewDirNorm = normalize_dir(fs::path(AppSettings::get_preview_dir()));
    std::wstring saveDirNorm = normalize_dir(fs::path(savePath));
    if (!previewDirNorm.empty() &&
        (saveDirNorm == previewDirNorm ||
         (saveDirNorm.size() > previewDirNorm.size() &&
          saveDirNorm.compare(0, previewDirNorm.size(), previewDirNorm) == 0 &&
          (saveDirNorm[previewDirNorm.size()] == L'\\' || saveDirNorm[previewDirNorm.size()] == L'/')))) {
        return;
    }

    std::vector<std::pair<std::wstring, fs::file_time_type>> files;
    try {
        for (const auto& entry : fs::directory_iterator(savePath, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            std::error_code statusEc;
            if (entry.is_regular_file(statusEc) && !statusEc) {
                std::wstring entryNorm = normalize_dir(entry.path());
                if (!previewDirNorm.empty() &&
                    entryNorm.size() > previewDirNorm.size() &&
                    entryNorm.compare(0, previewDirNorm.size(), previewDirNorm) == 0 &&
                    (entryNorm[previewDirNorm.size()] == L'\\' || entryNorm[previewDirNorm.size()] == L'/')) {
                    continue;
                }
                std::wstring ext = entry.path().extension().wstring();
                std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
                if (ext == L".wav" || ext == L".mp3" || ext == L".m4a") {
                    std::error_code timeEc;
                    auto lwt = entry.last_write_time(timeEc);
                    files.push_back({entry.path().filename().wstring(), timeEc ? fs::file_time_type::min() : lwt});
                }
            }
        }
    } catch (...) {
        // Crash resilience: ignore unexpected filesystem errors
    }

    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
        return a.second > b.second;
    });

    for (const auto& f : files) {
        SendMessageW(hListRecordings_, LB_ADDSTRING, 0, (LPARAM)f.first.c_str());
    }

    if (!files.empty()) {
        SendMessageW(hListRecordings_, LB_SETCURSEL, 0, 0);
    }
}

void AppWindow::update_seek_time_label(int curMs, int totalMs) {
    if (hLblSeekTime_) {
        std::wstring str = format_duration_ms(curMs) + L" / " + format_duration_ms(totalMs);
        SetWindowTextW(hLblSeekTime_, str.c_str());
    }
    if (hSliderSeek_) {
        AccessibilityManager::instance().set_accessible_value(
            hSliderSeek_, format_acc_seek_value(curMs, totalMs));
    }
}

void AppWindow::on_seek_interactive(int posMs) {
    player_.seek(posMs);
    update_seek_time_label(posMs, player_.get_duration());
    if (hSliderSeek_) {
        SendMessageW(hSliderSeek_, TBM_SETPOS, TRUE, posMs);
    }
}

void AppWindow::on_play_selected() {
    int sel = (int)SendMessageW(hListRecordings_, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return;

    std::wstring fileName = get_listbox_text(hListRecordings_, sel);
    if (fileName.empty()) return;

    std::wstring fullPath = (settings_.savePath.empty() ? AppSettings::get_default_save_path() : settings_.savePath) + L"\\" + fileName;

    if (player_.open(fullPath)) {
        float speed = 1.0f;
        if (!settings_.libraryPlaybackRate.empty()) {
            try {
                speed = std::stof(settings_.libraryPlaybackRate);
            } catch (...) {
                speed = 1.0f;
            }
        }
        player_.set_speed(speed);
        player_.set_volume(settings_.libraryVolume);
        player_.play();
        int dur = player_.get_duration();
        {
            AccessibilityManager::ScopedSliderGuard guard;
            SendMessageW(hSliderSeek_, TBM_SETRANGE, TRUE, MAKELPARAM(0, dur > 0 ? dur : 100));
            SendMessageW(hSliderSeek_, TBM_SETPOS, TRUE, 0);
            update_seek_time_label(0, dur);
        }

        update_playback_ui_visibility(true);
        set_button_label(hBtnPlay_, L"P&ause");
        InvalidateRect(hBtnPlay_, nullptr, TRUE);
        AccessibilityManager::instance().speak(L"Playing " + fileName, hWnd_);
    }
}

void AppWindow::on_play_pause_clicked() {
    int sel = (int)SendMessageW(hListRecordings_, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return;

    std::wstring fileName = get_listbox_text(hListRecordings_, sel);
    if (fileName.empty()) return;
    std::wstring fullPath = (settings_.savePath.empty() ? AppSettings::get_default_save_path() : settings_.savePath) + L"\\" + fileName;

    if (player_.is_playing() && player_.current_file() == fullPath) {
        player_.pause();
        set_button_label(hBtnPlay_, L"Resum&e");
        InvalidateRect(hBtnPlay_, nullptr, TRUE);
        AccessibilityManager::instance().speak(L"Paused", hWnd_);
        return;
    }

    if (player_.state() == PlayerState::Paused && player_.current_file() == fullPath) {
        player_.play();
        set_button_label(hBtnPlay_, L"P&ause");
        InvalidateRect(hBtnPlay_, nullptr, TRUE);
        AccessibilityManager::instance().speak(L"Resumed", hWnd_);
        return;
    }

    on_play_selected();
}

void AppWindow::on_stop_playback() {
    bool wasActive = (player_.state() != PlayerState::Stopped);
    player_.stop();
    {
        AccessibilityManager::ScopedSliderGuard guard;
        SendMessageW(hSliderSeek_, TBM_SETPOS, TRUE, 0);
        update_seek_time_label(0, player_.get_duration());
    }
    update_playback_ui_visibility(false);
    if (wasActive) {
        AccessibilityManager::instance().speak(L"Playback stopped", hWnd_);
    }
}

void AppWindow::on_open_folder() {
    std::wstring savePath = settings_.savePath.empty() ? AppSettings::get_default_save_path() : settings_.savePath;
    ShellExecuteW(nullptr, L"open", savePath.c_str(), nullptr, nullptr, SW_SHOWDEFAULT);
    AccessibilityManager::instance().speak(L"Recordings folder opened in Explorer", hWnd_);
}

void AppWindow::on_show_in_folder() {
    int sel = (int)SendMessageW(hListRecordings_, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return;

    std::wstring fileName = get_listbox_text(hListRecordings_, sel);
    if (fileName.empty()) return;
    std::wstring fullPath = (settings_.savePath.empty() ? AppSettings::get_default_save_path() : settings_.savePath) + L"\\" + fileName;

    std::error_code ec;
    if (!fs::exists(fullPath, ec) || ec) return;

    std::wstring params = L"/select,\"" + fullPath + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWDEFAULT);
    AccessibilityManager::instance().speak(L"Selected in Explorer: " + fileName, hWnd_);
}

void AppWindow::on_share_selected() {
    int sel = (int)SendMessageW(hListRecordings_, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return;

    std::wstring fileName = get_listbox_text(hListRecordings_, sel);
    if (fileName.empty()) return;
    std::wstring fullPath = (settings_.savePath.empty() ? AppSettings::get_default_save_path() : settings_.savePath) + L"\\" + fileName;

    std::error_code shareEc;
    if (!fs::exists(fullPath, shareEc) || shareEc) return;

    // Trigger Windows Native Share Dialog (Windows 10 / 11 Share UI)
    try {
        auto interop = winrt::get_activation_factory<winrt::Windows::ApplicationModel::DataTransfer::DataTransferManager, IDataTransferManagerInterop>();
        if (interop) {
            winrt::Windows::ApplicationModel::DataTransfer::DataTransferManager dtm{ nullptr };
            HRESULT hr = interop->GetForWindow(hWnd_, winrt::guid_of<winrt::Windows::ApplicationModel::DataTransfer::DataTransferManager>(), winrt::put_abi(dtm));
            if (SUCCEEDED(hr) && dtm) {
                struct ShareContext {
                    std::wstring path;
                    std::wstring filename;
                    winrt::event_token token;
                    winrt::Windows::ApplicationModel::DataTransfer::DataTransferManager dtm{ nullptr };
                };
                auto ctx = std::make_shared<ShareContext>();
                ctx->path = fullPath;
                ctx->filename = fileName;
                ctx->dtm = dtm;

                ctx->token = dtm.DataRequested([ctx](auto const& /*sender*/, winrt::Windows::ApplicationModel::DataTransfer::DataRequestedEventArgs const& args) {
                    auto request = args.Request();
                    auto deferral = request.GetDeferral();
                    try {
                        auto data = request.Data();
                        data.Properties().Title(ctx->filename);
                        data.Properties().Description(L"HeroRecorder Audio Recording");

                        auto op = winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(ctx->path);
                        op.Completed([ctx, request, deferral](auto const& asyncOp, winrt::Windows::Foundation::AsyncStatus status) {
                            try {
                                if (status == winrt::Windows::Foundation::AsyncStatus::Completed) {
                                    auto file = asyncOp.GetResults();
                                    std::vector<winrt::Windows::Storage::IStorageItem> items;
                                    items.push_back(file);
                                    request.Data().SetStorageItems(items);
                                }
                            } catch (...) {}
                            deferral.Complete();
                            if (ctx->dtm && ctx->token.value != 0) {
                                ctx->dtm.DataRequested(ctx->token);
                                ctx->token = {};
                            }
                        });
                    } catch (...) {
                        deferral.Complete();
                        if (ctx->dtm && ctx->token.value != 0) {
                            ctx->dtm.DataRequested(ctx->token);
                            ctx->token = {};
                        }
                    }
                });

                HRESULT hrShow = interop->ShowShareUIForWindow(hWnd_);
                if (SUCCEEDED(hrShow)) {
                    AccessibilityManager::instance().speak(L"Windows share dialog opened", hWnd_);
                    return;
                }
                if (ctx->dtm && ctx->token.value != 0) {
                    ctx->dtm.DataRequested(ctx->token);
                    ctx->token = {};
                }
            }
        }
    } catch (...) {}

    // Fallback: copy file to clipboard if Share UI cannot be invoked
    copy_selected_recording_file();
    AccessibilityManager::instance().speak(L"File copied for sharing", hWnd_);
}

void AppWindow::show_library_context_menu(int x, int y) {
    int sel = (int)SendMessageW(hListRecordings_, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return;

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    AppendMenuW(hMenu, MF_STRING, 2001, L"Copy\tCtrl+C");
    AppendMenuW(hMenu, MF_STRING, 2002, L"Share...\tCtrl+Shift+C");
    AppendMenuW(hMenu, MF_STRING, 2003, L"Show in Folder\tAlt+Enter");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, 2004, L"Delete\tDel");

    SetForegroundWindow(hWnd_);
    int cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, x, y, 0, hWnd_, nullptr);
    DestroyMenu(hMenu);

    if (cmd == 2001) {
        copy_selected_recording_file();
    } else if (cmd == 2002) {
        on_share_selected();
    } else if (cmd == 2003) {
        on_show_in_folder();
    } else if (cmd == 2004) {
        on_delete_selected();
    }
}

void AppWindow::on_delete_selected() {
    int sel = (int)SendMessageW(hListRecordings_, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return;

    std::wstring fileName = get_listbox_text(hListRecordings_, sel);
    if (fileName.empty()) return;

    bool shouldDelete = true;
    if (settings_.confirmDelete) {
        int res = MessageBoxW(hWnd_, (L"Delete file '" + fileName + L"'?").c_str(),
                              L"Delete Recording", MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2);
        shouldDelete = (res == IDYES);
    }

    if (shouldDelete) {
        player_.stop();
        player_.close();
        update_playback_ui_visibility(false);
        std::wstring fullPath = (settings_.savePath.empty() ? AppSettings::get_default_save_path() : settings_.savePath) + L"\\" + fileName;
        DeleteFileW(fullPath.c_str());
        refresh_recordings_list();
        int count = (int)SendMessageW(hListRecordings_, LB_GETCOUNT, 0, 0);
        if (count > 0) {
            SendMessageW(hListRecordings_, LB_SETCURSEL, std::min(sel, count - 1), 0);
        }
        SetFocus(hListRecordings_);
        AccessibilityManager::instance().speak(L"Recording deleted", hWnd_);
    } else {
        SetFocus(hListRecordings_);
    }
}

void AppWindow::copy_selected_recording_file() {
    int sel = (int)SendMessageW(hListRecordings_, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return;

    std::wstring fileName = get_listbox_text(hListRecordings_, sel);
    if (fileName.empty()) return;
    std::wstring fullPath = (settings_.savePath.empty() ? AppSettings::get_default_save_path() : settings_.savePath) + L"\\" + fileName;

    std::error_code copyEc;
    if (!fs::exists(fullPath, copyEc) || copyEc) return;

    if (OpenClipboard(hWnd_)) {
        EmptyClipboard();

        // 1. CF_HDROP File List (Double null-terminated)
        size_t pathLen = fullPath.length();
        size_t totalBytes = sizeof(DROPFILES) + (pathLen + 2) * sizeof(wchar_t);

        HGLOBAL hGlobal = GlobalAlloc(GHND, totalBytes);
        if (hGlobal) {
            auto* pDrop = reinterpret_cast<DROPFILES*>(GlobalLock(hGlobal));
            if (pDrop) {
                pDrop->pFiles = sizeof(DROPFILES);
                pDrop->pt = {0, 0};
                pDrop->fNC = FALSE;
                pDrop->fWide = TRUE;

                wchar_t* pFileList = reinterpret_cast<wchar_t*>(reinterpret_cast<BYTE*>(pDrop) + sizeof(DROPFILES));
                memcpy(pFileList, fullPath.c_str(), pathLen * sizeof(wchar_t));
                pFileList[pathLen] = L'\0';
                pFileList[pathLen + 1] = L'\0';

                GlobalUnlock(hGlobal);
                if (!SetClipboardData(CF_HDROP, hGlobal)) {
                    GlobalFree(hGlobal);
                }
            } else {
                GlobalFree(hGlobal);
            }
        }

        // 2. Preferred DropEffect (DROPEFFECT_COPY) for Windows Explorer & Shell
        UINT cfDropEffect = RegisterClipboardFormat(CFSTR_PREFERREDDROPEFFECT);
        if (cfDropEffect != 0) {
            HGLOBAL hDropEffect = GlobalAlloc(GHND, sizeof(DWORD));
            if (hDropEffect) {
                auto* pEffect = reinterpret_cast<DWORD*>(GlobalLock(hDropEffect));
                if (pEffect) {
                    *pEffect = DROPEFFECT_COPY;
                    GlobalUnlock(hDropEffect);
                    if (!SetClipboardData(cfDropEffect, hDropEffect)) {
                        GlobalFree(hDropEffect);
                    }
                } else {
                    GlobalFree(hDropEffect);
                }
            }
        }

        CloseClipboard();
        AccessibilityManager::instance().speak(L"Recording file copied to clipboard", hWnd_);
    }
}

void AppWindow::on_seek_changed(int posMs) {
    player_.seek(posMs);
    int dur = player_.get_duration();
    update_seek_time_label(posMs, dur);
    if (hSliderSeek_) {
        SendMessageW(hSliderSeek_, TBM_SETPOS, TRUE, posMs);
    }
}

void AppWindow::on_volume_changed(int vol) {
    settings_.libraryVolume = vol;
    settings_.save();
    player_.set_volume(vol);

    std::wstring volText = L"Volum&e: " + std::to_wstring(vol) + L"%";
    SetWindowTextW(hLblVol_, volText.c_str());
    AccessibilityManager::instance().set_accessible_value(
        hSliderVol_, format_acc_percent_value(vol));
}

void AppWindow::on_timer_tick() {
    if (isCountingDown_) {
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::seconds>(now - lastCountdownTick_).count() >= 1) {
            lastCountdownTick_ = now;
            countdownValue_--;
            if (countdownValue_ > 0) {
                SetWindowTextW(hLblTimer_, std::to_wstring(countdownValue_).c_str());
                if (settings_.playBeeps) SoundManager::play_countdown(countdownValue_);
                AccessibilityManager::instance().speak(std::to_wstring(countdownValue_), hWnd_);
            } else {
                isCountingDown_ = false;
                if (settings_.playBeeps) SoundManager::play_countdown(0);
                set_status(L"GET READY", L"Starting recording");
                SetTimer(hWnd_, kPreStartTimerId, 220, nullptr);
            }
        }
    } else if (pipeline_.is_recording() || pipeline_.is_paused()) {
        if (pipeline_.has_disk_write_error()) {
            on_stop_clicked();
            return;
        }
        std::wstring disconnectMsg;
        if (pipeline_.consume_device_disconnect_message(disconnectMsg)) {
            pendingDisconnectMessage_ = std::move(disconnectMsg);
            on_stop_clicked();
            return;
        }

        PipelineStats stats = pipeline_.get_stats();
        int totalSec = static_cast<int>(stats.durationSeconds);
        int hrs = totalSec / 3600;
        int mins = (totalSec % 3600) / 60;
        int secs = totalSec % 60;

        wchar_t buf[64];
        swprintf_s(buf, L"%02d:%02d:%02d", hrs, mins, secs);
        if (lastTimerText_ != buf) {
            lastTimerText_ = buf;
            SetWindowTextW(hLblTimer_, buf);
        }

        // Update accessible VU meter peak dB readout
        const VUMeterData& vu = pipeline_.vu_meter();
        auto to_db = [](float peak) -> float {
            return (peak <= 1e-5f) ? -100.0f : (20.0f * std::log10(peak));
        };
        auto fmt_db = [](float db) -> std::wstring {
            if (db <= -90.0f) return L"-inf dB";
            return std::to_wstring(static_cast<int>(std::lround(db))) + L" dB";
        };
        float micDb = to_db(vu.micPeak.load(std::memory_order_relaxed));
        float sysDb = to_db(vu.sysPeak.load(std::memory_order_relaxed));
        std::wstring levelStr = L"Level: Mic " + fmt_db(micDb) + L" | Sys " + fmt_db(sysDb);
        if (lastVuLevelText_ != levelStr) {
            lastVuLevelText_ = levelStr;
            SetWindowTextW(hLblVuLevel_, levelStr.c_str());
            AccessibilityManager::instance().set_accessible_name(hLblVuLevel_, levelStr);
        }

        auto now = std::chrono::steady_clock::now();
        bool significantChange = (std::abs(micDb - lastAnnouncedMicDb_) >= 6.0f ||
                                  std::abs(sysDb - lastAnnouncedSysDb_) >= 6.0f);
        if (settings_.announceLevelContinuously && significantChange &&
            levelStr != lastAnnouncedVuText_ &&
            (now - lastVuAnnounceTime_) >= std::chrono::seconds(3)) {
            lastAnnouncedMicDb_ = micDb;
            lastAnnouncedSysDb_ = sysDb;
            lastAnnouncedVuText_ = levelStr;
            lastVuAnnounceTime_ = now;
            NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, hLblVuLevel_, OBJID_CLIENT, CHILDID_SELF);
        }
    } else if (hLblVuLevel_) {
        if (lastVuLevelText_ != L"Level: Idle") {
            lastVuLevelText_ = L"Level: Idle";
            SetWindowTextW(hLblVuLevel_, L"Level: Idle");
            AccessibilityManager::instance().set_accessible_name(hLblVuLevel_, L"Level: Idle");
        }
    }

    if (isLibraryOpen_) {
        if (player_.is_playing()) {
            if (!isUserDraggingSeek_) {
                int curPos = player_.get_position();
                int dur = player_.get_duration();
                if (curPos != lastSeekPos_) {
                    lastSeekPos_ = curPos;
                    if (GetFocus() != hSliderSeek_) {
                        AccessibilityManager::ScopedSliderGuard guard;
                        SendMessageW(hSliderSeek_, TBM_SETPOS, TRUE, curPos);
                    }
                    update_seek_time_label(curPos, dur);
                }
            }
        } else if (player_.state() == PlayerState::Stopped && isPlaybackUiVisible_) {
            update_playback_ui_visibility(false);
        }
    }
}

LRESULT AppWindow::WindowProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_COMMAND: {
        int wmId = LOWORD(wParam);
        switch (wmId) {
        case IDC_BTN_RECORD:
            on_record_clicked();
            return 0;
        case IDC_BTN_PAUSE:
            on_pause_clicked();
            return 0;
        case IDC_BTN_PREVIEW:
            on_preview_clicked();
            return 0;
        case IDC_MENU_SETTINGS:
            on_settings_clicked();
            return 0;
        case IDC_MENU_CAPTURE_APPS:
            on_settings_clicked(SettingsDialog::kTabCaptureApps);
            return 0;
        case IDC_MENU_LIB:
            on_library_clicked();
            return 0;
        case IDC_MENU_EXIT:
            PostMessageW(hWnd_, WM_CLOSE, 0, 0);
            return 0;
        case IDC_MENU_HELP_KEYS:
            show_shortcuts_help_dialog();
            return 0;
        case IDC_MENU_CHECK_UPDATES:
            start_update_check(true);
            return 0;
        case IDC_MENU_ABOUT: {
            HWND hPrevFocus = GetFocus();
            MessageBoxW(hWnd_,
                        L"HeroRecorder 3.0.0\n\nAccessible audio recorder for Windows.\nCopyright Marwan Younis.\nWorks with NVDA, JAWS, and Narrator.",
                        L"About HeroRecorder", MB_OK | MB_ICONINFORMATION);
            if (hPrevFocus && IsWindow(hPrevFocus) && IsWindowVisible(hPrevFocus) && IsWindowEnabled(hPrevFocus)) {
                SetFocus(hPrevFocus);
            }
            return 0;
        }
        case IDC_COMBO_MODE:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                int modeIdx = (int)SendMessageW(hComboMode_, CB_GETCURSEL, 0, 0);
                bool hasMic = (modeIdx != 2);
                bool hasSys = (modeIdx != 1);
                EnableWindow(hComboMic_, hasMic);
                EnableWindow(hSliderMicVol_, hasMic);
                EnableWindow(hComboSys_, hasSys);
                EnableWindow(hSliderSysVol_, hasSys);
                if (hComboCapture_) EnableWindow(hComboCapture_, hasSys);
                if (hListCaptureApps_) EnableWindow(hListCaptureApps_, hasSys && is_process_loopback_runtime_supported());
                EnableWindow(hChkDenoise_, hasMic);
                EnableWindow(hSliderDenoise_, hasMic && (SendMessageW(hChkDenoise_, BM_GETCHECK, 0, 0) == BST_CHECKED));
                sync_settings_from_ui();
            }
            return 0;
        case IDC_COMBO_CAPTURE:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                on_capture_scope_changed();
            } else if (HIWORD(wParam) == CBN_SETFOCUS) {
                int sel = (int)SendMessageW(hComboCapture_, CB_GETCURSEL, 0, 0);
                if (sel == 1) {
                    size_t ticked = 0;
                    for (const auto& r : captureAppRows_) {
                        if (r.checked) ++ticked;
                    }
                    if (!is_process_loopback_runtime_supported()) {
                        AccessibilityManager::instance().speak(
                            L"Capture, Specific apps, unavailable.", hWnd_);
                    } else if (ticked == 0) {
                        AccessibilityManager::instance().speak(
                            L"Capture, Specific apps, none ticked, system audio.",
                            hWnd_);
                    } else {
                        AccessibilityManager::instance().speak(
                            L"Capture, Specific apps, " + std::to_wstring(ticked) +
                            (ticked == 1 ? L" app ticked." : L" apps ticked."), hWnd_);
                    }
                } else {
                    AccessibilityManager::instance().speak(
                        L"Capture, All system audio.", hWnd_);
                }
            }
            return 0;
        case IDC_COMBO_MIC:
        case IDC_COMBO_SYS:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                sync_settings_from_ui();
            }
            return 0;
        case IDC_CHK_DENOISE:
            if (HIWORD(wParam) == BN_CLICKED) {
                bool checked = (SendMessageW(hChkDenoise_, BM_GETCHECK, 0, 0) == BST_CHECKED);
                EnableWindow(hSliderDenoise_, checked);
                pipeline_.set_live_denoise(checked, settings_.denoiseStrength);
                sync_settings_from_ui();
            }
            return 0;
        case IDC_LIST_RECS:
            if (HIWORD(wParam) == LBN_DBLCLK) {
                on_play_selected();
            }
            return 0;
        case IDC_BTN_PLAY:
            on_play_pause_clicked();
            return 0;
        case IDC_BTN_STOP_AUDIO:
            on_stop_playback();
            return 0;
        case IDC_BTN_FOLDER:
            on_open_folder();
            return 0;
        case IDC_BTN_DELETE:
            on_delete_selected();
            return 0;
        case IDC_BTN_REFRESH_DEV:
            refresh_devices();
            if (settings_.captureScope == L"apps") {
                refresh_capture_apps_list();
            }
            AccessibilityManager::instance().speak(L"Audio devices refreshed", hWnd_);
            return 0;
        default:
            break;
        }
        break;
    }

    case WM_CLOSE: {
        if (stopWorkerThread_.joinable()) {
            stopWorkerThread_.join();
        }
        if (pipeline_.is_recording() || pipeline_.is_paused()) {
            pipeline_.stop_recording();
        }
        DestroyWindow(hWnd);
        return 0;
    }

    case WM_APP_PIPELINE_STATE: {
        if (isShuttingDown_) return 0;
        std::deque<std::pair<EngineState, std::wstring>> events;
        {
            std::lock_guard<std::mutex> lock(stateEventsMutex_);
            events.swap(pendingStateEvents_);
        }
        for (const auto& ev : events) {
            if (ev.first == EngineState::Error) {
                set_status(L"ERROR", ev.second);
                MessageBoxW(hWnd_, ev.second.c_str(), L"HeroRecorder Error", MB_ICONERROR | MB_OK);
                PostMessageW(hWnd_, WM_APP_RECORDING_FINISHED, 1, 0);
            } else if (ev.first == EngineState::Stopping) {
                set_status(L"FINALIZING...", ev.second);
            }
        }
        return 0;
    }

    case WM_NOTIFY: {
        auto* nmhdr = reinterpret_cast<NMHDR*>(lParam);
        if (nmhdr && nmhdr->idFrom == IDC_LIST_CAPTURE_APPS_MAIN && !populatingCaptureApps_) {
            if (nmhdr->code == LVN_ITEMCHANGING) {
                auto* pnm = reinterpret_cast<NMLISTVIEW*>(lParam);
                if (pnm && (pnm->uChanged & LVIF_STATE)) {
                    int oldCheck = ((pnm->uOldState & LVIS_STATEIMAGEMASK) >> 12);
                    int newCheck = ((pnm->uNewState & LVIS_STATEIMAGEMASK) >> 12);
                    if (oldCheck != newCheck && (newCheck == 1 || newCheck == 2)) {
                        if (!is_process_loopback_runtime_supported()) {
                            return TRUE;
                        }
                        size_t checkedNow = 0;
                        for (const auto& r : captureAppRows_) {
                            if (r.checked) ++checkedNow;
                        }
                        if (oldCheck == 1 && newCheck == 2 && checkedNow >= kMaxPerAppClients) {
                            AccessibilityManager::instance().speak(
                                L"Six apps selected, the maximum.",
                                hWnd_);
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
                        pnm->iItem >= 0 && static_cast<size_t>(pnm->iItem) < captureAppRows_.size()) {
                        bool nowChecked = (newCheck == 2);
                        captureAppRows_[static_cast<size_t>(pnm->iItem)].checked = nowChecked;

                        settings_.captureApps.clear();
                        for (const auto& r : captureAppRows_) {
                            if (r.checked && settings_.captureApps.size() < kMaxPerAppClients) {
                                std::wstring entry = !r.exePath.empty() ? r.exePath : (!r.exeName.empty() ? r.exeName : (r.processId != 0 ? std::to_wstring(r.processId) : L""));
                                if (!entry.empty()) settings_.captureApps.push_back(std::move(entry));
                            }
                        }
                        settings_.save();

                        const std::wstring& label = captureAppRows_[static_cast<size_t>(pnm->iItem)].label;
                        if (nowChecked) {
                            AccessibilityManager::instance().speak(label + L", checked", hWnd_);
                        } else if (settings_.captureApps.empty()) {
                            AccessibilityManager::instance().speak(
                                label + L", not checked. None ticked, system audio.",
                                hWnd_);
                        } else {
                            AccessibilityManager::instance().speak(label + L", not checked", hWnd_);
                        }
                    }
                }
                return 0;
            }
        }
        break;
    }

    case WM_APP_RECORDING_FINISHED: {
        if (isShuttingDown_) return 0;
        isStopping_ = false;
        EnableWindow(hBtnRecord_, TRUE);
        set_button_label(hBtnRecord_, L"S&tart");
        int btnY = 458 + (isCaptureAppsExpanded_ ? 104 : 0);
        SetWindowPos(hBtnRecord_, nullptr, 190, btnY, 750, 44, SWP_NOZORDER);
        ShowWindow(hBtnPause_, SW_HIDE);

        EnableWindow(hComboMode_, TRUE);
        int modeIdx = (int)SendMessageW(hComboMode_, CB_GETCURSEL, 0, 0);
        bool hasMic = (modeIdx != 2);
        bool hasSys = (modeIdx != 1);
        EnableWindow(hComboMic_, hasMic);
        EnableWindow(hSliderMicVol_, hasMic);
        EnableWindow(hComboSys_, hasSys);
        EnableWindow(hSliderSysVol_, hasSys);
        if (hComboCapture_) EnableWindow(hComboCapture_, hasSys);
        if (hListCaptureApps_) EnableWindow(hListCaptureApps_, hasSys && is_process_loopback_runtime_supported());
        EnableWindow(hChkDenoise_, hasMic);
        EnableWindow(hSliderDenoise_, hasMic && (SendMessageW(hChkDenoise_, BM_GETCHECK, 0, 0) == BST_CHECKED));

        EnableWindow(hBtnPreview_, TRUE);
        SetWindowTextW(hLblTimer_, L"00:00:00");

        if (wParam != 1) {
            std::wstring finishedPath;
            {
                std::lock_guard<std::mutex> lock(lastFinishedPathMutex_);
                finishedPath = lastFinishedPath_;
            }
            std::wstring savedName = finishedPath.empty()
                ? L"recording"
                : fs::path(finishedPath).filename().wstring();
            if (!pendingDisconnectMessage_.empty()) {
                std::wstring msg = std::move(pendingDisconnectMessage_);
                pendingDisconnectMessage_.clear();
                set_status(L"SAVED", msg);
            } else {
                set_status(L"SAVED", L"Stopped, saved as " + savedName);
            }

            refresh_recordings_list();

            if (settings_.revealInFolderAfterSave) {
                on_open_folder();
            }

            if (settings_.autoOpenLibrary && !isLibraryOpen_) {
                on_library_clicked();
            } else if (settings_.promptOpenLibrary && !isLibraryOpen_) {
                int res = MessageBoxW(hWnd_, L"Recording saved. Open Library?", L"Saved", MB_ICONQUESTION | MB_YESNO);
                if (res == IDYES) {
                    on_library_clicked();
                }
            }
        } else {
            pendingDisconnectMessage_.clear();
        }

        if (isLibraryOpen_) {
            SetFocus(hListRecordings_);
        } else {
            SetFocus(hBtnRecord_);
        }
        InvalidateRect(hWnd_, nullptr, TRUE);
        return 0;
    }

    case WM_APP_PREVIEW_FINISHED: {
        if (isShuttingDown_) return 0;
        stop_preview();
        std::wstring finishedPath;
        {
            std::lock_guard<std::mutex> lock(lastFinishedPathMutex_);
            finishedPath = lastFinishedPath_;
        }
        std::error_code ec;
        if (!finishedPath.empty() && fs::exists(finishedPath, ec) && !ec && player_.open(finishedPath)) {
            player_.play();
            set_status(L"PLAYING PREVIEW", L"Playing test preview");
        } else {
            auto paths = settings_.resolve_recording_paths(L"preview_test", true);
            ec.clear();
            if (fs::exists(paths.mainPath, ec) && !ec && player_.open(paths.mainPath)) {
                player_.play();
                set_status(L"PLAYING PREVIEW", L"Playing test preview");
            }
        }
        return 0;
    }

    case WM_APP_DEVICE_CHANGED: {
        if (isShuttingDown_) return 0;
        refresh_devices();
        return 0;
    }

    case WM_APP_UPDATE_CHECK_DONE: {
        if (isShuttingDown_) return 0;
        UpdateCheckResult res;
        bool wasManual = false;
        {
            std::lock_guard<std::mutex> lock(updaterState_->mtx);
            res = updaterState_->lastUpdateResult;
            wasManual = updaterState_->lastUpdateWasManual;
        }
        if (!wasManual) {
            if ((res.status == UpdateCheckStatus::UpdateAvailable ||
                 res.status == UpdateCheckStatus::UpdateRequired) && res.shouldAnnounce) {
                pendingUpdate_ = res.manifest;
                pendingUpdateRequired_ = (res.status == UpdateCheckStatus::UpdateRequired);
                hasPendingUpdate_ = true;
                if (!autoUpdatePromptShown_) {
                    pendingAutoUpdatePrompt_ = true;
                    SetTimer(hWnd_, kUpdatePromptTimerId, 500, nullptr);
                }
            }
            // NoUpdate, skipped version, and SilentFailure are completely silent on automatic check.
        } else {
            if (res.status == UpdateCheckStatus::UpdateAvailable ||
                res.status == UpdateCheckStatus::UpdateRequired) {
                pendingUpdate_ = res.manifest;
                pendingUpdateRequired_ = (res.status == UpdateCheckStatus::UpdateRequired);
                hasPendingUpdate_ = true;
                show_update_prompt();
            } else if (res.status == UpdateCheckStatus::NoUpdate) {
                std::wstring msgText = L"Up to date, version " +
                                       std::wstring(kAppCurrentVersion) + L".";
                AccessibilityManager::instance().speak(msgText, hWnd_);
                MessageBoxW(hWnd_, msgText.c_str(), L"Check for Updates", MB_OK | MB_ICONINFORMATION);
            } else {
                std::wstring msgText = L"Unable to check for updates.";
                AccessibilityManager::instance().speak(msgText, hWnd_);
                MessageBoxW(hWnd_, msgText.c_str(), L"Check for Updates", MB_OK | MB_ICONINFORMATION);
            }
        }
        return 0;
    }

    case WM_APP_UPDATE_DOWNLOAD_PROGRESS: {
        if (!isShuttingDown_) {
            int pct = static_cast<int>(wParam);
            AccessibilityManager::instance().speak(
                std::to_wstring(pct) + L" percent", hWnd_);
        }
        return 0;
    }

    case WM_APP_UPDATE_DOWNLOAD_DONE: {
        if (isShuttingDown_) return 0;
        UpdateDownloadResult dlRes;
        bool wasInstaller = false;
        {
            std::lock_guard<std::mutex> lock(updaterState_->mtx);
            dlRes = updaterState_->lastDownloadResult;
            wasInstaller = updaterState_->lastDownloadWasInstaller;
        }
        AccessibilityManager::instance().speak(dlRes.message, hWnd_);
        if (dlRes.ok) {
            show_download_finished_prompt(dlRes, wasInstaller);
        } else {
            MessageBoxW(hWnd_, dlRes.message.c_str(), L"Update Download", MB_OK | MB_ICONWARNING);
        }
        return 0;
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
        if (hScroll == hSliderMicVol_) {
            int pos = read_slider_pos(hSliderMicVol_, 0, 200);
            settings_.micVolume = pos;
            pipeline_.set_live_volumes(settings_.micVolume, settings_.systemVolume, settings_.micBoostDb);
            std::wstring valStr = format_volume_label(pos);
            SetWindowTextW(hLblMicVol_, valStr.c_str());
            std::wstring accVal = format_acc_percent_value(pos);
            std::wstring speech = (pos > 100)
                ? (L"Mic volume " + std::to_wstring(pos) + L" percent boost")
                : (L"Mic volume " + std::to_wstring(pos) + L" percent");
            AccessibilityManager::instance().announce_slider_value(hSliderMicVol_, hLblMicVol_, accVal, speech, hWnd_);
            SendMessageW(hSliderMicVol_, TBM_SETPOS, TRUE, pos);
        } else if (hScroll == hSliderSysVol_) {
            int pos = read_slider_pos(hSliderSysVol_, 0, 200);
            settings_.systemVolume = pos;
            pipeline_.set_live_volumes(settings_.micVolume, settings_.systemVolume, settings_.micBoostDb);
            std::wstring valStr = format_volume_label(pos);
            SetWindowTextW(hLblSysVol_, valStr.c_str());
            std::wstring accVal = format_acc_percent_value(pos);
            std::wstring speech = (pos > 100)
                ? (L"System volume " + std::to_wstring(pos) + L" percent boost")
                : (L"System volume " + std::to_wstring(pos) + L" percent");
            AccessibilityManager::instance().announce_slider_value(hSliderSysVol_, hLblSysVol_, accVal, speech, hWnd_);
            SendMessageW(hSliderSysVol_, TBM_SETPOS, TRUE, pos);
        } else if (hScroll == hSliderDenoise_) {
            int pos = read_slider_pos(hSliderDenoise_, 0, 100);
            settings_.denoiseStrength = pos;
            pipeline_.set_live_denoise(settings_.enableDenoise, pos);
            std::wstring valStr = std::to_wstring(pos) + L"%";
            SetWindowTextW(hLblDenoise_, valStr.c_str());
            std::wstring accVal = format_acc_percent_value(pos);
            AccessibilityManager::instance().announce_slider_value(
                hSliderDenoise_, hLblDenoise_, accVal,
                L"Denoise strength " + std::to_wstring(pos) + L" percent", hWnd_);
            SendMessageW(hSliderDenoise_, TBM_SETPOS, TRUE, pos);
        } else if (hScroll == hSliderVol_) {
            int pos = read_slider_pos(hSliderVol_, 0, 100);
            on_volume_changed(pos);
            std::wstring accVal = format_acc_percent_value(pos);
            AccessibilityManager::instance().announce_slider_value(
                hSliderVol_, hLblVol_, accVal,
                L"Playback volume " + std::to_wstring(pos) + L" percent", hWnd_);
            SendMessageW(hSliderVol_, TBM_SETPOS, TRUE, pos);
        } else if (hScroll == hSliderSeek_) {
            int dur = player_.get_duration();
            int pos = read_slider_pos(hSliderSeek_, 0, dur > 0 ? dur : 100);
            on_seek_changed(pos);
        }
        return 0;
    }

    case WM_HOTKEY: {
        if (wParam == 101) {
            on_record_clicked();
        } else if (wParam == 102) {
            on_pause_clicked();
        } else if (wParam == 104) {
            on_toggle_mic_mute();
        } else if (wParam == 105) {
            on_adjust_mic_volume(-10);
        } else if (wParam == 106) {
            on_adjust_mic_volume(10);
        }
        return 0;
    }

    case WM_TIMER: {
        if (wParam == kTimerId) {
            on_timer_tick();
        } else if (wParam == kPreStartTimerId) {
            KillTimer(hWnd, kPreStartTimerId);
            start_recording_now();
        } else if (wParam == kPreResumeTimerId) {
            KillTimer(hWnd, kPreResumeTimerId);
            if (pipeline_.resume_recording()) {
                set_button_label(hBtnPause_, L"Pa&use");
                set_status(L"RECORDING", L"Recording resumed");
                InvalidateRect(hBtnPause_, nullptr, TRUE);
            }
        } else if (wParam == kPreviewTimerId) {
            previewSecondsLeft_--;
            if (previewSecondsLeft_ > 0) {
                wchar_t buf[16];
                swprintf_s(buf, L"%02d", previewSecondsLeft_);
                SetWindowTextW(hLblTimer_, buf);
            } else {
                KillTimer(hWnd, kPreviewTimerId);
                pipeline_.stop_recording();
            }
        } else if (wParam == kUpdatePromptTimerId) {
            maybe_show_pending_auto_update_prompt();
        }
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC hdcStatic = (HDC)wParam;
        HWND hwndStatic = (HWND)lParam;
        SetBkColor(hdcStatic, kColorBg);

        if (hwndStatic == hLblTimer_) {
            SetTextColor(hdcStatic, RGB(248, 250, 252));
            return (INT_PTR)hBrushBg_;
        }
        if (hwndStatic == hLblStatus_ || hwndStatic == hLblVuLevel_) {
            SetTextColor(hdcStatic, hwndStatic == hLblStatus_ ? kColorCyan : kColorMuted);
            return (INT_PTR)hBrushBg_;
        }
        if (hwndStatic == hLblMicVol_ || hwndStatic == hLblSysVol_ || hwndStatic == hLblDenoise_) {
            SetTextColor(hdcStatic, kColorText);
            return (INT_PTR)hBrushCard_;
        }
        if (hwndStatic == hChkDenoise_) {
            SetTextColor(hdcStatic, kColorText);
            return (INT_PTR)hBrushCard_;
        }
        if (hwndStatic == hLblLibraryHeader_ || hwndStatic == hLblVol_ || hwndStatic == hLblSeekTime_) {
            SetTextColor(hdcStatic, kColorText);
            return (INT_PTR)hBrushBg_;
        }

        SetTextColor(hdcStatic, kColorMuted);
        return (INT_PTR)hBrushBg_;
    }

    case WM_CTLCOLORBTN: {
        HDC hdcBtn = (HDC)wParam;
        SetBkColor(hdcBtn, kColorBg);
        return (INT_PTR)hBrushBg_;
    }

    case WM_DRAWITEM: {
        auto* lpDrawItem = reinterpret_cast<LPDRAWITEMSTRUCT>(lParam);
        if (!lpDrawItem) break;

        HDC hdc = lpDrawItem->hDC;
        RECT rc = lpDrawItem->rcItem;
        bool isPressed = (lpDrawItem->itemState & ODS_SELECTED);
        bool isDisabled = (lpDrawItem->itemState & ODS_DISABLED);
        bool hasFocus = (lpDrawItem->itemState & ODS_FOCUS);

        COLORREF bgCol = kColorBtnSlate;
        COLORREF borderCol = kColorBtnSlateBorder;
        COLORREF textCol = RGB(248, 250, 252);

        if (lpDrawItem->CtlID == IDC_BTN_PREVIEW) {
            bgCol = isPressed ? RGB(29, 78, 216) : kColorBtnBlue;
            borderCol = bgCol;
        } else if (lpDrawItem->CtlID == IDC_BTN_RECORD) {
            bgCol = isPressed ? RGB(185, 28, 28) : kColorBtnRed;
            borderCol = bgCol;
        } else if (lpDrawItem->CtlID == IDC_BTN_PAUSE) {
            bgCol = isPressed ? RGB(180, 83, 9) : kColorBtnAmber;
            borderCol = bgCol;
        } else if (lpDrawItem->CtlID == IDC_BTN_DELETE) {
            bgCol = isPressed ? RGB(185, 28, 28) : RGB(220, 38, 38);
            borderCol = bgCol;
        } else if (lpDrawItem->CtlID == IDC_BTN_PLAY) {
            bgCol = isPressed ? RGB(29, 78, 216) : kColorBtnBlue;
            borderCol = bgCol;
        }

        if (isDisabled) {
            bgCol = RGB(51, 65, 85);
            borderCol = RGB(71, 85, 105);
            textCol = RGB(148, 163, 184);
        }

        HBRUSH btnBrush = CreateSolidBrush(bgCol);
        HPEN btnPen = CreatePen(PS_SOLID, 1, borderCol);
        HGDIOBJ oldBrush = SelectObject(hdc, btnBrush);
        HGDIOBJ oldPen = SelectObject(hdc, btnPen);

        RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 8, 8);

        SelectObject(hdc, oldBrush);
        SelectObject(hdc, oldPen);
        DeleteObject(btnBrush);
        DeleteObject(btnPen);

        if (hasFocus && !isDisabled) {
            HPEN focusPen = CreatePen(PS_DOT, 1, kColorCyan);
            HGDIOBJ prevPen = SelectObject(hdc, focusPen);
            HGDIOBJ prevBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
            RoundRect(hdc, rc.left + 2, rc.top + 2, rc.right - 2, rc.bottom - 2, 6, 6);
            SelectObject(hdc, prevBrush);
            SelectObject(hdc, prevPen);
            DeleteObject(focusPen);
        }

        wchar_t text[128];
        GetWindowTextW(lpDrawItem->hwndItem, text, 128);

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, textCol);
        HGDIOBJ oldFont = SelectObject(hdc, hFontStatus_);
        DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, oldFont);

        return TRUE;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);

        RECT rc;
        GetClientRect(hWnd, &rc);
        HDC memDC = CreateCompatibleDC(hdc);
        HBITMAP memBitmap = CreateCompatibleBitmap(hdc, rc.right - rc.left, rc.bottom - rc.top);
        HBITMAP oldBitmap = (HBITMAP)SelectObject(memDC, memBitmap);

        FillRect(memDC, &rc, hBrushBg_);

        int mainW = isLibraryOpen_ ? 940 : (rc.right - 40);

        // Top Status String
        SetTextColor(memDC, kColorCyan);
        SetBkMode(memDC, TRANSPARENT);
        SelectObject(memDC, hFontStatus_);
        TextOutW(memDC, 20, 8, currentStatusText_.c_str(), static_cast<int>(currentStatusText_.length()));

        // 1. Top Gradient Banner (#1e40af -> #0891b2)
        TRIVERTEX vertex[2];
        vertex[0].x = 20;
        vertex[0].y = 28;
        vertex[0].Red = 0x1e00;
        vertex[0].Green = 0x4000;
        vertex[0].Blue = 0xaf00;
        vertex[0].Alpha = 0x0000;

        vertex[1].x = 20 + mainW;
        vertex[1].y = 104;
        vertex[1].Red = 0x0800;
        vertex[1].Green = 0x9100;
        vertex[1].Blue = 0xb200;
        vertex[1].Alpha = 0x0000;

        GRADIENT_RECT gRect{0, 1};
        GradientFill(memDC, vertex, 2, &gRect, 1, GRADIENT_FILL_RECT_H);

        // Banner Text
        SetTextColor(memDC, RGB(255, 255, 255));
        SelectObject(memDC, hFontHeader_);
        TextOutW(memDC, 36, 36, L"HeroRecorder", 12);

        SetTextColor(memDC, RGB(200, 230, 255));
        SelectObject(memDC, hFontSubtitle_);
        TextOutW(memDC, 36, 70, L"Simple, powerful, and clean recording.", 38);

        // 2. GroupBox Card: Audio Sources and Levels
        int cardBottom = 308 + (isCaptureAppsExpanded_ ? 104 : 0);
        RECT cardRc{20, 114, 20 + mainW, cardBottom};
        HGDIOBJ oBrush = SelectObject(memDC, hBrushCard_);
        HGDIOBJ oPen = SelectObject(memDC, hPenBorder_);
        RoundRect(memDC, cardRc.left, cardRc.top, cardRc.right, cardRc.bottom, 10, 10);
        SelectObject(memDC, oBrush);
        SelectObject(memDC, oPen);

        // GroupBox Title Text
        SetTextColor(memDC, kColorMuted);
        SelectObject(memDC, hFontStatus_);
        TextOutW(memDC, 34, 118, L"Audio Sources and Levels", 24);

        BitBlt(hdc, 0, 0, rc.right - rc.left, rc.bottom - rc.top, memDC, 0, 0, SRCCOPY);

        SelectObject(memDC, oldBitmap);
        DeleteObject(memBitmap);
        DeleteDC(memDC);

        EndPaint(hWnd, &ps);
        return 0;
    }

    case WM_QUERYENDSESSION: {
        isCountingDown_ = false;
        isPreviewing_.store(false, std::memory_order_release);
        KillTimer(hWnd, kPreStartTimerId);
        KillTimer(hWnd, kPreResumeTimerId);
        KillTimer(hWnd, kPreviewTimerId);
        bool stopWorkerDetached = false;
        if (stopWorkerThread_.joinable()) {
            auto comp = stopWorkerCompletion_;
            bool finished = false;
            if (comp) {
                std::unique_lock<std::mutex> lock(comp->mtx);
                finished = comp->cv.wait_for(lock, std::chrono::milliseconds(3000), [&comp]() {
                    return comp->done;
                });
            }
            if (finished) {
                stopWorkerThread_.join();
            } else {
                stopWorkerThread_.detach();
                stopWorkerDetached = true;
            }
        }
        if (!stopWorkerDetached) {
            pipeline_.finalize_sync_with_timeout(std::chrono::milliseconds(3000));
        }
        sync_settings_from_ui();
        return TRUE;
    }

    case WM_ENDSESSION: {
        if (wParam != FALSE) {
            shutdown_subsystems();
        }
        return 0;
    }

    case WM_DESTROY:
        shutdown_subsystems();
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

void AppWindow::on_toggle_mic_mute() {
    if (!isMicMuted_) {
        preMuteMicVolume_ = settings_.micVolume > 0 ? settings_.micVolume : 100;
        settings_.micVolume = 0;
        isMicMuted_ = true;
        if (settings_.playBeeps) SoundManager::play_beep(500, 80);
    } else {
        settings_.micVolume = preMuteMicVolume_;
        isMicMuted_ = false;
        if (settings_.playBeeps) SoundManager::play_beep(850, 80);
    }
    pipeline_.set_live_volumes(settings_.micVolume, settings_.systemVolume, settings_.micBoostDb);
    std::wstring valStr = format_volume_label(settings_.micVolume);
    SetWindowTextW(hLblMicVol_, valStr.c_str());
    std::wstring accVal = format_acc_percent_value(settings_.micVolume);
    AccessibilityManager::instance().set_accessible_value(hSliderMicVol_, accVal);
    {
        AccessibilityManager::ScopedSliderGuard guard;
        SendMessageW(hSliderMicVol_, TBM_SETPOS, TRUE, settings_.micVolume);
    }
    settings_.save();

    if (GetFocus() != hSliderMicVol_) {
        std::wstring speech = isMicMuted_
            ? L"Microphone muted"
            : (L"Microphone unmuted, " + std::to_wstring(settings_.micVolume) + L" percent");
        AccessibilityManager::instance().speak(speech, hWnd_);
    }
}

void AppWindow::on_adjust_mic_volume(int delta) {
    int newVol = std::clamp(settings_.micVolume + delta, 0, 200);
    settings_.micVolume = newVol;
    if (newVol > 0) isMicMuted_ = false;
    if (settings_.playBeeps) {
        SoundManager::play_beep(delta > 0 ? 950 : 650, 50);
    }
    pipeline_.set_live_volumes(settings_.micVolume, settings_.systemVolume, settings_.micBoostDb);
    std::wstring valStr = format_volume_label(newVol);
    SetWindowTextW(hLblMicVol_, valStr.c_str());
    std::wstring accVal = format_acc_percent_value(newVol);
    std::wstring speech = (newVol > 100)
        ? (L"Mic volume " + std::to_wstring(newVol) + L" percent boost")
        : (L"Mic volume " + std::to_wstring(newVol) + L" percent");
    AccessibilityManager::instance().announce_slider_value(hSliderMicVol_, hLblMicVol_, accVal, speech, hWnd_);
    {
        AccessibilityManager::ScopedSliderGuard guard;
        SendMessageW(hSliderMicVol_, TBM_SETPOS, TRUE, newVol);
    }
    settings_.save();
}

namespace {

struct ModalChoiceState {
    bool running{true};
    int choice{IDCANCEL};
};

LRESULT CALLBACK ModalChoiceSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                         UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    auto* st = reinterpret_cast<ModalChoiceState*>(dwRefData);
    if (st) {
        if (uMsg == WM_CLOSE) {
            st->choice = IDCANCEL;
            st->running = false;
            PostMessageW(hWnd, WM_NULL, 0, 0);
            return 0;
        }
        if (uMsg == WM_COMMAND && HIWORD(wParam) == BN_CLICKED) {
            st->choice = LOWORD(wParam);
            st->running = false;
            PostMessageW(hWnd, WM_NULL, 0, 0);
            return 0;
        }
    }
    if (uMsg == WM_NCDESTROY) {
        RemoveWindowSubclass(hWnd, ModalChoiceSubclassProc, uIdSubclass);
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

std::wstring get_user_downloads_folder(const std::wstring& fallbackDir) {
    PWSTR knownPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &knownPath)) && knownPath) {
        std::wstring result(knownPath);
        CoTaskMemFree(knownPath);
        if (!result.empty()) return result;
    }
    return fallbackDir;
}

} // namespace

void AppWindow::show_shortcuts_help_dialog() {
    HWND hPrevFocus = GetFocus();
    ModalChoiceState state;
    HWND hHelpDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"#32770", L"HeroRecorder 3.0.0 - Keyboard Shortcuts",
                                    WS_POPUP | WS_VISIBLE | WS_CAPTION | WS_SYSMENU,
                                    CW_USEDEFAULT, CW_USEDEFAULT, 560, 440,
                                    hWnd_, nullptr, hInstance_, nullptr);
    if (!hHelpDlg) return;

    SetWindowSubclass(hHelpDlg, ModalChoiceSubclassProc, 1, reinterpret_cast<DWORD_PTR>(&state));

    const wchar_t* helpText =
        L"HeroRecorder 3.0.0 - Keyboard Shortcuts\r\n\r\n"
        L"Global Hotkeys (work even when minimized):\r\n"
        L"  Ctrl + .          Start / Stop recording\r\n"
        L"  Ctrl + /          Pause / Resume recording\r\n"
        L"  Ctrl + Shift + M  Mute / Unmute microphone\r\n"
        L"  Ctrl + Shift + Up/Down  Adjust mic volume (+/-10%)\r\n\r\n"
        L"Main Window Shortcuts & Mnemonics:\r\n"
        L"  F1                Open this Keyboard Shortcuts help\r\n"
        L"  Ctrl + L          Toggle Recordings Library\r\n"
        L"  Ctrl + ,          Open Preferences\r\n"
        L"  Alt+F / Alt+H     File / Help menus\r\n"
        L"  Alt+M / Alt+I / Alt+S  Mode / Mic / System combo\r\n"
        L"  Alt+V / Alt+Y     Mic / System volume slider\r\n"
        L"  Alt+R             Refresh Devices\r\n"
        L"  Alt+D / Alt+G     AI Denoise / Strength slider\r\n"
        L"  Alt+P / Alt+T / Alt+U  Preview / Start-Stop / Pause\r\n\r\n"
        L"Library Panel Shortcuts:\r\n"
        L"  Alt+O             Recordings list\r\n"
        L"  Enter / Space     Play or Pause selected\r\n"
        L"  Left / Right      Seek -5s / +5s\r\n"
        L"  Alt+A / Alt+B     Play-Pause / Stop Playback\r\n"
        L"  Alt+K / Alt+E     Seekbar / Playback volume\r\n"
        L"  Delete / Ctrl+C   Delete / Copy file to clipboard\r\n"
        L"  Escape            Close Library panel";

    HWND hEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", helpText,
                                 WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | WS_TABSTOP,
                                 16, 16, 512, 330, hHelpDlg, nullptr, hInstance_, nullptr);
    SendMessageW(hEdit, WM_SETFONT, (WPARAM)hFontMain_, TRUE);
    AccessibilityManager::instance().set_accessible_name(hEdit, L"Keyboard shortcuts list");

    HWND hBtnClose = CreateWindowExW(0, L"BUTTON", L"&Close",
                                     WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP,
                                     225, 358, 95, 30, hHelpDlg, (HMENU)IDCANCEL, hInstance_, nullptr);
    SendMessageW(hBtnClose, WM_SETFONT, (WPARAM)hFontMain_, TRUE);
    AccessibilityManager::instance().set_accessible_name(hBtnClose, L"Close");

    EnableWindow(hWnd_, FALSE);
    SetFocus(hEdit);

    MSG msg{};
    while (state.running) {
        BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
        if (gm == 0) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        if (gm < 0) break;
        if (msg.message == WM_KEYDOWN && (msg.wParam == VK_ESCAPE || msg.wParam == VK_RETURN)) {
            state.running = false;
            break;
        }
        if (!IsDialogMessageW(hHelpDlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    EnableWindow(hWnd_, TRUE);
    DestroyWindow(hHelpDlg);
    if (hPrevFocus && IsWindow(hPrevFocus) && IsWindowVisible(hPrevFocus) && IsWindowEnabled(hPrevFocus)) {
        SetFocus(hPrevFocus);
    } else {
        SetFocus(hBtnRecord_);
    }
}

void AppWindow::start_update_check(bool isManual) {
    if (isShuttingDown_) return;
    if (!isManual) {
        if (autoUpdateChecked_) return;
        autoUpdateChecked_ = true;
    }
    if (pipeline_.state() != EngineState::Idle || isPreviewing_.load(std::memory_order_acquire) || isCountingDown_) {
        if (isManual) {
            AccessibilityManager::instance().speak(L"Recording in progress.", hWnd_);
        }
        return;
    }
    {
        std::lock_guard<std::mutex> lock(updaterState_->mtx);
        if (updaterState_->updateCheckRunning) {
            if (isManual) {
                AccessibilityManager::instance().speak(L"Update check already in progress.", hWnd_);
            }
            return;
        }
        updaterState_->updateCheckRunning = true;
    }

    if (isManual) {
        AccessibilityManager::instance().speak(L"Checking for updates.", hWnd_);
    }

    std::wstring url = settings_.updateManifestUrl;
    std::wstring skipped = settings_.updateSkippedVersion;
    auto shared = updaterState_;

    std::thread([shared, url, skipped, isManual]() {
        UpdateCheckResult res = check_for_updates(url, kAppCurrentVersion, skipped, isManual);
        HWND targetHwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(shared->mtx);
            shared->updateCheckRunning = false;
            if (shared->alive) {
                shared->lastUpdateResult = std::move(res);
                shared->lastUpdateWasManual = isManual;
                targetHwnd = shared->hwnd;
            }
        }
        if (targetHwnd && IsWindow(targetHwnd)) {
            PostMessageW(targetHwnd, WM_APP_UPDATE_CHECK_DONE, 0, 0);
        }
    }).detach();
}

void AppWindow::maybe_show_pending_auto_update_prompt() {
    if (isShuttingDown_ || !pendingAutoUpdatePrompt_ || autoUpdatePromptShown_ || !hasPendingUpdate_) {
        if (hWnd_) KillTimer(hWnd_, kUpdatePromptTimerId);
        return;
    }
    if (pipeline_.state() != EngineState::Idle || isPreviewing_ || isCountingDown_ ||
        !IsWindowEnabled(hWnd_) || !IsWindowVisible(hWnd_)) {
        // Busy (recording, preview, countdown, or another modal dialog open): keep waiting until idle.
        return;
    }
    KillTimer(hWnd_, kUpdatePromptTimerId);
    pendingAutoUpdatePrompt_ = false;
    autoUpdatePromptShown_ = true;
    show_update_prompt();
}

void AppWindow::show_update_prompt() {
    if (!hasPendingUpdate_ || pipeline_.state() != EngineState::Idle || isPreviewing_ || isCountingDown_) return;
    pendingAutoUpdatePrompt_ = false;
    autoUpdatePromptShown_ = true;
    if (hWnd_) KillTimer(hWnd_, kUpdatePromptTimerId);

    constexpr int IDC_UPD_INSTALLER = 4101;
    constexpr int IDC_UPD_PORTABLE  = 4102;
    constexpr int IDC_UPD_SKIP      = 4103;

    HWND hPrevFocus = GetFocus();
    ModalChoiceState state;

    HWND hDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"#32770", L"HeroRecorder Update",
                                WS_POPUP | WS_VISIBLE | WS_CAPTION | WS_SYSMENU,
                                CW_USEDEFAULT, CW_USEDEFAULT, 520, 220,
                                hWnd_, nullptr, hInstance_, nullptr);
    if (!hDlg) return;

    SetWindowSubclass(hDlg, ModalChoiceSubclassProc, 1, reinterpret_cast<DWORD_PTR>(&state));

    std::wstring bodyText;
    if (pendingUpdateRequired_) {
        bodyText = L"Update required, version " + pendingUpdate_.version + L".";
    } else {
        bodyText = L"Update available, version " + pendingUpdate_.version + L".";
    }
    if (!pendingUpdate_.notesUrl.empty()) {
        bodyText += L"\r\n" + pendingUpdate_.notesUrl;
    }

    HWND hLbl = CreateWindowExW(0, L"STATIC", bodyText.c_str(),
                                WS_CHILD | WS_VISIBLE,
                                20, 18, 470, 96, hDlg, nullptr, hInstance_, nullptr);
    SendMessageW(hLbl, WM_SETFONT, (WPARAM)hFontMain_, TRUE);

    HWND hBtnInst = CreateWindowExW(0, L"BUTTON", L"Download &installer",
                                    WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP,
                                    20, 130, 145, 34, hDlg, (HMENU)IDC_UPD_INSTALLER, hInstance_, nullptr);
    HWND hBtnPort = CreateWindowExW(0, L"BUTTON", L"Download &portable",
                                    WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                    173, 130, 145, 34, hDlg, (HMENU)IDC_UPD_PORTABLE, hInstance_, nullptr);
    HWND hBtnSkip = CreateWindowExW(0, L"BUTTON", L"&Skip this version",
                                    WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                    326, 130, 125, 34, hDlg, (HMENU)IDC_UPD_SKIP, hInstance_, nullptr);
    HWND hBtnLater = CreateWindowExW(0, L"BUTTON", L"&Later",
                                     WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                     457, 130, 48, 34, hDlg, (HMENU)IDCANCEL, hInstance_, nullptr);

    SendMessageW(hBtnInst, WM_SETFONT, (WPARAM)hFontMain_, TRUE);
    SendMessageW(hBtnPort, WM_SETFONT, (WPARAM)hFontMain_, TRUE);
    SendMessageW(hBtnSkip, WM_SETFONT, (WPARAM)hFontMain_, TRUE);
    SendMessageW(hBtnLater, WM_SETFONT, (WPARAM)hFontMain_, TRUE);

    AccessibilityManager::instance().set_accessible_name(hBtnInst, L"Download installer");
    AccessibilityManager::instance().set_accessible_name(hBtnPort, L"Download portable");
    AccessibilityManager::instance().set_accessible_name(hBtnSkip, L"Skip this version");
    AccessibilityManager::instance().set_accessible_name(hBtnLater, L"Later");

    if (pendingUpdate_.installer.url.empty()) EnableWindow(hBtnInst, FALSE);
    if (pendingUpdate_.portable.url.empty()) EnableWindow(hBtnPort, FALSE);

    EnableWindow(hWnd_, FALSE);
    if (IsWindowEnabled(hBtnInst)) SetFocus(hBtnInst);
    else if (IsWindowEnabled(hBtnPort)) SetFocus(hBtnPort);
    else SetFocus(hBtnLater);

    std::wstring openSpeech = pendingUpdateRequired_
        ? (L"Update required, version " + pendingUpdate_.version + L".")
        : (L"Update available, version " + pendingUpdate_.version + L".");
    AccessibilityManager::instance().speak(openSpeech, hDlg);

    MSG msg{};
    while (state.running) {
        BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
        if (gm == 0) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        if (gm < 0) break;
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            state.choice = IDCANCEL;
            state.running = false;
            break;
        }
        if (!IsDialogMessageW(hDlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    EnableWindow(hWnd_, TRUE);
    DestroyWindow(hDlg);
    if (hPrevFocus && IsWindow(hPrevFocus) && IsWindowVisible(hPrevFocus) && IsWindowEnabled(hPrevFocus)) {
        SetFocus(hPrevFocus);
    } else {
        SetFocus(hBtnRecord_);
    }

    if (state.choice == IDC_UPD_INSTALLER) {
        start_update_download(pendingUpdate_.installer, true);
    } else if (state.choice == IDC_UPD_PORTABLE) {
        start_update_download(pendingUpdate_.portable, false);
    } else if (state.choice == IDC_UPD_SKIP) {
        settings_.updateSkippedVersion = pendingUpdate_.version;
        settings_.save();
        hasPendingUpdate_ = false;
        AccessibilityManager::instance().speak(
            L"Skipped version " + pendingUpdate_.version + L".", hWnd_);
    }
}

void AppWindow::start_update_download(const UpdateAsset& asset, bool isInstaller) {
    if (isShuttingDown_) return;
    {
        std::lock_guard<std::mutex> lock(updaterState_->mtx);
        if (updaterState_->updateDownloadRunning) {
            AccessibilityManager::instance().speak(L"A download is already in progress.", hWnd_);
            return;
        }
        updaterState_->updateDownloadRunning = true;
    }

    std::wstring fallbackDir = settings_.savePath.empty()
        ? AppSettings::get_default_save_path()
        : settings_.savePath;
    std::wstring destFolder = get_user_downloads_folder(fallbackDir);
    AccessibilityManager::instance().speak(L"Starting download.", hWnd_);

    auto shared = updaterState_;

    std::thread([shared, asset, isInstaller, destFolder]() {
        UpdateDownloadResult dlRes = download_update_asset(
            asset, destFolder,
            [shared](int pct) {
                HWND targetHwnd = nullptr;
                {
                    std::lock_guard<std::mutex> lock(shared->mtx);
                    if (shared->alive) targetHwnd = shared->hwnd;
                }
                if (targetHwnd && IsWindow(targetHwnd)) {
                    PostMessageW(targetHwnd, WM_APP_UPDATE_DOWNLOAD_PROGRESS, static_cast<WPARAM>(pct), 0);
                }
            });

        HWND targetHwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(shared->mtx);
            shared->updateDownloadRunning = false;
            if (shared->alive) {
                shared->lastDownloadResult = std::move(dlRes);
                shared->lastDownloadWasInstaller = isInstaller;
                targetHwnd = shared->hwnd;
            }
        }
        if (targetHwnd && IsWindow(targetHwnd)) {
            PostMessageW(targetHwnd, WM_APP_UPDATE_DOWNLOAD_DONE, 0, 0);
        }
    }).detach();
}

void AppWindow::show_download_finished_prompt(const UpdateDownloadResult& res, bool isInstaller) {
    constexpr int IDC_DL_OPEN_FOLDER = 4201;
    constexpr int IDC_DL_RUN_INST    = 4202;

    HWND hPrevFocus = GetFocus();
    ModalChoiceState state;

    HWND hDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"#32770", L"Update Downloaded",
                                WS_POPUP | WS_VISIBLE | WS_CAPTION | WS_SYSMENU,
                                CW_USEDEFAULT, CW_USEDEFAULT, 520, 210,
                                hWnd_, nullptr, hInstance_, nullptr);
    if (!hDlg) return;

    SetWindowSubclass(hDlg, ModalChoiceSubclassProc, 1, reinterpret_cast<DWORD_PTR>(&state));

    std::wstring bodyText = res.message + L"\r\nSaved to: " + res.savedPath;
    HWND hLbl = CreateWindowExW(0, L"STATIC", bodyText.c_str(),
                                WS_CHILD | WS_VISIBLE,
                                20, 18, 470, 88, hDlg, nullptr, hInstance_, nullptr);
    SendMessageW(hLbl, WM_SETFONT, (WPARAM)hFontMain_, TRUE);

    HWND hBtnFolder = CreateWindowExW(0, L"BUTTON", L"&Open folder",
                                      WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP,
                                      20, 120, 140, 34, hDlg, (HMENU)IDC_DL_OPEN_FOLDER, hInstance_, nullptr);
    SendMessageW(hBtnFolder, WM_SETFONT, (WPARAM)hFontMain_, TRUE);
    AccessibilityManager::instance().set_accessible_name(hBtnFolder, L"Open folder");

    HWND hBtnRun = nullptr;
    if (isInstaller) {
        hBtnRun = CreateWindowExW(0, L"BUTTON", L"&Run installer",
                                  WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                  172, 120, 140, 34, hDlg, (HMENU)IDC_DL_RUN_INST, hInstance_, nullptr);
        SendMessageW(hBtnRun, WM_SETFONT, (WPARAM)hFontMain_, TRUE);
        AccessibilityManager::instance().set_accessible_name(hBtnRun, L"Run installer");
    }

    HWND hBtnClose = CreateWindowExW(0, L"BUTTON", L"&Close",
                                     WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                     390, 120, 100, 34, hDlg, (HMENU)IDCANCEL, hInstance_, nullptr);
    SendMessageW(hBtnClose, WM_SETFONT, (WPARAM)hFontMain_, TRUE);
    AccessibilityManager::instance().set_accessible_name(hBtnClose, L"Close");

    EnableWindow(hWnd_, FALSE);
    SetFocus(hBtnFolder);

    MSG msg{};
    while (state.running) {
        BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
        if (gm == 0) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        if (gm < 0) break;
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            state.choice = IDCANCEL;
            state.running = false;
            break;
        }
        if (!IsDialogMessageW(hDlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    EnableWindow(hWnd_, TRUE);
    DestroyWindow(hDlg);
    if (hPrevFocus && IsWindow(hPrevFocus) && IsWindowVisible(hPrevFocus) && IsWindowEnabled(hPrevFocus)) {
        SetFocus(hPrevFocus);
    } else {
        SetFocus(hBtnRecord_);
    }

    if (state.choice == IDC_DL_OPEN_FOLDER && !res.savedPath.empty()) {
        std::wstring arg = L"/select,\"" + res.savedPath + L"\"";
        ShellExecuteW(hWnd_, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
    } else if (state.choice == IDC_DL_RUN_INST && isInstaller && !res.savedPath.empty()) {
        ShellExecuteW(hWnd_, L"open", res.savedPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

} // namespace herorecorder
