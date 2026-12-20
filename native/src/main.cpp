#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include "ui/app_window.hpp"

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hr)) {
        return 1;
    }

    int result = 1;
    {
        herorecorder::AppWindow app;
        if (app.create(hInstance, nCmdShow)) {
            result = app.run();
        }
    }

    CoUninitialize();
    return result;
}
