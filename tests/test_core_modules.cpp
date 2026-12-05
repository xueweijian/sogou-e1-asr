#include "note_store.h"
#include "test_common.h"
#include "thermal_governor.h"
#include "transcript_writer.h"
#include "ui_bridge.h"

#include <chrono>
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
    const auto cpu_online = tmp.Path() / "sys/devices/system/cpu/online";

    WriteFileText(temp_path, "42000\n");
    WriteFileText(bat_cap, "88\n");
    WriteFileText(bat_stat, "Discharging\n");
    WriteFileText(cpu_freq, "816000\n");
    WriteFileText(cpu_online, "0-3\n");

    UiBridge bridge;
    NoteStore store(tmp.Str());
    AppConfig cfg;
    cfg.thermal_throttle_c = 76.0f;
    cfg.thermal_critical_c = 85.0f;

    ThermalGovernor gov(bridge, store, cfg, tmp.Str());
    ASSERT_EQ(gov.EvaluateOnce(), ThermalState::Normal);
    auto snap = bridge.GetSnapshot();
    ASSERT_EQ(snap.system.battery_percent, 88);
    ASSERT_FALSE(snap.system.battery_charging);
    ASSERT_EQ(snap.system.cpu_freq_mhz, 816);
    ASSERT_EQ(snap.system.online_cores, 4);

    // Trigger >76C throttle
    WriteFileText(temp_path, "78500\n");
    ASSERT_EQ(gov.EvaluateOnce(), ThermalState::Throttled);
    snap = bridge.GetSnapshot();
    ASSERT_TRUE(snap.system.asr_throttled);

    // Trigger >85C critical
    WriteFileText(temp_path, "87000\n");
    ASSERT_EQ(gov.EvaluateOnce(), ThermalState::Critical);

    // Drop below 71C hysteresis -> recovers to Normal
    WriteFileText(temp_path, "65000\n");
    ASSERT_EQ(gov.EvaluateOnce(), ThermalState::Normal);
    snap = bridge.GetSnapshot();
    ASSERT_FALSE(snap.system.asr_throttled);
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
    TestUiBridgeNoDeadlockInSubscriber();

    if (FailureCount() == 0) {
        std::cout << "All core module tests PASSED.\n";
        return 0;
    }
    std::cerr << FailureCount() << " core module assertion(s) FAILED.\n";
    return 1;
}
