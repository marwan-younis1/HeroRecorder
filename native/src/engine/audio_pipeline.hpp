#pragma once

#include <windows.h>
#include <string>
#include <vector>
#include <deque>
#include <memory>
#include <thread>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <chrono>
#include "audio_types.hpp"
#include "wasapi_capture.hpp"
#include "process_loopback_capture.hpp"
#include "capture_selection.hpp"
#include "audio_device_manager.hpp"
#include "settings.hpp"
#include "dsp_filter.hpp"
#include "rnnoise_engine.hpp"
#include "mf_audio_writer.hpp"
#include "ring_buffer.hpp"
#include <array>

namespace herorecorder {

// Pure summing helper: reads up to requestedFrames stereo frames from each of clientCount
// ring buffers, zero-padding any client with fewer available samples, sums them into outStereo
// (size >= requestedFrames * 2), and returns the number of frames actually summed (max frames
// read across clients, <= requestedFrames). Uses caller-owned scratch to avoid allocations.
size_t sum_client_audio_buffers(
    LockFreeAudioBuffer<131072>* const* buffers,
    size_t clientCount,
    size_t requestedFrames,
    float* outStereo,
    std::vector<float>& scratch);

// Fixed-size stereo float delay line for per-app sync offset compensation on the mixer thread.
// Zero delay (0 ms) is an exact pass-through; positive delay uses a fixed circular buffer
// sized to (delayMs * sampleRate / 1000) stereo frames that never grows or underruns.
class FixedStereoDelayLine {
public:
    void configure(int delayMs, uint32_t sampleRate) {
        const int clampedMs = (delayMs < 0) ? 0 : (delayMs > 500 ? 500 : delayMs);
        delayFrames_ = (clampedMs > 0 && sampleRate > 0)
            ? static_cast<size_t>((static_cast<uint64_t>(clampedMs) * sampleRate) / 1000ULL)
            : 0;
        ring_.assign(delayFrames_ * 2, 0.0f);
        writePos_ = 0;
    }

    void clear() noexcept {
        std::fill(ring_.begin(), ring_.end(), 0.0f);
        writePos_ = 0;
    }

    size_t delay_frames() const noexcept { return delayFrames_; }
    size_t buffer_samples() const noexcept { return ring_.size(); }

    void process_in_place(float* stereoSamples, size_t frameCount) {
        if (!stereoSamples || frameCount == 0 || delayFrames_ == 0) {
            return;
        }
        const size_t totalSamples = frameCount * 2;
        const size_t ringSize = ring_.size();
        for (size_t i = 0; i < totalSamples; ++i) {
            float delayed = ring_[writePos_];
            ring_[writePos_] = stereoSamples[i];
            stereoSamples[i] = delayed;
            if (++writePos_ >= ringSize) {
                writePos_ = 0;
            }
        }
    }

private:
    size_t delayFrames_{0};
    std::vector<float> ring_;
    size_t writePos_{0};
};

class AudioPipeline {
public:
    using StateChangeCallback = std::function<void(EngineState newState, const std::wstring& message)>;
    using FinishedCallback = std::function<void(const std::wstring& outputPath)>;

    AudioPipeline();
    ~AudioPipeline();

    bool initialize(AudioDeviceManager* deviceManager);
    void shutdown();

    bool start_recording(const AppSettings& settings);
    bool pause_recording();
    bool resume_recording();
    bool stop_recording();
    void finalize_sync();
    bool finalize_sync_with_timeout(std::chrono::milliseconds timeout);

    EngineState state() const noexcept { return state_.load(std::memory_order_relaxed); }
    bool is_recording() const noexcept { return state() == EngineState::Recording; }
    bool is_paused() const noexcept { return state() == EngineState::Paused; }

    const VUMeterData& vu_meter();
    PipelineStats get_stats() const;

    uint64_t drift_inserts() const noexcept { return driftInserts_.load(std::memory_order_relaxed); }
    uint64_t drift_drops() const noexcept { return driftDrops_.load(std::memory_order_relaxed); }
    double current_drift_ratio() const noexcept { return currentDriftRatio_.load(std::memory_order_relaxed); }
    bool is_rnnoise_fallback() const noexcept { return rnnoiseFallbackActive_.load(std::memory_order_acquire); }
    bool did_encoder_fallback() const noexcept { return encoderFallbackActive_; }
    const std::wstring& encoder_fallback_message() const noexcept { return encoderFallbackMessage_; }
    bool is_per_app_active() const noexcept { return perAppActive_; }
    size_t active_per_app_count() const noexcept { return perAppCount_; }
    bool has_disk_write_error() const noexcept { return diskWriteError_.load(std::memory_order_acquire); }
    bool consume_device_disconnect_message(std::wstring& outMsg) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (deviceDisconnectMessage_.empty()) return false;
        outMsg = std::move(deviceDisconnectMessage_);
        deviceDisconnectMessage_.clear();
        return true;
    }

    void set_state_callback(StateChangeCallback callback);
    void set_finished_callback(FinishedCallback callback);

    void set_live_volumes(int micVol, int sysVol, int micBoostDb = 0);
    void set_live_denoise(bool enable, int strength);

    static bool post_process_wav(const std::wstring& wavPath,
                                 bool skipSilence,
                                 bool normalizeAudio,
                                 float silenceThresholdDb = -45.0f,
                                 float targetPeakDb = -1.0f);

private:
    void set_state(EngineState newState, const std::wstring& msg = L"");
    
    // Real-time audio stream callbacks
    void on_mic_audio_frame(const float* stereoSamples, uint32_t frameCount);
    void on_sys_audio_frame(const float* stereoSamples, uint32_t frameCount);
    void on_per_app_audio_frame(size_t clientIndex, const float* stereoSamples, uint32_t frameCount);
    void mixer_thread_proc();

    AudioDeviceManager* deviceManager_{nullptr};
    std::atomic<EngineState> state_{EngineState::Idle};

    AppSettings currentSettings_;
    VUMeterData vuData_;

    std::unique_ptr<WasapiStreamCapture> micCapture_;
    std::unique_ptr<WasapiStreamCapture> sysCapture_;
    std::array<std::unique_ptr<ProcessLoopbackCapture>, kMaxPerAppClients> perAppCaptures_;
    size_t perAppCount_{0};
    bool perAppActive_{false};

    // Zero-allocation lock-free real-time audio buffers
    LockFreeAudioBuffer<131072> micRingBuffer_;
    LockFreeAudioBuffer<131072> sysRingBuffer_;
    std::array<LockFreeAudioBuffer<131072>, kMaxPerAppClients> perAppRingBuffers_;
    std::atomic<bool> isStreamingActive_{false};
    std::atomic<bool> isStreamingPaused_{false};
    std::atomic<float> liveMicGain_{1.0f};
    std::atomic<float> liveSysGain_{1.0f};
    std::atomic<bool> liveDenoise_{false};
    std::atomic<int> liveDenoiseStrength_{100};

    // win-rnnoise neural voice filter engine
    RnnoiseEngine rnnoise_;
    std::mutex rnnoiseMutex_;
    uint32_t activeSampleRate_{48000};
    bool rnnoiseInitialized_{false};
    std::atomic<bool> rnnoiseFallbackActive_{false};

    // Direct zero-latency PCM WAV audio writers during live recording
    WavWriter mainWavWriter_;
    WavWriter micWavWriter_;
    WavWriter sysWavWriter_;

    NativeContainerFormat targetFormat_{NativeContainerFormat::WAV};
    bool encoderFallbackActive_{false};
    std::wstring encoderFallbackMessage_;
    std::atomic<bool> diskWriteError_{false};
    std::wstring deviceDisconnectMessage_;
    uint32_t targetBitrateKbps_{192};
    std::wstring finalOutputPath_;
    std::wstring micTrackPath_;
    std::wstring sysTrackPath_;
    std::wstring tempMainWavPath_;
    std::wstring tempMicWavPath_;
    std::wstring tempSysWavPath_;

    struct ThreadCompletion {
        std::mutex mtx;
        std::condition_variable cv;
        bool done{false};
        bool ownerAlive{true};
    };

    std::thread mixerThread_;
    std::thread postProcessThread_;
    std::shared_ptr<ThreadCompletion> postProcessCompletion_;
    HANDLE mixerNotifyEvent_{nullptr};
    std::mutex stateMutex_;
    StateChangeCallback stateCallback_;
    FinishedCallback finishedCallback_;

    std::atomic<uint64_t> totalMicFrames_{0};
    std::atomic<uint64_t> totalSysFrames_{0};
    std::atomic<uint64_t> totalMixedFrames_{0};

    // Monotonic QPC anchor for System-Only silence timeline
    LARGE_INTEGER qpcFreq_{};
    LARGE_INTEGER qpcMixerStart_{};
    LARGE_INTEGER qpcMixerPauseStart_{};
    std::atomic<int64_t> qpcMixerPausedTicks_{0};

    // Dynamic adaptive drift compensation
    AudioResampler sysDriftResampler_{48000, 48000, 2};
    std::atomic<uint64_t> driftInserts_{0};
    std::atomic<uint64_t> driftDrops_{0};
    std::atomic<double> currentDriftRatio_{1.0};

    std::chrono::steady_clock::time_point recordingStartTime_;
    std::chrono::steady_clock::duration totalPausedDuration_{0};
    std::chrono::steady_clock::time_point pauseStartTime_;
};

} // namespace herorecorder
