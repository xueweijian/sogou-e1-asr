#include "async_wav_writer.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace sogou_e1 {

namespace {
inline void PutU16LE(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFF);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

inline void PutU32LE(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFF);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}
}  // namespace

AsyncWavWriter::AsyncWavWriter(size_t buffer_bytes, uint32_t fsync_interval_ms)
    : capacity_bytes_(std::max<size_t>(buffer_bytes, 64 * 1024) + 1),
      fsync_interval_ms_(fsync_interval_ms),
      ring_(capacity_bytes_) {}

AsyncWavWriter::~AsyncWavWriter() {
    Close();
}

bool AsyncWavWriter::Open(const std::string& file_path,
                          uint32_t sample_rate,
                          uint16_t channels,
                          uint16_t bits_per_sample) {
    Close();

    if (sample_rate == 0 || channels == 0 || (bits_per_sample != 16 && bits_per_sample != 32)) {
        return false;
    }

    sample_rate_ = sample_rate;
    channels_ = channels;
    bits_per_sample_ = bits_per_sample;
    frame_bytes_ = static_cast<size_t>(channels_) * (bits_per_sample_ / 8);

    // Ensure at least ~4 seconds of ring buffer capacity for high-rate 8ch raw mode.
    const size_t min_bytes = static_cast<size_t>(sample_rate_) * frame_bytes_ * 4 + 1;
    if (capacity_bytes_ < min_bytes) {
        capacity_bytes_ = min_bytes;
        ring_.assign(capacity_bytes_, 0);
    }

    std::error_code ec;
    const std::filesystem::path p(file_path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }

    fp_ = std::fopen(file_path.c_str(), "wb");
    if (!fp_) {
        return false;
    }

    file_path_ = file_path;
    write_pos_.store(0, std::memory_order_release);
    read_pos_.store(0, std::memory_order_release);
    written_frames_.store(0, std::memory_order_release);
    dropped_frames_.store(0, std::memory_order_release);
    stop_requested_.store(false, std::memory_order_release);

    if (!WriteHeader(0)) {
        std::fclose(fp_);
        fp_ = nullptr;
        return false;
    }
    SyncFile();

    is_open_.store(true, std::memory_order_release);
    writer_thread_ = std::thread(&AsyncWavWriter::WriterLoop, this);
    return true;
}

void AsyncWavWriter::Close() {
    if (!is_open_.load(std::memory_order_acquire) && !writer_thread_.joinable()) {
        return;
    }

    stop_requested_.store(true, std::memory_order_release);
    cv_.notify_all();
    if (writer_thread_.joinable()) {
        writer_thread_.join();
    }

    if (fp_) {
        const uint64_t total_data_bytes =
            written_frames_.load(std::memory_order_relaxed) * frame_bytes_;
        WriteHeader(total_data_bytes);
        SyncFile();
        std::fclose(fp_);
        fp_ = nullptr;
    }
    is_open_.store(false, std::memory_order_release);
}

size_t AsyncWavWriter::PushSamples(const void* data, size_t num_frames) {
    if (!is_open_.load(std::memory_order_acquire) || !data || num_frames == 0) {
        return 0;
    }

    const size_t req_bytes = num_frames * frame_bytes_;
    const size_t r = read_pos_.load(std::memory_order_acquire);
    const size_t w = write_pos_.load(std::memory_order_relaxed);
    const size_t free_bytes = (w >= r) ? (capacity_bytes_ - 1 - (w - r)) : (r - w - 1);

    const size_t accepted_frames = std::min(num_frames, free_bytes / frame_bytes_);
    const size_t bytes_to_copy = accepted_frames * frame_bytes_;

    if (accepted_frames < num_frames) {
        dropped_frames_.fetch_add(num_frames - accepted_frames, std::memory_order_relaxed);
    }
    if (bytes_to_copy == 0) {
        return 0;
    }

    const auto* src = static_cast<const uint8_t*>(data);
    const size_t first = std::min(bytes_to_copy, capacity_bytes_ - w);
    std::memcpy(&ring_[w], src, first);
    if (bytes_to_copy > first) {
        std::memcpy(&ring_[0], src + first, bytes_to_copy - first);
    }

    const size_t next_w = (w + bytes_to_copy) % capacity_bytes_;
    write_pos_.store(next_w, std::memory_order_release);

    if (req_bytes > 0) {
        cv_.notify_one();
    }
    return accepted_frames;
}

void AsyncWavWriter::WriterLoop() {
    auto last_sync = std::chrono::steady_clock::now();
    uint64_t frames_since_sync = 0;
    // Batch writes in 256 KB chunks (~8s of 16kHz 16-bit mono) to minimize eMMC contention with mmap.
    std::vector<uint8_t> chunk(256 * 1024);

    while (true) {
        const size_t w = write_pos_.load(std::memory_order_acquire);
        const size_t r = read_pos_.load(std::memory_order_relaxed);
        const size_t avail = (w >= r) ? (w - r) : (capacity_bytes_ - r + w);

        if (avail == 0) {
            if (stop_requested_.load(std::memory_order_acquire)) {
                break;
            }
            std::unique_lock<std::mutex> lock(cv_mutex_);
            cv_.wait_for(lock, std::chrono::milliseconds(50), [&]() {
                return stop_requested_.load(std::memory_order_acquire) ||
                       write_pos_.load(std::memory_order_acquire) != read_pos_.load(std::memory_order_relaxed);
            });
            continue;
        }

        const size_t to_write = std::min(avail, chunk.size());
        const size_t first = std::min(to_write, capacity_bytes_ - r);
        std::memcpy(chunk.data(), &ring_[r], first);
        if (to_write > first) {
            std::memcpy(chunk.data() + first, &ring_[0], to_write - first);
        }

        const size_t next_r = (r + to_write) % capacity_bytes_;
        read_pos_.store(next_r, std::memory_order_release);

        if (fp_) {
            const size_t written = std::fwrite(chunk.data(), 1, to_write, fp_);
            const uint64_t newly_written_frames = written / frame_bytes_;
            written_frames_.fetch_add(newly_written_frames, std::memory_order_relaxed);
            frames_since_sync += newly_written_frames;

            const auto now = std::chrono::steady_clock::now();
            const auto elapsed_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sync).count();
            if (frames_since_sync > 0 && elapsed_ms >= static_cast<long long>(fsync_interval_ms_)) {
                const uint64_t total_bytes =
                    written_frames_.load(std::memory_order_relaxed) * frame_bytes_;
                // Patch header sizes in place and fsync for power-loss safety, then seek back to EOF.
                WriteHeader(total_bytes);
                std::fseek(fp_, 0, SEEK_END);
                SyncFile();
                last_sync = now;
                frames_since_sync = 0;
            }
        }
    }
}

bool AsyncWavWriter::WriteHeader(uint64_t data_bytes) {
    if (!fp_) {
        return false;
    }
    const uint32_t clamped_data =
        data_bytes > 0xFFFFFF00ULL ? 0xFFFFFF00U : static_cast<uint32_t>(data_bytes);
    const uint32_t riff_size = 36U + clamped_data;
    const uint32_t byte_rate = sample_rate_ * channels_ * (bits_per_sample_ / 8);
    const uint16_t block_align = channels_ * (bits_per_sample_ / 8);

    uint8_t hdr[44]{};
    std::memcpy(hdr + 0, "RIFF", 4);
    PutU32LE(hdr + 4, riff_size);
    std::memcpy(hdr + 8, "WAVE", 4);
    std::memcpy(hdr + 12, "fmt ", 4);
    PutU32LE(hdr + 16, 16);  // PCM fmt chunk size
    PutU16LE(hdr + 20, 1);   // AudioFormat = PCM
    PutU16LE(hdr + 22, channels_);
    PutU32LE(hdr + 24, sample_rate_);
    PutU32LE(hdr + 28, byte_rate);
    PutU16LE(hdr + 32, block_align);
    PutU16LE(hdr + 34, bits_per_sample_);
    std::memcpy(hdr + 36, "data", 4);
    PutU32LE(hdr + 40, clamped_data);

    std::fseek(fp_, 0, SEEK_SET);
    return std::fwrite(hdr, 1, sizeof(hdr), fp_) == sizeof(hdr);
}

void AsyncWavWriter::SyncFile() {
    if (!fp_) {
        return;
    }
    std::fflush(fp_);
#ifdef _WIN32
    _commit(_fileno(fp_));
#else
    ::fsync(fileno(fp_));
#endif
}

}  // namespace sogou_e1
