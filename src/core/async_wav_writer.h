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

// Completely decoupled asynchronous WAV writer (48 kHz, 8 ch, S32_LE).
// Producer (Audio Capture Thread 1) pushes frames into a pre-allocated ring buffer
// and NEVER blocks on disk I/O or ASR.
// A dedicated writer thread streams data to disk and performs periodic header patching
// + fsync() for power-loss safety.
class AsyncWavWriter {
public:
    static constexpr uint32_t kSampleRate = 48000;
    static constexpr uint16_t kChannels = 8;
    static constexpr uint16_t kBitsPerSample = 32;
    static constexpr size_t kFrameBytes = kChannels * (kBitsPerSample / 8);  // 32 bytes

    // Default buffer: 4 seconds of 48kHz 8ch S32_LE (~6.14 MB).
    explicit AsyncWavWriter(size_t buffer_frames = kSampleRate * 4,
                            uint32_t fsync_interval_ms = 2000);
    ~AsyncWavWriter();

    AsyncWavWriter(const AsyncWavWriter&) = delete;
    AsyncWavWriter& operator=(const AsyncWavWriter&) = delete;

    bool Open(const std::string& file_path);
    void Close();

    // Non-blocking push from Thread 1. Returns frames accepted.
    size_t PushFrames(const int32_t* frames_8ch, size_t num_frames);

    bool IsOpen() const { return is_open_.load(std::memory_order_acquire); }
    uint64_t WrittenFrames() const { return written_frames_.load(std::memory_order_relaxed); }
    uint64_t DroppedFrames() const { return dropped_frames_.load(std::memory_order_relaxed); }
    const std::string& FilePath() const { return file_path_; }

private:
    void WriterLoop();
    bool WriteHeader(uint64_t data_bytes);
    void SyncFile();

    const size_t capacity_bytes_;
    const uint32_t fsync_interval_ms_;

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
