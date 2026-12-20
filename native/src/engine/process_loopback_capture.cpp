#include "process_loopback_capture.hpp"
#include "capture_selection.hpp"

#include <mmdeviceapi.h>
#include <avrt.h>
#include <timeapi.h>
#include <wrl/implements.h>
#include <cmath>
#include <vector>

#if defined(__has_include)
#if __has_include(<audioclientactivationparams.h>)
#include <audioclientactivationparams.h>
#define HERORECORDER_HAS_PROCESS_LOOPBACK 1
#endif
#endif

namespace herorecorder {

namespace {

using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);

#if defined(HERORECORDER_HAS_PROCESS_LOOPBACK)

class ActivationCompletionHandler
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          Microsoft::WRL::FtmBase,
          IActivateAudioInterfaceCompletionHandler> {
public:
    HRESULT RuntimeClassInitialize() noexcept {
        completedEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        return completedEvent_ ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }

    ~ActivationCompletionHandler() override {
        if (completedEvent_) {
            CloseHandle(completedEvent_);
            completedEvent_ = nullptr;
        }
    }

    IFACEMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
        HRESULT hrActivate = E_FAIL;
        Microsoft::WRL::ComPtr<IUnknown> activatedUnk;
        HRESULT hr = operation ? operation->GetActivateResult(&hrActivate, &activatedUnk) : E_POINTER;
        if (SUCCEEDED(hr) && SUCCEEDED(hrActivate) && activatedUnk) {
            hr = activatedUnk.As(&audioClient_);
        } else if (SUCCEEDED(hr)) {
            hr = hrActivate;
        }
        activateHr_ = hr;
        if (completedEvent_) {
            SetEvent(completedEvent_);
        }
        return S_OK;
    }

    HRESULT wait_and_take_client(DWORD timeoutMs, Microsoft::WRL::ComPtr<IAudioClient>& outClient) noexcept {
        if (!completedEvent_) {
            return E_HANDLE;
        }
        DWORD waitRes = WaitForSingleObject(completedEvent_, timeoutMs);
        if (waitRes != WAIT_OBJECT_0) {
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        }
        if (FAILED(activateHr_)) {
            return activateHr_;
        }
        outClient = audioClient_;
        return outClient ? S_OK : E_NOINTERFACE;
    }

private:
    HANDLE completedEvent_{nullptr};
    HRESULT activateHr_{E_FAIL};
    Microsoft::WRL::ComPtr<IAudioClient> audioClient_;
};

#endif // HERORECORDER_HAS_PROCESS_LOOPBACK

} // namespace

uint32_t get_windows_build_number() noexcept {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) {
        return 0;
    }
    auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
    if (!fn) {
        return 0;
    }
    RTL_OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (fn(&info) != 0) {
        return 0;
    }
    return static_cast<uint32_t>(info.dwBuildNumber);
}

bool is_process_loopback_runtime_supported() noexcept {
#if defined(HERORECORDER_HAS_PROCESS_LOOPBACK)
    return per_app_capture_supported(get_windows_build_number());
#else
    return false;
#endif
}

ProcessLoopbackCapture::~ProcessLoopbackCapture() {
    stop();
}

void ProcessLoopbackCapture::cleanup_handles() noexcept {
    captureClient_.Reset();
    audioClient_.Reset();
    if (sampleReadyEvent_) {
        CloseHandle(sampleReadyEvent_);
        sampleReadyEvent_ = nullptr;
    }
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    if (processHandle_) {
        CloseHandle(processHandle_);
        processHandle_ = nullptr;
    }
}

bool ProcessLoopbackCapture::initialize(uint32_t processId, AudioFrameCallback callback, uint32_t targetSampleRate) {
    stop();

    isProcessExited_.store(false, std::memory_order_release);
    isDeviceInvalidated_.store(false, std::memory_order_release);
    totalFramesCaptured_.store(0, std::memory_order_relaxed);
    currentPeak_.store(0.0f, std::memory_order_relaxed);

#if !defined(HERORECORDER_HAS_PROCESS_LOOPBACK)
    (void)processId;
    (void)callback;
    (void)targetSampleRate;
    return false;
#else
    if (!is_process_loopback_runtime_supported() || processId == 0) {
        return false;
    }

    processId_ = processId;
    callback_ = std::move(callback);
    targetSampleRate_ = (targetSampleRate >= 16000 && targetSampleRate <= 48000) ? targetSampleRate : 48000;

    // Track target process exit via SYNCHRONIZE handle (optional if access is denied).
    processHandle_ = OpenProcess(SYNCHRONIZE, FALSE, processId_);
    if (processHandle_ && WaitForSingleObject(processHandle_, 0) == WAIT_OBJECT_0) {
        isProcessExited_.store(true, std::memory_order_release);
        cleanup_handles();
        return false;
    }

    AUDIOCLIENT_ACTIVATION_PARAMS activationParams{};
    activationParams.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    activationParams.ProcessLoopbackParams.TargetProcessId = processId_;
    activationParams.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

    PROPVARIANT activateProp{};
    activateProp.vt = VT_BLOB;
    activateProp.blob.cbSize = sizeof(activationParams);
    activateProp.blob.pBlobData = reinterpret_cast<BYTE*>(&activationParams);

    Microsoft::WRL::ComPtr<ActivationCompletionHandler> handler;
    HRESULT hr = Microsoft::WRL::MakeAndInitialize<ActivationCompletionHandler>(&handler);
    if (FAILED(hr) || !handler) {
        cleanup_handles();
        return false;
    }

    Microsoft::WRL::ComPtr<IActivateAudioInterfaceAsyncOperation> asyncOp;
    hr = ActivateAudioInterfaceAsync(
        VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
        __uuidof(IAudioClient),
        &activateProp,
        handler.Get(),
        &asyncOp);
    if (FAILED(hr)) {
        cleanup_handles();
        return false;
    }

    hr = handler->wait_and_take_client(5000, audioClient_);
    if (FAILED(hr) || !audioClient_) {
        cleanup_handles();
        return false;
    }

    // Request exact 2-channel 32-bit float interleaved format at targetSampleRate_.
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = targetSampleRate_;
    wfx.wBitsPerSample = 32;
    wfx.nBlockAlign = static_cast<WORD>(wfx.nChannels * (wfx.wBitsPerSample / 8));
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
    wfx.cbSize = 0;

    const DWORD streamFlags =
        AUDCLNT_STREAMFLAGS_LOOPBACK |
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

    hr = audioClient_->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        streamFlags,
        0,
        0,
        &wfx,
        nullptr);
    if (FAILED(hr)) {
        cleanup_handles();
        return false;
    }

    sampleReadyEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!sampleReadyEvent_ || !stopEvent_) {
        cleanup_handles();
        return false;
    }

    hr = audioClient_->SetEventHandle(sampleReadyEvent_);
    if (FAILED(hr)) {
        cleanup_handles();
        return false;
    }

    hr = audioClient_->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(captureClient_.GetAddressOf()));
    if (FAILED(hr) || !captureClient_) {
        cleanup_handles();
        return false;
    }

    return true;
#endif
}

bool ProcessLoopbackCapture::start() {
    if (!audioClient_ || !captureClient_ || !sampleReadyEvent_ || !stopEvent_) {
        return false;
    }
    if (isRunning_.load(std::memory_order_relaxed)) {
        return true;
    }

    ResetEvent(stopEvent_);
    isPaused_.store(false, std::memory_order_relaxed);
    isProcessExited_.store(false, std::memory_order_release);
    isDeviceInvalidated_.store(false, std::memory_order_release);
    totalFramesCaptured_.store(0, std::memory_order_relaxed);
    currentPeak_.store(0.0f, std::memory_order_relaxed);

    HRESULT hr = audioClient_->Start();
    if (FAILED(hr)) {
        return false;
    }

    isRunning_.store(true, std::memory_order_release);
    captureThread_ = std::thread(&ProcessLoopbackCapture::capture_thread_proc, this);
    return true;
}

void ProcessLoopbackCapture::pause() {
    if (!isRunning_.load(std::memory_order_relaxed) || isPaused_.load(std::memory_order_relaxed)) {
        return;
    }
    isPaused_.store(true, std::memory_order_release);
    currentPeak_.store(0.0f, std::memory_order_relaxed);
}

void ProcessLoopbackCapture::resume() {
    if (!isRunning_.load(std::memory_order_relaxed) || !isPaused_.load(std::memory_order_relaxed)) {
        return;
    }
    isPaused_.store(false, std::memory_order_release);
}

void ProcessLoopbackCapture::stop() {
    isRunning_.store(false, std::memory_order_release);
    if (stopEvent_) {
        SetEvent(stopEvent_);
    }

    if (captureThread_.joinable()) {
        captureThread_.join();
    }

    if (audioClient_) {
        audioClient_->Stop();
    }

    cleanup_handles();
    currentPeak_.store(0.0f, std::memory_order_relaxed);
}

void ProcessLoopbackCapture::capture_thread_proc() {
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    DWORD taskIndex = 0;
    HANDLE mmcssHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (!mmcssHandle) {
        mmcssHandle = AvSetMmThreadCharacteristicsW(L"Audio", &taskIndex);
    }
    if (mmcssHandle) {
        AvSetMmThreadPriority(mmcssHandle, AVRT_PRIORITY_CRITICAL);
    }

    HANDLE waitHandles[3] = { stopEvent_, sampleReadyEvent_, processHandle_ };
    const DWORD handleCount = processHandle_ ? 3 : 2;

    // Pre-allocated zero buffer for AUDCLNT_BUFFERFLAGS_SILENT packets (no per-packet allocations).
    std::vector<float> silenceBuf(8192, 0.0f);

    while (isRunning_.load(std::memory_order_acquire)) {
        DWORD waitResult = WaitForMultipleObjects(handleCount, waitHandles, FALSE, 2000);

        if (waitResult == WAIT_OBJECT_0) {
            break;
        }

        if (processHandle_ && waitResult == WAIT_OBJECT_0 + 2) {
            isProcessExited_.store(true, std::memory_order_release);
            currentPeak_.store(0.0f, std::memory_order_relaxed);
            break;
        }

        if (waitResult == WAIT_TIMEOUT) {
            currentPeak_.store(0.0f, std::memory_order_relaxed);
            if (processHandle_ && WaitForSingleObject(processHandle_, 0) == WAIT_OBJECT_0) {
                isProcessExited_.store(true, std::memory_order_release);
                break;
            }
            continue;
        }

        if (waitResult == WAIT_FAILED) {
            break;
        }

        if (waitResult != WAIT_OBJECT_0 + 1) {
            continue;
        }

        UINT32 nextPacketSize = 0;
        HRESULT hr = captureClient_->GetNextPacketSize(&nextPacketSize);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED) {
            isDeviceInvalidated_.store(true, std::memory_order_release);
            break;
        }

        bool invalidated = false;
        while (SUCCEEDED(hr) && nextPacketSize > 0) {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD flags = 0;

            hr = captureClient_->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED) {
                isDeviceInvalidated_.store(true, std::memory_order_release);
                invalidated = true;
                break;
            }
            if (FAILED(hr)) {
                break;
            }

            if (!isPaused_.load(std::memory_order_relaxed) && numFrames > 0) {
                const size_t sampleCount = static_cast<size_t>(numFrames) * 2;
                const float* outputPtr = nullptr;

                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr) {
                    if (sampleCount > silenceBuf.size()) {
                        silenceBuf.assign(sampleCount, 0.0f);
                    }
                    outputPtr = silenceBuf.data();
                    currentPeak_.store(0.0f, std::memory_order_relaxed);
                } else {
                    outputPtr = reinterpret_cast<const float*>(data);
                    float peak = 0.0f;
                    for (size_t i = 0; i < sampleCount; ++i) {
                        float absVal = std::abs(outputPtr[i]);
                        if (absVal > peak) peak = absVal;
                    }
                    currentPeak_.store(peak, std::memory_order_relaxed);
                }

                if (callback_) {
                    callback_(outputPtr, numFrames);
                }
                totalFramesCaptured_.fetch_add(numFrames, std::memory_order_relaxed);
            }

            HRESULT hrRel = captureClient_->ReleaseBuffer(numFrames);
            if (hrRel == AUDCLNT_E_DEVICE_INVALIDATED || hrRel == AUDCLNT_E_RESOURCES_INVALIDATED) {
                isDeviceInvalidated_.store(true, std::memory_order_release);
                invalidated = true;
                break;
            }
            hr = captureClient_->GetNextPacketSize(&nextPacketSize);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED) {
                isDeviceInvalidated_.store(true, std::memory_order_release);
                invalidated = true;
                break;
            }
        }
        if (invalidated) {
            break;
        }
    }

    isRunning_.store(false, std::memory_order_release);

    if (mmcssHandle) {
        AvRevertMmThreadCharacteristics(mmcssHandle);
    }

    timeEndPeriod(1);

    if (SUCCEEDED(hrCo)) {
        CoUninitialize();
    }
}

} // namespace herorecorder
