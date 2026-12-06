#include "asr_backend.h"
#include "asr_engine.h"
#include "audio_capture.h"
#include "ring_buffer.h"
#include "test_common.h"
#include "ui_bridge.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace sogou_e1;
using namespace sogou_e1_test;

namespace {

constexpr double kTwoPi = 6.28318530717958647692;

// Generates an 8ch 48kHz S32_LE WAV file with speech bursts (440Hz tone on ch6/ch7)
// separated by pauses (silence) to test RTF > 1.0 elastic catch-up + zero frame drops.
bool WriteSynthetic8chWav(const std::string& path,
                          const std::vector<std::pair<double, bool>>& segments) {
    uint64_t total_frames = 0;
    for (const auto& seg : segments) {
        total_frames += static_cast<uint64_t>(std::llround(seg.first * 48000.0));
    }

    const uint32_t data_bytes = static_cast<uint32_t>(total_frames * 8 * sizeof(int32_t));
    const uint32_t riff_size = 36U + data_bytes;
    auto put_u16 = [](uint8_t* p, uint16_t v) {
        p[0] = static_cast<uint8_t>(v & 0xFF);
        p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    };
    auto put_u32 = [](uint8_t* p, uint32_t v) {
        p[0] = static_cast<uint8_t>(v & 0xFF);
        p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };

    uint8_t hdr[44]{};
    std::memcpy(hdr + 0, "RIFF", 4);
    put_u32(hdr + 4, riff_size);
    std::memcpy(hdr + 8, "WAVE", 4);
    std::memcpy(hdr + 12, "fmt ", 4);
    put_u32(hdr + 16, 16);
    put_u16(hdr + 20, 1);        // PCM
    put_u16(hdr + 22, 8);        // 8 ch
    put_u32(hdr + 24, 48000);    // 48 kHz
    put_u32(hdr + 28, 48000 * 8 * 4);
    put_u16(hdr + 32, 32);       // block align
    put_u16(hdr + 34, 32);       // bits per sample
    std::memcpy(hdr + 36, "data", 4);
    put_u32(hdr + 40, data_bytes);

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(hdr), 44);

    uint64_t sample_idx = 0;
    std::vector<int32_t> frame(8, 0);
    for (const auto& seg : segments) {
        const size_t seg_frames = static_cast<size_t>(std::llround(seg.first * 48000.0));
        for (size_t i = 0; i < seg_frames; ++i) {
            std::fill(frame.begin(), frame.end(), 0);
            if (seg.second) {
                const double t = static_cast<double>(sample_idx) / 48000.0;
                const int32_t s = static_cast<int32_t>(
                    0.28 * std::sin(kTwoPi * 440.0 * t) * 2147483647.0);
                frame[0] = s;
                frame[6] = s;
                frame[7] = s;
            }
            ofs.write(reinterpret_cast<const char*>(frame.data()), 8 * sizeof(int32_t));
            ++sample_idx;
        }
    }
    return ofs.good();
}

// Simulates an ASR engine running slower than real-time (RTF = 1.15) during active speech,
// then catching up during pauses and EndOfRecording drain.
class SlowRtfAsrBackend : public IAsrBackend {
public:
    explicit SlowRtfAsrBackend(double target_rtf = 1.15) : target_rtf_(target_rtf) {}

    bool Initialize(const AsrModelConfig&) override {
        initialized_ = true;
        return true;
    }
    bool IsInitialized() const override { return initialized_; }
    std::string BackendName() const override { return "SlowMock"; }
    std::string ModelName() const override { return "slow-rtf-1.15"; }

    void StartStream() override {
        pending_samples_ = 0;
        total_fed_samples_ = 0;
        utterance_idx_ = 0;
        partial_.clear();
        endpoint_ = false;
    }

    void AcceptWaveform(const float*, size_t count) override {
        pending_samples_ += count;
        total_fed_samples_ += count;
    }

    void InputFinished() override {
        if (!partial_.empty()) {
            endpoint_ = true;
        }
    }

    bool IsReadyToDecode() override { return pending_samples_ >= 160; }

    void DecodeStep() override {
        const size_t step = pending_samples_;
        pending_samples_ = 0;
        const double audio_ms = (static_cast<double>(step) * 1000.0) / 16000.0;
        const auto sleep_us = static_cast<long long>(audio_ms * target_rtf_ * 1000.0);
        if (sleep_us > 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(sleep_us));
        }
        ++utterance_idx_;
        partial_ = "测试语音片段" + std::to_string((utterance_idx_ / 5) + 1);
    }

    std::string GetPartialResult() override { return partial_; }
    bool IsEndpoint() override { return endpoint_; }
    void ResetEndpoint() override {
        partial_.clear();
        endpoint_ = false;
        ++reset_count_;
    }
    void EndStream() override {}

    size_t TotalFedSamples() const { return total_fed_samples_; }
    size_t ResetCount() const { return reset_count_; }

private:
    double target_rtf_ = 1.15;
    bool initialized_ = false;
    size_t pending_samples_ = 0;
    size_t total_fed_samples_ = 0;
    size_t utterance_idx_ = 0;
    size_t reset_count_ = 0;
    std::string partial_;
    bool endpoint_ = false;
};

std::string ReadWholeFile(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return "";
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

void TestRingBufferWrapAndOverflow() {
    AudioRingBuffer<int16_t> rb(16);
    ASSERT_EQ(rb.Capacity(), 16u);
    ASSERT_EQ(rb.AvailableRead(), 0u);
    ASSERT_EQ(rb.AvailableWrite(), 16u);

    std::vector<int16_t> in1(12);
    for (int i = 0; i < 12; ++i) in1[i] = static_cast<int16_t>(100 + i);
    ASSERT_EQ(rb.Push(in1.data(), 12), 12u);
    ASSERT_EQ(rb.AvailableRead(), 12u);

    std::vector<int16_t> out1(8, 0);
    ASSERT_EQ(rb.Pop(out1.data(), 8), 8u);
    for (int i = 0; i < 8; ++i) ASSERT_EQ(out1[i], 100 + i);
    ASSERT_EQ(rb.AvailableRead(), 4u);

    // Push 15 samples: only 12 free -> 3 dropped without blocking.
    std::vector<int16_t> in2(15);
    for (int i = 0; i < 15; ++i) in2[i] = static_cast<int16_t>(200 + i);
    ASSERT_EQ(rb.Push(in2.data(), 15), 12u);
    ASSERT_EQ(rb.DroppedCount(), 3u);
    ASSERT_EQ(rb.AvailableRead(), 16u);

    std::vector<int16_t> out2(16, 0);
    ASSERT_EQ(rb.Pop(out2.data(), 16), 16u);
    for (int i = 0; i < 4; ++i) ASSERT_EQ(out2[i], 108 + i);
    for (int i = 0; i < 12; ++i) ASSERT_EQ(out2[4 + i], 200 + i);
}

void TestRingBufferConcurrentThroughput() {
    AudioRingBuffer<int16_t> rb(1024);
    constexpr size_t kTotal = 200000;
    std::atomic<bool> stop{false};

    std::thread producer([&]() {
        size_t sent = 0;
        std::vector<int16_t> blk(64);
        while (sent < kTotal) {
            const size_t avail = rb.AvailableWrite();
            if (avail == 0) {
                std::this_thread::yield();
                continue;
            }
            const size_t n = std::min<size_t>({blk.size(), avail, kTotal - sent});
            for (size_t i = 0; i < n; ++i) {
                blk[i] = static_cast<int16_t>((sent + i) & 0x7FFF);
            }
            const size_t pushed = rb.Push(blk.data(), n);
            sent += pushed;
        }
    });

    size_t received = 0;
    std::vector<int16_t> out(96);
    while (received < kTotal) {
        const size_t got = rb.Pop(out.data(), out.size());
        if (got == 0) {
            rb.WaitForData(1, std::chrono::milliseconds(5), stop);
            continue;
        }
        for (size_t i = 0; i < got; ++i) {
            ASSERT_EQ(out[i], static_cast<int16_t>((received + i) & 0x7FFF));
        }
        received += got;
    }

    producer.join();
    ASSERT_EQ(received, kTotal);
    ASSERT_EQ(rb.DroppedCount(), 0u);
}

void TestElasticCatchupRtf115WithPauses() {
    TempDir tmp("catchup");
    const std::string src_wav = (tmp.Path() / "input_8ch.wav").string();
    const std::string out_wav = (tmp.Path() / "20261205_210000.wav").string();
    const std::string out_txt = (tmp.Path() / "20261205_210000.txt").string();
    const std::string out_srt = (tmp.Path() / "20261205_210000.srt").string();

    // 1.4s speech -> 1.2s pause -> 1.4s speech -> 1.2s pause (5.2s total)
    const std::vector<std::pair<double, bool>> segments = {
        {1.4, true},
        {1.2, false},
        {1.4, true},
        {1.2, false},
    };
    ASSERT_TRUE(WriteSynthetic8chWav(src_wav, segments));

    UiBridge bridge;
    AudioRingBuffer<int16_t> asr_ring(480000);  // 30s @ 16kHz
    AudioCapturePipeline capture(asr_ring, bridge);
    AsrEngine asr(asr_ring, bridge);

    AppConfig cfg;
    cfg.asr_backend = AsrBackendKind::Mock;
    cfg.enable_vad = true;
    cfg.enable_wiener_or_hpf = true;

    auto slow_backend = std::make_unique<SlowRtfAsrBackend>(1.15);
    auto* slow_ptr = slow_backend.get();
    ASSERT_TRUE(asr.Prewarm(cfg, std::move(slow_backend)));
    ASSERT_TRUE(asr.StartSession(out_txt, out_srt));

    std::atomic<bool> eof_hit{false};
    auto mock_src = std::make_unique<MockWavCaptureSource>(src_wav, true, false);
    const auto t_start = std::chrono::steady_clock::now();
    ASSERT_TRUE(capture.Start(cfg, out_wav, std::move(mock_src), [&]() {
        eof_hit.store(true, std::memory_order_release);
    }));

    // Wait for EOF (must complete around ~5.2s regardless of RTF=1.15 ASR backlog).
    const auto deadline = t_start + std::chrono::seconds(15);
    bool bookmarked = false;
    while (!eof_hit.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        if (!bookmarked && capture.ElapsedMs() >= 1200) {
            asr.AddBookmark(capture.ElapsedMs());
            bookmarked = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ASSERT_TRUE(eof_hit.load(std::memory_order_acquire));

    capture.Stop();
    const double capture_wall_sec =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
    std::cout << "  [Catchup] Capture finished in " << capture_wall_sec
              << "s, captured_frames=" << capture.CapturedFrames()
              << ", dropped_wav=" << capture.DroppedWavFrames()
              << ", dropped_asr=" << asr_ring.DroppedCount()
              << ", backlog_at_stop=" << asr.BacklogSeconds() << "s\n";

    // Recording MUST NOT drop a single frame and MUST not stall on RTF=1.15 ASR.
    ASSERT_EQ(capture.CapturedFrames(), static_cast<uint64_t>(5.2 * 48000));
    ASSERT_EQ(capture.DroppedWavFrames(), 0u);
    ASSERT_EQ(asr_ring.DroppedCount(), 0u);

    // Drain remaining backlog cleanly and close .txt / .srt.
    asr.StopSession(15000);
    ASSERT_EQ(asr_ring.AvailableRead(), 0u);
    ASSERT_GE(slow_ptr->TotalFedSamples(), static_cast<size_t>(16000 * 2.0));
    ASSERT_GE(asr.LastRtf(), 0.9f);
    // Streaming drift reset should trigger on >1.2s silence gaps
    ASSERT_GE(slow_ptr->ResetCount(), 1u);

    // Verify lightweight default 16kHz 1ch S16_LE WAV header and exact payload size.
    std::ifstream wfs(out_wav, std::ios::binary | std::ios::ate);
    ASSERT_TRUE(wfs.is_open());
    const auto wav_bytes = static_cast<uint64_t>(wfs.tellg());
    const uint64_t expected_samples_16k = capture.CapturedFrames() / 3ULL;
    const uint64_t expected_wav_bytes = 44ULL + expected_samples_16k * 2ULL;
    ASSERT_EQ(wav_bytes, expected_wav_bytes);

    wfs.seekg(0, std::ios::beg);
    uint8_t hdr[44]{};
    wfs.read(reinterpret_cast<char*>(hdr), 44);
    ASSERT_TRUE(std::memcmp(hdr, "RIFF", 4) == 0);
    ASSERT_TRUE(std::memcmp(hdr + 8, "WAVE", 4) == 0);
    const uint16_t wav_ch = static_cast<uint16_t>(hdr[22]) | (static_cast<uint16_t>(hdr[23]) << 8);
    const uint32_t wav_sr = static_cast<uint32_t>(hdr[24]) | (static_cast<uint32_t>(hdr[25]) << 8) |
                            (static_cast<uint32_t>(hdr[26]) << 16) | (static_cast<uint32_t>(hdr[27]) << 24);
    const uint16_t wav_bps = static_cast<uint16_t>(hdr[34]) | (static_cast<uint16_t>(hdr[35]) << 8);
    ASSERT_EQ(wav_ch, 1u);
    ASSERT_EQ(wav_sr, 16000u);
    ASSERT_EQ(wav_bps, 16u);
    const uint32_t data_chunk_sz = static_cast<uint32_t>(hdr[40]) |
                                   (static_cast<uint32_t>(hdr[41]) << 8) |
                                   (static_cast<uint32_t>(hdr[42]) << 16) |
                                   (static_cast<uint32_t>(hdr[43]) << 24);
    ASSERT_EQ(data_chunk_sz, static_cast<uint32_t>(expected_samples_16k * 2ULL));

    // Verify .txt & .srt outputs and bookmark.
    const std::string txt = ReadWholeFile(out_txt);
    const std::string srt = ReadWholeFile(out_srt);
    ASSERT_FALSE(txt.empty());
    ASSERT_FALSE(srt.empty());
    ASSERT_TRUE(txt.find("[★ 00:01]") != std::string::npos);
    ASSERT_TRUE(txt.find("测试语音片段") != std::string::npos);
    ASSERT_TRUE(srt.find("-->") != std::string::npos);

    const AppSnapshot snap = bridge.GetSnapshot();
    ASSERT_GE(snap.committed_segments.size(), 2u);
    asr.Shutdown();
}

void TestArchiveRaw8chWavMode() {
    TempDir tmp("raw8ch");
    const std::string src_wav = (tmp.Path() / "in8ch.wav").string();
    const std::string out_wav = (tmp.Path() / "raw8ch.wav").string();
    ASSERT_TRUE(WriteSynthetic8chWav(src_wav, {{0.5, true}}));

    UiBridge bridge;
    AudioRingBuffer<int16_t> asr_ring(48000);
    AudioCapturePipeline capture(asr_ring, bridge);

    AppConfig cfg;
    cfg.archive_raw_8ch_wav = true;
    std::atomic<bool> eof_hit{false};
    auto mock_src = std::make_unique<MockWavCaptureSource>(src_wav, false, false);
    ASSERT_TRUE(capture.Start(cfg, out_wav, std::move(mock_src), [&]() {
        eof_hit.store(true, std::memory_order_release);
    }));
    for (int i = 0; i < 100 && !eof_hit.load(std::memory_order_acquire); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(eof_hit.load(std::memory_order_acquire));
    capture.Stop();
    ASSERT_EQ(capture.DroppedWavFrames(), 0u);

    std::ifstream wfs(out_wav, std::ios::binary | std::ios::ate);
    ASSERT_TRUE(wfs.is_open());
    const uint64_t wav_bytes = static_cast<uint64_t>(wfs.tellg());
    ASSERT_EQ(wav_bytes, 44ULL + capture.CapturedFrames() * 32ULL);
}

// Simulates Zipformer chunk=64/96 lookahead holding back a short (<800ms) utterance
// until trailing zero-padding is fed before CommitUtterance/ResetEndpoint.
class LookaheadMockAsrBackend : public IAsrBackend {
public:
    bool Initialize(const AsrModelConfig&) override { return true; }
    bool IsInitialized() const override { return true; }
    std::string BackendName() const override { return "LookaheadMock"; }
    std::string ModelName() const override { return "chunk-64-lookahead"; }
    void StartStream() override {
        samples_since_reset_ = 0;
        pending_samples_ = 0;
        partial_.clear();
        wiped_before_flush_ = false;
    }
    void AcceptWaveform(const float*, size_t count) override {
        samples_since_reset_ += count;
        pending_samples_ += count;
    }
    void InputFinished() override {}
    bool IsReadyToDecode() override { return pending_samples_ >= 1600; }
    void DecodeStep() override {
        pending_samples_ = 0;
        // Requires >= 12800 samples (800 ms) lookahead before emitting "爸爸"
        if (samples_since_reset_ >= 12800) {
            partial_ = "爸爸";
        }
    }
    std::string GetPartialResult() override { return partial_; }
    bool IsEndpoint() override { return false; }
    void ResetEndpoint() override {
        if (samples_since_reset_ > 0 && samples_since_reset_ < 12800 && partial_.empty()) {
            wiped_before_flush_ = true;
        }
        samples_since_reset_ = 0;
        pending_samples_ = 0;
        partial_.clear();
    }
    void EndStream() override {}

    bool WipedBeforeFlush() const { return wiped_before_flush_; }

private:
    size_t samples_since_reset_ = 0;
    size_t pending_samples_ = 0;
    std::string partial_;
    bool wiped_before_flush_ = false;
};

void TestAsrTailFlushPreservesLookaheadShortUtterance() {
    TempDir tmp("tail_flush");
    const std::string out_txt = (tmp.Path() / "short.txt").string();
    const std::string out_srt = (tmp.Path() / "short.srt").string();

    UiBridge bridge;
    AudioRingBuffer<int16_t> asr_ring(48000);
    AsrEngine asr(asr_ring, bridge);

    AppConfig cfg;
    cfg.asr_backend = AsrBackendKind::Mock;
    cfg.enable_vad = true;

    auto backend = std::make_unique<LookaheadMockAsrBackend>();
    auto* backend_ptr = backend.get();
    ASSERT_TRUE(asr.Prewarm(cfg, std::move(backend)));
    ASSERT_TRUE(asr.StartSession(out_txt, out_srt));

    // Push 300ms speech (4800 samples) -> with 500ms VAD hangover = 800ms total?
    // Wait: push 200ms speech (3200 samples @ 0.25 FS) + 2.0s silence -> VAD feeds ~700ms (<800ms lookahead!).
    std::vector<int16_t> speech(3200);
    for (size_t i = 0; i < speech.size(); ++i) {
        speech[i] = static_cast<int16_t>(0.25 * std::sin(kTwoPi * 440.0 * i / 16000.0) * 32767.0);
    }
    std::vector<int16_t> silence(32000, 0);  // 2.0s silence
    asr_ring.Push(speech.data(), speech.size());
    asr_ring.Push(silence.data(), silence.size());

    // Wait for ring to drain during session, then stop
    for (int i = 0; i < 60 && asr_ring.AvailableRead() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    asr.StopSession(5000);

    ASSERT_FALSE(backend_ptr->WipedBeforeFlush());
    const std::string txt = ReadWholeFile(out_txt);
    std::cout << "  [TailFlush] Short utterance recovered txt: " << txt;
    ASSERT_TRUE(txt.find("爸爸") != std::string::npos);
    asr.Shutdown();
}

}  // namespace

int main() {
    std::cout << "Running RingBuffer & Elastic Catch-up tests...\n";
    TestRingBufferWrapAndOverflow();
    TestRingBufferConcurrentThroughput();
    TestElasticCatchupRtf115WithPauses();
    TestArchiveRaw8chWavMode();
    TestAsrTailFlushPreservesLookaheadShortUtterance();

    if (FailureCount() == 0) {
        std::cout << "All RingBuffer & Catch-up tests PASSED.\n";
        return 0;
    }
    std::cerr << FailureCount() << " RingBuffer/Catch-up assertion(s) FAILED.\n";
    return 1;
}
