#pragma once

#include <windows.h>
#include <string>
#include <vector>
#include <iostream>
#include <algorithm>
#include <memory>
#include <filesystem>
#include "dsp_filter.hpp"
#include "resampler.hpp"

namespace fs = std::filesystem;

namespace herorecorder {

// VST 2.4 structures for loading win-rnnoise (noise-suppression-for-voice)
#pragma pack(push, 8)
struct AEffect;

typedef intptr_t (*audioMasterCallback)(AEffect* effect, int32_t opcode, int32_t index, intptr_t value, void* ptr, float opt);
typedef intptr_t (*AEffectDispatcherProc)(AEffect* effect, int32_t opcode, int32_t index, intptr_t value, void* ptr, float opt);
typedef void (*AEffectProcessProc)(AEffect* effect, float** inputs, float** outputs, int32_t sampleframes);
typedef void (*AEffectSetParameterProc)(AEffect* effect, int32_t index, float parameter);
typedef float (*AEffectGetParameterProc)(AEffect* effect, int32_t index);

struct AEffect {
    int32_t magic; // 'VstP' = 0x56737450
    AEffectDispatcherProc dispatcher;
    AEffectProcessProc process;
    AEffectSetParameterProc setParameter;
    AEffectGetParameterProc getParameter;
    int32_t numPrograms;
    int32_t numParams;
    int32_t numInputs;
    int32_t numOutputs;
    int32_t flags;
    intptr_t resvd1;
    intptr_t resvd2;
    int32_t initialDelay;
    int32_t realQualities;
    int32_t offQualities;
    float ioRatio;
    void* object;
    void* user;
    int32_t uniqueID;
    int32_t version;
    AEffectProcessProc processReplacing;
    AEffectProcessProc processDoubleReplacing;
    char future[56];
};
#pragma pack(pop)

typedef AEffect* (*VstPluginMainProc)(audioMasterCallback audioMaster);

class RnnoiseEngine {
public:
    RnnoiseEngine() = default;
    ~RnnoiseEngine() {
        shutdown();
    }

    bool initialize(uint32_t sampleRate = 48000, const std::wstring& customDllPath = L"") {
        shutdown();

        sampleRate_ = (sampleRate >= 16000 && sampleRate <= 48000) ? sampleRate : 48000;
        resamplerTo48k_.reset(sampleRate_, 48000, 2);
        resamplerFrom48k_.reset(48000, sampleRate_, 2);
        highPass_.reset(80.0f, static_cast<float>(sampleRate_));
        fallbackGate_.set_sample_rate(static_cast<float>(sampleRate_));
        fallbackGate_.set_strength(strength_);
        fifoIn48k_.clear();
        fifoOut_.clear();

        std::wstring dllPath = resolve_plugin_path(customDllPath);
        if (dllPath.empty()) {
            useFallback_ = true;
            return false;
        }

        hDll_ = LoadLibraryW(dllPath.c_str());
        if (!hDll_) {
            useFallback_ = true;
            return false;
        }

        auto mainProc = reinterpret_cast<VstPluginMainProc>(GetProcAddress(hDll_, "VSTPluginMain"));
        if (!mainProc) {
            mainProc = reinterpret_cast<VstPluginMainProc>(GetProcAddress(hDll_, "main"));
        }

        if (!mainProc) {
            FreeLibrary(hDll_);
            hDll_ = nullptr;
            useFallback_ = true;
            return false;
        }

        effect_ = mainProc(&RnnoiseEngine::host_callback);
        if (!effect_ || effect_->magic != 0x56737450 /* 'VstP' */) {
            if (hDll_) FreeLibrary(hDll_);
            hDll_ = nullptr;
            effect_ = nullptr;
            useFallback_ = true;
            return false;
        }

        // Initialize VST plugin (effOpen = 0, effSetSampleRate = 10, effSetBlockSize = 11, effMainsChanged = 12)
        dispatch(0, 0, 0, nullptr, 0.0f);             // effOpen
        dispatch(10, 0, 0, nullptr, 48000.0f);        // effSetSampleRate (48kHz internal)
        dispatch(11, 0, 480, nullptr, 0.0f);          // effSetBlockSize (480 frames = 10ms)
        dispatch(12, 0, 1, nullptr, 0.0f);            // effMainsChanged (Resume)

        inL_.resize(480, 0.0f);
        inR_.resize(480, 0.0f);
        outL_.resize(480, 0.0f);
        outR_.resize(480, 0.0f);
        block48k_.assign(480 * 2, 0.0f);
        useFallback_ = false;
        set_strength(strength_);

        // Pre-warm filter state with 1 silent block to eliminate initial transient
        if (effect_->processReplacing) {
            float* dummyInputs[2] = { inL_.data(), inR_.data() };
            float* dummyOutputs[2] = { outL_.data(), outR_.data() };
            effect_->processReplacing(effect_, dummyInputs, dummyOutputs, 480);
        }

        // Prime output FIFO when sample rate != 48 kHz so the first chunk is not zero-padded
        if (sampleRate_ != 48000) {
            std::fill(block48k_.begin(), block48k_.end(), 0.0f);
            resamplerFrom48k_.process(block48k_.data(), 480, bufferDst_);
            fifoOut_.insert(fifoOut_.end(), bufferDst_.begin(), bufferDst_.end());
            size_t minPrimeSamples = static_cast<size_t>(sampleRate_ / 100) * 2;
            if (fifoOut_.size() < minPrimeSamples) {
                fifoOut_.resize(minPrimeSamples, 0.0f);
            }
        }

        return true;
    }

    void shutdown() {
        if (effect_) {
            dispatch(12, 0, 0, nullptr, 0.0f); // effMainsChanged (Suspend)
            dispatch(1, 0, 0, nullptr, 0.0f);  // effClose
            effect_ = nullptr;
        }
        if (hDll_) {
            FreeLibrary(hDll_);
            hDll_ = nullptr;
        }
        useFallback_ = true;
        fifoIn48k_.clear();
        fifoOut_.clear();
    }

    void set_strength(int strengthPercent) {
        strength_ = std::clamp(strengthPercent, 0, 100);
        if (effect_ && effect_->setParameter) {
            float norm = strength_ / 100.0f;
            effect_->setParameter(effect_, 0, norm);
        }
        fallbackGate_.set_strength(strength_);
    }

    // Processes interleaved stereo frames at sampleRate_
    void process(float* interleavedStereo, uint32_t frameCount) {
        if (frameCount == 0 || !interleavedStereo) return;

        // Section 14: True bit-identical bypass when strength is 0%
        if (strength_ == 0) {
            return;
        }

        // Apply high pass rumble filter
        for (uint32_t i = 0; i < frameCount; ++i) {
            highPass_.process_stereo_frame(interleavedStereo[i * 2], interleavedStereo[i * 2 + 1]);
        }

        if (!useFallback_ && effect_ && effect_->processReplacing) {
            if (sampleRate_ == 48000) {
                // Section 8: Accumulate in persistent FIFO to process only exact 480-sample blocks
                fifoIn48k_.insert(fifoIn48k_.end(), interleavedStereo, interleavedStereo + static_cast<size_t>(frameCount) * 2);

                while (fifoIn48k_.size() >= 480 * 2) {
                    for (size_t i = 0; i < 480; ++i) {
                        inL_[i] = fifoIn48k_[i * 2];
                        inR_[i] = fifoIn48k_[i * 2 + 1];
                    }
                    float* inputs[2] = { inL_.data(), inR_.data() };
                    float* outputs[2] = { outL_.data(), outR_.data() };
                    effect_->processReplacing(effect_, inputs, outputs, 480);

                    for (size_t i = 0; i < 480; ++i) {
                        fifoOut_.push_back(outL_[i]);
                        fifoOut_.push_back(outR_[i]);
                    }
                    fifoIn48k_.erase(fifoIn48k_.begin(), fifoIn48k_.begin() + 480 * 2);
                }

                size_t needed = static_cast<size_t>(frameCount) * 2;
                size_t toCopy = std::min(needed, fifoOut_.size());
                if (toCopy > 0) {
                    std::memcpy(interleavedStereo, fifoOut_.data(), toCopy * sizeof(float));
                    fifoOut_.erase(fifoOut_.begin(), fifoOut_.begin() + toCopy);
                }
                if (toCopy < needed) {
                    std::fill(interleavedStereo + toCopy, interleavedStereo + needed, 0.0f);
                }
            } else {
                // Resample to 48kHz -> Process in 480-sample blocks -> Resample back
                resamplerTo48k_.process(interleavedStereo, frameCount, buffer48k_);
                fifoIn48k_.insert(fifoIn48k_.end(), buffer48k_.begin(), buffer48k_.end());

                while (fifoIn48k_.size() >= 480 * 2) {
                    for (size_t i = 0; i < 480; ++i) {
                        inL_[i] = fifoIn48k_[i * 2];
                        inR_[i] = fifoIn48k_[i * 2 + 1];
                    }
                    float* inputs[2] = { inL_.data(), inR_.data() };
                    float* outputs[2] = { outL_.data(), outR_.data() };
                    effect_->processReplacing(effect_, inputs, outputs, 480);

                    for (size_t i = 0; i < 480; ++i) {
                        block48k_[i * 2] = outL_[i];
                        block48k_[i * 2 + 1] = outR_[i];
                    }
                    resamplerFrom48k_.process(block48k_.data(), 480, bufferDst_);
                    fifoOut_.insert(fifoOut_.end(), bufferDst_.begin(), bufferDst_.end());

                    fifoIn48k_.erase(fifoIn48k_.begin(), fifoIn48k_.begin() + 480 * 2);
                }

                size_t needed = static_cast<size_t>(frameCount) * 2;
                size_t toCopy = std::min(needed, fifoOut_.size());
                if (toCopy > 0) {
                    std::memcpy(interleavedStereo, fifoOut_.data(), toCopy * sizeof(float));
                    fifoOut_.erase(fifoOut_.begin(), fifoOut_.begin() + toCopy);
                }
                if (toCopy < needed) {
                    std::fill(interleavedStereo + toCopy, interleavedStereo + needed, 0.0f);
                }
            }
        } else {
            // High-quality fallback adaptive gate
            for (uint32_t i = 0; i < frameCount; ++i) {
                fallbackGate_.process_stereo_frame(interleavedStereo[i * 2], interleavedStereo[i * 2 + 1]);
            }
        }
    }

    bool is_rnnoise_loaded() const noexcept {
        return !useFallback_ && effect_ != nullptr;
    }

    uint32_t sample_rate() const noexcept {
        return sampleRate_;
    }

    static bool is_dll_available(const std::wstring& custom = L"") {
        return !resolve_plugin_path(custom).empty();
    }

private:
    static intptr_t host_callback(AEffect* effect, int32_t opcode, int32_t index, intptr_t value, void* ptr, float opt) {
        (void)effect; (void)opcode; (void)index; (void)value; (void)ptr; (void)opt;
        if (opcode == 1) return 2400; // VST 2.4
        return 0;
    }

    intptr_t dispatch(int32_t opcode, int32_t index, intptr_t value, void* ptr, float opt) {
        if (effect_ && effect_->dispatcher) {
            return effect_->dispatcher(effect_, opcode, index, value, ptr, opt);
        }
        return 0;
    }

    static std::wstring resolve_plugin_path(const std::wstring& custom) {
        if (!custom.empty() && fs::exists(custom)) return custom;

        wchar_t exePath[MAX_PATH];
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        std::wstring appDir = exePath;
        size_t lastSlash = appDir.find_last_of(L"\\/");
        if (lastSlash != std::wstring::npos) {
            appDir = appDir.substr(0, lastSlash);
        }

        std::vector<std::wstring> candidates = {
            appDir + L"\\rnnoise_stereo.dll",
            appDir + L"\\plugins\\rnnoise_stereo.dll",
            appDir + L"\\vst\\rnnoise_stereo.dll",
            appDir + L"\\win-rnnoise\\vst\\rnnoise_stereo.dll",
            appDir + L"\\win-rnnoise\\win-rnnoise\\vst\\rnnoise_stereo.dll"
        };

        for (const auto& cand : candidates) {
            if (fs::exists(cand)) return cand;
        }
        return L"";
    }

    HMODULE hDll_{nullptr};
    AEffect* effect_{nullptr};
    bool useFallback_{true};
    int strength_{100};
    uint32_t sampleRate_{48000};

    std::vector<float> inL_;
    std::vector<float> inR_;
    std::vector<float> outL_;
    std::vector<float> outR_;

    std::vector<float> buffer48k_;
    std::vector<float> block48k_;
    std::vector<float> bufferDst_;
    std::vector<float> fifoIn48k_;
    std::vector<float> fifoOut_;

    AudioResampler resamplerTo48k_{48000, 48000, 2};
    AudioResampler resamplerFrom48k_{48000, 48000, 2};

    HighPassFilter highPass_{80.0f, 48000.0f};
    NoiseGateFilter fallbackGate_{48000.0f};
};

} // namespace herorecorder
