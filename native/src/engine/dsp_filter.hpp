#pragma once

#include <cmath>
#include <algorithm>
#include <vector>
#include <cstdint>

namespace herorecorder {

// Real-time 2nd-order IIR Butterworth High-Pass Filter (80Hz cutoff at 48kHz)
class HighPassFilter {
public:
    HighPassFilter(float cutoffHz = 80.0f, float sampleRate = 48000.0f) {
        reset(cutoffHz, sampleRate);
    }

    void reset(float cutoffHz = 80.0f, float sampleRate = 48000.0f) {
        sampleRate = std::max(sampleRate, 8000.0f);
        cutoffHz = std::clamp(cutoffHz, 1.0f, sampleRate * 0.45f);
        constexpr float kPi = 3.14159265358979323846f;
        float omega = 2.0f * kPi * cutoffHz / sampleRate;
        float sn = std::sin(omega);
        float cs = std::cos(omega);
        float alpha = sn / (2.0f * 0.70710678f);

        float a0 = 1.0f + alpha;
        b0_ = ((1.0f + cs) * 0.5f) / a0;
        b1_ = (-(1.0f + cs)) / a0;
        b2_ = ((1.0f + cs) * 0.5f) / a0;
        a1_ = (-2.0f * cs) / a0;
        a2_ = (1.0f - alpha) / a0;

        x1_L = x2_L = y1_L = y2_L = 0.0f;
        x1_R = x2_R = y1_R = y2_R = 0.0f;
    }

    inline void process_stereo_frame(float& left, float& right) noexcept {
        // Left channel
        float yL = b0_ * left + b1_ * x1_L + b2_ * x2_L - a1_ * y1_L - a2_ * y2_L;
        x2_L = x1_L;
        x1_L = left;
        y2_L = y1_L;
        y1_L = yL;
        left = yL;

        // Right channel
        float yR = b0_ * right + b1_ * x1_R + b2_ * x2_R - a1_ * y1_R - a2_ * y2_R;
        x2_R = x1_R;
        x1_R = right;
        y2_R = y1_R;
        y1_R = yR;
        right = yR;
    }

private:
    float b0_{1.0f}, b1_{0.0f}, b2_{0.0f};
    float a1_{0.0f}, a2_{0.0f};
    float x1_L{0.0f}, x2_L{0.0f}, y1_L{0.0f}, y2_L{0.0f};
    float x1_R{0.0f}, x2_R{0.0f}, y1_R{0.0f}, y2_R{0.0f};
};

// Real-time Adaptive Noise Gate & Soft Expander
class NoiseGateFilter {
public:
    NoiseGateFilter(float sampleRate = 48000.0f) : sampleRate_(sampleRate) {
        set_strength(100);
        reset();
    }

    void reset() {
        envelope_ = 0.0f;
        currentGain_ = 1.0f;
    }

    void set_sample_rate(float sampleRate) {
        sampleRate_ = sampleRate;
        set_strength(strength_);
    }

    float sample_rate() const noexcept { return sampleRate_; }
    float attack_coeff() const noexcept { return attackCoeff_; }
    float release_coeff() const noexcept { return releaseCoeff_; }
    float gain_smooth_coeff() const noexcept { return gainSmoothCoeff_; }

    void set_strength(int strengthPercent) {
        strength_ = std::clamp(strengthPercent, 0, 100);
        // Map strength (0..100) to threshold: 0% -> -55dB, 50% -> -40dB, 100% -> -28dB
        float threshDb = -55.0f + (strength_ / 100.0f) * 27.0f;
        thresholdLinear_ = std::pow(10.0f, threshDb / 20.0f);

        // Attack = 1.5ms (ultra fast open to prevent clipping attack consonants)
        // Release = 60ms (smooth natural release)
        float sr = std::max(sampleRate_, 8000.0f);
        float attackMs = 1.5f;
        float releaseMs = 60.0f;
        attackCoeff_ = std::exp(-1.0f / (sr * (attackMs / 1000.0f)));
        releaseCoeff_ = std::exp(-1.0f / (sr * (releaseMs / 1000.0f)));
        gainSmoothCoeff_ = std::exp(-1.0f / (sr * 0.0004f));
    }

    inline void process_stereo_frame(float& left, float& right) noexcept {
        if (strength_ == 0) return;

        float peak = std::max(std::abs(left), std::abs(right));

        // Smooth envelope follower
        if (peak > envelope_) {
            envelope_ = attackCoeff_ * envelope_ + (1.0f - attackCoeff_) * peak;
        } else {
            envelope_ = releaseCoeff_ * envelope_ + (1.0f - releaseCoeff_) * peak;
        }

        // Target gain based on threshold
        float targetGain = 1.0f;
        if (envelope_ < thresholdLinear_) {
            if (thresholdLinear_ > 1e-6f) {
                float ratio = envelope_ / thresholdLinear_;
                // Soft exponential floor
                float expRatio = ratio * ratio;
                float atten = (strength_ / 100.0f);
                targetGain = (1.0f - atten) + atten * expRatio;
            } else {
                targetGain = 0.0f;
            }
        }

        // Smooth gain transition
        currentGain_ = currentGain_ * gainSmoothCoeff_ + targetGain * (1.0f - gainSmoothCoeff_);

        left *= currentGain_;
        right *= currentGain_;
    }

private:
    float sampleRate_{48000.0f};
    int strength_{100};
    float thresholdLinear_{0.01f};
    float attackCoeff_{0.9f};
    float releaseCoeff_{0.999f};
    float gainSmoothCoeff_{0.95f};
    float envelope_{0.0f};
    float currentGain_{1.0f};
};

// Soft-knee Limiter to prevent clipping above 0dB without harsh digital distortion
class AudioSoftLimiter {
public:
    static inline float limit(float x) noexcept {
        if (std::isnan(x)) {
            return 0.0f;
        }
        constexpr float kThreshold = 0.85f;
        float absX = std::abs(x);
        if (absX <= kThreshold) {
            return x;
        }
        float sign = (x > 0.0f) ? 1.0f : -1.0f;
        float excess = (absX - kThreshold) / (1.0f - kThreshold);
        float compressed = kThreshold + (1.0f - kThreshold) * std::tanh(excess);
        return sign * std::clamp(compressed, -1.0f, 1.0f);
    }
};

} // namespace herorecorder
