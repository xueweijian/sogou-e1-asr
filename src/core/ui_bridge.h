#pragma once

#include "app_state.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace sogou_e1 {

// Thread-safe bridge between Audio/ASR/Thermal core threads and UI/HTTP threads.
// Design guarantees:
// 1. State setters are safe to call from any real-time or worker thread without blocking UI.
//    (Keep Audio Thread 1 updates lightweight; UI polls GetSnapshot() or listens via Subscribe().)
// 2. Callbacks are ALWAYS invoked outside internal mutex locks to prevent deadlocks.
// 3. UI & HTTP layers interact with core actions solely through CommandHandlers registered
//    by app_main (or test stubs), keeping UI/HTTP completely decoupled from audio/ASR headers.
class UiBridge {
public:
    using EventCallback = std::function<void(const UiEvent&)>;

    struct CommandHandlers {
        std::function<bool()> on_start_recording;
        std::function<bool()> on_stop_recording;
        std::function<bool()> on_add_bookmark;
        std::function<std::vector<NoteSummary>()> on_list_notes;
        std::function<std::optional<NoteDetail>(const std::string& note_id)> on_get_note_detail;
        std::function<bool(const std::string& note_id)> on_delete_note;
        std::function<bool(bool enabled)> on_set_http_export;
        std::function<bool(int64_t unix_epoch_sec)> on_sync_rtc;
        std::function<bool()> on_factory_restore_and_reboot;
        std::function<void(HardwareKey key, bool pressed)> on_hardware_key;
        std::function<bool(const std::string& mode)> on_set_engine_mode;
        std::function<bool(const std::string& lang)> on_set_sv_language;
    };

    UiBridge() = default;
    ~UiBridge() = default;

    UiBridge(const UiBridge&) = delete;
    UiBridge& operator=(const UiBridge&) = delete;

    // --- Handler registration (called by app_main or test harness) ---
    void SetCommandHandlers(CommandHandlers handlers);

    // --- Core -> UI state updates ---
    void SetRecordingState(RecordingState state, const std::string& active_note_id = "");
    void UpdateAudioMetrics(const AudioMetrics& metrics);
    void UpdateSystemStatus(const SystemStatus& status);
    void UpdateAsrStatus(AsrState state,
                         float rtf,
                         float backlog_sec,
                         float ring_fill_pct,
                         const std::string& active_model_name,
                         int queued_utterances = 0);
    void UpdateEngineConfigStatus(const std::string& engine_mode,
                                  const std::string& sv_language);
    void UpdateThermalAndPower(int battery_percent,
                               bool battery_charging,
                               float cpu_temp_c,
                               ThermalState thermal_state,
                               int cpu_freq_mhz,
                               int online_cores,
                               bool asr_throttled,
                               uint64_t free_storage_mb,
                               bool rtc_valid);
    void UpdateHttpStatus(bool active, uint16_t port, const std::string& wifi_ip);
    void UpdatePartialTranscript(const std::string& text, uint64_t start_ms);
    void AppendFinalSegment(const TranscriptSegment& segment);
    void AppendBookmark(uint64_t offset_ms, const std::string& label);
    void ResetTranscript();
    void NotifyNotesListChanged();
    void NotifyError(const std::string& message);

    // --- UI / HTTP read access ---
    AppSnapshot GetSnapshot() const;
    uint64_t GetStateVersion() const;
    std::string GetHttpExportUrl() const;

    // --- Event subscription (optional push notifications) ---
    uint64_t Subscribe(EventCallback cb);
    void Unsubscribe(uint64_t subscription_id);

    // --- UI / HTTP -> Core command invocations ---
    bool RequestStartRecording();
    bool RequestStopRecording();
    bool RequestToggleRecording();
    bool RequestAddBookmark();
    void HandleHardwareKey(HardwareKey key, bool pressed);

    std::vector<NoteSummary> ListNotes();
    std::optional<NoteDetail> GetNoteDetail(const std::string& note_id);
    bool DeleteNote(const std::string& note_id);

    bool SetHttpExportEnabled(bool enabled);
    bool SyncRtcTime(int64_t unix_epoch_sec);
    bool RequestFactoryRestoreAndReboot();
    bool SetEngineMode(const std::string& mode);
    bool SetSvLanguage(const std::string& lang);

private:
    void EmitEvent(const UiEvent& ev);

    mutable std::mutex state_mutex_;
    AppSnapshot snapshot_;

    mutable std::mutex handlers_mutex_;
    CommandHandlers handlers_;

    mutable std::mutex listeners_mutex_;
    uint64_t next_sub_id_ = 1;
    std::unordered_map<uint64_t, EventCallback> listeners_;
};

}  // namespace sogou_e1
