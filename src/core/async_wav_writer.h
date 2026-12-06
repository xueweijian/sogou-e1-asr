#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace sogou_e1 {

// Completely decoupled asynchronous WAV writer.
// Supports lightweight 16 kHz / 16-bit mono WAV (default, 32 KB/s) or raw 48 kHz / 8ch / S32_LE.
// Producer (Audio Capture Thread 1) pushes frames into a pre-allocated ring buffer
// and NEVER blocks on disk I/O or ASR.
// A dedicated writer thread streams large buffered writes to disk and performs periodic
// header patching + fsync() for power-loss safety.
class AsyncWavWriter {
public:
    static constexpr uint32_t kDefaultSampleRate = 16000;
    static constexpr uint16_t kDefaultChannels = 1;
    static constexpr uint16_t kDefaultBitsPerSample = 16;

    // Default buffer: 512 KB (~16s of 16kHz/16-bit mono, or auto-expanded for 8ch 48kHz).
    explicit AsyncWavWriter(size_t buffer_bytes = 512 * 1024,
                            uint32_t fsync_interval_ms = 2000);
    ~AsyncWavWriter();

    AsyncWavWriter(const AsyncWavWriter&) = delete;
    AsyncWavWriter& operator=(const AsyncWavWriter&) = delete;

    bool Open(const std::string& file_path,
              uint32_t sample_rate = kDefaultSampleRate,
              uint16_t channels = kDefaultChannels,
              uint16_t bits_per_sample = kDefaultBitsPerSample);
    void Close();

    // Non-blocking push from Thread 1. Returns frames accepted.
    size_t PushSamples(const void* data, size_t num_frames);
    size_t PushFrames16(const int16_t* samples, size_t num_frames) {
        return PushSamples(samples, num_frames);
    }
    size_t PushFrames(const int32_t* frames_8ch, size_t num_frames) {
        return PushSamples(frames_8ch, num_frames);
    }

    bool IsOpen() const { return is_open_.load(std::memory_order_acquire); }
    uint64_t WrittenFrames() const { return written_frames_.load(std::memory_order_relaxed); }
    uint64_t DroppedFrames() const { return dropped_frames_.load(std::memory_order_relaxed); }
    uint32_t SampleRate() const { return sample_rate_; }
    uint16_t Channels() const { return channels_; }
    uint16_t BitsPerSample() const { return bits_per_sample_; }
    const std::string& FilePath() const { return file_path_; }

private:
    void WriterLoop();
    bool WriteHeader(uint64_t data_bytes);
    void SyncFile();

    size_t capacity_bytes_;
    const uint32_t fsync_interval_ms_;

    uint32_t sample_rate_ = kDefaultSampleRate;
    uint16_t channels_ = kDefaultChannels;
    uint16_t bits_per_sample_ = kDefaultBitsPerSample;
    size_t frame_bytes_ = 2;

    std::vector<uint8_t> ring_;
    std::atomic<size_t> write_pos_{0};
    std::atomic<size_t> read_pos_{0};

    std::atomic<bool> is_open_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<uint64_t> written_frames_{0};
    std::atomic<uint64_t> dropped_frames_{0};

    std::string file_path_;
    std::FILE* fp_ = nullptr;

    std::mutex cv_mutex_;
    std::condition_variable cv_;
    std::thread writer_thread_;
};

}  // namespace sogou_e1
