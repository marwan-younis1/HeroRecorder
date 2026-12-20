#pragma once

#include <windows.h>
#include <audioclient.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

namespace herorecorder {

// Queries the true Windows build number via ntdll!RtlGetVersion (unaffected by app manifest).
uint32_t get_windows_build_number() noexcept;

// Returns true if the running OS build supports WASAPI process loopback (>= 19041)
// and this binary was built against an SDK with audioclientactivationparams.h.
bool is_process_loopback_runtime_supported() noexcept;

class ProcessLoopbackCapture {
public:
    using AudioFrameCallback = std::function<void(const float* stereoSamples, uint32_t frameCount)>;

    ProcessLoopbackCapture() = default;
    ~ProcessLoopbackCapture();

    ProcessLoopbackCapture(const ProcessLoopbackCapture&) = delete;
    ProcessLoopbackCapture& operator=(const ProcessLoopbackCapture&) = delete;
    ProcessLoopbackCapture(ProcessLoopbackCapture&&) = delete;
    ProcessLoopbackCapture& operator=(ProcessLoopbackCapture&&) = delete;

    // Initializes an event-driven WASAPI process-loopback capture client for processId,
    // delivering 2-channel 32-bit float interleaved audio at targetSampleRate to callback.
    bool initialize(uint32_t processId, AudioFrameCallback callback = nullptr, uint32_t targetSampleRate = 48000);
    bool start();
    void pause();
    void resume();
    void stop();

    bool is_running() const noexcept { return isRunning_.load(std::memory_order_relaxed); }
    bool is_paused() const noexcept { return isPaused_.load(std::memory_order_relaxed); }
    bool is_process_exited() const noexcept { return isProcessExited_.load(std::memory_order_acquire); }
    bool is_device_invalidated() const noexcept { return isDeviceInvalidated_.load(std::memory_order_acquire); }
    uint64_t total_frames() const noexcept { return totalFramesCaptured_.load(std::memory_order_relaxed); }
    float get_peak() const noexcept { return currentPeak_.load(std::memory_order_relaxed); }
    uint32_t process_id() const noexcept { return processId_; }
    uint32_t target_sample_rate() const noexcept { return targetSampleRate_; }

private:
    void capture_thread_proc();
    void cleanup_handles() noexcept;

    uint32_t processId_{0};
    uint32_t targetSampleRate_{48000};
    AudioFrameCallback callback_{nullptr};

    Microsoft::WRL::ComPtr<IAudioClient> audioClient_;
    Microsoft::WRL::ComPtr<IAudioCaptureClient> captureClient_;

    HANDLE sampleReadyEvent_{nullptr};
    HANDLE stopEvent_{nullptr};
    HANDLE processHandle_{nullptr};

    std::thread captureThread_;
    std::atomic<bool> isRunning_{false};
    std::atomic<bool> isPaused_{false};
    std::atomic<bool> isProcessExited_{false};
    std::atomic<bool> isDeviceInvalidated_{false};
    std::atomic<uint64_t> totalFramesCaptured_{0};
    std::atomic<float> currentPeak_{0.0f};
};

} // namespace herorecorder
