#include "ui_bridge.h"

#include <sstream>
#include <utility>

namespace sogou_e1 {

void UiBridge::SetCommandHandlers(CommandHandlers handlers) {
    std::lock_guard<std::mutex> lock(handlers_mutex_);
    handlers_ = std::move(handlers);
}

void UiBridge::SetRecordingState(RecordingState state, const std::string& active_note_id) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snapshot_.recording_state = state;
        if (!active_note_id.empty() || state == RecordingState::Idle) {
            snapshot_.active_note_id = active_note_id;
        }
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::RecordingStateChanged;
    ev.recording_state = state;
    ev.text = active_note_id;
    EmitEvent(ev);
}

void UiBridge::UpdateAudioMetrics(const AudioMetrics& metrics) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snapshot_.audio = metrics;
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::AudioMetricsUpdated;
    EmitEvent(ev);
}

void UiBridge::UpdateSystemStatus(const SystemStatus& status) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snapshot_.system = status;
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::SystemStatusUpdated;
    EmitEvent(ev);
}

void UiBridge::UpdateAsrStatus(AsrState state,
                               float rtf,
                               float backlog_sec,
                               float ring_fill_pct,
                               const std::string& active_model_name,
                               int queued_utterances) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snapshot_.system.asr_state = state;
        snapshot_.system.asr_rtf = rtf;
        snapshot_.system.asr_backlog_sec = backlog_sec;
        snapshot_.system.ringbuffer_fill_pct = ring_fill_pct;
        snapshot_.system.asr_queued_utterances = queued_utterances;
        if (!active_model_name.empty()) {
            snapshot_.system.active_model_name = active_model_name;
        }
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::SystemStatusUpdated;
    EmitEvent(ev);
}

void UiBridge::UpdateEngineConfigStatus(const std::string& engine_mode,
                                        const std::string& sv_language) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!engine_mode.empty()) {
            snapshot_.system.active_engine_mode = engine_mode;
        }
        if (!sv_language.empty()) {
            snapshot_.system.sv_language = sv_language;
        }
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::SystemStatusUpdated;
    EmitEvent(ev);
}

void UiBridge::UpdateThermalAndPower(int battery_percent,
                                     bool battery_charging,
                                     float cpu_temp_c,
                                     ThermalState thermal_state,
                                     int cpu_freq_mhz,
                                     int online_cores,
                                     bool asr_throttled,
                                     uint64_t free_storage_mb,
                                     bool rtc_valid) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snapshot_.system.battery_percent = battery_percent;
        snapshot_.system.battery_charging = battery_charging;
        snapshot_.system.cpu_temp_c = cpu_temp_c;
        snapshot_.system.thermal_state = thermal_state;
        snapshot_.system.cpu_freq_mhz = cpu_freq_mhz;
        snapshot_.system.online_cores = online_cores;
        snapshot_.system.asr_throttled = asr_throttled;
        snapshot_.system.free_storage_mb = free_storage_mb;
        snapshot_.system.rtc_valid = rtc_valid;
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::SystemStatusUpdated;
    EmitEvent(ev);
}

void UiBridge::UpdateHttpStatus(bool active, uint16_t port, const std::string& wifi_ip) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snapshot_.system.http_export_active = active;
        snapshot_.system.http_port = port;
        snapshot_.system.wifi_ip = wifi_ip;
        snapshot_.system.wifi_connected = !wifi_ip.empty() && wifi_ip != "127.0.0.1";
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::SystemStatusUpdated;
    EmitEvent(ev);
}

void UiBridge::UpdatePartialTranscript(const std::string& text, uint64_t start_ms) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snapshot_.live_partial_text = text;
        snapshot_.live_partial_start_ms = start_ms;
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::PartialTranscriptUpdated;
    ev.text = text;
    ev.segment.start_ms = start_ms;
    ev.segment.text = text;
    ev.segment.is_final = false;
    EmitEvent(ev);
}

void UiBridge::AppendFinalSegment(const TranscriptSegment& segment) {
    TranscriptSegment committed = segment;
    committed.is_final = true;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (committed.id == 0) {
            committed.id = snapshot_.committed_segments.size() + 1;
        }
        snapshot_.committed_segments.push_back(committed);
        if (snapshot_.committed_segments.size() > 500) {
            snapshot_.committed_segments.erase(snapshot_.committed_segments.begin());
        }
        snapshot_.live_partial_text.clear();
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::FinalSegmentAppended;
    ev.segment = committed;
    ev.text = committed.text;
    EmitEvent(ev);
}

void UiBridge::AppendBookmark(uint64_t offset_ms, const std::string& label) {
    TranscriptSegment seg;
    seg.start_ms = offset_ms;
    seg.end_ms = offset_ms;
    seg.text = label;
    seg.is_final = true;
    seg.is_bookmark = true;
    seg.bookmark_label = label;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        seg.id = snapshot_.committed_segments.size() + 1;
        snapshot_.committed_segments.push_back(seg);
        if (snapshot_.committed_segments.size() > 500) {
            snapshot_.committed_segments.erase(snapshot_.committed_segments.begin());
        }
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::BookmarkAdded;
    ev.segment = seg;
    ev.text = label;
    EmitEvent(ev);
}

void UiBridge::ResetTranscript() {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snapshot_.committed_segments.clear();
        snapshot_.live_partial_text.clear();
        snapshot_.live_partial_start_ms = 0;
        snapshot_.last_error.clear();
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::TranscriptReset;
    EmitEvent(ev);
}

void UiBridge::NotifyNotesListChanged() {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::NotesListChanged;
    EmitEvent(ev);
}

void UiBridge::NotifyError(const std::string& message) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snapshot_.last_error = message;
        snapshot_.state_version++;
    }
    UiEvent ev;
    ev.type = UiEventType::ErrorOccurred;
    ev.text = message;
    EmitEvent(ev);
}

AppSnapshot UiBridge::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return snapshot_;
}

uint64_t UiBridge::GetStateVersion() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return snapshot_.state_version;
}

std::string UiBridge::GetHttpExportUrl() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!snapshot_.system.http_export_active) {
        return "";
    }
    const std::string ip = snapshot_.system.wifi_ip.empty() ? "127.0.0.1" : snapshot_.system.wifi_ip;
    std::ostringstream oss;
    oss << "http://" << ip << ":" << snapshot_.system.http_port;
    return oss.str();
}

uint64_t UiBridge::Subscribe(EventCallback cb) {
    if (!cb) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(listeners_mutex_);
    const uint64_t id = next_sub_id_++;
    listeners_.emplace(id, std::move(cb));
    return id;
}

void UiBridge::Unsubscribe(uint64_t subscription_id) {
    std::lock_guard<std::mutex> lock(listeners_mutex_);
    listeners_.erase(subscription_id);
}

void UiBridge::EmitEvent(const UiEvent& ev) {
    std::vector<EventCallback> copy;
    {
        std::lock_guard<std::mutex> lock(listeners_mutex_);
        if (listeners_.empty()) {
            return;
        }
        copy.reserve(listeners_.size());
        for (const auto& kv : listeners_) {
            copy.push_back(kv.second);
        }
    }
    for (const auto& cb : copy) {
        if (cb) {
            cb(ev);
        }
    }
}

bool UiBridge::RequestStartRecording() {
    std::function<bool()> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_start_recording;
    }
    return fn ? fn() : false;
}

bool UiBridge::RequestStopRecording() {
    std::function<bool()> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_stop_recording;
    }
    return fn ? fn() : false;
}

bool UiBridge::RequestToggleRecording() {
    RecordingState current = RecordingState::Idle;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        current = snapshot_.recording_state;
    }
    if (current == RecordingState::Recording || current == RecordingState::Starting) {
        return RequestStopRecording();
    }
    return RequestStartRecording();
}

bool UiBridge::RequestAddBookmark() {
    std::function<bool()> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_add_bookmark;
    }
    return fn ? fn() : false;
}

void UiBridge::HandleHardwareKey(HardwareKey key, bool pressed) {
    std::function<void(HardwareKey, bool)> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_hardware_key;
    }
    if (fn) {
        fn(key, pressed);
        return;
    }
    // Default mapping if no custom key handler is registered.
    if (!pressed) {
        return;
    }
    switch (key) {
        case HardwareKey::Rec:
            RequestStartRecording();
            break;
        case HardwareKey::Stop:
            RequestStopRecording();
            break;
        case HardwareKey::Mark:
            RequestAddBookmark();
            break;
        default:
            break;
    }
}

std::vector<NoteSummary> UiBridge::ListNotes() {
    std::function<std::vector<NoteSummary>()> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_list_notes;
    }
    return fn ? fn() : std::vector<NoteSummary>{};
}

std::optional<NoteDetail> UiBridge::GetNoteDetail(const std::string& note_id) {
    std::function<std::optional<NoteDetail>(const std::string&)> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_get_note_detail;
    }
    return fn ? fn(note_id) : std::nullopt;
}

bool UiBridge::DeleteNote(const std::string& note_id) {
    std::function<bool(const std::string&)> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_delete_note;
    }
    bool ok = fn ? fn(note_id) : false;
    if (ok) {
        NotifyNotesListChanged();
    }
    return ok;
}

bool UiBridge::SetHttpExportEnabled(bool enabled) {
    std::function<bool(bool)> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_set_http_export;
    }
    return fn ? fn(enabled) : false;
}

bool UiBridge::SyncRtcTime(int64_t unix_epoch_sec) {
    std::function<bool(int64_t)> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_sync_rtc;
    }
    return fn ? fn(unix_epoch_sec) : false;
}

bool UiBridge::RequestFactoryRestoreAndReboot() {
    std::function<bool()> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_factory_restore_and_reboot;
    }
    return fn ? fn() : false;
}

bool UiBridge::SetEngineMode(const std::string& mode) {
    std::function<bool(const std::string&)> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_set_engine_mode;
    }
    const bool ok = fn ? fn(mode) : false;
    if (ok) {
        UpdateEngineConfigStatus(mode, "");
    }
    return ok;
}

bool UiBridge::SetSvLanguage(const std::string& lang) {
    std::function<bool(const std::string&)> fn;
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        fn = handlers_.on_set_sv_language;
    }
    const bool ok = fn ? fn(lang) : false;
    if (ok) {
        UpdateEngineConfigStatus("", lang);
    }
    return ok;
}

}  // namespace sogou_e1
