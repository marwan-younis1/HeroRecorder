#include "wasapi_capture.hpp"
#include <mmreg.h>
#include <ksmedia.h>
#include <iostream>
#include <algorithm>
#include <timeapi.h>

#pragma comment(lib, "winmm.lib")

namespace herorecorder {

WasapiStreamCapture::WasapiStreamCapture(bool isLoopback, const std::wstring& deviceId)
    : isLoopback_(isLoopback), deviceId_(deviceId) {}

WasapiStreamCapture::~WasapiStreamCapture() {
    stop();
}

bool WasapiStreamCapture::initialize(IMMDevice* device, AudioFrameCallback callback, const std::wstring& optionalWavPath, uint32_t targetSampleRate) {
    stop();
    if (!device) {
        return false;
    }

    callback_ = std::move(callback);
    outputPath_ = optionalWavPath;
    targetSampleRate_ = (targetSampleRate >= 16000 && targetSampleRate <= 48000) ? targetSampleRate : 48000;
    totalFramesCaptured_.store(0, std::memory_order_relaxed);
    isPaused_.store(false, std::memory_order_relaxed);

    auto cleanup_init = [this]() {
        if (wavWriter_.is_open()) {
            wavWriter_.close();
        }
        if (stopEvent_) {
            CloseHandle(stopEvent_);
            stopEvent_ = nullptr;
        }
        if (sampleReadyEvent_) {
            CloseHandle(sampleReadyEvent_);
            sampleReadyEvent_ = nullptr;
        }
        captureClient_.Reset();
        audioClient_.Reset();
    };

    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(audioClient_.GetAddressOf()));
    if (FAILED(hr) || !audioClient_) {
        return false;
    }

    WAVEFORMATEX* mixFormat = nullptr;
    hr = audioClient_->GetMixFormat(&mixFormat);
    if (FAILED(hr) || !mixFormat) {
        cleanup_init();
        return false;
    }

    sampleRate_ = mixFormat->nSamplesPerSec;
    channels_ = mixFormat->nChannels;
    bitsPerSample_ = mixFormat->wBitsPerSample;
    validBitsPerSample_ = mixFormat->wBitsPerSample;

    if (mixFormat->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        isFloat_ = true;
    } else if (mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mixFormat);
        isFloat_ = (ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
        validBitsPerSample_ = ext->Samples.wValidBitsPerSample;
    } else {
        isFloat_ = false;
    }

    resampler_.reset(sampleRate_, targetSampleRate_, 2);

    constexpr REFERENCE_TIME kBufferDurationHns = 200000; // 20ms
    DWORD streamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    if (isLoopback_) {
        streamFlags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    }

    hr = audioClient_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                 streamFlags,
                                 kBufferDurationHns,
                                 0,
                                 mixFormat,
                                 nullptr);
    CoTaskMemFree(mixFormat);

    if (FAILED(hr)) {
        cleanup_init();
        return false;
    }

    sampleReadyEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!sampleReadyEvent_) {
        cleanup_init();
        return false;
    }

    hr = audioClient_->SetEventHandle(sampleReadyEvent_);
    if (FAILED(hr)) {
        cleanup_init();
        return false;
    }

    hr = audioClient_->GetService(__uuidof(IAudioCaptureClient),
                                  reinterpret_cast<void**>(captureClient_.GetAddressOf()));
    if (FAILED(hr) || !captureClient_) {
        cleanup_init();
        return false;
    }

    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) {
        cleanup_init();
        return false;
    }

    // Open WAV Writer if an output path was specified
    if (!outputPath_.empty()) {
        if (!wavWriter_.open(outputPath_, targetSampleRate_, 2, false)) {
            cleanup_init();
            return false;
        }
    }

    return true;
}

bool WasapiStreamCapture::start() {
    if (isRunning_.load(std::memory_order_relaxed)) {
        return true;
    }

    if (!audioClient_ || !captureClient_ || !sampleReadyEvent_ || !stopEvent_) {
        return false;
    }

    ResetEvent(stopEvent_);
    isDeviceInvalidated_.store(false, std::memory_order_relaxed);
    totalFramesCaptured_.store(0, std::memory_order_relaxed);

    HRESULT hr = audioClient_->Start();
    if (FAILED(hr)) {
        return false;
    }

    isRunning_.store(true, std::memory_order_release);
    captureThread_ = std::thread(&WasapiStreamCapture::capture_thread_proc, this);
    return true;
}

void WasapiStreamCapture::pause() {
    isPaused_.store(true, std::memory_order_release);
}

void WasapiStreamCapture::resume() {
    isPaused_.store(false, std::memory_order_release);
}

void WasapiStreamCapture::stop() {
    bool wasRunning = isRunning_.exchange(false, std::memory_order_acq_rel);

    if (stopEvent_) {
        SetEvent(stopEvent_);
    }

    if (captureThread_.joinable()) {
        captureThread_.join();
    }

    if (audioClient_ && wasRunning) {
        audioClient_->Stop();
    }

    if (wavWriter_.is_open()) {
        wavWriter_.close();
    }

    if (sampleReadyEvent_) {
        CloseHandle(sampleReadyEvent_);
        sampleReadyEvent_ = nullptr;
    }

    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }

    captureClient_.Reset();
    audioClient_.Reset();
}

void WasapiStreamCapture::capture_thread_proc() {
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    timeBeginPeriod(1); // 1ms high precision scheduling for zero stutter

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    DWORD taskIndex = 0;
    HANDLE mmcssHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (!mmcssHandle) {
        mmcssHandle = AvSetMmThreadCharacteristicsW(L"Audio", &taskIndex);
    }
    if (mmcssHandle) {
        AvSetMmThreadPriority(mmcssHandle, AVRT_PRIORITY_CRITICAL);
    }

    HANDLE waitHandles[2] = { stopEvent_, sampleReadyEvent_ };
    std::vector<float> decodedSamples;
    decodedSamples.reserve(4096);
    std::vector<float> stereoSamples;
    stereoSamples.reserve(4096);
    std::vector<float> resampledDst;
    resampledDst.reserve(4096);

    while (isRunning_.load(std::memory_order_relaxed)) {
        // Pure OBS Studio style event-driven wait on hardware sampleReadyEvent_
        DWORD waitResult = WaitForMultipleObjects(2, waitHandles, FALSE, 2000);

        if (waitResult == WAIT_OBJECT_0) {
            // Stop event signaled
            break;
        }

        if (waitResult == WAIT_TIMEOUT) {
            currentPeak_.store(0.0f, std::memory_order_relaxed);
            continue;
        }

        if (waitResult == WAIT_FAILED) {
            break;
        }

        if (waitResult != WAIT_OBJECT_0 + 1) {
            continue;
        }

        // Hardware buffer ready: pull and push audio frames immediately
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
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr) {
                    decodedSamples.assign(static_cast<size_t>(numFrames) * channels_, 0.0f);
                    currentPeak_.store(0.0f, std::memory_order_relaxed);
                } else {
                    AudioFormatConverter::decode_to_float(data,
                                                          numFrames,
                                                          channels_,
                                                          bitsPerSample_,
                                                          validBitsPerSample_,
                                                          isFloat_,
                                                          decodedSamples);

                    float peak = 0.0f;
                    for (float s : decodedSamples) {
                        float absVal = std::abs(s);
                        if (absVal > peak) peak = absVal;
                    }
                    currentPeak_.store(peak, std::memory_order_relaxed);
                }

                // 1. Channel conversion to Stereo (2 channels)
                if (channels_ == 2) {
                    std::swap(stereoSamples, decodedSamples);
                } else {
                    AudioFormatConverter::convert_channels_to_stereo(decodedSamples.data(), numFrames, channels_, stereoSamples);
                }

                // 2. Resample to targetSampleRate_ if needed
                uint32_t outFrames = numFrames;
                const float* outputPtr = stereoSamples.data();

                if (sampleRate_ != targetSampleRate_) {
                    resampler_.process(stereoSamples.data(), numFrames, resampledDst);
                    outFrames = static_cast<uint32_t>(resampledDst.size() / 2);
                    outputPtr = resampledDst.data();
                }

                if (outFrames > 0) {
                    if (callback_) {
                        callback_(outputPtr, outFrames);
                    }
                    if (wavWriter_.is_open()) {
                        wavWriter_.write_frames(outputPtr, outFrames);
                    }
                    totalFramesCaptured_.fetch_add(outFrames, std::memory_order_relaxed);
                }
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
