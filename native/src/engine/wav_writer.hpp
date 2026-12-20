#pragma once

#include <string>
#include <vector>
#include <deque>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <chrono>
#include <memory>
#include "audio_types.hpp"

namespace herorecorder {

#pragma pack(push, 1)
struct WavHeader {
    // RIFF Chunk
    char riffId[4] = {'R', 'I', 'F', 'F'};
    uint32_t riffSize{0}; // fileSize - 8
    char waveId[4] = {'W', 'A', 'V', 'E'};

    // fmt Chunk
    char fmtId[4] = {'f', 'm', 't', ' '};
    uint32_t fmtSize{16};
    uint16_t audioFormat{1}; // 1 = PCM, 3 = IEEE Float
    uint16_t numChannels{2};
    uint32_t sampleRate{48000};
    uint32_t byteRate{192000};
    uint16_t blockAlign{4};
    uint16_t bitsPerSample{16};

    // data Chunk
    char dataId[4] = {'d', 'a', 't', 'a'};
    uint32_t dataSize{0};
};
#pragma pack(pop)

class WavWriter {
public:
    WavWriter() = default;
    ~WavWriter() {
        close();
    }

    // Non-copyable, movable
    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;

    WavWriter(WavWriter&& other) noexcept {
        *this = std::move(other);
    }

    WavWriter& operator=(WavWriter&& other) {
        if (this != &other) {
            close();
            bool restartWorker = false;
            if (other.asyncState_) {
                {
                    std::lock_guard<std::mutex> lock(other.asyncState_->queueMutex);
                    other.asyncState_->running.store(false, std::memory_order_release);
                }
                other.asyncState_->cv.notify_all();
                if (other.asyncState_->workerThread.joinable()) {
                    other.asyncState_->workerThread.join();
                }
                restartWorker = (other.file_ != nullptr) &&
                                !other.writeError_.load(std::memory_order_relaxed) &&
                                !other.asyncState_->limitReached.load(std::memory_order_relaxed);
            }
            file_ = other.file_;
            filePath_ = std::move(other.filePath_);
            format_ = other.format_;
            totalFramesWritten_.store(other.totalFramesWritten_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            totalFramesCommitted_ = other.totalFramesCommitted_;
            writeError_.store(other.writeError_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            header_ = other.header_;
            lastFlushTime_ = other.lastFlushTime_;
            asyncState_ = std::move(other.asyncState_);

            other.file_ = nullptr;
            other.totalFramesWritten_.store(0, std::memory_order_relaxed);
            other.totalFramesCommitted_ = 0;
            other.writeError_.store(false, std::memory_order_relaxed);

            if (restartWorker && asyncState_) {
                asyncState_->running.store(true, std::memory_order_release);
                asyncState_->workerThread = std::thread(&WavWriter::writer_thread_proc, this);
            }
        }
        return *this;
    }

    bool open(const std::wstring& filePath, uint32_t sampleRate = 48000, uint16_t channels = 2, bool writeFloat = false) {
        close();
        if (sampleRate == 0 || channels == 0) {
            return false;
        }

        errno_t err = _wfopen_s(&file_, filePath.c_str(), L"wb");
        if (err != 0 || !file_) {
            return false;
        }

        setvbuf(file_, nullptr, _IOFBF, 65536); // 64KB Write Buffer
        lastFlushTime_ = std::chrono::steady_clock::now();

        filePath_ = filePath;
        format_.sampleRate = sampleRate;
        format_.channels = channels;
        format_.bitsPerSample = writeFloat ? 32 : 16;
        format_.isFloat = writeFloat;
        totalFramesWritten_.store(0, std::memory_order_relaxed);
        totalFramesCommitted_ = 0;
        writeError_.store(false, std::memory_order_relaxed);

        header_.audioFormat = writeFloat ? 3 : 1;
        header_.numChannels = channels;
        header_.sampleRate = sampleRate;
        header_.bitsPerSample = format_.bitsPerSample;
        header_.blockAlign = static_cast<uint16_t>((channels * header_.bitsPerSample) / 8);
        header_.byteRate = sampleRate * header_.blockAlign;
        header_.dataSize = 0;
        header_.riffSize = sizeof(WavHeader) - 8;

        // Write initial header placeholder
        if (std::fwrite(&header_, sizeof(WavHeader), 1, file_) != 1) {
            close();
            return false;
        }

        // Initialize dedicated asynchronous write queue and worker thread
        asyncState_ = std::make_unique<AsyncState>();
        asyncState_->running.store(true, std::memory_order_release);
        asyncState_->workerThread = std::thread(&WavWriter::writer_thread_proc, this);

        return true;
    }

    // Non-blocking chunk enqueue for real-time mixer thread.
    // Uses try_lock so the audio thread NEVER blocks waiting for disk I/O.
    bool write_frames(const float* floatSamples, uint32_t frameCount) {
        if (!file_ || !asyncState_ || frameCount == 0 || !floatSamples) {
            return false;
        }

        // Check 4 GB limit or write error flag set by the writer thread
        if (asyncState_->limitReached.load(std::memory_order_relaxed) ||
            writeError_.load(std::memory_order_relaxed)) {
            return false;
        }

        totalFramesWritten_.fetch_add(frameCount, std::memory_order_relaxed);

        const size_t totalSamples = static_cast<size_t>(frameCount) * format_.channels;

        // try_lock: if the disk-writer thread holds the mutex, drop this chunk rather than block.
        if (!asyncState_->queueMutex.try_lock()) {
            asyncState_->droppedFrames.fetch_add(frameCount, std::memory_order_relaxed);
            return true; // non-blocking drop: caller succeeds, chunk is silently dropped
        }
        {
            std::lock_guard<std::mutex> lock(asyncState_->queueMutex, std::adopt_lock);
            // Bounded queue: max 500 chunks (~5 seconds at 10ms chunking)
            if (asyncState_->queue.size() >= kMaxQueueChunks) {
                // Disk is stalled: drop oldest chunk
                asyncState_->droppedFrames.fetch_add(asyncState_->queue.front().frameCount, std::memory_order_relaxed);
                asyncState_->queue.pop_front();
            }

            FrameChunk chunk;
            chunk.frameCount = frameCount;
            chunk.samples.assign(floatSamples, floatSamples + totalSamples);
            asyncState_->queue.push_back(std::move(chunk));
        }
        asyncState_->cv.notify_one();
        return true;
    }

    void flush() {
        if (asyncState_) {
            // Wait until queue is empty and worker is not mid-write
            while (true) {
                {
                    std::lock_guard<std::mutex> lock(asyncState_->queueMutex);
                    if (asyncState_->queue.empty() || !asyncState_->running.load(std::memory_order_acquire)) {
                        break;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            std::lock_guard<std::mutex> fLock(asyncState_->fileMutex);
            if (file_) {
                if (std::fflush(file_) != 0) {
                    writeError_.store(true, std::memory_order_release);
                }
                patch_header();
            }
        } else if (file_) {
            if (std::fflush(file_) != 0) {
                writeError_.store(true, std::memory_order_release);
            }
            patch_header();
        }
    }

    void close() {
        if (asyncState_) {
            {
                std::lock_guard<std::mutex> lock(asyncState_->queueMutex);
                asyncState_->running.store(false, std::memory_order_release);
            }
            asyncState_->cv.notify_all();

            if (asyncState_->workerThread.joinable()) {
                asyncState_->workerThread.join();
            }
            asyncState_.reset();
        }

        if (file_) {
            patch_header();
            if (std::fflush(file_) != 0) {
                writeError_.store(true, std::memory_order_release);
            }
            if (std::fclose(file_) != 0) {
                writeError_.store(true, std::memory_order_release);
            }
            file_ = nullptr;
        }
        totalFramesWritten_.store(0, std::memory_order_relaxed);
        totalFramesCommitted_ = 0;
        filePath_.clear();
    }

    bool is_open() const noexcept {
        return file_ != nullptr;
    }

    uint64_t frames_written() const noexcept {
        return totalFramesWritten_.load(std::memory_order_relaxed);
    }

    uint64_t dropped_frames() const noexcept {
        return asyncState_ ? asyncState_->droppedFrames.load(std::memory_order_relaxed) : 0;
    }

    bool has_write_error() const noexcept {
        return writeError_.load(std::memory_order_acquire);
    }

    const std::wstring& file_path() const noexcept {
        return filePath_;
    }

private:
    struct FrameChunk {
        std::vector<float> samples;
        uint32_t frameCount{0};
    };

    static constexpr size_t kMaxQueueChunks = 500;

    struct AsyncState {
        std::thread workerThread;
        std::mutex queueMutex;
        std::mutex fileMutex;
        std::condition_variable cv;
        std::deque<FrameChunk> queue;
        std::atomic<bool> running{false};
        std::atomic<uint64_t> droppedFrames{0};
        // Set by writer_thread_proc when total bytes approach 4 GB limit
        std::atomic<bool> limitReached{false};
    };

    void writer_thread_proc() {
        std::vector<int16_t> pcmBuffer;
        pcmBuffer.reserve(4096);

        while (true) {
            FrameChunk chunk;
            {
                std::unique_lock<std::mutex> lock(asyncState_->queueMutex);
                asyncState_->cv.wait(lock, [this]() {
                    return !asyncState_->queue.empty() || !asyncState_->running.load(std::memory_order_relaxed);
                });

                if (asyncState_->queue.empty()) {
                    if (!asyncState_->running.load(std::memory_order_relaxed)) {
                        break;
                    }
                    continue;
                }

                chunk = std::move(asyncState_->queue.front());
                asyncState_->queue.pop_front();
            }

            if (file_ && chunk.frameCount > 0) {
                const size_t totalSamples = static_cast<size_t>(chunk.frameCount) * format_.channels;
                std::lock_guard<std::mutex> fLock(asyncState_->fileMutex);

                size_t written = 0;
                if (format_.isFloat) {
                    written = std::fwrite(chunk.samples.data(), sizeof(float), totalSamples, file_);
                } else {
                    pcmBuffer.resize(totalSamples);
                    for (size_t i = 0; i < totalSamples; ++i) {
                        float s = chunk.samples[i];
                        if (!std::isfinite(s)) s = 0.0f;
                        float val = std::clamp(s, -1.0f, 1.0f);
                        int32_t pcmVal = static_cast<int32_t>(val * 32767.0f);
                        pcmBuffer[i] = static_cast<int16_t>(std::clamp(pcmVal, -32768, 32767));
                    }
                    written = std::fwrite(pcmBuffer.data(), sizeof(int16_t), totalSamples, file_);
                }

                if (written != totalSamples || std::ferror(file_)) {
                    writeError_.store(true, std::memory_order_release);
                    asyncState_->running.store(false, std::memory_order_release);
                    patch_header();
                    break;
                }

                totalFramesCommitted_ += chunk.frameCount;

                // --- Bug (c) fix: stop cleanly at 4 GB limit ---
                // Check after each write; stop before riffSize/dataSize overflow uint32.
                constexpr uint64_t kMaxDataBytes = 0xFFFFFF00ULL; // ~4 GB - 256 bytes headroom
                if (totalFramesCommitted_ * static_cast<uint64_t>(format_.bytesPerFrame()) >= kMaxDataBytes) {
                    asyncState_->limitReached.store(true, std::memory_order_release);
                    asyncState_->running.store(false, std::memory_order_release);
                    patch_header();
                    break;
                }

                // Periodic header patch every 30s safely performed on worker thread
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - lastFlushTime_).count() >= 30) {
                    lastFlushTime_ = now;
                    patch_header();
                }
            }
        }
    }

    bool patch_header() {
        if (!file_) return false;

        // Bug (c): We now stop cleanly before 4 GB overflow, so dataSize always fits in uint32.
        uint64_t totalBytes64 = totalFramesCommitted_ * static_cast<uint64_t>(format_.bytesPerFrame());
        uint32_t dataBytes = static_cast<uint32_t>(std::min(totalBytes64, static_cast<uint64_t>(0xFFFFFF00ULL)));
        uint32_t riffBytes = dataBytes + static_cast<uint32_t>(sizeof(WavHeader)) - 8u;

        // Save current write position
        long long currentPos = _ftelli64(file_);
        if (currentPos < 0) {
            writeError_.store(true, std::memory_order_release);
            return false;
        }

        // Seek and patch riffSize (offset 4)
        if (_fseeki64(file_, 4, SEEK_SET) != 0 ||
            std::fwrite(&riffBytes, sizeof(uint32_t), 1, file_) != 1) {
            writeError_.store(true, std::memory_order_release);
            return false;
        }

        // Seek and patch dataSize (offset sizeof(WavHeader) - 4)
        if (_fseeki64(file_, sizeof(WavHeader) - 4, SEEK_SET) != 0 ||
            std::fwrite(&dataBytes, sizeof(uint32_t), 1, file_) != 1) {
            writeError_.store(true, std::memory_order_release);
            return false;
        }

        // Restore position
        if (_fseeki64(file_, currentPos, SEEK_SET) != 0) {
            writeError_.store(true, std::memory_order_release);
            return false;
        }
        return true;
    }

    FILE* file_{nullptr};
    std::wstring filePath_;
    AudioFormat format_;
    std::atomic<uint64_t> totalFramesWritten_{0};
    uint64_t totalFramesCommitted_{0};
    std::atomic<bool> writeError_{false};
    WavHeader header_{};
    std::chrono::steady_clock::time_point lastFlushTime_{};
    std::unique_ptr<AsyncState> asyncState_;
};

} // namespace herorecorder