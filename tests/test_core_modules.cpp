#include "async_wav_writer.h"
#include "note_store.h"
#include "test_common.h"
#include "thermal_governor.h"
#include "transcript_writer.h"
#include "ui_bridge.h"
#include "utterance_segmenter.h"
#include "vad_gate.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace sogou_e1;
using namespace sogou_e1_test;

namespace {

void WriteFileText(const std::filesystem::path& p, const std::string& content) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary);
    ofs << content;
}

void TestTranscriptWriterFormatting() {
    ASSERT_EQ(TranscriptWriter::FormatPauseText("你好世界", 500, false), "你好世界，");
    ASSERT_EQ(TranscriptWriter::FormatPauseText("hello world", 500, false), "hello world, ");
    ASSERT_EQ(TranscriptWriter::FormatPauseText("你好世界", 1200, true), "你好世界。");
    ASSERT_EQ(TranscriptWriter::FormatPauseText("hello world", 1200, true), "hello world.");
    ASSERT_EQ(TranscriptWriter::FormatPauseText("已经有句号。", 1500, true), "已经有句号。");
    ASSERT_EQ(TranscriptWriter::FormatBookmarkLabel(83000), "[★ 01:23]");

    TempDir tmp("writer");
    const std::string txt_path = (tmp.Path() / "note.txt").string();
    const std::string srt_path = (tmp.Path() / "note.srt").string();

    {
        TranscriptWriter w;
        ASSERT_TRUE(w.Open(txt_path, srt_path));
        w.WriteSegment(0, 1200, "第一句，", false);
        w.WriteSegment(1200, 2600, "第二句。", true);
        w.WriteBookmark(2700);
        w.Close();
    }

    std::ifstream tfs(txt_path, std::ios::binary);
    std::string txt((std::istreambuf_iterator<char>(tfs)), std::istreambuf_iterator<char>());
    ASSERT_TRUE(txt.find("第一句，第二句。\n") != std::string::npos);
    ASSERT_TRUE(txt.find("[★ 00:02]") != std::string::npos);

    std::ifstream sfs(srt_path, std::ios::binary);
    std::string srt((std::istreambuf_iterator<char>(sfs)), std::istreambuf_iterator<char>());
    ASSERT_TRUE(srt.find("00:00:00,000 --> 00:00:01,200") != std::string::npos);
    ASSERT_TRUE(srt.find("00:00:01,200 --> 00:00:02,600") != std::string::npos);
}

void TestNoteStoreCrudAndSafety() {
    TempDir tmp("notes");
    WriteFileText(tmp.Path() / "20261205_101500.txt", "会议记录开始\n[★ 00:45] 重点结论\n");
    WriteFileText(tmp.Path() / "20261205_101500.srt", "1\n00:00:00,000 --> 00:00:02,000\n会议记录开始\n");

    // Minimal valid 48kHz 8ch S32_LE WAV (1 second = 48000 * 32 bytes)
    {
        std::ofstream wfs(tmp.Path() / "20261205_101500.wav", std::ios::binary);
        uint8_t hdr[44]{};
        std::memcpy(hdr, "RIFF", 4);
        std::memcpy(hdr + 8, "WAVEfmt ", 8);
        hdr[16] = 16;
        hdr[20] = 1;
        hdr[22] = 8;
        const uint32_t sr = 48000;
        const uint32_t br = 48000 * 32;
        std::memcpy(hdr + 24, &sr, 4);
        std::memcpy(hdr + 28, &br, 4);
        hdr[32] = 32;
        hdr[34] = 32;
        std::memcpy(hdr + 36, "data", 4);
        const uint32_t dsz = 48000 * 32;
        std::memcpy(hdr + 40, &dsz, 4);
        wfs.write(reinterpret_cast<const char*>(hdr), 44);
        std::vector<char> zeros(48000 * 32, 0);
        wfs.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
    }

    NoteStore store(tmp.Str());
    const auto notes = store.ListNotes();
    ASSERT_EQ(notes.size(), 1u);
    ASSERT_EQ(notes[0].id, "20261205_101500");
    ASSERT_TRUE(notes[0].has_wav);
    ASSERT_TRUE(notes[0].has_txt);
    ASSERT_TRUE(notes[0].has_srt);
    ASSERT_EQ(notes[0].duration_ms, 1000u);

    const auto detail = store.GetNoteDetail("20261205_101500");
    ASSERT_TRUE(detail.has_value());
    ASSERT_EQ(detail->bookmarks.size(), 1u);
    ASSERT_EQ(detail->bookmarks[0].offset_ms, 45000u);

    // Path traversal rejection
    ASSERT_FALSE(store.GetNoteDetail("../etc/passwd").has_value());
    ASSERT_FALSE(store.DeleteNote("../etc/passwd"));
    ASSERT_FALSE(store.DeleteNote("a/b"));

    ASSERT_TRUE(store.DeleteNote("20261205_101500"));
    ASSERT_EQ(store.ListNotes().size(), 0u);
    ASSERT_TRUE(NoteStore::IsRtcValid());
}

void TestThermalGovernorHysteresis() {
    TempDir tmp("thermal");
    const auto temp_path = tmp.Path() / "sys/class/thermal/thermal_zone0/temp";
    const auto bat_cap = tmp.Path() / "sys/class/power_supply/rk816-battery/capacity";
    const auto bat_stat = tmp.Path() / "sys/class/power_supply/rk816-battery/status";
    const auto cpu_freq = tmp.Path() / "sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq";
    const auto cpu_max_freq = tmp.Path() / "sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq";
    const auto cpu3_online = tmp.Path() / "sys/devices/system/cpu/cpu3/online";
    const auto cpu_online = tmp.Path() / "sys/devices/system/cpu/online";

    WriteFileText(temp_path, "42000\n");
    WriteFileText(bat_cap, "88\n");
    WriteFileText(bat_stat, "Discharging\n");
    WriteFileText(cpu_freq, "816000\n");
    WriteFileText(cpu_max_freq, "816000\n");
    WriteFileText(cpu3_online, "1\n");
    WriteFileText(cpu_online, "0-3\n");

    auto read_line = [](const std::filesystem::path& p) {
        std::ifstream ifs(p);
        std::string s;
        std::getline(ifs, s);
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
        return s;
    };

    UiBridge bridge;
    NoteStore store(tmp.Str());
    AppConfig cfg;
    cfg.thermal_throttle_c = 76.0f;
    cfg.thermal_critical_c = 85.0f;

    ThermalGovernor gov(bridge, store, cfg, tmp.Str());
    ASSERT_EQ(gov.EvaluateOnce(), ThermalState::Normal);
    // Idle defaults to 408 MHz power-save
    ASSERT_EQ(gov.TargetMaxFreqKhz(), 408000);
    ASSERT_EQ(read_line(cpu_max_freq), "408000");

    // Recording starts (<76C) -> uncap factory 816MHz up to 1296 MHz
    gov.SetRecordingActive(true);
    ASSERT_EQ(gov.TargetMaxFreqKhz(), 1296000);
    ASSERT_EQ(read_line(cpu_max_freq), "1296000");

    auto snap = bridge.GetSnapshot();
    ASSERT_EQ(snap.system.battery_percent, 88);
    ASSERT_FALSE(snap.system.battery_charging);
    ASSERT_EQ(snap.system.cpu_freq_mhz, 816);
    ASSERT_EQ(snap.system.online_cores, 4);

    // Trigger >=76C throttle -> 1008 MHz + cpu3 off
    WriteFileText(temp_path, "78500\n");
    ASSERT_EQ(gov.EvaluateOnce(), ThermalState::Throttled);
    ASSERT_EQ(gov.TargetMaxFreqKhz(), 1008000);
    ASSERT_EQ(read_line(cpu_max_freq), "1008000");
    ASSERT_EQ(read_line(cpu3_online), "0");
    snap = bridge.GetSnapshot();
    ASSERT_TRUE(snap.system.asr_throttled);

    // Trigger >=85C critical -> 816 MHz + cpu3 off
    WriteFileText(temp_path, "87000\n");
    ASSERT_EQ(gov.EvaluateOnce(), ThermalState::Critical);
    ASSERT_EQ(gov.TargetMaxFreqKhz(), 816000);
    ASSERT_EQ(read_line(cpu_max_freq), "816000");

    // Drop below 71C hysteresis while still recording -> restores 1296 MHz + cpu3 on
    WriteFileText(temp_path, "65000\n");
    ASSERT_EQ(gov.EvaluateOnce(), ThermalState::Normal);
    ASSERT_EQ(gov.TargetMaxFreqKhz(), 1296000);
    ASSERT_EQ(read_line(cpu_max_freq), "1296000");
    ASSERT_EQ(read_line(cpu3_online), "1");
    snap = bridge.GetSnapshot();
    ASSERT_FALSE(snap.system.asr_throttled);

    // Stopping recording -> drops back to 408 MHz idle power-save
    gov.SetRecordingActive(false);
    ASSERT_EQ(gov.TargetMaxFreqKhz(), 408000);
    ASSERT_EQ(read_line(cpu_max_freq), "408000");
}

void TestVadGateSoftSpeech53dbfsAndFloorAdapt() {
    // Default VadGate uses 500ms hangover and 350ms pre-roll (5600 samples @ 16kHz).
    VadGate vad;
    std::vector<float> fed;

    // 1.0s of -75 dBFS room floor (440 Hz tone at ~0.00018 FS -> peak ~6 LSB)
    std::vector<int16_t> room_noise(1600);
    for (int c = 0; c < 10; ++c) {
        for (size_t i = 0; i < room_noise.size(); ++i) {
            room_noise[i] = static_cast<int16_t>(
                0.00025 * std::sin(6.2831853 * 220.0 * (c * 1600 + i) / 16000.0) * 32767.0);
        }
        auto r = vad.ProcessChunk(room_noise.data(), room_noise.size(), fed);
        ASSERT_FALSE(r.is_speech);
        ASSERT_FALSE(r.should_feed_asr);
        ASSERT_TRUE(fed.empty());
    }

    // Now feed -48 dBFS soft speech (440 Hz sine at 0.0056 FS -> RMS ~0.0040 = -48 dBFS)
    std::vector<int16_t> soft_speech(1600);
    for (size_t i = 0; i < soft_speech.size(); ++i) {
        soft_speech[i] = static_cast<int16_t>(
            0.0056 * std::sin(6.2831853 * 440.0 * i / 16000.0) * 32767.0);
    }
    auto r_soft = vad.ProcessChunk(soft_speech.data(), soft_speech.size(), fed);
    ASSERT_TRUE(r_soft.is_speech);
    ASSERT_TRUE(r_soft.should_feed_asr);
    // 350ms pre-roll (5600) + 1600 current chunk = 7200 samples
    ASSERT_EQ(fed.size(), 5600u + 1600u);
}

void TestVadGate300msPreroll() {
    VadGate vad(16000, true, 360, 300);

    // Feed 500ms of quiet low-amplitude tag signal (0.002 FS, below 0.010 speech threshold)
    // in 100ms chunks (1600 samples).
    std::vector<int16_t> quiet(1600, 64);  // ~0.00195 FS
    std::vector<float> fed;
    for (int c = 0; c < 5; ++c) {
        auto r = vad.ProcessChunk(quiet.data(), quiet.size(), fed);
        ASSERT_FALSE(r.should_feed_asr);
        ASSERT_TRUE(fed.empty());
    }

    // Now feed 100ms speech burst (440Hz at 0.30 FS) -> must prepend 300ms = 4800 pre-roll samples!
    std::vector<int16_t> speech(1600);
    for (size_t i = 0; i < speech.size(); ++i) {
        speech[i] = static_cast<int16_t>(0.30 * std::sin(6.2831853 * 440.0 * i / 16000.0) * 32767.0);
    }
    auto r_speech = vad.ProcessChunk(speech.data(), speech.size(), fed);
    ASSERT_TRUE(r_speech.is_speech);
    ASSERT_TRUE(r_speech.should_feed_asr);
    ASSERT_EQ(fed.size(), 4800u + 1600u);
    // First 4800 samples must match the pre-roll quiet tag (~64 / 32768)
    ASSERT_NEAR(fed[0], 64.0f / 32768.0f, 1e-4);
    ASSERT_NEAR(fed[4799], 64.0f / 32768.0f, 1e-4);
}

void TestBilingualItnFormatting() {
    ASSERT_EQ(TranscriptWriter::StripSenseVoiceTags("<|zh|><|NEUTRAL|><|Speech|><|withitn|>昨天是▁MONDAY。"),
              "昨天是 MONDAY。");
    ASSERT_EQ(TranscriptWriter::FormatBilingualItn("<|yue|><|EMO_UNKNOWN|><|Speech|><|withitn|>你能听得懂粤语吗？"),
              "你能听得懂粤语吗？");
    ASSERT_EQ(TranscriptWriter::FormatBilingualItn("昨天是MONDAY TODAY IS AFTER TOMORROW"),
              "昨天是 Monday today is after tomorrow");
    ASSERT_EQ(TranscriptWriter::FormatBilingualItn("使用API和CPU测试WIFI连接OK"),
              "使用 API 和 CPU 测试 WiFi 连接 OK");
    ASSERT_EQ(TranscriptWriter::FormatBilingualItn("HELLO WORLD"),
              "Hello world");
}

void TestUtteranceSegmenterAndSilenceFolding() {
    auto make_tone = [](size_t samples, double amp) {
        std::vector<int16_t> pcm(samples);
        for (size_t i = 0; i < samples; ++i) {
            pcm[i] = static_cast<int16_t>(
                amp * std::sin(6.2831853 * 440.0 * static_cast<double>(i) / 16000.0) * 32767.0);
        }
        return pcm;
    };

    // 1. 450ms pause cut + <350ms noise burst rejection
    UtteranceSegmenter seg;
    std::vector<UtteranceChunk> chunks;
    // Short 200ms burst + 500ms silence -> rejected (< 350ms min_speech_ms)
    auto short_burst = make_tone(3200, 0.25);
    std::vector<int16_t> sil500(8000, 0);
    seg.Feed(short_burst.data(), short_burst.size(), chunks);
    seg.Feed(sil500.data(), sil500.size(), chunks);
    ASSERT_EQ(chunks.size(), 0u);

    // 600ms speech + 460ms silence -> cuts on 450ms pause with ended_by_pause=true
    auto speech600 = make_tone(9600, 0.25);
    std::vector<int16_t> sil460(7360, 0);
    seg.Feed(speech600.data(), speech600.size(), chunks);
    seg.Feed(sil460.data(), sil460.size(), chunks);
    ASSERT_EQ(chunks.size(), 1u);
    ASSERT_TRUE(chunks[0].ended_by_pause);

    // 2. Valley split near 4-5s when continuous speech reaches max_utterance_ms (5000ms)
    seg.Reset();
    chunks.clear();
    auto speech3900 = make_tone(16000 * 39 / 10, 0.25);  // 3.9s
    auto valley200 = make_tone(3200, 0.005);            // 0.2s low-energy valley in [4.0s, 5.0s]
    auto speech1200 = make_tone(19200, 0.25);           // 1.2s pushes past 5.0s
    seg.Feed(speech3900.data(), speech3900.size(), chunks);
    seg.Feed(valley200.data(), valley200.size(), chunks);
    seg.Feed(speech1200.data(), speech1200.size(), chunks);
    ASSERT_EQ(chunks.size(), 1u);
    ASSERT_FALSE(chunks[0].ended_by_pause);
    // Cut should occur at the valley (~4.0s-4.1s, well before 5.0s = 80000 samples)
    ASSERT_LE(chunks[0].samples_16k.size(), 72000u);
    seg.Flush(chunks);
    ASSERT_EQ(chunks.size(), 2u);

    // 3. Silence folding (>120ms internal pause collapsed to 70ms)
    const size_t frame_samples = 320;  // 20ms @ 16kHz
    const size_t total_frames = 60;    // 1.2s: 15 speech, 20 silence (400ms), 25 speech
    std::vector<float> samples(total_frames * frame_samples, 0.2f);
    std::vector<bool> is_speech(total_frames, true);
    for (size_t f = 15; f < 35; ++f) {
        is_speech[f] = false;
        std::fill(samples.begin() + f * frame_samples,
                  samples.begin() + (f + 1) * frame_samples, 0.0f);
    }
    const auto folded = UtteranceSegmenter::FoldInternalSilences(
        samples, is_speech, frame_samples, 120, 70, 16000);
    // 20 silence frames (400ms) -> ceil(70/20)=4 frames (80ms) => 16 frames saved = 5120 samples
    ASSERT_EQ(folded.size(), (total_frames - 16) * frame_samples);
}

void TestAsyncWavWriter256KbBatching() {
    TempDir tmp("wav256k");
    const std::string wav_path = (tmp.Path() / "batch256k.wav").string();
    AsyncWavWriter writer;
    ASSERT_TRUE(writer.Open(wav_path, 16000, 1, 16));

    // Write > 256 KB (160,000 samples = 320,000 bytes = 10s @ 16k mono)
    std::vector<int16_t> chunk(16000, 1234);
    for (int i = 0; i < 10; ++i) {
        ASSERT_EQ(writer.PushFrames16(chunk.data(), chunk.size()), chunk.size());
    }
    writer.Close();
    ASSERT_EQ(writer.DroppedFrames(), 0u);
    ASSERT_EQ(writer.WrittenFrames(), 160000u);

    std::ifstream ifs(wav_path, std::ios::binary | std::ios::ate);
    ASSERT_TRUE(ifs.is_open());
    ASSERT_EQ(static_cast<uint64_t>(ifs.tellg()), 44ULL + 320000ULL);
}

void TestUiBridgeNoDeadlockInSubscriber() {
    UiBridge bridge;
    bool callback_ran = false;
    uint64_t sub = bridge.Subscribe([&](const UiEvent&) {
        // Calling GetSnapshot() inside subscriber must NEVER deadlock.
        auto snap = bridge.GetSnapshot();
        ASSERT_EQ(snap.recording_state, RecordingState::Recording);
        callback_ran = true;
    });
    bridge.SetRecordingState(RecordingState::Recording, "20261205_120000");
    ASSERT_TRUE(callback_ran);
    bridge.Unsubscribe(sub);
}

}  // namespace

int main() {
    std::cout << "Running core modules unit tests...\n";
    TestTranscriptWriterFormatting();
    TestNoteStoreCrudAndSafety();
    TestThermalGovernorHysteresis();
    TestVadGateSoftSpeech53dbfsAndFloorAdapt();
    TestVadGate300msPreroll();
    TestBilingualItnFormatting();
    TestUtteranceSegmenterAndSilenceFolding();
    TestAsyncWavWriter256KbBatching();
    TestUiBridgeNoDeadlockInSubscriber();

    if (FailureCount() == 0) {
        std::cout << "All core module tests PASSED.\n";
        return 0;
    }
    std::cerr << FailureCount() << " core module assertion(s) FAILED.\n";
    return 1;
}
