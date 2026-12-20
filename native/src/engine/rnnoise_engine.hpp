#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "dsp_filter.hpp"
#include "resampler.hpp"
#include "rnnoise.h"

namespace herorecorder {

class RnnoiseEngine {
public:
    static constexpr size_t kFrameSize = 480;         // 10 ms at 48 kHz
    static constexpr size_t kFifoCapacity = 32768;    // 16384 stereo frames (>340 ms at 48 kHz)

    RnnoiseEngine() = default;
    ~RnnoiseEngine() {
        shutdown();
    }

    RnnoiseEngine(const RnnoiseEngine&) = delete;
    RnnoiseEngine& operator=(const RnnoiseEngine&) = delete;

    // Pure dry/wet linear blend helper (0 = 100% dry, 100 = 100% wet).
    static float blend_dry_wet(float dry, float wet, int strengthPercent) noexcept {
        const float wetGain = static_cast<float>(std::clamp(strengthPercent, 0, 100)) * 0.01f;
        return dry * (1.0f - wetGain) + wet * wetGain;
    }

    bool initialize(uint32_t sampleRate = 48000, const std::wstring& /*unused*/ = L"") {
        shutdown();

        sampleRate_ = (sampleRate >= 16000 && sampleRate <= 48000) ? sampleRate : 48000;
        resamplerTo48k_.reset(sampleRate_, 48000, 2);
        resamplerFrom48k_.reset(48000, sampleRate_, 2);
        highPass_.reset(80.0f, static_cast<float>(sampleRate_));
        fallbackGate_.set_sample_rate(static_cast<float>(sampleRate_));
        fallbackGate_.set_strength(strength_);

        fifoIn48k_.clear();
        fifoOut_.clear();

        // Pre-reserve resampler scratch buffers so process() never allocates.
        buffer48k_.reserve(kFifoCapacity);
        bufferDst_.reserve(kFifoCapacity);

        if (forceInitFailureForTest_) {
            useFallback_ = true;
            return false;
        }

        stL_ = rnnoise_create(nullptr);
        stR_ = rnnoise_create(nullptr);
        if (!stL_ || !stR_) {
            if (stL_) { rnnoise_destroy(stL_); stL_ = nullptr; }
            if (stR_) { rnnoise_destroy(stR_); stR_ = nullptr; }
            useFallback_ = true;
            return false;
        }

        inL_.fill(0.0f);
        inR_.fill(0.0f);
        outL_.fill(0.0f);
        outR_.fill(0.0f);
        block48k_.fill(0.0f);
        useFallback_ = false;
        set_strength(strength_);

        // Pre-warm both channel states with 1 silent block to eliminate initial transient.
        rnnoise_process_frame(stL_, outL_.data(), inL_.data());
        rnnoise_process_frame(stR_, outR_.data(), inR_.data());

        // Prime output FIFO when sample rate != 48 kHz so the first chunk is not zero-padded.
        if (sampleRate_ != 48000) {
            block48k_.fill(0.0f);
            resamplerFrom48k_.process(block48k_.data(), static_cast<uint32_t>(kFrameSize), bufferDst_);
            fifoOut_.push(bufferDst_.data(), bufferDst_.size());
            const size_t minPrimeSamples = static_cast<size_t>(sampleRate_ / 100) * 2;
            while (fifoOut_.size() < minPrimeSamples) {
                const float zero = 0.0f;
                fifoOut_.push(&zero, 1);
            }
        }

        return true;
    }

    void shutdown() {
        if (stL_) {
            rnnoise_destroy(stL_);
            stL_ = nullptr;
        }
        if (stR_) {
            rnnoise_destroy(stR_);
            stR_ = nullptr;
        }
        useFallback_ = true;
        fifoIn48k_.clear();
        fifoOut_.clear();
    }

    void set_strength(int strengthPercent) noexcept {
        strength_ = std::clamp(strengthPercent, 0, 100);
        fallbackGate_.set_strength(strength_);
    }

    int strength() const noexcept {
        return strength_;
    }

    // Processes interleaved stereo frames at sampleRate_. No allocations and no locks.
    void process(float* interleavedStereo, uint32_t frameCount) {
        if (frameCount == 0 || !interleavedStereo) return;

        // True bit-identical bypass when strength is 0%
        if (strength_ == 0) {
            return;
        }

        // Apply high pass rumble filter
        for (uint32_t i = 0; i < frameCount; ++i) {
            highPass_.process_stereo_frame(interleavedStereo[i * 2], interleavedStereo[i * 2 + 1]);
        }

        if (!useFallback_ && stL_ && stR_) {
            constexpr float kScaleToPcm16 = 32768.0f;
            constexpr float kScaleFromPcm16 = 1.0f / 32768.0f;

            if (sampleRate_ == 48000) {
                const size_t inSamples = static_cast<size_t>(frameCount) * 2;
                fifoIn48k_.push(interleavedStereo, inSamples);

                while (fifoIn48k_.size() >= kFrameSize * 2) {
                    fifoIn48k_.pop(block48k_.data(), kFrameSize * 2);

                    for (size_t i = 0; i < kFrameSize; ++i) {
                        inL_[i] = block48k_[i * 2] * kScaleToPcm16;
                        inR_[i] = block48k_[i * 2 + 1] * kScaleToPcm16;
                    }

                    rnnoise_process_frame(stL_, outL_.data(), inL_.data());
                    rnnoise_process_frame(stR_, outR_.data(), inR_.data());

                    for (size_t i = 0; i < kFrameSize; ++i) {
                        const float dryL = block48k_[i * 2];
                        const float dryR = block48k_[i * 2 + 1];
                        const float wetL = outL_[i] * kScaleFromPcm16;
                        const float wetR = outR_[i] * kScaleFromPcm16;
                        block48k_[i * 2] = blend_dry_wet(dryL, wetL, strength_);
                        block48k_[i * 2 + 1] = blend_dry_wet(dryR, wetR, strength_);
                    }

                    fifoOut_.push(block48k_.data(), kFrameSize * 2);
                }

                const size_t toCopy = std::min(inSamples, fifoOut_.size());
                if (toCopy > 0) {
                    fifoOut_.pop(interleavedStereo, toCopy);
                }
                if (toCopy < inSamples) {
                    std::fill(interleavedStereo + toCopy, interleavedStereo + inSamples, 0.0f);
                }
            } else {
                // Resample to 48 kHz -> Process in 480-sample blocks -> Resample back
                resamplerTo48k_.process(interleavedStereo, frameCount, buffer48k_);
                fifoIn48k_.push(buffer48k_.data(), buffer48k_.size());

                while (fifoIn48k_.size() >= kFrameSize * 2) {
                    fifoIn48k_.pop(block48k_.data(), kFrameSize * 2);

                    for (size_t i = 0; i < kFrameSize; ++i) {
                        inL_[i] = block48k_[i * 2] * kScaleToPcm16;
                        inR_[i] = block48k_[i * 2 + 1] * kScaleToPcm16;
                    }

                    rnnoise_process_frame(stL_, outL_.data(), inL_.data());
                    rnnoise_process_frame(stR_, outR_.data(), inR_.data());

                    for (size_t i = 0; i < kFrameSize; ++i) {
                        const float dryL = block48k_[i * 2];
                        const float dryR = block48k_[i * 2 + 1];
                        const float wetL = outL_[i] * kScaleFromPcm16;
                        const float wetR = outR_[i] * kScaleFromPcm16;
                        block48k_[i * 2] = blend_dry_wet(dryL, wetL, strength_);
                        block48k_[i * 2 + 1] = blend_dry_wet(dryR, wetR, strength_);
                    }

                    resamplerFrom48k_.process(block48k_.data(), static_cast<uint32_t>(kFrameSize), bufferDst_);
                    fifoOut_.push(bufferDst_.data(), bufferDst_.size());
                }

                const size_t needed = static_cast<size_t>(frameCount) * 2;
                const size_t toCopy = std::min(needed, fifoOut_.size());
                if (toCopy > 0) {
                    fifoOut_.pop(interleavedStereo, toCopy);
                }
                if (toCopy < needed) {
                    std::fill(interleavedStereo + toCopy, interleavedStereo + needed, 0.0f);
                }
            }
        } else {
            // Built-in adaptive noise gate fallback
            for (uint32_t i = 0; i < frameCount; ++i) {
                fallbackGate_.process_stereo_frame(interleavedStereo[i * 2], interleavedStereo[i * 2 + 1]);
            }
        }
    }

    bool is_available() const noexcept {
        return !useFallback_ && stL_ != nullptr && stR_ != nullptr;
    }

    bool is_rnnoise_loaded() const noexcept {
        return is_available();
    }

    uint32_t sample_rate() const noexcept {
        return sampleRate_;
    }

    // Statically linked RNNoise is always compiled in.
    static bool is_dll_available(const std::wstring& /*unused*/ = L"") noexcept {
        return true;
    }

    // Test hook: simulate rnnoise_create failure so fallback path can be unit-tested.
    void set_force_init_failure_for_test(bool fail) noexcept {
        forceInitFailureForTest_ = fail;
    }

private:
    // Fixed-capacity circular float FIFO: zero heap allocations during process().
    struct FixedFloatFifo {
        std::array<float, kFifoCapacity> data{};
        size_t head{0};
        size_t tail{0};
        size_t count{0};

        void clear() noexcept {
            head = 0;
            tail = 0;
            count = 0;
        }

        size_t size() const noexcept { return count; }

        void push(const float* src, size_t n) noexcept {
            if (!src || n == 0) return;
            if (n >= kFifoCapacity) {
                // Keep most recent kFifoCapacity samples if caller exceeds capacity.
                src += (n - kFifoCapacity);
                n = kFifoCapacity;
                clear();
            } else if (count + n > kFifoCapacity) {
                const size_t drop = (count + n) - kFifoCapacity;
                head = (head + drop) % kFifoCapacity;
                count -= drop;
            }
            const size_t first = std::min(n, kFifoCapacity - tail);
            std::memcpy(data.data() + tail, src, first * sizeof(float));
            const size_t rem = n - first;
            if (rem > 0) {
                std::memcpy(data.data(), src + first, rem * sizeof(float));
            }
            tail = (tail + n) % kFifoCapacity;
            count += n;
        }

        void pop(float* dst, size_t n) noexcept {
            const size_t toRead = std::min(n, count);
            if (!dst || toRead == 0) return;
            const size_t first = std::min(toRead, kFifoCapacity - head);
            std::memcpy(dst, data.data() + head, first * sizeof(float));
            const size_t rem = toRead - first;
            if (rem > 0) {
                std::memcpy(dst + first, data.data(), rem * sizeof(float));
            }
            head = (head + toRead) % kFifoCapacity;
            count -= toRead;
        }
    };

    DenoiseState* stL_{nullptr};
    DenoiseState* stR_{nullptr};
    bool useFallback_{true};
    bool forceInitFailureForTest_{false};
    int strength_{100};
    uint32_t sampleRate_{48000};

    std::array<float, kFrameSize> inL_{};
    std::array<float, kFrameSize> inR_{};
    std::array<float, kFrameSize> outL_{};
    std::array<float, kFrameSize> outR_{};
    std::array<float, kFrameSize * 2> block48k_{};

    std::vector<float> buffer48k_;
    std::vector<float> bufferDst_;
    FixedFloatFifo fifoIn48k_{};
    FixedFloatFifo fifoOut_{};

    AudioResampler resamplerTo48k_{48000, 48000, 2};
    AudioResampler resamplerFrom48k_{48000, 48000, 2};

    HighPassFilter highPass_{80.0f, 48000.0f};
    NoiseGateFilter fallbackGate_{48000.0f};
};

} // namespace herorecorder
