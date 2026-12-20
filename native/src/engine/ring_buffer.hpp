#pragma once

#include <atomic>
#include <vector>
#include <optional>
#include <cstdint>
#include <cassert>
#include <new>
#include "audio_types.hpp"

namespace herorecorder {

// Lock-free Single-Producer Single-Consumer (SPSC) Queue for Real-Time Audio
template <typename T, size_t Capacity = 2048>
class SpscRingBuffer {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of 2");

public:
    SpscRingBuffer() {
        buffer_.resize(Capacity);
    }

    ~SpscRingBuffer() = default;

    // Non-copyable, non-movable
    SpscRingBuffer(const SpscRingBuffer&) = delete;
    SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;

    // Called only by Producer (Audio Capture Thread)
    template <typename U>
    bool try_push(U&& item) {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t tail = tail_.load(std::memory_order_acquire);

        if (((head + 1) & (Capacity - 1)) == tail) {
            // Buffer is full
            return false;
        }

        buffer_[head] = std::forward<U>(item);
        head_.store((head + 1) & (Capacity - 1), std::memory_order_release);
        return true;
    }

    // Called only by Consumer (Processing / Writer Thread)
    bool try_pop(T& item) {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t head = head_.load(std::memory_order_acquire);

        if (tail == head) {
            // Buffer is empty
            return false;
        }

        item = std::move(buffer_[tail]);
        tail_.store((tail + 1) & (Capacity - 1), std::memory_order_release);
        return true;
    }

    bool empty() const noexcept {
        return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_acquire);
    }

    size_t size() const noexcept {
        const size_t head = head_.load(std::memory_order_acquire);
        const size_t tail = tail_.load(std::memory_order_acquire);
        return (head >= tail) ? (head - tail) : (Capacity - tail + head);
    }

    void clear() {
        T dummy;
        while (try_pop(dummy)) {}
    }

private:
    std::vector<T> buffer_;

    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

using AudioRingBuffer = SpscRingBuffer<AudioPacket, 2048>;

// High-performance lock-free float audio sample buffer with zero memory allocations in real-time callbacks
template <size_t Capacity = 131072>
class LockFreeAudioBuffer {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of 2");

public:
    LockFreeAudioBuffer() {
        buffer_.resize(Capacity, 0.0f);
    }

    void reset() {
        // Use seq_cst to ensure all prior writes to the buffer are visible before
        // the indices are reset, preventing start/stop races.
        head_.store(0, std::memory_order_seq_cst);
        tail_.store(0, std::memory_order_seq_cst);
    }

    size_t write(const float* samples, size_t count) {
        if (!samples || count == 0) return 0;

        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t tail = tail_.load(std::memory_order_acquire);
        const size_t available = Capacity - ((head - tail) & (Capacity - 1)) - 1;

        const size_t toWrite = std::min(count, available);
        if (toWrite == 0) return 0;

        for (size_t i = 0; i < toWrite; ++i) {
            buffer_[(head + i) & (Capacity - 1)] = samples[i];
        }

        head_.store((head + toWrite) & (Capacity - 1), std::memory_order_release);
        return toWrite;
    }

    size_t read(float* dest, size_t count) {
        if (!dest || count == 0) return 0;

        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t head = head_.load(std::memory_order_acquire);
        const size_t available = (head - tail) & (Capacity - 1);

        const size_t toRead = std::min(count, available);
        for (size_t i = 0; i < toRead; ++i) {
            dest[i] = buffer_[(tail + i) & (Capacity - 1)];
        }

        tail_.store((tail + toRead) & (Capacity - 1), std::memory_order_release);
        return toRead;
    }

    size_t available_read() const noexcept {
        const size_t tail = tail_.load(std::memory_order_acquire);
        const size_t head = head_.load(std::memory_order_acquire);
        return (head - tail) & (Capacity - 1);
    }

    bool empty() const noexcept {
        return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_acquire);
    }

private:
    std::vector<float> buffer_;
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

} // namespace herorecorder
