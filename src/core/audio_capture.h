#pragma once

#include "app_state.h"
#include "async_wav_writer.h"
#include "audio_dsp.h"
#include "ring_buffer.h"
#include "ui_bridge.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace sogou_e1 {

// Abstract PCM capture source delivering 48 kHz, 8-channel, S32_LE interleaved frames.
class IPcmCaptureSource {
public:
    virtual ~IPcmCaptureSource() = default;
    virtual bool Open() = 0;
    virtual void Close() = 0;
    // Reads up to `max_frames` into `out_8ch` (size >= max_frames * 8).
    // Returns >0 frames read, 0 on clean EOF, -1 on transient recoverable error (retry),
    // or -2 on fatal error.
    virtual int64_t ReadFrames(int32_t* out_8ch, size_t max_frames) = 0;
};

// Mock / WAV-file PCM capture source for host unit tests and hardware-free demos.
// Accepts 8ch 48kHz S32_LE natively, or auto-converts 1ch/2ch S16_LE/S32_LE (16kHz/48kHz)
// into ch6/ch7 of an 8ch 48kHz S32_LE stream. If `wav_path` is empty, generates a
// synthetic speech-band test signal on ch6/ch7.
class MockWavCaptureSource : public IPcmCaptureSource {
public:
    MockWavCaptureSource(std::string wav_path,
                         bool realtime_pacing = true,
                         bool loop_on_eof = false);

    bool Open() override;
    void Close() override;
    int64_t ReadFrames(int32_t* out_8ch, size_t max_frames) override;

private:
    std::string wav_path_;
    bool realtime_pacing_ = true;
    bool loop_on_eof_ = false;
    bool is_open_ = false;
    bool synthetic_mode_ = false;

    uint16_t src_channels_ = 8;
    uint32_t src_sample_rate_ = 48000;
    uint16_t src_bits_per_sample_ = 32;
    std::vector<int32_t> preloaded_8ch_48k_;
    size_t read_frame_cursor_ = 0;
    uint64_t synth_sample_index_ = 0;
};

#ifdef SOGOU_ENABLE_ALSA
// Hardware ALSA PCM capture for Sogou E1 `hw:2,0` (8ch, 48kHz, S32_LE).
class AlsaCaptureSource : public IPcmCaptureSource {
public:
    explicit AlsaCaptureSource(std::string device_name = "hw:2,0");
    ~AlsaCaptureSource() override;

    bool Open() override;
    void Close() override;
    int64_t ReadFrames(int32_t* out_8ch, size_t max_frames) override;

private:
    std::string device_name_;
    void* pcm_handle_ = nullptr;  // snd_pcm_t*
};
#elif defined(__linux__)
// Zero-dependency Linux capture via `arecord` pipe for static binaries lacking libasound.a.
class ArecordPipeCaptureSource : public IPcmCaptureSource {
public:
    explicit ArecordPipeCaptureSource(std::string device_name = "hw:2,0");
    ~ArecordPipeCaptureSource() override;

    bool Open() override;
    void Close() override;
    int64_t ReadFrames(int32_t* out_8ch, size_t max_frames) override;

private:
    std::string device_name_;
    int pipe_fd_ = -1;
    int child_pid_ = -1;
};
#endif

// Thread 1 orchestrator:
//   ALSA/Mock Capture (48kHz/8ch/S32_LE)
//     ├──▶ AsyncWavWriter (48kHz/8ch/S32_LE disk archive — NEVER blocks)
//     └──▶ AudioDsp (ch6+ch7 -> 3:1 Q15 FIR -> 80Hz HPF -> AGC)
//            └──▶ AudioRingBuffer<int16_t> (16kHz mono for Thread 2 ASR)
class AudioCapturePipeline {
public:
    static constexpr size_t kChunkFrames48k = 960;  // 20 ms at 48 kHz

    AudioCapturePipeline(AudioRingBuffer<int16_t>& asr_ring, UiBridge& ui_bridge);
    ~AudioCapturePipeline();

    AudioCapturePipeline(const AudioCapturePipeline&) = delete;
    AudioCapturePipeline& operator=(const AudioCapturePipeline&) = delete;

    // Starts Thread 1 recording into `wav_output_path`.
    // If `custom_source` is provided, uses it instead of ALSA/Mock config.
    bool Start(const AppConfig& config,
               const std::string& wav_output_path,
               std::unique_ptr<IPcmCaptureSource> custom_source = nullptr,
               std::function<void()> on_eof_callback = nullptr);

    void Stop();

    bool IsRunning() const { return running_.load(std::memory_order_acquire); }
    uint64_t ElapsedMs() const { return elapsed_ms_.load(std::memory_order_relaxed); }
    uint64_t CapturedFrames() const { return captured_frames_.load(std::memory_order_relaxed); }
    uint64_t DroppedWavFrames() const { return wav_writer_.DroppedFrames(); }

    AudioDsp& Dsp() { return dsp_; }

private:
    void CaptureLoop(std::function<void()> on_eof_callback);

    AudioRingBuffer<int16_t>& asr_ring_;
    UiBridge& ui_bridge_;
    AudioDsp dsp_;
    AsyncWavWriter wav_writer_;

    std::unique_ptr<IPcmCaptureSource> source_;
    std::thread capture_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<uint64_t> elapsed_ms_{0};
    std::atomic<uint64_t> captured_frames_{0};
    bool archive_raw_8ch_ = false;
};

}  // namespace sogou_e1
