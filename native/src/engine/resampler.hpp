#pragma once

#include <vector>
#include <cstdint>
#include <cmath>
#include <algorithm>
#include <cstring>
#include "audio_types.hpp"

namespace herorecorder {

class AudioFormatConverter {
public:
    // Decodes incoming raw WASAPI bytes into normalized float32 samples [-1.0f, 1.0f]
    static void decode_to_float(const uint8_t* rawData,
                                uint32_t frameCount,
                                uint16_t channels,
                                uint16_t bitsPerSample,
                                uint16_t validBitsPerSample,
                                bool isFloat,
                                std::vector<float>& outSamples) {
        const size_t totalSamples = static_cast<size_t>(frameCount) * channels;
        outSamples.resize(totalSamples);

        if (isFloat && bitsPerSample == 32) {
            const float* src = reinterpret_cast<const float*>(rawData);
            std::memcpy(outSamples.data(), src, totalSamples * sizeof(float));
        } else if (!isFloat && bitsPerSample == 16) {
            const int16_t* src = reinterpret_cast<const int16_t*>(rawData);
            constexpr float kScale = 1.0f / 32768.0f;
            for (size_t i = 0; i < totalSamples; ++i) {
                outSamples[i] = src[i] * kScale;
            }
        } else if (!isFloat && bitsPerSample == 24) {
            // Packed 24-bit (3 bytes per sample)
            constexpr float kScale = 1.0f / 8388608.0f;
            for (size_t i = 0; i < totalSamples; ++i) {
                size_t byteIdx = i * 3;
                int32_t val = (static_cast<int32_t>(rawData[byteIdx]) << 8) |
                              (static_cast<int32_t>(rawData[byteIdx + 1]) << 16) |
                              (static_cast<int32_t>(rawData[byteIdx + 2]) << 24);
                // Shift down arithmetic to preserve sign
                val >>= 8;
                outSamples[i] = val * kScale;
            }
        } else if (!isFloat && bitsPerSample == 32) {
            const int32_t* src = reinterpret_cast<const int32_t*>(rawData);
            // In standard WASAPI extensible format, 24 valid bits in 32-bit container
            // are packed in the most significant 24 bits (left-aligned).
            // Dividing by 2^31 (2147483648.0f) normalizes the range [-1.0, 1.0].
            (void)validBitsPerSample;
            constexpr float kScale = 1.0f / 2147483648.0f;
            for (size_t i = 0; i < totalSamples; ++i) {
                outSamples[i] = src[i] * kScale;
            }
        } else {
            // Fallback: fill silence
            std::fill(outSamples.begin(), outSamples.end(), 0.0f);
        }

        // Clamp to prevent out-of-range floats from crashing downstream DACs
        for (size_t i = 0; i < totalSamples; ++i) {
            outSamples[i] = std::clamp(outSamples[i], -1.0f, 1.0f);
        }
    }

    // Remaps multi-channel or mono audio to standard stereo (2 channels)
    static void convert_channels_to_stereo(const float* inSamples,
                                           uint32_t frameCount,
                                           uint16_t inChannels,
                                           std::vector<float>& outStereo) {
        outStereo.resize(static_cast<size_t>(frameCount) * 2);

        if (inChannels == 1) {
            // Mono -> Stereo (duplicate to both channels)
            for (uint32_t i = 0; i < frameCount; ++i) {
                float val = inSamples[i];
                outStereo[i * 2]     = val;
                outStereo[i * 2 + 1] = val;
            }
        } else if (inChannels == 2) {
            // Stereo -> Stereo (direct copy)
            std::memcpy(outStereo.data(), inSamples, frameCount * 2 * sizeof(float));
        } else if (inChannels == 6) {
            // Standard 5.1 Surround ITU Downmix
            // [0]=L, [1]=R, [2]=C, [3]=LFE, [4]=Ls/BL, [5]=Rs/BR
            constexpr float kCenterScale = 0.7071f;
            constexpr float kSurroundScale = 0.7071f;
            constexpr float kNorm51 = 1.0f / (1.0f + kCenterScale + kSurroundScale);

            for (uint32_t i = 0; i < frameCount; ++i) {
                const float* frame = &inSamples[i * inChannels];
                float l = frame[0];
                float r = frame[1];
                float c = frame[2];
                float ls = frame[4];
                float rs = frame[5];

                float outL = (l + c * kCenterScale + ls * kSurroundScale) * kNorm51;
                float outR = (r + c * kCenterScale + rs * kSurroundScale) * kNorm51;
                outStereo[i * 2]     = std::clamp(outL, -1.0f, 1.0f);
                outStereo[i * 2 + 1] = std::clamp(outR, -1.0f, 1.0f);
            }
        } else if (inChannels == 8) {
            // Standard 7.1 Surround ITU Downmix
            // [0]=FL, [1]=FR, [2]=FC, [3]=LFE, [4]=BL, [5]=BR, [6]=SL, [7]=SR
            // Preserves Side Left (6) and Side Right (7) channels along with Back Surrounds
            constexpr float kCenterScale = 0.7071f;
            constexpr float kBackScale = 0.7071f;
            constexpr float kSideScale = 0.7071f;
            constexpr float kNorm71 = 1.0f / (1.0f + kCenterScale + kBackScale + kSideScale);

            for (uint32_t i = 0; i < frameCount; ++i) {
                const float* frame = &inSamples[i * inChannels];
                float fl = frame[0];
                float fr = frame[1];
                float fc = frame[2];
                float bl = frame[4];
                float br = frame[5];
                float sl = frame[6];
                float sr = frame[7];

                float outL = (fl + fc * kCenterScale + bl * kBackScale + sl * kSideScale) * kNorm71;
                float outR = (fr + fc * kCenterScale + br * kBackScale + sr * kSideScale) * kNorm71;
                outStereo[i * 2]     = std::clamp(outL, -1.0f, 1.0f);
                outStereo[i * 2 + 1] = std::clamp(outR, -1.0f, 1.0f);
            }
        } else if (inChannels >= 3) {
            // Safe generalized downmix for 3, 4, 5, 7 or >8 channels
            float norm = 1.0f / (1.0f + (inChannels - 2) * 0.7071f);
            for (uint32_t i = 0; i < frameCount; ++i) {
                const float* frame = &inSamples[i * inChannels];
                float leftSum = frame[0];
                float rightSum = frame[1];
                float centerWeight = 0.7071f;
                leftSum += frame[2] * centerWeight;
                rightSum += frame[2] * centerWeight;

                for (uint16_t ch = 3; ch < inChannels; ++ch) {
                    if (ch % 2 == 1) {
                        rightSum += frame[ch] * 0.7071f;
                    } else {
                        leftSum += frame[ch] * 0.7071f;
                    }
                }
                outStereo[i * 2]     = std::clamp(leftSum * norm, -1.0f, 1.0f);
                outStereo[i * 2 + 1] = std::clamp(rightSum * norm, -1.0f, 1.0f);
            }
        }
    }
};

class AudioResampler {
public:
    AudioResampler(uint32_t srcRate = 48000, uint32_t dstRate = 48000, uint16_t channels = 2)
        : srcRate_(srcRate), dstRate_(dstRate), channels_(channels), phase_(0.0) {
        prevSample_.assign(channels, 0.0f);
    }

    void reset(uint32_t srcRate, uint32_t dstRate, uint16_t channels) {
        srcRate_ = srcRate;
        dstRate_ = dstRate;
        channels_ = channels;
        phase_ = 0.0;
        prevSample_.assign(channels, 0.0f);
        useCustomRatio_ = false;
        customRatio_ = 1.0;
    }

    void set_custom_ratio(double ratio) noexcept {
        if (ratio > 0.0) {
            customRatio_ = ratio;
            useCustomRatio_ = true;
        }
    }

    void clear_custom_ratio() noexcept {
        useCustomRatio_ = false;
    }

    double get_current_ratio() const noexcept {
        return useCustomRatio_ ? customRatio_ : (static_cast<double>(srcRate_) / static_cast<double>(dstRate_));
    }

    // High quality linear-cubic continuous resampler with exact phase preservation
    void process(const float* inSamples, uint32_t inFrames, std::vector<float>& outSamples) {
        if (inFrames == 0) {
            outSamples.clear();
            return;
        }

        if (!useCustomRatio_ && srcRate_ == dstRate_) {
            outSamples.assign(inSamples, inSamples + inFrames * channels_);
            return;
        }

        const double ratio = get_current_ratio();
        if (channels_ == 0 || ratio <= 0.0 || !std::isfinite(ratio)) {
            outSamples.clear();
            return;
        }
        // Estimate output frames
        const double remaining = std::max(0.0, static_cast<double>(inFrames) - phase_);
        const uint32_t estimatedOutFrames = static_cast<uint32_t>(std::ceil(remaining / ratio)) + 2;
        outSamples.clear();
        outSamples.reserve(estimatedOutFrames * channels_);

        double currentSrcPos = phase_;

        while (currentSrcPos < inFrames) {
            uint32_t idx0 = static_cast<uint32_t>(std::floor(currentSrcPos));
            double frac = currentSrcPos - idx0;

            for (uint16_t ch = 0; ch < channels_; ++ch) {
                float s0 = (idx0 == 0) ? prevSample_[ch] : inSamples[(idx0 - 1) * channels_ + ch];
                float s1 = inSamples[idx0 * channels_ + ch];
                float s2 = ((idx0 + 1) < inFrames) ? inSamples[(idx0 + 1) * channels_ + ch] : s1;
                float s3 = ((idx0 + 2) < inFrames) ? inSamples[(idx0 + 2) * channels_ + ch] : s2;

                // Hermite cubic interpolation for high audio fidelity
                float c0 = s1;
                float c1 = 0.5f * (s2 - s0);
                float c2 = s0 - 2.5f * s1 + 2.0f * s2 - 0.5f * s3;
                float c3 = 0.5f * (s3 - s0) + 1.5f * (s1 - s2);
                float interpolated = ((c3 * static_cast<float>(frac) + c2) * static_cast<float>(frac) + c1) * static_cast<float>(frac) + c0;

                outSamples.push_back(std::clamp(interpolated, -1.0f, 1.0f));
            }

            currentSrcPos += ratio;
        }

        // Store residual phase and last frame for seamless continuous streaming across buffer boundaries
        phase_ = currentSrcPos - inFrames;
        if (phase_ < 0.0) {
            phase_ = 0.0;
        }
        for (uint16_t ch = 0; ch < channels_; ++ch) {
            prevSample_[ch] = inSamples[(inFrames - 1) * channels_ + ch];
        }
    }

    // Returns the exact number of input frames required in a persistent FIFO so that
    // process_fixed_output() can produce exactly outFrames with full 4-point Hermite
    // lookahead (idx0 + 2) and zero edge clamping.
    uint32_t required_input_frames(uint32_t outFrames) const noexcept {
        if (outFrames == 0) return 0;
        const double ratio = get_current_ratio();
        if (ratio <= 0.0 || !std::isfinite(ratio)) return outFrames;
        const double lastPos = phase_ + static_cast<double>(outFrames - 1) * ratio;
        return static_cast<uint32_t>(std::floor(lastPos)) + 3;
    }

    // Produces EXACTLY outFrames interleaved frames into outSamples from a persistent
    // caller-owned input FIFO (inFifo), advancing phase_ continuously and removing
    // consumed frames from the front of inFifo. Zero heap allocations and zero
    // boundary clicks/zero-fills.
    void process_fixed_output(std::vector<float>& inFifo, uint32_t outFrames, float* outSamples) {
        if (!outSamples || outFrames == 0 || channels_ == 0) {
            return;
        }
        const double ratio = get_current_ratio();
        if (ratio <= 0.0 || !std::isfinite(ratio)) {
            std::fill_n(outSamples, static_cast<size_t>(outFrames) * channels_, 0.0f);
            return;
        }

        const size_t inFrames = inFifo.size() / channels_;
        if (inFrames == 0) {
            std::fill_n(outSamples, static_cast<size_t>(outFrames) * channels_, 0.0f);
            return;
        }

        const float* inData = inFifo.data();
        double currentSrcPos = phase_;

        for (uint32_t outIdx = 0; outIdx < outFrames; ++outIdx) {
            const uint32_t idx0 = static_cast<uint32_t>(std::floor(currentSrcPos));
            const float frac = static_cast<float>(currentSrcPos - idx0);
            const size_t safeIdx0 = std::min<size_t>(idx0, inFrames - 1);
            const size_t safeIdx1 = std::min<size_t>(safeIdx0 + 1, inFrames - 1);
            const size_t safeIdx2 = std::min<size_t>(safeIdx0 + 2, inFrames - 1);

            for (uint16_t ch = 0; ch < channels_; ++ch) {
                const float s0 = (idx0 == 0) ? prevSample_[ch] : inData[(safeIdx0 - 1) * channels_ + ch];
                const float s1 = inData[safeIdx0 * channels_ + ch];
                const float s2 = inData[safeIdx1 * channels_ + ch];
                const float s3 = inData[safeIdx2 * channels_ + ch];

                const float c0 = s1;
                const float c1 = 0.5f * (s2 - s0);
                const float c2 = s0 - 2.5f * s1 + 2.0f * s2 - 0.5f * s3;
                const float c3 = 0.5f * (s3 - s0) + 1.5f * (s1 - s2);
                const float interpolated = ((c3 * frac + c2) * frac + c1) * frac + c0;

                outSamples[static_cast<size_t>(outIdx) * channels_ + ch] = std::clamp(interpolated, -1.0f, 1.0f);
            }

            currentSrcPos += ratio;
        }

        const size_t consumedFrames = std::min<size_t>(static_cast<size_t>(std::floor(currentSrcPos)), inFrames);
        if (consumedFrames > 0) {
            for (uint16_t ch = 0; ch < channels_; ++ch) {
                prevSample_[ch] = inData[(consumedFrames - 1) * channels_ + ch];
            }
            const size_t consumedSamples = consumedFrames * channels_;
            const size_t remainingSamples = inFifo.size() - consumedSamples;
            if (remainingSamples > 0) {
                std::memmove(inFifo.data(), inFifo.data() + consumedSamples, remainingSamples * sizeof(float));
            }
            inFifo.resize(remainingSamples);
        }

        phase_ = currentSrcPos - static_cast<double>(consumedFrames);
        if (phase_ < 0.0) {
            phase_ = 0.0;
        }
    }

private:
    uint32_t srcRate_;
    uint32_t dstRate_;
    uint16_t channels_;
    double phase_{0.0};
    std::vector<float> prevSample_;
    bool useCustomRatio_{false};
    double customRatio_{1.0};
};

} // namespace herorecorder
