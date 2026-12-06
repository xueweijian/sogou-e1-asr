#pragma once

#include "e1_hal.h"
#include "ui_bridge.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace sogou_e1 {

enum class ScreenPage {
    LiveNote = 0,
    History = 1,
    Settings = 2
};

class E1UiApp {
public:
    E1UiApp(UiBridge& bridge, UiHalConfig hal_cfg = {});
    ~E1UiApp();

    E1UiApp(const E1UiApp&) = delete;
    E1UiApp& operator=(const E1UiApp&) = delete;

    bool Init();
    void Shutdown();

    // Blocking UI loop (device / interactive host). Polls hardware evdev + runs LVGL timers.
    void RunLoop(std::atomic<bool>& stop_flag);

    // Deterministic single-step update for unit/integration tests.
    void Step(uint32_t advance_ms = 20);

    void ShowPage(ScreenPage page);
    ScreenPage CurrentPage() const { return current_page_; }
    bool IsHistoryDetailOpen() const { return history_detail_open_; }
    std::string SelectedHistoryNoteId() const { return selected_note_id_; }

    E1DisplayHal& Hal() { return hal_; }
    const E1DisplayHal& Hal() const { return hal_; }

    // Exposed for deterministic testing of UI state / rendering.
    void RefreshHistoryList();
    bool OpenHistoryNote(const std::string& note_id);
    void CloseHistoryNote();
    void ShowToast(const std::string& msg, uint32_t duration_ms = 2200);

private:
    void BuildUi();
    void BuildStatusBar(lv_obj_t* parent);
    void BuildLiveNotePage(lv_obj_t* parent);
    void BuildHistoryPage(lv_obj_t* parent);
    void BuildSettingsPage(lv_obj_t* parent);
    void BuildConfirmModal(lv_obj_t* parent);

    void SyncFromSnapshot(bool force = false);
    void RebuildTranscriptWidgets(const AppSnapshot& snap);
    void UpdateLivePartialWidget(const AppSnapshot& snap);
    void UpdateStatusBar(const AppSnapshot& snap);
    void UpdateSettingsWidgets(const AppSnapshot& snap);
    void UpdatePageDots();

    void OnHardwareKey(HardwareKey key, bool pressed);
    void OnSwipe(int dx, int dy);
    void MarkActivity();
    void CheckIdleScreenOff();

    enum class ConfirmAction {
        DeleteNote = 0,
        FactoryRestore,
        SwitchEngineMode
    };

    void OpenConfirmModal(const std::string& title,
                          const std::string& body,
                          ConfirmAction action);
    void CloseConfirmModal();
    void DrainPendingEvents();
    int ComputeNextWaitMs() const;
    void UpdateToastExpiry();

    UiBridge& bridge_;
    E1DisplayHal hal_;
    bool initialized_ = false;
    ScreenPage current_page_ = ScreenPage::LiveNote;

    // Top-level layout objects
    lv_obj_t* root_screen_ = nullptr;
    lv_obj_t* status_bar_ = nullptr;
    lv_obj_t* status_rec_dot_ = nullptr;
    lv_obj_t* status_rec_lbl_ = nullptr;
    lv_obj_t* status_time_lbl_ = nullptr;
    lv_obj_t* status_queue_lbl_ = nullptr;
    lv_obj_t* status_temp_lbl_ = nullptr;
    lv_obj_t* status_batt_lbl_ = nullptr;
    lv_obj_t* status_wifi_dot_ = nullptr;

    lv_obj_t* pages_[3] = {nullptr, nullptr, nullptr};
    lv_obj_t* dot_objs_[3] = {nullptr, nullptr, nullptr};

    // Page 0: Live Note
    lv_obj_t* transcript_box_ = nullptr;
    lv_obj_t* transcript_empty_lbl_ = nullptr;
    lv_obj_t* partial_lbl_ = nullptr;
    std::vector<lv_obj_t*> segment_lbls_;
    lv_obj_t* level_bar_ = nullptr;
    lv_obj_t* btn_rec_ = nullptr;
    lv_obj_t* btn_rec_lbl_ = nullptr;
    lv_obj_t* btn_mark_ = nullptr;
    lv_obj_t* btn_stop_ = nullptr;

    // Page 1: History Notes
    lv_obj_t* history_list_wrap_ = nullptr;
    lv_obj_t* history_count_lbl_ = nullptr;
    lv_obj_t* history_list_box_ = nullptr;
    lv_obj_t* history_detail_wrap_ = nullptr;
    lv_obj_t* history_detail_title_ = nullptr;
    lv_obj_t* history_marks_row_ = nullptr;
    lv_obj_t* history_text_scroll_ = nullptr;
    lv_obj_t* history_text_lbl_ = nullptr;
    bool history_detail_open_ = false;
    std::string selected_note_id_;
    std::optional<NoteDetail> selected_note_detail_;
    std::vector<NoteSummary> cached_notes_;

    // Page 2: Settings
    lv_obj_t* engine_mode_btn_ = nullptr;
    lv_obj_t* engine_mode_lbl_ = nullptr;
    lv_obj_t* sv_lang_row_ = nullptr;
    lv_obj_t* sv_lang_btns_[4] = {nullptr, nullptr, nullptr, nullptr};
    lv_obj_t* http_switch_ = nullptr;
    lv_obj_t* http_url_lbl_ = nullptr;
    lv_obj_t* http_qr_ = nullptr;
    lv_obj_t* rtc_status_lbl_ = nullptr;
    lv_obj_t* model_info_lbl_ = nullptr;
    bool updating_switch_ui_ = false;

    // Toast & Modal
    lv_obj_t* toast_box_ = nullptr;
    lv_obj_t* toast_lbl_ = nullptr;
    uint32_t toast_hide_at_ms_ = 0;

    lv_obj_t* modal_backdrop_ = nullptr;
    lv_obj_t* modal_title_lbl_ = nullptr;
    lv_obj_t* modal_body_lbl_ = nullptr;
    ConfirmAction modal_action_ = ConfirmAction::DeleteNote;
    std::string modal_target_engine_mode_;

    // Snapshot & activity tracking
    uint64_t sub_id_ = 0;
    std::mutex event_mutex_;
    std::string pending_toast_;
    bool pending_history_refresh_ = false;
    uint64_t last_state_version_ = 0;
    size_t rendered_committed_count_ = 0;
    std::string last_active_note_id_;
    std::string last_qr_url_;
    uint32_t last_activity_ms_ = 0;
    bool prev_recording_ = false;

    // Dirty-render dedup caches (avoid redundant LVGL invalidations / fb0 writes)
    RecordingState cached_rec_state_ = static_cast<RecordingState>(-1);
    RecordingState cached_btn_rec_state_ = static_cast<RecordingState>(-1);
    uint64_t cached_elapsed_sec_ = UINT64_MAX;
    std::string cached_queue_label_;
    uint32_t cached_queue_col_ = 0;
    int cached_temp_c_ = -999;
    int cached_batt_pct_ = -999;
    bool cached_batt_chg_ = false;
    uint32_t cached_wifi_col_ = 0;
    int cached_level_pct_ = -1;
    std::string cached_partial_text_;
    uint32_t cached_partial_col_ = 0;
    bool cached_has_partial_ = false;
    bool cached_has_committed_ = false;
    std::string cached_engine_mode_;
    std::string cached_sv_language_;
    std::string cached_rtc_text_;
    std::string cached_model_info_;
};

}  // namespace sogou_e1
