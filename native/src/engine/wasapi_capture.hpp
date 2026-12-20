#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <wrl/client.h>
#include <thread>
#include <atomic>
#include <string>
#include <memory>
#include <functional>
#include <vector>
#include "audio_types.hpp"
#include "wav_writer.hpp"
#include "resampler.hpp"

namespace herorecorder {

using Microsoft::WRL::ComPtr;

class WasapiStreamCapture {
public:
    using AudioFrameCallback = std::function<void(const float* stereoSamples, uint32_t frameCount)>;

    WasapiStreamCapture(bool isLoopback, const std::wstring& deviceId = L"");
    ~WasapiStreamCapture();

    bool initialize(IMMDevice* device, AudioFrameCallback callback = nullptr, const std::wstring& optionalWavPath = L"", uint32_t targetSampleRate = 48000);
    bool start();
    void pause();
    void resume();
    void stop();

    bool is_running() const noexcept { return isRunning_.load(std::memory_order_relaxed); }
    bool is_paused() const noexcept { return isPaused_.load(std::memory_order_relaxed); }
    bool is_device_invalidated() const noexcept { return isDeviceInvalidated_.load(std::memory_order_relaxed); }
    uint64_t total_frames() const noexcept { return totalFramesCaptured_.load(std::memory_order_relaxed); }
    float get_peak() const noexcept { return currentPeak_.load(std::memory_order_relaxed); }
    const std::wstring& output_path() const noexcept { return outputPath_; }
    uint32_t target_sample_rate() const noexcept { return targetSampleRate_; }

private:
    void capture_thread_proc();

    bool isLoopback_{false};
    std::wstring deviceId_;
    std::wstring outputPath_;
    AudioFrameCallback callback_{nullptr};
    uint32_t targetSampleRate_{48000};

    ComPtr<IAudioClient> audioClient_;
    ComPtr<IAudioCaptureClient> captureClient_;

    HANDLE sampleReadyEvent_{nullptr};
    HANDLE stopEvent_{nullptr};

    std::thread captureThread_;
    std::atomic<bool> isRunning_{false};
    std::atomic<bool> isPaused_{false};
    std::atomic<bool> isDeviceInvalidated_{false};
    std::atomic<uint64_t> totalFramesCaptured_{0};
    std::atomic<float> currentPeak_{0.0f};

    LARGE_INTEGER qpcFrequency_{};
    LARGE_INTEGER qpcStart_{};
    LARGE_INTEGER qpcPauseStart_{};
    LARGE_INTEGER qpcLastPacketTime_{};
    int64_t totalPausedTicks_{0};

    uint32_t sampleRate_{48000};
    uint16_t channels_{2};
    uint16_t bitsPerSample_{16};
    uint16_t validBitsPerSample_{16};
    bool isFloat_{false};

    AudioResampler resampler_{48000, 48000, 2};
    WavWriter wavWriter_;
};

} // namespace herorecorder
