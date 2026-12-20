#include "audio_pipeline.hpp"
#include "sound_manager.hpp"
#include <iomanip>
#include <sstream>
#include <ctime>
#include <cmath>
#include <iostream>
#include <filesystem>
#include <algorithm>
#include <windows.h>
#include <mmsystem.h>
#include <timeapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <audiopolicy.h>
#include <unordered_set>

namespace fs = std::filesystem;

namespace herorecorder {

size_t sum_client_audio_buffers(
    LockFreeAudioBuffer<131072>* const* buffers,
    size_t clientCount,
    size_t requestedFrames,
    float* outStereo,
    std::vector<float>& scratch) {

    const size_t requestedSamples = requestedFrames * 2;
    if (!outStereo || requestedSamples == 0) {
        return 0;
    }
    std::fill_n(outStereo, requestedSamples, 0.0f);

    if (!buffers || clientCount == 0) {
        return 0;
    }

    if (scratch.size() < requestedSamples) {
        scratch.resize(requestedSamples, 0.0f);
    }

    size_t maxFramesRead = 0;
    for (size_t c = 0; c < clientCount; ++c) {
        if (!buffers[c]) {
            continue;
        }
        size_t readSamples = buffers[c]->read(scratch.data(), requestedSamples);
        readSamples = (readSamples / 2) * 2; // keep stereo alignment
        for (size_t i = 0; i < readSamples; ++i) {
            outStereo[i] += scratch[i];
        }
        const size_t framesRead = readSamples / 2;
        if (framesRead > maxFramesRead) {
            maxFramesRead = framesRead;
        }
    }
    return maxFramesRead;
}

namespace {

std::vector<CaptureCandidate> enumerate_running_capture_candidates(IMMDevice* renderDevice) {
    std::vector<CaptureCandidate> candidates;
    if (!renderDevice) return candidates;

    ComPtr<IAudioSessionManager2> mgr;
    if (FAILED(renderDevice->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                      reinterpret_cast<void**>(mgr.GetAddressOf()))) || !mgr) {
        return candidates;
    }

    ComPtr<IAudioSessionEnumerator> senum;
    if (FAILED(mgr->GetSessionEnumerator(senum.GetAddressOf())) || !senum) {
        return candidates;
    }

    int count = 0;
    if (FAILED(senum->GetCount(&count)) || count <= 0) {
        return candidates;
    }

    std::unordered_set<uint32_t> seenPids;
    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> ctrl;
        if (FAILED(senum->GetSession(i, ctrl.GetAddressOf())) || !ctrl) continue;

        ComPtr<IAudioSessionControl2> ctrl2;
        if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;

        DWORD pid = 0;
        if (FAILED(ctrl2->GetProcessId(&pid)) || pid == 0) continue;
        if (!seenPids.insert(static_cast<uint32_t>(pid)).second) continue;

        CaptureCandidate cand;
        cand.processId = static_cast<uint32_t>(pid);

        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hProc) {
            wchar_t pathBuf[MAX_PATH * 4]{};
            DWORD bufLen = static_cast<DWORD>(std::size(pathBuf));
            if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &bufLen) && bufLen > 0) {
                cand.exePath.assign(pathBuf, bufLen);
                size_t slash = cand.exePath.find_last_of(L"\\/");
                cand.displayName = (slash != std::wstring::npos) ? cand.exePath.substr(slash + 1) : cand.exePath;
            }
            CloseHandle(hProc);
        }

        if (cand.displayName.empty()) {
            LPWSTR disp = nullptr;
            if (SUCCEEDED(ctrl2->GetDisplayName(&disp)) && disp) {
                cand.displayName = disp;
                CoTaskMemFree(disp);
            }
        }

        candidates.push_back(std::move(cand));
    }

    return candidates;
}

std::wstring get_foreground_window_title_clean() {
    HWND fgHwnd = GetForegroundWindow();
    if (!fgHwnd) return L"HeroRecorder";

    wchar_t titleBuf[256] = {0};
    int len = InternalGetWindowText(fgHwnd, titleBuf, 255);
    if (len <= 0) {
        DWORD_PTR dwResult = 0;
        if (SendMessageTimeoutW(fgHwnd, WM_GETTEXT, 255, (LPARAM)titleBuf, SMTO_ABORTIFHUNG | SMTO_BLOCK, 100, &dwResult) > 0) {
            len = static_cast<int>(dwResult);
        }
    }
    if (len <= 0) return L"HeroRecorder";
    if (len > 255) len = 255;

    std::wstring clean;
    for (int i = 0; i < len; ++i) {
        wchar_t c = titleBuf[i];
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' ||
            c == L'"' || c == L'<' || c == L'>' || c == L'|' || c == L'\r' || c == L'\n') {
            continue;
        }
        clean += c;
    }

    clean.erase(0, clean.find_first_not_of(L" \t"));
    clean.erase(clean.find_last_not_of(L" \t") + 1);

    if (clean.length() > 30) {
        clean = clean.substr(0, 30);
    }

    return clean.empty() ? L"HeroRecorder" : clean;
}

} // namespace

AudioPipeline::AudioPipeline() = default;

AudioPipeline::~AudioPipeline() {
    shutdown();
}

bool AudioPipeline::initialize(AudioDeviceManager* deviceManager) {
    deviceManager_ = deviceManager;
    if (!mixerNotifyEvent_) {
        mixerNotifyEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!mixerNotifyEvent_) {
            return false;
        }
    }
    return true;
}

void AudioPipeline::finalize_sync() {
    stop_recording();
    if (postProcessThread_.joinable()) {
        postProcessThread_.join();
    }
}

bool AudioPipeline::finalize_sync_with_timeout(std::chrono::milliseconds timeout) {
    stop_recording();
    if (!postProcessThread_.joinable()) {
        return true;
    }
    auto comp = postProcessCompletion_;
    if (comp) {
        std::unique_lock<std::mutex> lock(comp->mtx);
        if (comp->cv.wait_for(lock, timeout, [&comp]() { return comp->done; })) {
            lock.unlock();
            postProcessThread_.join();
            return true;
        }
        comp->ownerAlive = false;
    }
    postProcessThread_.detach();
    return false;
}

void AudioPipeline::shutdown() {
    if (auto comp = postProcessCompletion_) {
        std::lock_guard<std::mutex> lock(comp->mtx);
        comp->ownerAlive = false;
    }
    finalize_sync();
    micCapture_.reset();
    sysCapture_.reset();
    for (auto& c : perAppCaptures_) {
        c.reset();
    }
    perAppCount_ = 0;
    perAppActive_ = false;
    if (mixerNotifyEvent_) {
        CloseHandle(mixerNotifyEvent_);
        mixerNotifyEvent_ = nullptr;
    }
}

void AudioPipeline::set_state_callback(StateChangeCallback callback) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    stateCallback_ = std::move(callback);
}

void AudioPipeline::set_finished_callback(FinishedCallback callback) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    finishedCallback_ = std::move(callback);
}

void AudioPipeline::set_state(EngineState newState, const std::wstring& msg) {
    state_.store(newState, std::memory_order_release);
    StateChangeCallback cb;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        cb = stateCallback_;
    }
    if (cb) {
        cb(newState, msg);
    }
}

const VUMeterData& AudioPipeline::vu_meter() {
    if (micCapture_) {
        vuData_.micPeak.store(micCapture_->get_peak(), std::memory_order_relaxed);
    } else {
        vuData_.micPeak.store(0.0f, std::memory_order_relaxed);
    }
    if (perAppActive_ && perAppCount_ > 0) {
        float peak = 0.0f;
        for (size_t i = 0; i < perAppCount_; ++i) {
            if (perAppCaptures_[i]) {
                float p = perAppCaptures_[i]->get_peak();
                if (p > peak) peak = p;
            }
        }
        vuData_.sysPeak.store(peak, std::memory_order_relaxed);
    } else if (sysCapture_) {
        vuData_.sysPeak.store(sysCapture_->get_peak(), std::memory_order_relaxed);
    } else {
        vuData_.sysPeak.store(0.0f, std::memory_order_relaxed);
    }
    return vuData_;
}

PipelineStats AudioPipeline::get_stats() const {
    PipelineStats stats;
    stats.micFramesCaptured = totalMicFrames_.load(std::memory_order_relaxed);
    stats.sysFramesCaptured = totalSysFrames_.load(std::memory_order_relaxed);
    stats.micFramesWritten = totalMixedFrames_.load(std::memory_order_relaxed);
    stats.sysFramesWritten = totalMixedFrames_.load(std::memory_order_relaxed);
    stats.droppedPackets = driftDrops_.load(std::memory_order_relaxed);

    if (state_.load(std::memory_order_relaxed) == EngineState::Recording ||
        state_.load(std::memory_order_relaxed) == EngineState::Paused ||
        state_.load(std::memory_order_relaxed) == EngineState::Stopping) {
        auto now = std::chrono::steady_clock::now();
        auto dur = now - recordingStartTime_ - totalPausedDuration_;
        stats.durationSeconds = std::chrono::duration<double>(dur).count();
    }
    return stats;
}

void AudioPipeline::set_live_volumes(int micVol, int sysVol, int micBoostDb) {
    float mGain = std::clamp(micVol, 0, 200) / 100.0f;
    if (micBoostDb > 0) {
        mGain *= std::pow(10.0f, micBoostDb / 20.0f);
    }
    float sGain = std::clamp(sysVol, 0, 200) / 100.0f;
    liveMicGain_.store(mGain, std::memory_order_release);
    liveSysGain_.store(sGain, std::memory_order_release);
}

void AudioPipeline::set_live_denoise(bool enable, int strength) {
    int st = std::clamp(strength, 0, 100);
    liveDenoiseStrength_.store(st, std::memory_order_release);

    if (enable && (is_recording() || is_paused())) {
        std::lock_guard<std::mutex> lock(rnnoiseMutex_);
        if (!rnnoiseInitialized_ || rnnoise_.sample_rate() != activeSampleRate_) {
            rnnoiseFallbackActive_ = !rnnoise_.initialize(activeSampleRate_);
            rnnoiseInitialized_ = true;
        }
        rnnoise_.set_strength(st);
        liveDenoise_.store(true, std::memory_order_release);
        return;
    }

    liveDenoise_.store(enable, std::memory_order_release);
    std::lock_guard<std::mutex> lock(rnnoiseMutex_);
    rnnoise_.set_strength(st);
}

void AudioPipeline::on_mic_audio_frame(const float* stereoSamples, uint32_t frameCount) {
    if (!isStreamingActive_.load(std::memory_order_relaxed) || isStreamingPaused_.load(std::memory_order_relaxed)) {
        return;
    }
    micRingBuffer_.write(stereoSamples, static_cast<size_t>(frameCount) * 2);
    totalMicFrames_.fetch_add(frameCount, std::memory_order_relaxed);
    if (mixerNotifyEvent_) {
        SetEvent(mixerNotifyEvent_);
    }
}

void AudioPipeline::on_sys_audio_frame(const float* stereoSamples, uint32_t frameCount) {
    if (!isStreamingActive_.load(std::memory_order_relaxed) || isStreamingPaused_.load(std::memory_order_relaxed)) {
        return;
    }
    sysRingBuffer_.write(stereoSamples, static_cast<size_t>(frameCount) * 2);
    totalSysFrames_.fetch_add(frameCount, std::memory_order_relaxed);
    if (mixerNotifyEvent_) {
        SetEvent(mixerNotifyEvent_);
    }
}

void AudioPipeline::on_per_app_audio_frame(size_t clientIndex, const float* stereoSamples, uint32_t frameCount) {
    if (!isStreamingActive_.load(std::memory_order_relaxed) || isStreamingPaused_.load(std::memory_order_relaxed)) {
        return;
    }
    if (clientIndex >= kMaxPerAppClients) {
        return;
    }
    perAppRingBuffers_[clientIndex].write(stereoSamples, static_cast<size_t>(frameCount) * 2);
    if (mixerNotifyEvent_) {
        SetEvent(mixerNotifyEvent_);
    }
}

void AudioPipeline::mixer_thread_proc() {
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (!mmcss) mmcss = AvSetMmThreadCharacteristicsW(L"Audio", &taskIndex);
    if (mmcss) AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_CRITICAL);

    RecordMode mode = currentSettings_.get_record_mode();
    bool hasMic = (mode == RecordMode::MicAndSystem || mode == RecordMode::MicOnly);
    bool hasSys = (mode == RecordMode::MicAndSystem || mode == RecordMode::SystemOnly);
    bool separate = currentSettings_.separateTracks && hasMic && hasSys;

    uint32_t sr = currentSettings_.sampleRate;
    if (sr < 16000 || sr > 48000) sr = 48000;

    // Strict 10ms Frame Chunking (480 frames at 48kHz, 320 at 32kHz, etc.)
    const size_t kChunkFrames = sr / 100;
    const size_t kChunkSamples = kChunkFrames * 2; // Stereo interleaved samples

    std::vector<float> mixBlock(kChunkSamples, 0.0f);
    std::vector<float> micBlock(kChunkSamples, 0.0f);
    std::vector<float> sysBlock(kChunkSamples, 0.0f);
    std::vector<float> sysInputFifo;
    sysInputFifo.reserve(kChunkSamples * 4);
    std::vector<float> rawSys;
    rawSys.reserve(kChunkSamples * 4);
    std::vector<float> dropScratch;
    dropScratch.reserve(kChunkSamples * 16);
    std::vector<float> perAppScratch;
    perAppScratch.reserve(kChunkSamples * 4);

    const bool usePerApp = perAppActive_ && perAppCount_ > 0;
    std::array<LockFreeAudioBuffer<131072>*, kMaxPerAppClients> perAppBufPtrs{};
    for (size_t i = 0; i < perAppCount_; ++i) {
        perAppBufPtrs[i] = &perAppRingBuffers_[i];
    }
    FixedStereoDelayLine perAppMicDelayLine;
    if (usePerApp && hasMic) {
        perAppMicDelayLine.configure(currentSettings_.perAppMicDelayMs, sr);
    }

    // Adaptive PI drift compensation parameters (Mic + System mode):
    // Target 30 ms pre-pull occupancy (= 20 ms remaining after each 10 ms pull) with +/-10 ms deadband
    // ([20 ms, 40 ms] pre-pull = [10 ms, 30 ms] post-pull) so the buffer never starves to 0 ms,
    // startup stays well-behaved, and long-term crystal drift stays bounded over multi-hour sessions.
    const size_t targetOccupancyFrames = kChunkFrames * 3; // 30 ms pre-pull (20 ms post-pull)
    const size_t toleranceFrames = kChunkFrames;           // +/-10 ms deadband
    const size_t targetOccupancySamples = targetOccupancyFrames * 2;
    double integralTerm = 0.0;
    double smoothedRatio = 1.0;
    bool wasPaused = false;

    while (isStreamingActive_.load(std::memory_order_relaxed)) {
        // OBS Studio Hardware-Driven Wait: Pure event wait on incoming audio packets
        DWORD waitRes = WaitForSingleObject(mixerNotifyEvent_, 20);
        (void)waitRes;

        if (!isStreamingActive_.load(std::memory_order_relaxed)) {
            break;
        }

        if (mainWavWriter_.has_write_error() || micWavWriter_.has_write_error() || sysWavWriter_.has_write_error()) {
            diskWriteError_.store(true, std::memory_order_release);
            isStreamingActive_.store(false, std::memory_order_release);
            break;
        }

        bool micInvalid = (micCapture_ && micCapture_->is_device_invalidated());
        bool sysInvalid = false;
        if (usePerApp) {
            // An exited app contributes silence and does not stop recording.
            // Only a real device invalidation across active clients stops recording.
            size_t liveClients = 0;
            size_t invalidatedClients = 0;
            for (size_t i = 0; i < perAppCount_; ++i) {
                if (perAppCaptures_[i] && !perAppCaptures_[i]->is_process_exited()) {
                    ++liveClients;
                    if (perAppCaptures_[i]->is_device_invalidated()) {
                        ++invalidatedClients;
                    }
                }
            }
            sysInvalid = (liveClients > 0 && invalidatedClients == liveClients);
        } else {
            sysInvalid = (sysCapture_ && sysCapture_->is_device_invalidated());
        }
        if (micInvalid || sysInvalid) {
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                deviceDisconnectMessage_ = micInvalid
                    ? L"Microphone disconnected, recording stopped and saved"
                    : L"System audio device disconnected, recording stopped and saved";
            }
            isStreamingActive_.store(false, std::memory_order_release);
            break;
        }

        if (isStreamingPaused_.load(std::memory_order_relaxed)) {
            // Drain any residual pre-pause frames from the consumer side (SPSC-safe)
            // so resume starts cleanly aligned without stale pre-pause audio.
            auto drain_buf = [&](LockFreeAudioBuffer<131072>& rb) {
                while (rb.available_read() > 0) {
                    if (rb.read(dropScratch.data(), dropScratch.capacity()) == 0) break;
                }
            };
            if (dropScratch.size() < kChunkSamples) dropScratch.resize(kChunkSamples, 0.0f);
            drain_buf(micRingBuffer_);
            drain_buf(sysRingBuffer_);
            for (size_t c = 0; c < perAppCount_; ++c) {
                drain_buf(perAppRingBuffers_[c]);
            }
            if (!wasPaused) {
                sysInputFifo.clear();
                perAppMicDelayLine.clear();
                wasPaused = true;
            }
            continue;
        }
        wasPaused = false;

        float micGain = liveMicGain_.load(std::memory_order_relaxed);
        float sysGain = liveSysGain_.load(std::memory_order_relaxed);
        bool denoise = liveDenoise_.load(std::memory_order_relaxed);
        int denoiseStr = liveDenoiseStrength_.load(std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(rnnoiseMutex_);
            rnnoise_.set_strength(denoiseStr);
        }

        if (hasMic) {
            // Master Clock = Microphone hardware audio stream
            while (micRingBuffer_.available_read() >= kChunkSamples) {
                std::fill(micBlock.begin(), micBlock.end(), 0.0f);
                std::fill(sysBlock.begin(), sysBlock.end(), 0.0f);

                size_t readMic = micRingBuffer_.read(micBlock.data(), kChunkSamples);
                if (readMic > 0 && micGain != 1.0f) {
                    for (size_t i = 0; i < readMic; ++i) {
                        micBlock[i] *= micGain;
                    }
                }
                if (usePerApp) {
                    perAppMicDelayLine.process_in_place(micBlock.data(), kChunkFrames);
                }

                if (hasSys) {
                    if (usePerApp) {
                        // Per-client overflow safeguard (> 80% full) without letting one fast app steer drift.
                        for (size_t c = 0; c < perAppCount_; ++c) {
                            size_t cAvail = perAppRingBuffers_[c].available_read();
                            if (cAvail > 104857) {
                                size_t excess = ((cAvail - targetOccupancySamples) / 2) * 2;
                                if (dropScratch.size() < excess) dropScratch.resize(excess);
                                size_t dropped = perAppRingBuffers_[c].read(dropScratch.data(), excess);
                                driftDrops_.fetch_add(dropped / 2, std::memory_order_relaxed);
                            }
                        }

                        sysDriftResampler_.set_custom_ratio(smoothedRatio);
                        const uint32_t reqTotalFrames = sysDriftResampler_.required_input_frames(static_cast<uint32_t>(kChunkFrames));
                        const size_t bufferedFrames = sysInputFifo.size() / 2;
                        const size_t pullFrames = (reqTotalFrames > bufferedFrames) ? (reqTotalFrames - bufferedFrames) : 0;

                        size_t framesSummed = 0;
                        if (pullFrames > 0) {
                            const size_t pullSamples = pullFrames * 2;
                            if (rawSys.size() < pullSamples) rawSys.resize(pullSamples, 0.0f);
                            framesSummed = sum_client_audio_buffers(
                                perAppBufPtrs.data(), perAppCount_, pullFrames, rawSys.data(), perAppScratch);
                            totalSysFrames_.fetch_add(framesSummed, std::memory_order_relaxed);
                            if (framesSummed < pullFrames) {
                                driftInserts_.fetch_add(pullFrames - framesSummed, std::memory_order_relaxed);
                            }
                            sysInputFifo.insert(sysInputFifo.end(), rawSys.begin(), rawSys.begin() + pullSamples);
                        }

                        // PI drift controller driven from active summed frames (silent apps do not steer drift).
                        double errFrames = 0.0;
                        if (framesSummed > 0) {
                            size_t contribCount = 0;
                            size_t sumRemainingSamples = 0;
                            for (size_t c = 0; c < perAppCount_; ++c) {
                                size_t rem = perAppRingBuffers_[c].available_read();
                                if (rem > 0) {
                                    sumRemainingSamples += rem;
                                    ++contribCount;
                                }
                            }
                            size_t avgAvailFrames = framesSummed + ((contribCount > 0) ? (sumRemainingSamples / (2 * contribCount)) : 0);
                            if (avgAvailFrames > targetOccupancyFrames + toleranceFrames) {
                                errFrames = static_cast<double>(avgAvailFrames - (targetOccupancyFrames + toleranceFrames));
                            } else if (avgAvailFrames < targetOccupancyFrames - toleranceFrames) {
                                errFrames = -static_cast<double>((targetOccupancyFrames - toleranceFrames) - avgAvailFrames);
                            }
                        }

                        const double normErr = errFrames / static_cast<double>(targetOccupancyFrames);
                        const double pTerm = std::clamp(normErr * 0.002, -0.002, 0.002);
                        integralTerm = std::clamp(integralTerm + normErr * 0.000002, -0.001, 0.001);
                        const double targetRatio = std::clamp(1.0 + pTerm + integralTerm, 0.998, 1.002);

                        smoothedRatio = smoothedRatio * 0.98 + targetRatio * 0.02;
                        currentDriftRatio_.store(smoothedRatio, std::memory_order_relaxed);
                        sysDriftResampler_.set_custom_ratio(smoothedRatio);

                        sysDriftResampler_.process_fixed_output(
                            sysInputFifo, static_cast<uint32_t>(kChunkFrames), sysBlock.data());

                        if (sysGain != 1.0f) {
                            for (size_t i = 0; i < kChunkSamples; ++i) {
                                sysBlock[i] *= sysGain;
                            }
                        }
                    } else {
                        size_t sysAvail = sysRingBuffer_.available_read();

                        // Gross desynchronization safeguard (> 80% full = > 104857 samples)
                        if (sysAvail > 104857) {
                            size_t excess = ((sysAvail - targetOccupancySamples) / 2) * 2;
                            if (dropScratch.size() < excess) dropScratch.resize(excess);
                            size_t dropped = sysRingBuffer_.read(dropScratch.data(), excess);
                            driftDrops_.fetch_add(dropped / 2, std::memory_order_relaxed);
                            sysAvail = sysRingBuffer_.available_read();
                        }

                        // Adaptive PI drift ratio calculation (20 ms target, +/-10 ms deadband, +/-0.2% max)
                        const size_t sysAvailFrames = (sysAvail + sysInputFifo.size()) / 2;
                        double errFrames = 0.0;
                        if (sysAvailFrames > targetOccupancyFrames + toleranceFrames) {
                            errFrames = static_cast<double>(sysAvailFrames - (targetOccupancyFrames + toleranceFrames));
                        } else if (sysAvailFrames < targetOccupancyFrames - toleranceFrames) {
                            errFrames = -static_cast<double>((targetOccupancyFrames - toleranceFrames) - sysAvailFrames);
                        }

                        const double normErr = errFrames / static_cast<double>(targetOccupancyFrames);
                        const double pTerm = std::clamp(normErr * 0.002, -0.002, 0.002);
                        integralTerm = std::clamp(integralTerm + normErr * 0.000002, -0.001, 0.001);
                        const double targetRatio = std::clamp(1.0 + pTerm + integralTerm, 0.998, 1.002);

                        smoothedRatio = smoothedRatio * 0.98 + targetRatio * 0.02;
                        currentDriftRatio_.store(smoothedRatio, std::memory_order_relaxed);
                        sysDriftResampler_.set_custom_ratio(smoothedRatio);

                        const uint32_t reqTotalFrames = sysDriftResampler_.required_input_frames(static_cast<uint32_t>(kChunkFrames));
                        const size_t bufferedFrames = sysInputFifo.size() / 2;
                        const size_t pullFrames = (reqTotalFrames > bufferedFrames) ? (reqTotalFrames - bufferedFrames) : 0;

                        if (pullFrames > 0) {
                            const size_t pullSamples = pullFrames * 2;
                            if (rawSys.size() < pullSamples) rawSys.resize(pullSamples, 0.0f);
                            size_t readSys = sysRingBuffer_.read(rawSys.data(), pullSamples);
                            if (readSys < pullSamples) {
                                std::fill(rawSys.begin() + readSys, rawSys.begin() + pullSamples, 0.0f);
                                driftInserts_.fetch_add((pullSamples - readSys) / 2, std::memory_order_relaxed);
                            }
                            sysInputFifo.insert(sysInputFifo.end(), rawSys.begin(), rawSys.begin() + pullSamples);
                        }

                        sysDriftResampler_.process_fixed_output(
                            sysInputFifo, static_cast<uint32_t>(kChunkFrames), sysBlock.data());

                        if (sysGain != 1.0f) {
                            for (size_t i = 0; i < kChunkSamples; ++i) {
                                sysBlock[i] *= sysGain;
                            }
                        }
                    }
                }

                if (denoise) {
                    std::lock_guard<std::mutex> lock(rnnoiseMutex_);
                    rnnoise_.process(micBlock.data(), static_cast<uint32_t>(kChunkFrames));
                }

                for (size_t i = 0; i < kChunkSamples; ++i) {
                    mixBlock[i] = AudioSoftLimiter::limit(micBlock[i] + sysBlock[i]);
                }

                mainWavWriter_.write_frames(mixBlock.data(), static_cast<uint32_t>(kChunkFrames));

                if (separate) {
                    if (micWavWriter_.is_open()) {
                        for (size_t i = 0; i < kChunkSamples; ++i) {
                            micBlock[i] = AudioSoftLimiter::limit(micBlock[i]);
                        }
                        micWavWriter_.write_frames(micBlock.data(), static_cast<uint32_t>(kChunkFrames));
                    }
                    if (sysWavWriter_.is_open()) sysWavWriter_.write_frames(sysBlock.data(), static_cast<uint32_t>(kChunkFrames));
                }

                totalMixedFrames_.fetch_add(kChunkFrames, std::memory_order_relaxed);
            }
        } else if (hasSys) {
            // System Only mode: Sys is Master Clock
            // 1. Drain available real packets
            if (usePerApp) {
                auto hasPerAppChunk = [&]() -> bool {
                    for (size_t c = 0; c < perAppCount_; ++c) {
                        if (perAppRingBuffers_[c].available_read() >= kChunkSamples) return true;
                    }
                    return false;
                };
                while (hasPerAppChunk()) {
                    size_t framesSummed = sum_client_audio_buffers(
                        perAppBufPtrs.data(), perAppCount_, kChunkFrames, sysBlock.data(), perAppScratch);
                    totalSysFrames_.fetch_add(framesSummed, std::memory_order_relaxed);
                    if (sysGain != 1.0f) {
                        for (size_t i = 0; i < kChunkSamples; ++i) {
                            sysBlock[i] *= sysGain;
                        }
                    }
                    mainWavWriter_.write_frames(sysBlock.data(), static_cast<uint32_t>(kChunkFrames));
                    totalMixedFrames_.fetch_add(kChunkFrames, std::memory_order_relaxed);
                }
            } else {
                while (sysRingBuffer_.available_read() >= kChunkSamples) {
                    std::fill(sysBlock.begin(), sysBlock.end(), 0.0f);

                    size_t readSys = sysRingBuffer_.read(sysBlock.data(), kChunkSamples);
                    if (readSys > 0 && sysGain != 1.0f) {
                        for (size_t i = 0; i < readSys; ++i) {
                            sysBlock[i] *= sysGain;
                        }
                    }

                    mainWavWriter_.write_frames(sysBlock.data(), static_cast<uint32_t>(kChunkFrames));
                    totalMixedFrames_.fetch_add(kChunkFrames, std::memory_order_relaxed);
                }
            }

            // 2. Monotonic QPC anchor: reconcile missing silence frames according to wall-clock time
            LARGE_INTEGER qpcNow;
            QueryPerformanceCounter(&qpcNow);
            int64_t activeTicks = qpcNow.QuadPart - qpcMixerStart_.QuadPart - qpcMixerPausedTicks_.load(std::memory_order_acquire);
            if (activeTicks > 0 && qpcFreq_.QuadPart > 0) {
                uint64_t expectedFrames = static_cast<uint64_t>((static_cast<double>(activeTicks) * sr) / qpcFreq_.QuadPart);
                uint64_t currentFrames = totalMixedFrames_.load(std::memory_order_relaxed);
                if (expectedFrames > currentFrames) {
                    uint64_t missingFrames = expectedFrames - currentFrames;
                    std::fill(sysBlock.begin(), sysBlock.end(), 0.0f);
                    while (missingFrames > 0 && isStreamingActive_.load(std::memory_order_relaxed)) {
                        uint32_t framesToWrite = static_cast<uint32_t>(std::min<uint64_t>(missingFrames, kChunkFrames));
                        if (!mainWavWriter_.write_frames(sysBlock.data(), framesToWrite) || mainWavWriter_.has_write_error()) {
                            diskWriteError_.store(true, std::memory_order_release);
                            isStreamingActive_.store(false, std::memory_order_release);
                            break;
                        }
                        totalMixedFrames_.fetch_add(framesToWrite, std::memory_order_relaxed);
                        missingFrames -= framesToWrite;
                    }
                }
            }
        }
    }

    // Drain remaining buffered frames on shutdown in exact kChunkFrames increments
    while (!diskWriteError_.load(std::memory_order_acquire)) {
        size_t micAvail = hasMic ? micRingBuffer_.available_read() : 0;
        size_t sysAvail = 0;
        if (hasSys) {
            if (usePerApp) {
                for (size_t c = 0; c < perAppCount_; ++c) {
                    size_t a = perAppRingBuffers_[c].available_read();
                    if (a > sysAvail) sysAvail = a;
                }
            } else {
                sysAvail = sysRingBuffer_.available_read();
            }
        }
        if (micAvail == 0 && sysAvail == 0) break;

        std::fill(micBlock.begin(), micBlock.end(), 0.0f);
        std::fill(sysBlock.begin(), sysBlock.end(), 0.0f);

        float micGain = liveMicGain_.load(std::memory_order_relaxed);
        float sysGain = liveSysGain_.load(std::memory_order_relaxed);

        if (hasMic && micAvail > 0) {
            size_t readMic = micRingBuffer_.read(micBlock.data(), kChunkSamples);
            if (readMic > 0 && micGain != 1.0f) {
                for (size_t i = 0; i < readMic; ++i) micBlock[i] *= micGain;
            }
            if (readMic < kChunkSamples) {
                std::fill(micBlock.begin() + readMic, micBlock.end(), 0.0f);
            }
            if (usePerApp) {
                perAppMicDelayLine.process_in_place(micBlock.data(), kChunkFrames);
            }
        }

        if (hasSys && sysAvail > 0) {
            if (usePerApp) {
                size_t framesSummed = sum_client_audio_buffers(
                    perAppBufPtrs.data(), perAppCount_, kChunkFrames, sysBlock.data(), perAppScratch);
                totalSysFrames_.fetch_add(framesSummed, std::memory_order_relaxed);
                if (sysGain != 1.0f) {
                    for (size_t i = 0; i < kChunkSamples; ++i) sysBlock[i] *= sysGain;
                }
            } else {
                size_t readSys = sysRingBuffer_.read(sysBlock.data(), kChunkSamples);
                if (readSys > 0 && sysGain != 1.0f) {
                    for (size_t i = 0; i < readSys; ++i) sysBlock[i] *= sysGain;
                }
                if (readSys < kChunkSamples) {
                    std::fill(sysBlock.begin() + readSys, sysBlock.end(), 0.0f);
                }
            }
        }

        for (size_t i = 0; i < kChunkSamples; ++i) {
            mixBlock[i] = AudioSoftLimiter::limit(micBlock[i] + sysBlock[i]);
        }

        mainWavWriter_.write_frames(mixBlock.data(), static_cast<uint32_t>(kChunkFrames));
        if (separate) {
            if (micWavWriter_.is_open()) {
                for (size_t i = 0; i < kChunkSamples; ++i) {
                    micBlock[i] = AudioSoftLimiter::limit(micBlock[i]);
                }
                micWavWriter_.write_frames(micBlock.data(), static_cast<uint32_t>(kChunkFrames));
            }
            if (sysWavWriter_.is_open()) sysWavWriter_.write_frames(sysBlock.data(), static_cast<uint32_t>(kChunkFrames));
        }
        totalMixedFrames_.fetch_add(kChunkFrames, std::memory_order_relaxed);
    }

    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    if (SUCCEEDED(hrCo)) CoUninitialize();
}

bool AudioPipeline::start_recording(const AppSettings& settings) {
    EngineState expected = EngineState::Idle;
    if (!state_.compare_exchange_strong(expected, EngineState::Starting,
                                        std::memory_order_acq_rel, std::memory_order_acquire)) {
        if (expected != EngineState::Error ||
            !state_.compare_exchange_strong(expected, EngineState::Starting,
                                            std::memory_order_acq_rel, std::memory_order_acquire)) {
            return false;
        }
    }

    if (!deviceManager_ || !mixerNotifyEvent_) {
        set_state(EngineState::Error, L"Audio pipeline not initialized.");
        return false;
    }

    if (mixerThread_.joinable()) mixerThread_.join();
    if (postProcessThread_.joinable()) postProcessThread_.join();

    // Bug (b): Explicitly stop+destroy prior capture objects before resetting buffers.
    // This ensures no lingering capture callback can write to the buffer after reset().
    micCapture_.reset();
    sysCapture_.reset();
    for (auto& c : perAppCaptures_) {
        c.reset();
    }
    perAppCount_ = 0;
    perAppActive_ = false;
    std::atomic_thread_fence(std::memory_order_seq_cst);

    currentSettings_ = settings;
    vuData_.reset();
    totalMicFrames_.store(0, std::memory_order_relaxed);
    totalSysFrames_.store(0, std::memory_order_relaxed);
    totalMixedFrames_.store(0, std::memory_order_relaxed);
    driftInserts_.store(0, std::memory_order_relaxed);
    driftDrops_.store(0, std::memory_order_relaxed);
    currentDriftRatio_.store(1.0, std::memory_order_relaxed);
    diskWriteError_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        deviceDisconnectMessage_.clear();
    }
    totalPausedDuration_ = std::chrono::steady_clock::duration::zero();

    uint32_t targetSr = (settings.sampleRate >= 16000 && settings.sampleRate <= 48000) ? settings.sampleRate : 48000;
    activeSampleRate_ = targetSr;
    sysDriftResampler_.reset(targetSr, targetSr, 2);
    QueryPerformanceFrequency(&qpcFreq_);
    QueryPerformanceCounter(&qpcMixerStart_);
    qpcMixerPauseStart_.QuadPart = 0;
    qpcMixerPausedTicks_.store(0, std::memory_order_release);

    set_live_volumes(settings.micVolume, settings.systemVolume, settings.micBoostDb);
    set_live_denoise(settings.enableDenoise, settings.denoiseStrength);

    micRingBuffer_.reset();
    sysRingBuffer_.reset();
    for (auto& rb : perAppRingBuffers_) {
        rb.reset();
    }

    RecordMode mode = settings.get_record_mode();
    bool useMic = (mode == RecordMode::MicAndSystem || mode == RecordMode::MicOnly);
    bool useSys = (mode == RecordMode::MicAndSystem || mode == RecordMode::SystemOnly);

    // Initialize win-rnnoise voice noise suppression only when mic is used and denoise is on
    {
        std::lock_guard<std::mutex> lock(rnnoiseMutex_);
        rnnoiseFallbackActive_ = false;
        rnnoiseInitialized_ = false;
        if (useMic && settings.enableDenoise) {
            if (!rnnoise_.initialize(targetSr)) {
                rnnoiseFallbackActive_ = true;
            }
            rnnoise_.set_strength(settings.denoiseStrength);
            rnnoiseInitialized_ = true;
        }
    }

    NativeContainerFormat requestedFormat = NativeContainerFormat::MP3;
    std::wstring requestedExt = L"mp3";
    std::wstring requestedFormatName = L"MP3";
    if (settings.format == L"AAC") {
        requestedFormat = NativeContainerFormat::AAC;
        requestedExt = L"m4a";
        requestedFormatName = L"AAC";
    } else if (settings.format == L"WAV") {
        requestedFormat = NativeContainerFormat::WAV;
        requestedExt = L"wav";
        requestedFormatName = L"WAV";
    }

    bool encoderAvailable = MfAudioWriter::is_encoder_available(requestedFormat);
    OutputFormatDecision formatDecision = decide_output_format(requestedExt, encoderAvailable);

    encoderFallbackActive_ = formatDecision.fellBack;
    encoderFallbackMessage_.clear();

    AppSettings effectiveSettings = settings;
    if (formatDecision.fellBack) {
        targetFormat_ = NativeContainerFormat::WAV;
        effectiveSettings.format = L"WAV";
        currentSettings_.format = L"WAV";
        encoderFallbackMessage_ = requestedFormatName + L" encoder unavailable, saving as WAV";
    } else {
        targetFormat_ = requestedFormat;
    }

    std::wstring customTitle;
    if (effectiveSettings.filenamePattern.find(L"{title}") != std::wstring::npos) {
        customTitle = get_foreground_window_title_clean();
    }
    RecordingPaths recPaths = AppSettings::resolve_recording_paths(effectiveSettings, customTitle, false);

    targetBitrateKbps_ = 192;
    if (!settings.bitrate.empty()) {
        try {
            targetBitrateKbps_ = std::stoul(settings.bitrate);
        } catch (...) {
            targetBitrateKbps_ = 192;
        }
    }

    finalOutputPath_ = recPaths.mainPath;
    tempMainWavPath_ = recPaths.tempMainWav;

    if (!mainWavWriter_.open(tempMainWavPath_, targetSr, 2, false)) {
        {
        std::lock_guard<std::mutex> lock(rnnoiseMutex_);
        rnnoise_.shutdown();
        rnnoiseInitialized_ = false;
    }
        set_state(EngineState::Error, L"Failed to create output audio writer for: " + tempMainWavPath_);
        return false;
    }

    // Separate tracks if requested
    if (settings.separateTracks && useMic && useSys) {
        micTrackPath_ = recPaths.micPath;
        sysTrackPath_ = recPaths.sysPath;
        tempMicWavPath_ = recPaths.tempMicWav;
        tempSysWavPath_ = recPaths.tempSysWav;

        if (!micWavWriter_.open(tempMicWavPath_, targetSr, 2, false) ||
            !sysWavWriter_.open(tempSysWavPath_, targetSr, 2, false)) {
            mainWavWriter_.close();
            micWavWriter_.close();
            sysWavWriter_.close();
            {
        std::lock_guard<std::mutex> lock(rnnoiseMutex_);
        rnnoise_.shutdown();
        rnnoiseInitialized_ = false;
    }
            set_state(EngineState::Error, L"Failed to create separate track audio writers.");
            return false;
        }
    } else {
        micTrackPath_.clear();
        sysTrackPath_.clear();
        tempMicWavPath_.clear();
        tempSysWavPath_.clear();
    }

    // Initialize Devices
    if (useMic) {
        AudioDevice micDev = deviceManager_->get_device_by_id(settings.lastMicDevice, true);
        ComPtr<IMMDevice> dev;
        ComPtr<IMMDeviceEnumerator> enumerator;
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                         __uuidof(IMMDeviceEnumerator), (void**)enumerator.GetAddressOf());
        if (enumerator) {
            if (!micDev.id.empty()) {
                HRESULT hrDev = enumerator->GetDevice(micDev.id.c_str(), dev.GetAddressOf());
                if (FAILED(hrDev) || !dev) {
                    enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, dev.GetAddressOf());
                }
            } else {
                enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, dev.GetAddressOf());
            }
        }

        if (dev) {
            micCapture_ = std::make_unique<WasapiStreamCapture>(false, micDev.id);
            if (!micCapture_->initialize(dev.Get(), [this](const float* s, uint32_t c) {
                on_mic_audio_frame(s, c);
            }, L"", targetSr)) {
                micCapture_.reset();
                mainWavWriter_.close();
                micWavWriter_.close();
                sysWavWriter_.close();
                {
        std::lock_guard<std::mutex> lock(rnnoiseMutex_);
        rnnoise_.shutdown();
        rnnoiseInitialized_ = false;
    }
                set_state(EngineState::Error, L"Failed to initialize Microphone capture.");
                return false;
            }
        }
    }

    if (useSys) {
        AudioDevice sysDev = deviceManager_->get_device_by_id(settings.lastSysDevice, false);
        ComPtr<IMMDevice> dev;
        ComPtr<IMMDeviceEnumerator> enumerator;
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                         __uuidof(IMMDeviceEnumerator), (void**)enumerator.GetAddressOf());
        if (enumerator) {
            if (!sysDev.id.empty()) {
                HRESULT hrDev = enumerator->GetDevice(sysDev.id.c_str(), dev.GetAddressOf());
                if (FAILED(hrDev) || !dev) {
                    enumerator->GetDefaultAudioEndpoint(eRender, eConsole, dev.GetAddressOf());
                }
            } else {
                enumerator->GetDefaultAudioEndpoint(eRender, eConsole, dev.GetAddressOf());
            }
        }

        bool usePerAppSelected = false;
        if (dev && settings.captureScope == L"apps" && !settings.captureApps.empty() && is_process_loopback_runtime_supported()) {
            auto runningApps = enumerate_running_capture_candidates(dev.Get());
            CaptureSelectionResult sel = resolve_capture_selection(settings.captureApps, runningApps);
            if (sel.scope == CaptureScope::PerApp && !sel.processIds.empty()) {
                size_t created = 0;
                for (uint32_t pid : sel.processIds) {
                    if (created >= kMaxPerAppClients) break;
                    auto client = std::make_unique<ProcessLoopbackCapture>();
                    size_t idx = created;
                    if (client->initialize(pid, [this, idx](const float* s, uint32_t c) {
                        on_per_app_audio_frame(idx, s, c);
                    }, targetSr)) {
                        perAppCaptures_[created] = std::move(client);
                        ++created;
                    }
                }
                if (created > 0) {
                    perAppCount_ = created;
                    perAppActive_ = true;
                    usePerAppSelected = true;
                }
            }
        }

        if (dev && !usePerAppSelected) {
            sysCapture_ = std::make_unique<WasapiStreamCapture>(true, sysDev.id);
            if (!sysCapture_->initialize(dev.Get(), [this](const float* s, uint32_t c) {
                on_sys_audio_frame(s, c);
            }, L"", targetSr)) {
                sysCapture_.reset();
                if (micCapture_) micCapture_.reset();
                mainWavWriter_.close();
                micWavWriter_.close();
                sysWavWriter_.close();
                {
        std::lock_guard<std::mutex> lock(rnnoiseMutex_);
        rnnoise_.shutdown();
        rnnoiseInitialized_ = false;
    }
                set_state(EngineState::Error, L"Failed to initialize System Audio capture.");
                return false;
            }
        }
    }

    isStreamingActive_.store(true, std::memory_order_release);
    isStreamingPaused_.store(false, std::memory_order_release);

    if (micCapture_ && !micCapture_->start()) {
        isStreamingActive_.store(false, std::memory_order_release);
        mainWavWriter_.close();
        micWavWriter_.close();
        sysWavWriter_.close();
        {
        std::lock_guard<std::mutex> lock(rnnoiseMutex_);
        rnnoise_.shutdown();
        rnnoiseInitialized_ = false;
    }
        set_state(EngineState::Error, L"Failed to start Microphone stream.");
        return false;
    }

    if (perAppActive_ && perAppCount_ > 0) {
        size_t startedClients = 0;
        for (size_t i = 0; i < perAppCount_; ++i) {
            if (perAppCaptures_[i] && perAppCaptures_[i]->start()) {
                ++startedClients;
            }
        }
        if (startedClients == 0) {
            for (size_t i = 0; i < perAppCount_; ++i) {
                if (perAppCaptures_[i]) perAppCaptures_[i]->stop();
            }
            if (micCapture_) micCapture_->stop();
            isStreamingActive_.store(false, std::memory_order_release);
            mainWavWriter_.close();
            micWavWriter_.close();
            sysWavWriter_.close();
            {
                std::lock_guard<std::mutex> lock(rnnoiseMutex_);
                rnnoise_.shutdown();
                rnnoiseInitialized_ = false;
            }
            set_state(EngineState::Error, L"Failed to start Per-App System Audio stream.");
            return false;
        }
    } else if (sysCapture_ && !sysCapture_->start()) {
        if (micCapture_) micCapture_->stop();
        isStreamingActive_.store(false, std::memory_order_release);
        mainWavWriter_.close();
        micWavWriter_.close();
        sysWavWriter_.close();
        {
        std::lock_guard<std::mutex> lock(rnnoiseMutex_);
        rnnoise_.shutdown();
        rnnoiseInitialized_ = false;
    }
        set_state(EngineState::Error, L"Failed to start System Audio stream.");
        return false;
    }

    mixerThread_ = std::thread(&AudioPipeline::mixer_thread_proc, this);

    recordingStartTime_ = std::chrono::steady_clock::now();
    set_state(EngineState::Recording, L"Recording");
    return true;
}

bool AudioPipeline::pause_recording() {
    EngineState expected = EngineState::Recording;
    if (!state_.compare_exchange_strong(expected, EngineState::Paused, std::memory_order_acq_rel)) {
        return false;
    }

    pauseStartTime_ = std::chrono::steady_clock::now();
    QueryPerformanceCounter(&qpcMixerPauseStart_);
    isStreamingPaused_.store(true, std::memory_order_release);
    if (micCapture_) micCapture_->pause();
    if (sysCapture_) sysCapture_->pause();
    for (size_t i = 0; i < perAppCount_; ++i) {
        if (perAppCaptures_[i]) perAppCaptures_[i]->pause();
    }

    set_state(EngineState::Paused, L"Paused");
    return true;
}

bool AudioPipeline::resume_recording() {
    EngineState expected = EngineState::Paused;
    if (!state_.compare_exchange_strong(expected, EngineState::Recording, std::memory_order_acq_rel)) {
        return false;
    }

    auto now = std::chrono::steady_clock::now();
    totalPausedDuration_ += (now - pauseStartTime_);

    LARGE_INTEGER qpcNow;
    QueryPerformanceCounter(&qpcNow);
    if (qpcMixerPauseStart_.QuadPart > 0 && qpcNow.QuadPart > qpcMixerPauseStart_.QuadPart) {
        qpcMixerPausedTicks_.fetch_add(qpcNow.QuadPart - qpcMixerPauseStart_.QuadPart, std::memory_order_acq_rel);
    }
    qpcMixerPauseStart_.QuadPart = 0;

    isStreamingPaused_.store(false, std::memory_order_release);
    if (micCapture_) micCapture_->resume();
    if (sysCapture_) sysCapture_->resume();
    for (size_t i = 0; i < perAppCount_; ++i) {
        if (perAppCaptures_[i]) perAppCaptures_[i]->resume();
    }

    set_state(EngineState::Recording, L"Recording");
    return true;
}

bool AudioPipeline::stop_recording() {
    EngineState expected = state_.load(std::memory_order_acquire);
    while (true) {
        if (expected == EngineState::Idle || expected == EngineState::Stopping || expected == EngineState::Starting) {
            return true;
        }
        if (expected == EngineState::Error) {
            if (state_.compare_exchange_strong(expected, EngineState::Idle,
                                               std::memory_order_acq_rel, std::memory_order_acquire)) {
                return true;
            }
            continue;
        }
        if (state_.compare_exchange_strong(expected, EngineState::Stopping,
                                           std::memory_order_acq_rel, std::memory_order_acquire)) {
            break;
        }
    }

    // Notify listeners of Stopping transition
    {
        StateChangeCallback cb;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            cb = stateCallback_;
        }
        if (cb) {
            cb(EngineState::Stopping, L"Finalizing...");
        }
    }

    isStreamingActive_.store(false, std::memory_order_release);

    if (micCapture_) micCapture_->stop();
    if (sysCapture_) sysCapture_->stop();
    for (size_t i = 0; i < perAppCount_; ++i) {
        if (perAppCaptures_[i]) perAppCaptures_[i]->stop();
    }

    if (mixerNotifyEvent_) {
        SetEvent(mixerNotifyEvent_);
    }

    if (mixerThread_.joinable()) {
        mixerThread_.join();
    }

    // Direct instantaneous finalization of raw WAV files (< 5ms)
    mainWavWriter_.close();
    micWavWriter_.close();
    sysWavWriter_.close();

    bool writeFailed = diskWriteError_.load(std::memory_order_acquire) ||
                       mainWavWriter_.has_write_error() ||
                       micWavWriter_.has_write_error() ||
                       sysWavWriter_.has_write_error();

    {
        std::lock_guard<std::mutex> lock(rnnoiseMutex_);
        rnnoise_.shutdown();
        rnnoiseInitialized_ = false;
    }

    if (writeFailed) {
        set_state(EngineState::Error, L"Disk write failed. Recording stopped.");
        return false;
    }

    if (targetFormat_ == NativeContainerFormat::WAV &&
        !currentSettings_.skipSilence &&
        !currentSettings_.normalizeAudio) {
        set_state(EngineState::Idle, L"Saved");
        FinishedCallback cb;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            cb = finishedCallback_;
        }
        if (cb) {
            cb(finalOutputPath_);
        }
        return true;
    }

    // Asynchronous Fast Post-Processing (silence skip / normalize / MP3 / AAC) in separate thread
    set_state(EngineState::Stopping,
              targetFormat_ == NativeContainerFormat::WAV
                  ? L"Post-processing audio..."
                  : (L"Converting to " + currentSettings_.format + L"..."));

    if (postProcessThread_.joinable()) {
        postProcessThread_.join();
    }

    std::wstring finalMain = finalOutputPath_;
    std::wstring finalMic = micTrackPath_;
    std::wstring finalSys = sysTrackPath_;
    std::wstring tempMain = tempMainWavPath_;
    std::wstring tempMic = tempMicWavPath_;
    std::wstring tempSys = tempSysWavPath_;
    NativeContainerFormat fmt = targetFormat_;
    uint32_t bitrate = targetBitrateKbps_;
    bool doSkipSilence = currentSettings_.skipSilence;
    bool doNormalize = currentSettings_.normalizeAudio;

    auto completion = std::make_shared<ThreadCompletion>();
    postProcessCompletion_ = completion;

    postProcessThread_ = std::thread([this, completion, finalMain, finalMic, finalSys, tempMain, tempMic, tempSys, fmt, bitrate, doSkipSilence, doNormalize]() {
        struct CompletionGuard {
            std::shared_ptr<ThreadCompletion> comp;
            ~CompletionGuard() {
                if (comp) {
                    {
                        std::lock_guard<std::mutex> lock(comp->mtx);
                        comp->done = true;
                    }
                    comp->cv.notify_all();
                }
            }
        } guard{completion};

        HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool conversionFailed = false;

        try {
            std::error_code ec;
            // 1. Post-process & Convert Main Track
            if (!tempMain.empty() && fs::exists(tempMain, ec) && !ec) {
                if (doSkipSilence || doNormalize) {
                    if (!post_process_wav(tempMain, doSkipSilence, doNormalize)) {
                        conversionFailed = true;
                    }
                }
                if (fmt != NativeContainerFormat::WAV) {
                    if (MfAudioWriter::convert_wav_to_compressed(tempMain, finalMain, fmt, bitrate)) {
                        std::error_code rmEc;
                        fs::remove(tempMain, rmEc);
                    } else {
                        conversionFailed = true;
                    }
                }
            }

            // 2. Post-process & Convert Separate Tracks if present
            ec.clear();
            if (!tempMic.empty() && fs::exists(tempMic, ec) && !ec) {
                if (doSkipSilence || doNormalize) {
                    post_process_wav(tempMic, doSkipSilence, doNormalize);
                }
                if (fmt != NativeContainerFormat::WAV) {
                    if (MfAudioWriter::convert_wav_to_compressed(tempMic, finalMic, fmt, bitrate)) {
                        std::error_code rmEc;
                        fs::remove(tempMic, rmEc);
                    }
                }
            }
            ec.clear();
            if (!tempSys.empty() && fs::exists(tempSys, ec) && !ec) {
                if (doSkipSilence || doNormalize) {
                    post_process_wav(tempSys, doSkipSilence, doNormalize);
                }
                if (fmt != NativeContainerFormat::WAV) {
                    if (MfAudioWriter::convert_wav_to_compressed(tempSys, finalSys, fmt, bitrate)) {
                        std::error_code rmEc;
                        fs::remove(tempSys, rmEc);
                    }
                }
            }
        } catch (...) {
            conversionFailed = true;
        }

        if (SUCCEEDED(hrCo)) {
            CoUninitialize();
        }

        {
            std::lock_guard<std::mutex> ownerLock(completion->mtx);
            if (!completion->ownerAlive) {
                return;
            }
        }

        if (conversionFailed) {
            set_state(EngineState::Error, L"Audio post-processing or conversion failed.");
            return;
        }

        set_state(EngineState::Idle, L"Saved");
        FinishedCallback cb;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            cb = finishedCallback_;
        }
        if (cb) {
            cb(finalMain);
        }
    });

    return true;
}

bool AudioPipeline::post_process_wav(const std::wstring& wavPath,
                                     bool skipSilence,
                                     bool normalizeAudio,
                                     float silenceThresholdDb,
                                     float targetPeakDb) {
    if (!skipSilence && !normalizeAudio) {
        return true;
    }

    auto parse_wav_chunks = [](FILE* f, WavHeader& outHdr, uint64_t& outDataBytes, bool& outBounded) -> bool {
        char riff[12]{};
        if (std::fread(riff, sizeof(riff), 1, f) != 1 ||
            std::memcmp(riff, "RIFF", 4) != 0 ||
            std::memcmp(riff + 8, "WAVE", 4) != 0) {
            return false;
        }
        bool foundFmt = false;
        bool foundData = false;
        outDataBytes = 0;
        outBounded = false;
        outHdr = WavHeader{};

        while (!foundData) {
            char id[4]{};
            uint32_t sz = 0;
            if (std::fread(id, 4, 1, f) != 1 || std::fread(&sz, sizeof(uint32_t), 1, f) != 1) {
                break;
            }
            if (std::memcmp(id, "fmt ", 4) == 0) {
                if (sz < 16) return false;
                uint8_t fmtBuf[16]{};
                if (std::fread(fmtBuf, 16, 1, f) != 1) return false;
                std::memcpy(&outHdr.audioFormat, fmtBuf + 0, 2);
                std::memcpy(&outHdr.numChannels, fmtBuf + 2, 2);
                std::memcpy(&outHdr.sampleRate, fmtBuf + 4, 4);
                std::memcpy(&outHdr.byteRate, fmtBuf + 8, 4);
                std::memcpy(&outHdr.blockAlign, fmtBuf + 12, 2);
                std::memcpy(&outHdr.bitsPerSample, fmtBuf + 14, 2);
                foundFmt = true;
                int64_t extra = static_cast<int64_t>(sz) - 16 + (sz & 1);
                if (extra > 0 && _fseeki64(f, extra, SEEK_CUR) != 0) return false;
            } else if (std::memcmp(id, "data", 4) == 0) {
                foundData = true;
                if (sz != 0xFFFFFFFFu) {
                    outBounded = true;
                    outDataBytes = static_cast<uint64_t>(sz);
                }
            } else {
                int64_t skip = static_cast<int64_t>(sz) + (sz & 1);
                if (skip > 0 && _fseeki64(f, skip, SEEK_CUR) != 0) return false;
            }
        }
        return foundFmt && foundData &&
               outHdr.audioFormat == 1 &&
               outHdr.bitsPerSample == 16 &&
               outHdr.numChannels > 0 &&
               outHdr.sampleRate > 0;
    };

    auto remove_no_throw = [](const std::wstring& p) {
        std::error_code ec;
        fs::remove(fs::path(p), ec);
    };

    FILE* fIn = nullptr;
    if (_wfopen_s(&fIn, wavPath.c_str(), L"rb") != 0 || !fIn) {
        return false;
    }

    WavHeader hdr{};
    uint64_t inDataBytesRemaining = 0;
    bool inBounded = false;
    if (!parse_wav_chunks(fIn, hdr, inDataBytesRemaining, inBounded)) {
        std::fclose(fIn);
        return false;
    }

    const uint32_t channels = hdr.numChannels;
    const uint32_t windowFrames = std::max<uint32_t>(1, hdr.sampleRate / 50); // 20ms window
    const size_t windowSamples = static_cast<size_t>(windowFrames) * channels;
    const float silenceThreshLin = std::pow(10.0f, silenceThresholdDb / 20.0f);
    constexpr int kHangoverWindows = 10; // 200ms hangover
    constexpr uint64_t kMaxWavDataBytes = 0xFFFFFF00ULL;

    std::wstring workPath = wavPath;
    std::wstring tempSkipPath = wavPath + L".skip.tmp";
    float maxAbs = 0.0f;

    if (skipSilence) {
        FILE* fOut = nullptr;
        if (_wfopen_s(&fOut, tempSkipPath.c_str(), L"wb") != 0 || !fOut) {
            std::fclose(fIn);
            return false;
        }
        WavHeader outHdr = hdr;
        outHdr.dataSize = 0;
        outHdr.riffSize = sizeof(WavHeader) - 8;
        bool ioOk = (std::fwrite(&outHdr, sizeof(WavHeader), 1, fOut) == 1);

        std::vector<int16_t> buf(windowSamples);
        uint64_t totalBytesWritten = 0;
        int hangover = 0;

        while (ioOk) {
            size_t toReadSamples = windowSamples;
            if (inBounded) {
                uint64_t remSamples = inDataBytesRemaining / sizeof(int16_t);
                if (remSamples == 0) break;
                toReadSamples = static_cast<size_t>(std::min<uint64_t>(remSamples, windowSamples));
            }
            size_t samplesRead = std::fread(buf.data(), sizeof(int16_t), toReadSamples, fIn);
            if (samplesRead == 0) break;
            if (inBounded) {
                inDataBytesRemaining -= static_cast<uint64_t>(samplesRead) * sizeof(int16_t);
            }

            double sumSq = 0.0;
            float winPeak = 0.0f;
            for (size_t i = 0; i < samplesRead; ++i) {
                float s = static_cast<float>(buf[i]) / 32768.0f;
                sumSq += static_cast<double>(s) * static_cast<double>(s);
                float a = std::abs(s);
                if (a > winPeak) winPeak = a;
            }
            float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(samplesRead)));

            bool keep = false;
            if (rms >= silenceThreshLin) {
                hangover = kHangoverWindows;
                keep = true;
            } else if (hangover > 0) {
                --hangover;
                keep = true;
            }

            if (keep) {
                uint64_t chunkBytes = static_cast<uint64_t>(samplesRead) * sizeof(int16_t);
                if (totalBytesWritten + chunkBytes > kMaxWavDataBytes) {
                    ioOk = false;
                    break;
                }
                if (winPeak > maxAbs) maxAbs = winPeak;
                if (std::fwrite(buf.data(), sizeof(int16_t), samplesRead, fOut) != samplesRead) {
                    ioOk = false;
                    break;
                }
                totalBytesWritten += chunkBytes;
            }
        }

        if (std::ferror(fIn) || std::ferror(fOut)) {
            ioOk = false;
        }

        if (ioOk) {
            outHdr.dataSize = static_cast<uint32_t>(totalBytesWritten);
            outHdr.riffSize = static_cast<uint32_t>((sizeof(WavHeader) - 8) + totalBytesWritten);
            if (_fseeki64(fOut, 0, SEEK_SET) != 0 ||
                std::fwrite(&outHdr, sizeof(WavHeader), 1, fOut) != 1 ||
                std::fflush(fOut) != 0) {
                ioOk = false;
            }
        }

        std::fclose(fOut);
        std::fclose(fIn);

        if (!ioOk) {
            remove_no_throw(tempSkipPath);
            return false;
        }

        if (!normalizeAudio) {
            BOOL moved = MoveFileExW(tempSkipPath.c_str(), wavPath.c_str(), MOVEFILE_REPLACE_EXISTING);
            if (!moved) {
                remove_no_throw(tempSkipPath);
                return false;
            }
            return true;
        }
        workPath = tempSkipPath;
    } else {
        // Scan for peak amplitude
        std::vector<int16_t> buf(windowSamples);
        while (true) {
            size_t toReadSamples = windowSamples;
            if (inBounded) {
                uint64_t remSamples = inDataBytesRemaining / sizeof(int16_t);
                if (remSamples == 0) break;
                toReadSamples = static_cast<size_t>(std::min<uint64_t>(remSamples, windowSamples));
            }
            size_t samplesRead = std::fread(buf.data(), sizeof(int16_t), toReadSamples, fIn);
            if (samplesRead == 0) break;
            if (inBounded) {
                inDataBytesRemaining -= static_cast<uint64_t>(samplesRead) * sizeof(int16_t);
            }
            for (size_t i = 0; i < samplesRead; ++i) {
                float a = std::abs(static_cast<float>(buf[i]) / 32768.0f);
                if (a > maxAbs) maxAbs = a;
            }
        }
        bool readErr = (std::ferror(fIn) != 0);
        std::fclose(fIn);
        if (readErr) return false;
    }

    // Peak normalization pass
    if (normalizeAudio) {
        const float targetPeakLin = std::pow(10.0f, targetPeakDb / 20.0f);
        if (maxAbs > 1e-5f) {
            float gain = std::min(targetPeakLin / maxAbs, 31.6228f); // cap at +30 dB
            if (std::abs(gain - 1.0f) > 1e-3f) {
                FILE* fSrc = nullptr;
                if (_wfopen_s(&fSrc, workPath.c_str(), L"rb") != 0 || !fSrc) {
                    if (skipSilence) remove_no_throw(tempSkipPath);
                    return false;
                }
                WavHeader srcHdr{};
                uint64_t srcBytesRemaining = 0;
                bool srcBounded = false;
                if (!parse_wav_chunks(fSrc, srcHdr, srcBytesRemaining, srcBounded)) {
                    std::fclose(fSrc);
                    if (skipSilence) remove_no_throw(tempSkipPath);
                    return false;
                }

                std::wstring tempNormPath = wavPath + L".norm.tmp";
                FILE* fDst = nullptr;
                if (_wfopen_s(&fDst, tempNormPath.c_str(), L"wb") != 0 || !fDst) {
                    std::fclose(fSrc);
                    if (skipSilence) remove_no_throw(tempSkipPath);
                    return false;
                }
                WavHeader dstHdr = srcHdr;
                dstHdr.dataSize = 0;
                dstHdr.riffSize = sizeof(WavHeader) - 8;
                bool ioOk = (std::fwrite(&dstHdr, sizeof(WavHeader), 1, fDst) == 1);

                std::vector<int16_t> buf(windowSamples);
                uint64_t normBytesWritten = 0;
                while (ioOk) {
                    size_t toReadSamples = windowSamples;
                    if (srcBounded) {
                        uint64_t remSamples = srcBytesRemaining / sizeof(int16_t);
                        if (remSamples == 0) break;
                        toReadSamples = static_cast<size_t>(std::min<uint64_t>(remSamples, windowSamples));
                    }
                    size_t samplesRead = std::fread(buf.data(), sizeof(int16_t), toReadSamples, fSrc);
                    if (samplesRead == 0) break;
                    if (srcBounded) {
                        srcBytesRemaining -= static_cast<uint64_t>(samplesRead) * sizeof(int16_t);
                    }
                    uint64_t chunkBytes = static_cast<uint64_t>(samplesRead) * sizeof(int16_t);
                    if (normBytesWritten + chunkBytes > kMaxWavDataBytes) {
                        ioOk = false;
                        break;
                    }
                    for (size_t i = 0; i < samplesRead; ++i) {
                        float scaled = static_cast<float>(buf[i]) * gain;
                        int32_t clamped = static_cast<int32_t>(std::lround(std::clamp(scaled, -32767.0f, 32767.0f)));
                        buf[i] = static_cast<int16_t>(clamped);
                    }
                    if (std::fwrite(buf.data(), sizeof(int16_t), samplesRead, fDst) != samplesRead) {
                        ioOk = false;
                        break;
                    }
                    normBytesWritten += chunkBytes;
                }

                if (std::ferror(fSrc) || std::ferror(fDst)) {
                    ioOk = false;
                }
                if (ioOk) {
                    dstHdr.dataSize = static_cast<uint32_t>(normBytesWritten);
                    dstHdr.riffSize = static_cast<uint32_t>((sizeof(WavHeader) - 8) + normBytesWritten);
                    if (_fseeki64(fDst, 0, SEEK_SET) != 0 ||
                        std::fwrite(&dstHdr, sizeof(WavHeader), 1, fDst) != 1 ||
                        std::fflush(fDst) != 0) {
                        ioOk = false;
                    }
                }

                std::fclose(fDst);
                std::fclose(fSrc);
                if (skipSilence) {
                    remove_no_throw(tempSkipPath);
                }
                if (!ioOk) {
                    remove_no_throw(tempNormPath);
                    return false;
                }
                BOOL moved = MoveFileExW(tempNormPath.c_str(), wavPath.c_str(), MOVEFILE_REPLACE_EXISTING);
                if (!moved) {
                    remove_no_throw(tempNormPath);
                    return false;
                }
                return true;
            }
        }
        if (skipSilence) {
            BOOL moved = MoveFileExW(tempSkipPath.c_str(), wavPath.c_str(), MOVEFILE_REPLACE_EXISTING);
            if (!moved) {
                remove_no_throw(tempSkipPath);
                return false;
            }
        }
    }

    return true;
}

} // namespace herorecorder
