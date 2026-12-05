#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace sogou_e1 {

// Single-Producer Single-Consumer (SPSC) wait-free ring buffer for Thread 1 -> Thread 2
// audio handoff (e.g. 30 seconds at 16kHz = 480,000 int16_t samples = ~960 KB).
// Producer (Thread 1) NEVER blocks on Consumer (Thread 2).
template <typename T>
class AudioRingBuffer {
public:
    explicit AudioRingBuffer(size_t capacity_samples = 480000)
        : capacity_(capacity_samples + 1),
          buffer_(capacity_samples + 1) {}

    size_t Capacity() const { return capacity_ - 1; }

    size_t AvailableRead() const {
        const size_t w = write_pos_.load(std::memory_order_acquire);
        const size_t r = read_pos_.load(std::memory_order_acquire);
        if (w >= r) {
            return w - r;
        }
        return capacity_ - r + w;
    }

    size_t AvailableWrite() const {
        return (capacity_ - 1) - AvailableRead();
    }

    float FillRatio() const {
        const size_t cap = Capacity();
        return cap > 0 ? static_cast<float>(AvailableRead()) / static_cast<float>(cap) : 0.0f;
    }

    uint64_t DroppedCount() const {
        return dropped_samples_.load(std::memory_order_relaxed);
    }

    void Clear() {
        read_pos_.store(0, std::memory_order_release);
        write_pos_.store(0, std::memory_order_release);
        dropped_samples_.store(0, std::memory_order_relaxed);
    }

    // Producer-only: pushes up to `count` samples without ever blocking.
    // Returns number of samples written; excess samples are dropped and counted.
    size_t Push(const T* data, size_t count) {
        if (!data || count == 0) {
            return 0;
        }
        const size_t r = read_pos_.load(std::memory_order_acquire);
        size_t w = write_pos_.load(std::memory_order_relaxed);

        const size_t free_space = (w >= r) ? (capacity_ - 1 - (w - r)) : (r - w - 1);
        const size_t to_write = std::min(count, free_space);
        if (to_write < count) {
            dropped_samples_.fetch_add(count - to_write, std::memory_order_relaxed);
        }
        if (to_write == 0) {
            return 0;
        }

        const size_t first = std::min(to_write, capacity_ - w);
        std::memcpy(&buffer_[w], data, first * sizeof(T));
        if (to_write > first) {
            std::memcpy(&buffer_[0], data + first, (to_write - first) * sizeof(T));
        }

        const size_t next_w = (w + to_write) % capacity_;
        write_pos_.store(next_w, std::memory_order_release);
        cv_.notify_one();
        return to_write;
    }

    // Consumer-only: pops up to `max_count` samples without blocking.
    size_t Pop(T* out, size_t max_count) {
        if (!out || max_count == 0) {
            return 0;
        }
        const size_t w = write_pos_.load(std::memory_order_acquire);
        size_t r = read_pos_.load(std::memory_order_relaxed);

        const size_t avail = (w >= r) ? (w - r) : (capacity_ - r + w);
        const size_t to_read = std::min(max_count, avail);
        if (to_read == 0) {
            return 0;
        }

        const size_t first = std::min(to_read, capacity_ - r);
        std::memcpy(out, &buffer_[r], first * sizeof(T));
        if (to_read > first) {
            std::memcpy(out + first, &buffer_[0], (to_read - first) * sizeof(T));
        }

        const size_t next_r = (r + to_read) % capacity_;
        read_pos_.store(next_r, std::memory_order_release);
        return to_read;
    }

    // Consumer-only: sleep at 0% CPU until `min_samples` available, wakeup requested, or timeout.
    bool WaitForData(size_t min_samples, std::chrono::milliseconds timeout,
                     const std::atomic<bool>& stop_flag) {
        if (AvailableRead() >= min_samples) {
            return true;
        }
        std::unique_lock<std::mutex> lock(wait_mutex_);
        return cv_.wait_for(lock, timeout, [&]() {
            return stop_flag.load(std::memory_order_acquire) ||
                   AvailableRead() >= min_samples;
        });
    }

    void NotifyAll() {
        cv_.notify_all();
    }

private:
    const size_t capacity_;
    std::vector<T> buffer_;
    std::atomic<size_t> write_pos_{0};
    std::atomic<size_t> read_pos_{0};
    std::atomic<uint64_t> dropped_samples_{0};

    std::mutex wait_mutex_;
    std::condition_variable cv_;
};

}  // namespace sogou_e1
