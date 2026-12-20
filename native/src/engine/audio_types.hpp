#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <memory>
#include <atomic>
#include <chrono>

namespace herorecorder {

enum class RecordMode {
    MicAndSystem = 0,
    MicOnly = 1,
    SystemOnly = 2
};

enum class OutputFormat {
    WAV = 0,
    MP3 = 1,
    AAC = 2
};

enum class EngineState {
    Idle = 0,
    CountingDown,
    Starting,
    Recording,
    Paused,
    Stopping,
    Error
};

struct AudioFormat {
    uint32_t sampleRate{48000};
    uint16_t channels{2};
    uint16_t bitsPerSample{32};
    bool isFloat{true};

    uint32_t bytesPerFrame() const noexcept {
        return (channels * bitsPerSample) / 8;
    }

    uint32_t bytesPerSecond() const noexcept {
        return sampleRate * bytesPerFrame();
    }

    bool operator==(const AudioFormat& other) const noexcept {
        return sampleRate == other.sampleRate &&
               channels == other.channels &&
               bitsPerSample == other.bitsPerSample &&
               isFloat == other.isFloat;
    }
};

struct AudioDevice {
    std::wstring id;
    std::wstring name;
    bool isDefault{false};
    bool isCapture{false};
};

struct AudioPacket {
    int64_t timestampQpc{0};
    uint32_t sampleCount{0};
    uint16_t channels{2};
    uint32_t sampleRate{48000};
    std::vector<float> samples; // Interleaved normalized float [-1.0, 1.0]
    bool isSilence{false};
};

struct VUMeterData {
    std::atomic<float> micPeak{0.0f};
    std::atomic<float> micRms{0.0f};
    std::atomic<float> sysPeak{0.0f};
    std::atomic<float> sysRms{0.0f};

    void reset() noexcept {
        micPeak.store(0.0f, std::memory_order_relaxed);
        micRms.store(0.0f, std::memory_order_relaxed);
        sysPeak.store(0.0f, std::memory_order_relaxed);
        sysRms.store(0.0f, std::memory_order_relaxed);
    }
};

struct PipelineStats {
    uint64_t micFramesCaptured{0};
    uint64_t sysFramesCaptured{0};
    uint64_t micFramesWritten{0};
    uint64_t sysFramesWritten{0};
    uint64_t droppedPackets{0};
    double durationSeconds{0.0};
};

} // namespace herorecorder
