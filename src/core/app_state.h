#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sogou_e1 {

// Recording lifecycle state for Audio Thread (Thread 1).
// Audio recording MUST NEVER block on ASR or UI.
enum class RecordingState {
    Idle = 0,
    Starting,
    Recording,
    Paused,
    Stopping,
    Error
};

// Resident ASR engine state (Thread 2).
enum class AsrState {
    Uninitialized = 0,
    Loading,
    Ready,          // Pre-warmed, 0% CPU idle
    Transcribing,   // Active real-time decoding
    CatchingUp,     // RingBuffer draining after RTF > 1.0 burst
    Throttled,      // Reduced threads/paused due to thermal governor
    Error
};

// Thermal & power governor state based on /sys/class/thermal/thermal_zone0/temp.
enum class ThermalState {
    Normal = 0,     // < 68 C
    Warm,           // 68 - 76 C
    Throttled,      // > 76 C (auto-throttle active)
    Critical        // > 85 C (pause ASR, keep WAV recording)
};

// Physical keys on Sogou E1 (via Linux evdev) and logical UI actions.
enum class HardwareKey {
    Rec = 0,
    Mark,
    Stop,
    VolUp,
    VolDown,
    Power
};

// ASR backend selection.
enum class AsrBackendKind {
    Auto = 0,
    SherpaNcnn,
    SherpaOnnx,
    SenseVoiceCpp,
    Mock
};

// Microphone capture routing on Sogou E1 8-mic PDM array:
//   - OmniCh0: ch0 front omnidirectional MEMS mic (360-deg pickup, zero comb filtering)
//   - TopCh6: ch6 top directional mic
//   - DualTopCh6Ch7: 0.5*(ch6+ch7) top directional pair
enum class MicMode {
    OmniCh0 = 0,
    TopCh6,
    DualTopCh6Ch7
};

// Single transcript utterance or bookmark item displayed on UI and saved to .txt/.srt.
struct TranscriptSegment {
    uint64_t id = 0;
    uint64_t start_ms = 0;
    uint64_t end_ms = 0;
    std::string text;
    bool is_final = false;
    bool is_bookmark = false;
    std::string bookmark_label;  // e.g. "[★ 01:23]"
};

// Live audio capture and DSP metering updated by Thread 1.
struct AudioMetrics {
    float rms_db = -90.0f;
    float peak_db = -90.0f;
    float level_norm = 0.0f;         // Clamped [0.0, 1.0] for UI meter
    uint64_t captured_frames = 0;    // 48kHz frames captured
    uint64_t dropped_wav_frames = 0; // Should always be 0
    uint64_t dropped_asr_frames = 0; // RingBuffer overflow count if backlog > 30s
    uint64_t elapsed_ms = 0;
};

// System health, ASR elastic queue, and connectivity status.
struct SystemStatus {
    int battery_percent = -1;        // 0..100, -1 if unavailable
    bool battery_charging = false;
    float cpu_temp_c = 0.0f;
    ThermalState thermal_state = ThermalState::Normal;
    int cpu_freq_mhz = 0;
    int online_cores = 4;
    bool asr_throttled = false;

    AsrState asr_state = AsrState::Uninitialized;
    float asr_rtf = 0.0f;            // Real-time factor (decode_time / audio_time)
    float asr_backlog_sec = 0.0f;    // Buffered seconds waiting in 30s RingBuffer
    float ringbuffer_fill_pct = 0.0f;// 0..100%
    int asr_queued_utterances = 0;   // Micro-utterances queued in SenseVoice async queue

    std::string active_engine_mode = "sensevoice"; // "sensevoice" | "stream"
    std::string sv_language = "auto";              // "auto" | "zh" | "yue" | "en"

    bool wifi_connected = false;
    std::string wifi_ip;
    bool http_export_active = false;
    uint16_t http_port = 8080;

    std::string active_model_name;
    std::string status_message;
    uint64_t free_storage_mb = 0;
    bool rtc_valid = false;          // false if year < 2024 (factory 2019-10-02 bug)
};

// Metadata for a recorded note under notes_dir (e.g. /mnt/sdcard/notes/20261205_201500.*).
struct NoteSummary {
    std::string id;                  // Filename stem, e.g. "20261205_201500"
    std::string title;               // Display title or first snippet
    std::string wav_path;
    std::string txt_path;
    std::string srt_path;
    uint64_t wav_size_bytes = 0;
    uint64_t txt_size_bytes = 0;
    uint64_t srt_size_bytes = 0;
    uint64_t duration_ms = 0;
    int64_t created_epoch_sec = 0;
    bool has_wav = false;
    bool has_txt = false;
    bool has_srt = false;
};

struct BookmarkEntry {
    uint64_t offset_ms = 0;
    std::string label;               // e.g. "[★ 01:23]"
};

struct NoteDetail {
    NoteSummary summary;
    std::string full_text;
    std::vector<BookmarkEntry> bookmarks;
};

// Thread-safe immutable snapshot for UI rendering (30-60 Hz poll).
struct AppSnapshot {
    uint64_t state_version = 0;
    RecordingState recording_state = RecordingState::Idle;
    std::string active_note_id;
    AudioMetrics audio;
    SystemStatus system;
    std::vector<TranscriptSegment> committed_segments;
    std::string live_partial_text;
    uint64_t live_partial_start_ms = 0;
    std::string last_error;
};

// Event notification delivered to optional UI/HTTP subscribers.
enum class UiEventType {
    RecordingStateChanged = 0,
    PartialTranscriptUpdated,
    FinalSegmentAppended,
    BookmarkAdded,
    AudioMetricsUpdated,
    SystemStatusUpdated,
    TranscriptReset,
    NotesListChanged,
    ErrorOccurred
};

struct UiEvent {
    UiEventType type = UiEventType::SystemStatusUpdated;
    RecordingState recording_state = RecordingState::Idle;
    TranscriptSegment segment;
    std::string text;
};

// Runtime configuration (loaded from config.json or CLI args).
struct AppConfig {
    std::string notes_dir = "/mnt/sdcard/notes";
    std::string models_dir = "/mnt/sdcard/models";
    std::string alsa_device = "hw:2,0";
    bool use_mock_audio = false;
    std::string mock_wav_path;

    AsrBackendKind asr_backend = AsrBackendKind::Auto;
    std::string engine_mode = "sensevoice";  // "sensevoice" | "stream"
    std::string sv_language = "auto";        // "auto" | "zh" | "yue" | "en"
    std::string mode_conf_path = "/mnt/sdcard/models/mode.conf";
    std::string sv_model_path = "/mnt/sdcard/models/sensevoice-gguf/sense-voice-small-q4_k.gguf";
    std::string asr_model_dir;
    std::string ncnn_chunk_dir = "64";  // Prefer 64/ encoder (640ms low latency, 0.646 RTF @ 1296MHz T=4)
    int asr_threads = 4;                // T=4 optimal on RK3308 for chunk=64 (0.646 RTF)
    bool enable_vad = true;
    bool enable_wiener_or_hpf = true;
    MicMode mic_mode = MicMode::OmniCh0;// Default front omni ch0 for 360-deg 20cm-1.5m pickup
    bool dual_mic_mix = false;          // Deprecated compat flag; true forces DualTopCh6Ch7
    bool archive_raw_8ch_wav = false;   // false = lightweight 16kHz/16-bit mono WAV (32 KB/s)

    uint16_t http_port = 8080;
    bool auto_start_http = false;
    bool headless_ui = false;

    float thermal_throttle_c = 76.0f;
    float thermal_critical_c = 85.0f;
    std::string factory_restore_flag = "/userdata/system/SogouE1.disable";
    std::string takeover_binary_path = "/userdata/system/SogouE1";
};

inline const char* ToString(RecordingState s) {
    switch (s) {
        case RecordingState::Idle: return "Idle";
        case RecordingState::Starting: return "Starting";
        case RecordingState::Recording: return "Recording";
        case RecordingState::Paused: return "Paused";
        case RecordingState::Stopping: return "Stopping";
        case RecordingState::Error: return "Error";
    }
    return "Unknown";
}

inline const char* ToString(AsrState s) {
    switch (s) {
        case AsrState::Uninitialized: return "Uninitialized";
        case AsrState::Loading: return "Loading";
        case AsrState::Ready: return "Ready";
        case AsrState::Transcribing: return "Transcribing";
        case AsrState::CatchingUp: return "CatchingUp";
        case AsrState::Throttled: return "Throttled";
        case AsrState::Error: return "Error";
    }
    return "Unknown";
}

inline const char* ToString(ThermalState s) {
    switch (s) {
        case ThermalState::Normal: return "Normal";
        case ThermalState::Warm: return "Warm";
        case ThermalState::Throttled: return "Throttled";
        case ThermalState::Critical: return "Critical";
    }
    return "Unknown";
}

}  // namespace sogou_e1
