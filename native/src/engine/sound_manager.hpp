#pragma once

#include <windows.h>
#include <oleacc.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <thread>
#include <iostream>
#include <cmath>
#include <algorithm>
#include <chrono>
#include <cwctype>
#include "audio_types.hpp"

namespace herorecorder {

inline std::wstring format_duration_ms(int ms) {
    int totalSec = (ms > 0) ? (ms / 1000) : 0;
    int hrs = totalSec / 3600;
    int mins = (totalSec % 3600) / 60;
    int secs = totalSec % 60;
    wchar_t buf[64];
    if (hrs > 0) {
        swprintf_s(buf, L"%02d:%02d:%02d", hrs, mins, secs);
    } else {
        swprintf_s(buf, L"%02d:%02d", mins, secs);
    }
    return std::wstring(buf);
}

inline std::wstring format_acc_percent_value(int value) {
    return std::to_wstring(value) + (value > 100 ? L" percent boost" : L" percent");
}

inline std::wstring format_acc_db_value(int db) {
    return std::to_wstring(db) + L" dB";
}

inline std::wstring format_acc_seconds_value(int seconds) {
    return std::to_wstring(seconds) + (seconds == 1 ? L" second" : L" seconds");
}

inline std::wstring format_acc_speed_value(const std::wstring& speedStr) {
    return speedStr.empty() ? L"1.0x" : speedStr;
}

inline std::wstring format_acc_seek_value(int curMs, int totalMs) {
    return format_duration_ms(curMs) + L" of " + format_duration_ms(totalMs);
}

inline std::wstring strip_mnemonic(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'&') {
            if (i + 1 < text.size() && text[i + 1] == L'&') {
                out.push_back(L'&');
                ++i;
            }
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

inline wchar_t extract_mnemonic_char(const std::wstring& text) {
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'&') {
            if (i + 1 < text.size()) {
                if (text[i + 1] == L'&') {
                    ++i;
                    continue;
                }
                return static_cast<wchar_t>(std::towupper(text[i + 1]));
            }
        }
    }
    return 0;
}

inline bool has_duplicate_mnemonics(const std::vector<std::wstring>& labels) {
    std::vector<wchar_t> seen;
    for (const auto& lbl : labels) {
        wchar_t ch = extract_mnemonic_char(lbl);
        if (ch == 0) continue;
        if (std::find(seen.begin(), seen.end(), ch) != seen.end()) {
            return true;
        }
        seen.push_back(ch);
    }
    return false;
}

inline int peak_to_percent(float peak) {
    float clamped = std::clamp(peak, 0.0f, 1.0f);
    return static_cast<int>(std::lround(clamped * 100.0f));
}

inline float peak_to_db(float peak) {
    return (peak <= 1e-5f) ? -100.0f : (20.0f * std::log10(peak));
}

inline std::wstring format_single_level_speech(const std::wstring& prefix, float peak) {
    int pct = peak_to_percent(peak);
    float db = peak_to_db(peak);
    std::wstring dbStr = (db <= -90.0f) ? L"minus infinity dB"
                                        : (std::to_wstring(static_cast<int>(std::lround(db))) + L" dB");
    return prefix + L" " + std::to_wstring(pct) + L" percent, " + dbStr;
}

inline std::wstring format_level_speech(float micPeak, float sysPeak, RecordMode mode, bool isIdle = false) {
    if (isIdle) {
        return L"Input level idle, 0 percent";
    }
    if (mode == RecordMode::MicOnly) {
        return format_single_level_speech(L"Mic level", micPeak);
    }
    if (mode == RecordMode::SystemOnly) {
        return format_single_level_speech(L"System level", sysPeak);
    }
    return format_single_level_speech(L"Mic level", micPeak) + L"; " +
           format_single_level_speech(L"System level", sysPeak);
}

class SoundManager {
public:
    static void play_beep(DWORD freq, DWORD duration) {
        std::thread([freq, duration]() {
            Beep(freq, duration);
        }).detach();
    }

    static void play_start() {
        play_beep(1000, 150);
    }

    static void play_stop() {
        play_beep(400, 200);
    }

    static void play_pause() {
        std::thread([]() {
            Beep(600, 100);
            Sleep(50);
            Beep(600, 100);
        }).detach();
    }

    static void play_resume() {
        play_beep(800, 150);
    }

    static void play_countdown(int count) {
        if (count > 0) {
            play_beep(750, 100);
        } else {
            play_beep(1200, 250);
        }
    }
};

class SpeechDeduper {
public:
    static constexpr int kDefaultWindowMs = 1500;

    explicit SpeechDeduper(int windowMs = kDefaultWindowMs)
        : windowMs_(windowMs > 0 ? windowMs : kDefaultWindowMs) {}

    bool is_duplicate(const std::wstring& text, std::chrono::steady_clock::time_point now) const {
        if (text.empty()) return true;
        if (!hasLast_ || text != lastText_) return false;
        auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTime_).count();
        return elapsedMs >= 0 && elapsedMs < windowMs_;
    }

    bool should_speak(const std::wstring& text, std::chrono::steady_clock::time_point now) {
        if (text.empty()) return false;
        if (is_duplicate(text, now)) {
            return false;
        }
        lastText_ = text;
        lastTime_ = now;
        hasLast_ = true;
        return true;
    }

    void reset() {
        lastText_.clear();
        lastTime_ = {};
        hasLast_ = false;
    }

    int window_ms() const { return windowMs_; }

private:
    int windowMs_{kDefaultWindowMs};
    std::wstring lastText_;
    std::chrono::steady_clock::time_point lastTime_{};
    bool hasLast_{false};
};

class AccessibilityManager {
public:
    class ScopedSliderGuard {
    public:
        ScopedSliderGuard() { AccessibilityManager::instance().begin_programmatic_slider_update(); }
        ~ScopedSliderGuard() { AccessibilityManager::instance().end_programmatic_slider_update(); }
        ScopedSliderGuard(const ScopedSliderGuard&) = delete;
        ScopedSliderGuard& operator=(const ScopedSliderGuard&) = delete;
    };

    static AccessibilityManager& instance() {
        static AccessibilityManager inst;
        return inst;
    }

    void begin_programmatic_slider_update() { ++programmaticSliderDepth_; }
    void end_programmatic_slider_update() {
        if (programmaticSliderDepth_ > 0) --programmaticSliderDepth_;
    }
    bool is_programmatic_slider_update() const { return programmaticSliderDepth_ > 0; }

    void initialize() {
        if (initialized_) return;

        // Try loading NVDA controller client if available
        hNvdaDll_ = LoadLibraryW(L"nvdaControllerClient64.dll");
        if (!hNvdaDll_) {
            hNvdaDll_ = LoadLibraryW(L"nvdaControllerClient32.dll");
        }

        if (hNvdaDll_) {
            nvdaSpeakText_ = reinterpret_cast<NvdaSpeakTextFn>(GetProcAddress(hNvdaDll_, "nvdaController_speakText"));
            nvdaTestRunning_ = reinterpret_cast<NvdaTestRunningFn>(GetProcAddress(hNvdaDll_, "nvdaController_testIfRunning"));
        }

        // Dynamically load UIAutomationCore.dll for Narrator & JAWS text notifications
        hUiaDll_ = LoadLibraryW(L"UIAutomationCore.dll");
        if (hUiaDll_) {
            uiaHostProviderFromHwnd_ = reinterpret_cast<UiaHostProviderFromHwndFn>(
                GetProcAddress(hUiaDll_, "UiaHostProviderFromHwnd"));
            uiaRaiseNotificationEvent_ = reinterpret_cast<UiaRaiseNotificationEventFn>(
                GetProcAddress(hUiaDll_, "UiaRaiseNotificationEvent"));
        }

        CoCreateInstance(kClsidAccPropServices, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(accPropServices_.GetAddressOf()));

        initialized_ = true;
    }

    void shutdown() {
        if (throttleTimerId_ != 0) {
            KillTimer(nullptr, throttleTimerId_);
            throttleTimerId_ = 0;
        }
        pendingThrottledText_.clear();
        pendingThrottledHwnd_ = nullptr;
        deduper_.reset();
        programmaticSliderDepth_ = 0;
        accPropServices_.Reset();
        if (hUiaDll_) {
            FreeLibrary(hUiaDll_);
            hUiaDll_ = nullptr;
        }
        uiaHostProviderFromHwnd_ = nullptr;
        uiaRaiseNotificationEvent_ = nullptr;

        if (hNvdaDll_) {
            FreeLibrary(hNvdaDll_);
            hNvdaDll_ = nullptr;
        }
        nvdaSpeakText_ = nullptr;
        nvdaTestRunning_ = nullptr;
        hLiveRegionWnd_ = nullptr;
        initialized_ = false;
    }

    void set_live_region_hwnd(HWND hwnd) {
        hLiveRegionWnd_ = hwnd;
        if (hwnd) {
            set_live_region(hwnd, 1 /* Polite */);
        }
    }

    void set_accessible_name(HWND hwnd, const std::wstring& name) {
        if (!hwnd) return;
        ensure_acc_prop_services();
        if (accPropServices_) {
            accPropServices_->SetHwndPropStr(hwnd, static_cast<DWORD>(OBJID_CLIENT),
                                             static_cast<DWORD>(CHILDID_SELF), kPropidAccName, name.c_str());
        }
    }

    void set_accessible_value(HWND hwnd, const std::wstring& value) {
        if (!hwnd) return;
        ensure_acc_prop_services();
        if (accPropServices_) {
            accPropServices_->SetHwndPropStr(hwnd, static_cast<DWORD>(OBJID_CLIENT),
                                             static_cast<DWORD>(CHILDID_SELF), kPropidAccValue, value.c_str());
        }
    }

    void set_accessible_role(HWND hwnd, long role) {
        if (!hwnd) return;
        ensure_acc_prop_services();
        if (accPropServices_) {
            VARIANT var;
            VariantInit(&var);
            var.vt = VT_I4;
            var.lVal = role;
            accPropServices_->SetHwndProp(hwnd, static_cast<DWORD>(OBJID_CLIENT),
                                          static_cast<DWORD>(CHILDID_SELF), kPropidAccRole, var);
        }
    }

    void set_live_region(HWND hwnd, int liveSetting = 1) {
        if (!hwnd) return;
        ensure_acc_prop_services();
        if (accPropServices_) {
            // LiveSetting_Property_GUID: {C12BCD8E-2A8E-4950-8A0D-3B8346D0EB56}
            static constexpr GUID kLiveSettingPropGuid = {
                0xc12bcd8e, 0x2a8e, 0x4950, { 0x8a, 0x0d, 0x3b, 0x83, 0x46, 0xd0, 0xeb, 0x56 }
            };
            VARIANT var;
            VariantInit(&var);
            var.vt = VT_I4;
            var.lVal = liveSetting;
            accPropServices_->SetHwndProp(hwnd, static_cast<DWORD>(OBJID_CLIENT),
                                          static_cast<DWORD>(CHILDID_SELF), kLiveSettingPropGuid, var);
        }
    }

    void announce_slider_value(HWND hSlider, HWND hLabel, const std::wstring& valueText,
                               const std::wstring& speechText, HWND hNotifyParent,
                               bool fireValueChangeEvent = false) {
        if (is_programmatic_slider_update()) return;
        if (hSlider) {
            set_accessible_value(hSlider, valueText);
            if (fireValueChangeEvent) {
                NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, hSlider, OBJID_CLIENT, CHILDID_SELF);
            }
        }
        if (hLabel) {
            set_accessible_name(hLabel, valueText);
        }
        // Only speak explicitly when the slider is NOT focused (e.g., adjusted via global hotkey).
        // When focused, TBM_SETPOS / EVENT_OBJECT_VALUECHANGE already announces the new value without doubling.
        bool isFocused = (hSlider && GetFocus() == hSlider);
        if (!isFocused && !speechText.empty()) {
            speak_throttled(speechText, hNotifyParent);
        }
    }

    void speak_throttled(const std::wstring& text, HWND hWnd = nullptr, int minIntervalMs = 150) {
        if (text.empty()) return;
        minIntervalMs = std::max(1, minIntervalMs);
        auto now = std::chrono::steady_clock::now();
        if (deduper_.is_duplicate(text, now)) return;
        auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastThrottledSpeakTime_).count();
        if (elapsedMs >= minIntervalMs && throttleTimerId_ == 0) {
            lastThrottledSpeakTime_ = now;
            speak(text, hWnd);
            return;
        }
        pendingThrottledText_ = text;
        pendingThrottledHwnd_ = hWnd;
        if (throttleTimerId_ == 0) {
            throttleTimerId_ = SetTimer(nullptr, 0, static_cast<UINT>(minIntervalMs), ThrottledSpeakTimerProc);
            if (throttleTimerId_ == 0) {
                pendingThrottledText_.clear();
                pendingThrottledHwnd_ = nullptr;
                lastThrottledSpeakTime_ = now;
                speak(text, hWnd);
            }
        }
    }

    bool is_nvda_running() const {
        if (nvdaTestRunning_) {
            return nvdaTestRunning_() == 0;
        }
        // Fallback: check if NVDA window exists
        return FindWindowW(L"wxWindowClassNR", nullptr) != nullptr;
    }

    void speak(const std::wstring& text, HWND hWnd = nullptr) {
        if (text.empty()) return;

        // Drop any stale queued throttled message when a new announcement arrives.
        if (throttleTimerId_ != 0) {
            KillTimer(nullptr, throttleTimerId_);
            throttleTimerId_ = 0;
        }
        pendingThrottledText_.clear();
        pendingThrottledHwnd_ = nullptr;

        if (!deduper_.should_speak(text, std::chrono::steady_clock::now())) {
            return;
        }

        // Choose exactly one speech path per message:
        // 1. Direct NVDA Speech if controller client is loaded and NVDA is running
        if (nvdaSpeakText_ && is_nvda_running()) {
            if (nvdaSpeakText_(text.c_str()) == 0) {
                return;
            }
        }

        // 2. UIA Notification Event for Narrator, JAWS, and modern screen readers
        HWND targetWnd = (hWnd && IsWindow(hWnd))
            ? hWnd
            : ((hLiveRegionWnd_ && IsWindow(hLiveRegionWnd_)) ? hLiveRegionWnd_ : nullptr);
        if (targetWnd && uiaHostProviderFromHwnd_ && uiaRaiseNotificationEvent_) {
            IRawElementProviderSimple* pProvider = nullptr;
            if (SUCCEEDED(uiaHostProviderFromHwnd_(targetWnd, &pProvider)) && pProvider) {
                BSTR bstrText = SysAllocString(text.c_str());
                BSTR bstrActivity = SysAllocString(L"HeroRecorderStatus");
                HRESULT hrNotify = E_FAIL;
                if (bstrText && bstrActivity) {
                    hrNotify = uiaRaiseNotificationEvent_(pProvider, NotificationKind_ActionCompleted,
                                                          NotificationProcessing_MostRecent, bstrText, bstrActivity);
                }
                if (bstrText) SysFreeString(bstrText);
                if (bstrActivity) SysFreeString(bstrActivity);
                pProvider->Release();
                if (SUCCEEDED(hrNotify)) {
                    return;
                }
            }
        }

        // 3. Live-region static control fallback only when neither NVDA nor UIA handled it
        if (hLiveRegionWnd_ && IsWindow(hLiveRegionWnd_)) {
            SetWindowTextW(hLiveRegionWnd_, text.c_str());
            set_accessible_name(hLiveRegionWnd_, text);
            NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, hLiveRegionWnd_, OBJID_CLIENT, CHILDID_SELF);
        }
    }

private:
    AccessibilityManager() = default;
    ~AccessibilityManager() {
        shutdown();
    }

    void ensure_acc_prop_services() {
        if (!initialized_ || accPropServices_) return;
        CoCreateInstance(kClsidAccPropServices, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(accPropServices_.GetAddressOf()));
    }

    static constexpr GUID kClsidAccPropServices = {
        0xb5f8350b, 0x0548, 0x48b1, { 0xa6, 0xee, 0x88, 0xbd, 0x00, 0xb4, 0xa5, 0xe7 }
    };
    static constexpr GUID kPropidAccName = {
        0x608d3df8, 0x8128, 0x4aa7, { 0xa4, 0x28, 0xf5, 0x5e, 0x49, 0x26, 0x72, 0x91 }
    };
    static constexpr GUID kPropidAccValue = {
        0x123fe443, 0x211a, 0x4615, { 0x95, 0x27, 0xc4, 0x5a, 0x7e, 0x93, 0x71, 0x7a }
    };
    static constexpr GUID kPropidAccRole = {
        0xcb905ff2, 0x7bd1, 0x4c05, { 0xb3, 0xc8, 0xe6, 0xc2, 0x41, 0x36, 0x4d, 0x70 }
    };

    using NvdaSpeakTextFn = long (__cdecl*)(const wchar_t*);
    using NvdaTestRunningFn = long (__cdecl*)();
    using UiaHostProviderFromHwndFn = HRESULT (WINAPI*)(HWND, IRawElementProviderSimple**);
    using UiaRaiseNotificationEventFn = HRESULT (WINAPI*)(IRawElementProviderSimple*, NotificationKind,
                                                            NotificationProcessing, BSTR, BSTR);

    HMODULE hNvdaDll_{nullptr};
    NvdaSpeakTextFn nvdaSpeakText_{nullptr};
    NvdaTestRunningFn nvdaTestRunning_{nullptr};
    HMODULE hUiaDll_{nullptr};
    UiaHostProviderFromHwndFn uiaHostProviderFromHwnd_{nullptr};
    UiaRaiseNotificationEventFn uiaRaiseNotificationEvent_{nullptr};
    Microsoft::WRL::ComPtr<IAccPropServices> accPropServices_;
    HWND hLiveRegionWnd_{nullptr};
    bool initialized_{false};

    std::chrono::steady_clock::time_point lastThrottledSpeakTime_{};
    std::wstring pendingThrottledText_;
    HWND pendingThrottledHwnd_{nullptr};
    UINT_PTR throttleTimerId_{0};
    SpeechDeduper deduper_{SpeechDeduper::kDefaultWindowMs};
    int programmaticSliderDepth_{0};

    static VOID CALLBACK ThrottledSpeakTimerProc(HWND /*hwnd*/, UINT /*msg*/, UINT_PTR idEvent, DWORD /*dwTime*/) {
        auto& mgr = AccessibilityManager::instance();
        KillTimer(nullptr, idEvent);
        if (idEvent != mgr.throttleTimerId_) {
            return;
        }
        mgr.throttleTimerId_ = 0;
        if (!mgr.pendingThrottledText_.empty()) {
            std::wstring text = std::move(mgr.pendingThrottledText_);
            HWND target = mgr.pendingThrottledHwnd_;
            mgr.pendingThrottledText_.clear();
            mgr.pendingThrottledHwnd_ = nullptr;
            mgr.lastThrottledSpeakTime_ = std::chrono::steady_clock::now();
            mgr.speak(text, target);
        }
    }
};

} // namespace herorecorder
