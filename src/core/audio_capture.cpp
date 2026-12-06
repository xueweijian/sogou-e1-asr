#include "audio_capture.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>

#ifndef _WIN32
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#endif

#ifdef SOGOU_ENABLE_ALSA
#include <alsa/asoundlib.h>
#endif

namespace sogou_e1 {

namespace {
uint16_t ReadU16LE(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

int32_t ReadS16AsS32(const uint8_t* p) {
    const int16_t s = static_cast<int16_t>(ReadU16LE(p));
    return static_cast<int32_t>(s) << 16;
}

int32_t ReadS32LE(const uint8_t* p) {
    return static_cast<int32_t>(ReadU32LE(p));
}

void TryEnableRealtimePriority() {
#ifndef _WIN32
    struct sched_param sp{};
    sp.sched_priority = 20;
    // Best-effort SCHED_FIFO for low-jitter ALSA capture; gracefully ignored without CAP_SYS_NICE.
    (void)pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
#endif
}
}  // namespace

MockWavCaptureSource::MockWavCaptureSource(std::string wav_path,
                                           bool realtime_pacing,
                                           bool loop_on_eof)
    : wav_path_(std::move(wav_path)),
      realtime_pacing_(realtime_pacing),
      loop_on_eof_(loop_on_eof) {}

bool MockWavCaptureSource::Open() {
    Close();
    read_frame_cursor_ = 0;
    synth_sample_index_ = 0;

    if (wav_path_.empty()) {
        synthetic_mode_ = true;
        is_open_ = true;
        return true;
    }

    std::ifstream ifs(wav_path_, std::ios::binary);
    if (!ifs) {
        return false;
    }

    uint8_t riff[12]{};
    if (!ifs.read(reinterpret_cast<char*>(riff), 12)) {
        return false;
    }
    if (std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        return false;
    }

    bool found_fmt = false;
    bool found_data = false;
    std::vector<uint8_t> raw_pcm;

    uint8_t chunk_hdr[8]{};
    while (ifs.read(reinterpret_cast<char*>(chunk_hdr), 8)) {
        const uint32_t sz = ReadU32LE(chunk_hdr + 4);
        if (std::memcmp(chunk_hdr, "fmt ", 4) == 0 && sz >= 16) {
            std::vector<uint8_t> fmt(sz);
            if (!ifs.read(reinterpret_cast<char*>(fmt.data()), sz)) {
                return false;
            }
            const uint16_t audio_fmt = ReadU16LE(fmt.data() + 0);
            src_channels_ = ReadU16LE(fmt.data() + 2);
            src_sample_rate_ = ReadU32LE(fmt.data() + 4);
            src_bits_per_sample_ = ReadU16LE(fmt.data() + 14);
            if (audio_fmt != 1 || src_channels_ == 0) {
                return false;
            }
            found_fmt = true;
        } else if (std::memcmp(chunk_hdr, "data", 4) == 0) {
            raw_pcm.resize(sz);
            if (sz > 0 && !ifs.read(reinterpret_cast<char*>(raw_pcm.data()), sz)) {
                // Allow truncated WAV files in testing: resize to actual read.
                raw_pcm.resize(static_cast<size_t>(ifs.gcount()));
            }
            found_data = true;
            break;
        } else {
            ifs.seekg(sz + (sz & 1), std::ios::cur);
        }
    }

    if (!found_fmt || !found_data ||
        (src_bits_per_sample_ != 16 && src_bits_per_sample_ != 32)) {
        return false;
    }

    const size_t bytes_per_sample = src_bits_per_sample_ / 8;
    const size_t src_frame_bytes = src_channels_ * bytes_per_sample;
    if (src_frame_bytes == 0) {
        return false;
    }
    const size_t src_frames = raw_pcm.size() / src_frame_bytes;

    if (src_channels_ == 8 && src_sample_rate_ == 48000 && src_bits_per_sample_ == 32) {
        preloaded_8ch_48k_.resize(src_frames * 8);
        for (size_t i = 0; i < src_frames * 8; ++i) {
            preloaded_8ch_48k_[i] = ReadS32LE(raw_pcm.data() + i * 4);
        }
    } else {
        // Convert mono/stereo 16kHz or 48kHz WAV into 8ch 48kHz S32_LE on ch6/ch7.
        std::vector<int32_t> mono_src(src_frames, 0);
        for (size_t i = 0; i < src_frames; ++i) {
            const uint8_t* frame = raw_pcm.data() + i * src_frame_bytes;
            int64_t acc = 0;
            for (uint16_t c = 0; c < src_channels_; ++c) {
                const uint8_t* sp = frame + c * bytes_per_sample;
                acc += (src_bits_per_sample_ == 16) ? ReadS16AsS32(sp) : ReadS32LE(sp);
            }
            mono_src[i] = static_cast<int32_t>(acc / src_channels_);
        }

        const double ratio = 48000.0 / static_cast<double>(src_sample_rate_);
        const size_t out_frames = static_cast<size_t>(std::llround(src_frames * ratio));
        preloaded_8ch_48k_.assign(out_frames * 8, 0);
        for (size_t i = 0; i < out_frames; ++i) {
            const double src_pos = static_cast<double>(i) / ratio;
            const size_t idx0 = std::min(static_cast<size_t>(src_pos), src_frames - 1);
            const size_t idx1 = std::min(idx0 + 1, src_frames - 1);
            const double frac = src_pos - static_cast<double>(idx0);
            const int32_t val = static_cast<int32_t>(
                (1.0 - frac) * static_cast<double>(mono_src[idx0]) +
                frac * static_cast<double>(mono_src[idx1]));
            preloaded_8ch_48k_[i * 8 + 0] = val;
            preloaded_8ch_48k_[i * 8 + 6] = val;
            preloaded_8ch_48k_[i * 8 + 7] = val;
        }
    }

    synthetic_mode_ = false;
    is_open_ = true;
    return true;
}

void MockWavCaptureSource::Close() {
    is_open_ = false;
    preloaded_8ch_48k_.clear();
}

int64_t MockWavCaptureSource::ReadFrames(int32_t* out_8ch, size_t max_frames) {
    if (!is_open_ || !out_8ch || max_frames == 0) {
        return -2;
    }

    if (realtime_pacing_) {
        const auto chunk_us = static_cast<long long>((max_frames * 1000000ULL) / 48000ULL);
        std::this_thread::sleep_for(std::chrono::microseconds(chunk_us));
    }

    if (synthetic_mode_) {
        constexpr double kTwoPi = 6.28318530717958647692;
        for (size_t i = 0; i < max_frames; ++i) {
            std::memset(out_8ch + i * 8, 0, 8 * sizeof(int32_t));
            const double t = static_cast<double>(synth_sample_index_++) / 48000.0;
            // Alternate 1.5s speech-like 440Hz tone and 0.7s silence for VAD/punctuation tests.
            const double mod = std::fmod(t, 2.2);
            int32_t s = 0;
            if (mod < 1.5) {
                const double wave = 0.25 * std::sin(kTwoPi * 440.0 * t);
                s = static_cast<int32_t>(wave * 2147483647.0);
            }
            out_8ch[i * 8 + 0] = s;
            out_8ch[i * 8 + 6] = s;
            out_8ch[i * 8 + 7] = s;
        }
        return static_cast<int64_t>(max_frames);
    }

    const size_t total_frames = preloaded_8ch_48k_.size() / 8;
    if (read_frame_cursor_ >= total_frames) {
        if (loop_on_eof_ && total_frames > 0) {
            read_frame_cursor_ = 0;
        } else {
            return 0;
        }
    }

    const size_t n = std::min(max_frames, total_frames - read_frame_cursor_);
    std::memcpy(out_8ch,
                preloaded_8ch_48k_.data() + read_frame_cursor_ * 8,
                n * 8 * sizeof(int32_t));
    read_frame_cursor_ += n;
    return static_cast<int64_t>(n);
}

#ifdef SOGOU_ENABLE_ALSA
AlsaCaptureSource::AlsaCaptureSource(std::string device_name)
    : device_name_(std::move(device_name)) {}

AlsaCaptureSource::~AlsaCaptureSource() {
    Close();
}

bool AlsaCaptureSource::Open() {
    Close();
    snd_pcm_t* handle = nullptr;
    int err = snd_pcm_open(&handle, device_name_.c_str(), SND_PCM_STREAM_CAPTURE, 0);
    if (err < 0 || !handle) {
        return false;
    }

    snd_pcm_hw_params_t* params = nullptr;
    snd_pcm_hw_params_alloca(&params);
    snd_pcm_hw_params_any(handle, params);

    err = snd_pcm_hw_params_set_access(handle, params, SND_PCM_ACCESS_RW_INTERLEAVED);
    if (err >= 0) err = snd_pcm_hw_params_set_format(handle, params, SND_PCM_FORMAT_S32_LE);
    if (err >= 0) err = snd_pcm_hw_params_set_channels(handle, params, 8);

    unsigned int rate = 48000;
    if (err >= 0) err = snd_pcm_hw_params_set_rate_near(handle, params, &rate, nullptr);

    snd_pcm_uframes_t period_size = 960;  // 20 ms
    snd_pcm_uframes_t buffer_size = 7680; // 160 ms
    if (err >= 0) err = snd_pcm_hw_params_set_period_size_near(handle, params, &period_size, nullptr);
    if (err >= 0) err = snd_pcm_hw_params_set_buffer_size_near(handle, params, &buffer_size);
    if (err >= 0) err = snd_pcm_hw_params(handle, params);

    if (err < 0 || rate != 48000) {
        snd_pcm_close(handle);
        return false;
    }

    err = snd_pcm_prepare(handle);
    if (err < 0) {
        snd_pcm_close(handle);
        return false;
    }

    pcm_handle_ = handle;
    return true;
}

void AlsaCaptureSource::Close() {
    if (pcm_handle_) {
        snd_pcm_t* handle = static_cast<snd_pcm_t*>(pcm_handle_);
        snd_pcm_drop(handle);
        snd_pcm_close(handle);
        pcm_handle_ = nullptr;
    }
}

int64_t AlsaCaptureSource::ReadFrames(int32_t* out_8ch, size_t max_frames) {
    if (!pcm_handle_ || !out_8ch || max_frames == 0) {
        return -2;
    }
    snd_pcm_t* handle = static_cast<snd_pcm_t*>(pcm_handle_);
    snd_pcm_sframes_t rc = snd_pcm_readi(handle, out_8ch, static_cast<snd_pcm_uframes_t>(max_frames));
    if (rc == -EPIPE) {
        snd_pcm_prepare(handle);
        return -1;
    }
    if (rc == -ESTRPIPE) {
        while ((rc = snd_pcm_resume(handle)) == -EAGAIN) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (rc < 0) {
            snd_pcm_prepare(handle);
        }
        return -1;
    }
    if (rc < 0) {
        rc = snd_pcm_recover(handle, static_cast<int>(rc), 1);
        return (rc < 0) ? -2 : -1;
    }
    return static_cast<int64_t>(rc);
}
#elif defined(__linux__)
ArecordPipeCaptureSource::ArecordPipeCaptureSource(std::string device_name)
    : device_name_(std::move(device_name)) {}

ArecordPipeCaptureSource::~ArecordPipeCaptureSource() {
    Close();
}

bool ArecordPipeCaptureSource::Open() {
    Close();
    int pipefd[2]{-1, -1};
    if (::pipe(pipefd) != 0) {
        return false;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return false;
    }

    if (pid == 0) {
        ::prctl(PR_SET_PDEATHSIG, SIGTERM);
        ::dup2(pipefd[1], STDOUT_FILENO);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        const char* argv[] = {
            "arecord",
            "-D", device_name_.c_str(),
            "-f", "S32_LE",
            "-r", "48000",
            "-c", "8",
            "-t", "raw",
            "-q",
            nullptr
        };
        ::execvp("arecord", const_cast<char* const*>(argv));
        ::_exit(127);
    }

    ::close(pipefd[1]);
    pipe_fd_ = pipefd[0];
    child_pid_ = static_cast<int>(pid);
    return true;
}

void ArecordPipeCaptureSource::Close() {
    if (pipe_fd_ >= 0) {
        ::close(pipe_fd_);
        pipe_fd_ = -1;
    }
    if (child_pid_ > 0) {
        ::kill(static_cast<pid_t>(child_pid_), SIGTERM);
        int status = 0;
        ::waitpid(static_cast<pid_t>(child_pid_), &status, 0);
        child_pid_ = -1;
    }
}

int64_t ArecordPipeCaptureSource::ReadFrames(int32_t* out_8ch, size_t max_frames) {
    if (pipe_fd_ < 0 || !out_8ch || max_frames == 0) {
        return -2;
    }
    const size_t frame_bytes = 8 * sizeof(int32_t);
    const size_t target_bytes = max_frames * frame_bytes;
    uint8_t* dst = reinterpret_cast<uint8_t*>(out_8ch);
    size_t got = 0;

    while (got < target_bytes) {
        const ssize_t n = ::read(pipe_fd_, dst + got, target_bytes - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -2;
        }
        if (n == 0) {
            break;
        }
        got += static_cast<size_t>(n);
    }
    return static_cast<int64_t>(got / frame_bytes);
}
#endif  // SOGOU_ENABLE_ALSA

AudioCapturePipeline::AudioCapturePipeline(AudioRingBuffer<int16_t>& asr_ring, UiBridge& ui_bridge)
    : asr_ring_(asr_ring), ui_bridge_(ui_bridge) {}

AudioCapturePipeline::~AudioCapturePipeline() {
    Stop();
}

bool AudioCapturePipeline::Start(const AppConfig& config,
                                 const std::string& wav_output_path,
                                 std::unique_ptr<IPcmCaptureSource> custom_source,
                                 std::function<void()> on_eof_callback) {
    Stop();

    dsp_.Reset();
    dsp_.SetHpfEnabled(config.enable_wiener_or_hpf);
    dsp_.SetMicMode(config.dual_mic_mix ? MicMode::DualTopCh6Ch7 : config.mic_mode);
    archive_raw_8ch_ = config.archive_raw_8ch_wav;
    elapsed_ms_.store(0, std::memory_order_release);
    captured_frames_.store(0, std::memory_order_release);

    const bool wav_ok = archive_raw_8ch_
        ? wav_writer_.Open(wav_output_path, 48000, 8, 32)
        : wav_writer_.Open(wav_output_path, 16000, 1, 16);
    if (!wav_ok) {
        ui_bridge_.NotifyError("Failed to open WAV output: " + wav_output_path);
        return false;
    }

    if (custom_source) {
        source_ = std::move(custom_source);
    } else if (config.use_mock_audio) {
        source_ = std::make_unique<MockWavCaptureSource>(config.mock_wav_path, true, false);
    } else {
#ifdef SOGOU_ENABLE_ALSA
        source_ = std::make_unique<AlsaCaptureSource>(config.alsa_device);
#elif defined(__linux__)
        source_ = std::make_unique<ArecordPipeCaptureSource>(config.alsa_device);
#else
        source_ = std::make_unique<MockWavCaptureSource>(config.mock_wav_path, true, false);
#endif
    }

    if (!source_->Open()) {
        wav_writer_.Close();
        source_.reset();
        ui_bridge_.NotifyError("Failed to open audio capture source");
        return false;
    }

    stop_requested_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    capture_thread_ = std::thread(&AudioCapturePipeline::CaptureLoop, this, std::move(on_eof_callback));
    return true;
}

void AudioCapturePipeline::Stop() {
    stop_requested_.store(true, std::memory_order_release);
    if (capture_thread_.joinable()) {
        capture_thread_.join();
    }
    if (source_) {
        source_->Close();
        source_.reset();
    }
    wav_writer_.Close();
    running_.store(false, std::memory_order_release);
}

void AudioCapturePipeline::CaptureLoop(std::function<void()> on_eof_callback) {
    TryEnableRealtimePriority();

    std::vector<int32_t> raw_8ch(kChunkFrames48k * 8);
    std::vector<int16_t> mono_16k;
    mono_16k.reserve(kChunkFrames48k / 3 + 16);

    auto last_ui_update = std::chrono::steady_clock::now();

    while (!stop_requested_.load(std::memory_order_acquire)) {
        const int64_t frames_read = source_->ReadFrames(raw_8ch.data(), kChunkFrames48k);
        if (frames_read == -1) {
            // Transient ALSA xrun / resume recovered; continue capturing.
            continue;
        }
        if (frames_read < -1) {
            ui_bridge_.NotifyError("Audio capture read error");
            break;
        }
        if (frames_read == 0) {
            // Clean EOF (e.g. MockWavCaptureSource).
            if (on_eof_callback) {
                on_eof_callback();
            }
            break;
        }

        const size_t nframes = static_cast<size_t>(frames_read);

        if (archive_raw_8ch_) {
            // Optional raw 48kHz 8ch S32_LE archive (NEVER blocks on ASR).
            wav_writer_.PushFrames(raw_8ch.data(), nframes);
        }

        const uint64_t total =
            captured_frames_.fetch_add(nframes, std::memory_order_relaxed) + nframes;
        const uint64_t cur_elapsed_ms = (total * 1000ULL) / 48000ULL;
        elapsed_ms_.store(cur_elapsed_ms, std::memory_order_relaxed);

        // DSP: ch6 (or ch6+ch7) -> Q15 3:1 FIR -> 120Hz HPF -> AGC + soft-knee limiter.
        mono_16k.clear();
        AudioMetrics metrics{};
        dsp_.Process48k8chTo16kMono(raw_8ch.data(), nframes, mono_16k, &metrics);

        if (!archive_raw_8ch_ && !mono_16k.empty()) {
            // Default lightweight 16kHz / 16-bit mono WAV archive (32 KB/s, zero bus contention).
            wav_writer_.PushFrames16(mono_16k.data(), mono_16k.size());
        }

        // Push 16kHz mono to elastic 30s ASR RingBuffer (wait-free).
        if (!mono_16k.empty()) {
            asr_ring_.Push(mono_16k.data(), mono_16k.size());
        }

        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_ui_update).count() >= 50) {
            metrics.captured_frames = total;
            metrics.dropped_wav_frames = wav_writer_.DroppedFrames();
            metrics.dropped_asr_frames = asr_ring_.DroppedCount();
            metrics.elapsed_ms = cur_elapsed_ms;
            ui_bridge_.UpdateAudioMetrics(metrics);
            last_ui_update = now;
        }
    }

    // Final metrics flush.
    AudioMetrics final_metrics{};
    final_metrics.captured_frames = captured_frames_.load(std::memory_order_relaxed);
    final_metrics.dropped_wav_frames = wav_writer_.DroppedFrames();
    final_metrics.dropped_asr_frames = asr_ring_.DroppedCount();
    final_metrics.elapsed_ms = elapsed_ms_.load(std::memory_order_relaxed);
    ui_bridge_.UpdateAudioMetrics(final_metrics);

    running_.store(false, std::memory_order_release);
}

}  // namespace sogou_e1
