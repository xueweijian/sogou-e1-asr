#include "e1_ui.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <thread>

extern "C" {
extern const lv_font_t font_e1_zh_20;
}

namespace sogou_e1 {

namespace {

// High-contrast dark palette tuned for 1.54" 320x320 TFT LCD
constexpr uint32_t kColBg        = 0x090C12;
constexpr uint32_t kColCard      = 0x131824;
constexpr uint32_t kColCardAlt   = 0x1A2233;
constexpr uint32_t kColBorder    = 0x263147;
constexpr uint32_t kColText      = 0xF1F5F9;
constexpr uint32_t kColMuted     = 0x8B95A7;
constexpr uint32_t kColCyan      = 0x22D3EE;
constexpr uint32_t kColRed       = 0xFF3B30;
constexpr uint32_t kColGreen     = 0x34D399;
constexpr uint32_t kColAmber     = 0xFBBF24;

constexpr int kStatusBarH = 34;
constexpr int kPageTop    = kStatusBarH;
constexpr int kPageH      = kScreenHeight - kStatusBarH;  // 286 px
constexpr size_t kMaxTranscriptChildren = 80;

std::string FormatMmSs(uint64_t ms) {
    const uint64_t total_sec = ms / 1000ULL;
    const unsigned mins = static_cast<unsigned>(total_sec / 60ULL);
    const unsigned secs = static_cast<unsigned>(total_sec % 60ULL);
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02u:%02u", mins, secs);
    return buf;
}

std::string FormatEpochTime(int64_t epoch_sec) {
    if (epoch_sec <= 0) {
        return "2019-10-02 --:--";
    }
    std::time_t tt = static_cast<std::time_t>(epoch_sec);
    std::tm tm_val{};
#ifdef _WIN32
    localtime_s(&tm_val, &tt);
#else
    localtime_r(&tt, &tm_val);
#endif
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d",
                  tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday,
                  tm_val.tm_hour, tm_val.tm_min);
    return buf;
}

void StyleCard(lv_obj_t* obj, uint32_t bg = kColCard, int radius = 10, int pad = 8) {
    lv_obj_set_style_bg_color(obj, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(kColBorder), 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_pad_all(obj, pad, 0);
}

void StylePlainBox(lv_obj_t* obj) {
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
}

lv_obj_t* MakeZhLabel(lv_obj_t* parent, const char* text, uint32_t color_hex,
                      const lv_font_t* font = &font_e1_zh_20) {
    lv_obj_t* lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color_hex), 0);
    return lbl;
}

}  // namespace

E1UiApp::E1UiApp(UiBridge& bridge, UiHalConfig hal_cfg)
    : bridge_(bridge), hal_(std::move(hal_cfg)) {}

E1UiApp::~E1UiApp() {
    Shutdown();
}

bool E1UiApp::Init() {
    if (initialized_) {
        return true;
    }
    if (!hal_.Init()) {
        return false;
    }

    hal_.SetKeyCallback([this](HardwareKey k, bool pressed) { OnHardwareKey(k, pressed); });
    hal_.SetSwipeCallback([this](int dx, int dy) { OnSwipe(dx, dy); });
    hal_.SetActivityCallback([this]() { MarkActivity(); });

    BuildUi();
    RefreshHistoryList();
    SyncFromSnapshot(true);

    sub_id_ = bridge_.Subscribe([this](const UiEvent& ev) {
        bool should_wake = false;
        {
            std::lock_guard<std::mutex> lock(event_mutex_);
            if (ev.type == UiEventType::BookmarkAdded) {
                pending_toast_ = "已标记 " + (ev.segment.bookmark_label.empty()
                                                ? FormatMmSs(ev.segment.start_ms)
                                                : ev.segment.bookmark_label);
                should_wake = true;
            } else if (ev.type == UiEventType::NotesListChanged) {
                pending_history_refresh_ = true;
                should_wake = true;
            } else if (ev.type == UiEventType::ErrorOccurred && !ev.text.empty()) {
                pending_toast_ = ev.text;
                should_wake = true;
            } else if (ev.type == UiEventType::RecordingStateChanged ||
                       ev.type == UiEventType::PartialTranscriptUpdated ||
                       ev.type == UiEventType::FinalSegmentAppended ||
                       ev.type == UiEventType::TranscriptReset) {
                should_wake = true;
            } else if (ev.type == UiEventType::SystemStatusUpdated && !prev_recording_) {
                should_wake = true;
            }
            // AudioMetricsUpdated is intentionally NOT woken immediately:
            // RunLoop refreshes elapsed time & level bar at 1Hz while recording.
        }
        if (should_wake) {
            hal_.Wakeup();
        }
    });

    last_activity_ms_ = lv_tick_get();
    initialized_ = true;
    lv_timer_handler();
    return true;
}

void E1UiApp::Shutdown() {
    if (!initialized_) {
        return;
    }
    if (sub_id_ != 0) {
        bridge_.Unsubscribe(sub_id_);
        sub_id_ = 0;
    }
    hal_.SetStatusLed(false, false);
    hal_.Shutdown();
    root_screen_ = nullptr;
    initialized_ = false;
}

void E1UiApp::DrainPendingEvents() {
    std::string toast_msg;
    bool do_refresh = false;
    {
        std::lock_guard<std::mutex> lock(event_mutex_);
        if (!pending_toast_.empty()) {
            toast_msg.swap(pending_toast_);
        }
        if (pending_history_refresh_) {
            do_refresh = true;
            pending_history_refresh_ = false;
        }
    }
    if (!toast_msg.empty()) {
        ShowToast(toast_msg);
    }
    if (do_refresh && current_page_ == ScreenPage::History && !history_detail_open_) {
        RefreshHistoryList();
    }
}

void E1UiApp::UpdateToastExpiry() {
    if (toast_box_ && !lv_obj_has_flag(toast_box_, LV_OBJ_FLAG_HIDDEN)) {
        if (static_cast<int32_t>(lv_tick_get() - toast_hide_at_ms_) >= 0) {
            lv_obj_add_flag(toast_box_, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

int E1UiApp::ComputeNextWaitMs() const {
    if (hal_.IsTouchDown() || lv_anim_count_running() > 0) {
        return 33;
    }

    int wait_ms = -1;
    auto cap_wait = [&](int candidate) {
        if (candidate < 0) return;
        if (wait_ms < 0 || candidate < wait_ms) {
            wait_ms = candidate;
        }
    };

    if (toast_box_ && !lv_obj_has_flag(toast_box_, LV_OBJ_FLAG_HIDDEN)) {
        const int32_t rem = static_cast<int32_t>(toast_hide_at_ms_ - lv_tick_get());
        cap_wait(std::max<int32_t>(10, rem));
    }

    if (prev_recording_ && hal_.IsScreenOn()) {
        // 1Hz elapsed timer & audio level update while recording
        cap_wait(1000);
    }

    if (hal_.IsScreenOn()) {
        const uint32_t elapsed_idle = lv_tick_get() - last_activity_ms_;
        const auto& cfg = hal_.Config();
        if (!hal_.IsScreenDimmed() && cfg.idle_dim_sec > 0) {
            const uint32_t dim_ms = static_cast<uint32_t>(cfg.idle_dim_sec) * 1000U;
            cap_wait(elapsed_idle >= dim_ms ? 10 : static_cast<int>(dim_ms - elapsed_idle));
        } else if (cfg.idle_screen_off_sec > 0) {
            const uint32_t off_ms = static_cast<uint32_t>(cfg.idle_screen_off_sec) * 1000U;
            cap_wait(elapsed_idle >= off_ms ? 10 : static_cast<int>(off_ms - elapsed_idle));
        }
    }

    return wait_ms;
}

void E1UiApp::Step(uint32_t advance_ms) {
    if (!initialized_) {
        return;
    }
    hal_.PollHardwareEvents();
    if (hal_.PointerIndev()) {
        lv_indev_read(hal_.PointerIndev());
    }
    hal_.AdvanceTick(advance_ms);
    DrainPendingEvents();
    SyncFromSnapshot(false);
    UpdateToastExpiry();
    CheckIdleScreenOff();
    lv_timer_handler();
}

void E1UiApp::RunLoop(std::atomic<bool>& stop_flag) {
    while (!stop_flag.load()) {
        const int wait_ms = ComputeNextWaitMs();
#ifdef __linux__
        (void)hal_.WaitForEvents(wait_ms);
#else
        std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms > 0 ? std::min(wait_ms, 50) : 50));
#endif
        if (stop_flag.load()) {
            break;
        }
        hal_.PollHardwareEvents();
        if (hal_.PointerIndev()) {
            lv_indev_read(hal_.PointerIndev());
        }
        DrainPendingEvents();
        SyncFromSnapshot(false);
        UpdateToastExpiry();
        CheckIdleScreenOff();
        lv_timer_handler();
    }
}

void E1UiApp::BuildUi() {
    root_screen_ = lv_screen_active();
    lv_obj_set_style_bg_color(root_screen_, lv_color_hex(kColBg), 0);
    lv_obj_set_style_bg_opa(root_screen_, LV_OPA_COVER, 0);
    lv_obj_remove_flag(root_screen_, LV_OBJ_FLAG_SCROLLABLE);

    BuildStatusBar(root_screen_);

    for (int i = 0; i < 3; ++i) {
        pages_[i] = lv_obj_create(root_screen_);
        StylePlainBox(pages_[i]);
        lv_obj_set_pos(pages_[i], 0, kPageTop);
        lv_obj_set_size(pages_[i], kScreenWidth, kPageH);
        lv_obj_remove_flag(pages_[i], LV_OBJ_FLAG_SCROLLABLE);
        if (i != 0) {
            lv_obj_add_flag(pages_[i], LV_OBJ_FLAG_HIDDEN);
        }
    }

    BuildLiveNotePage(pages_[0]);
    BuildHistoryPage(pages_[1]);
    BuildSettingsPage(pages_[2]);

    // Page indicator dots centered near bottom edge (overlay on bottom border)
    lv_obj_t* dots_row = lv_obj_create(root_screen_);
    StylePlainBox(dots_row);
    lv_obj_set_size(dots_row, 54, 10);
    lv_obj_align(dots_row, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_set_flex_flow(dots_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dots_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dots_row, 8, 0);
    lv_obj_remove_flag(dots_row, LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < 3; ++i) {
        dot_objs_[i] = lv_obj_create(dots_row);
        lv_obj_set_size(dot_objs_[i], 6, 6);
        lv_obj_set_style_radius(dot_objs_[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(dot_objs_[i], 0, 0);
        lv_obj_remove_flag(dot_objs_[i], LV_OBJ_FLAG_CLICKABLE);
    }

    // Toast banner
    toast_box_ = lv_obj_create(root_screen_);
    StyleCard(toast_box_, kColCardAlt, 14, 6);
    lv_obj_set_style_border_color(toast_box_, lv_color_hex(kColCyan), 0);
    lv_obj_set_size(toast_box_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(toast_box_, 296, 0);
    lv_obj_align(toast_box_, LV_ALIGN_TOP_MID, 0, kStatusBarH + 6);
    toast_lbl_ = MakeZhLabel(toast_box_, "", kColText, &font_e1_zh_20);
    lv_obj_add_flag(toast_box_, LV_OBJ_FLAG_HIDDEN);

    BuildConfirmModal(root_screen_);
    UpdatePageDots();
}

void E1UiApp::BuildStatusBar(lv_obj_t* parent) {
    status_bar_ = lv_obj_create(parent);
    lv_obj_set_pos(status_bar_, 0, 0);
    lv_obj_set_size(status_bar_, kScreenWidth, kStatusBarH);
    lv_obj_set_style_bg_color(status_bar_, lv_color_hex(0x0D111A), 0);
    lv_obj_set_style_bg_opa(status_bar_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(status_bar_, lv_color_hex(kColBorder), 0);
    lv_obj_set_style_border_width(status_bar_, 1, 0);
    lv_obj_set_style_border_side(status_bar_, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_radius(status_bar_, 0, 0);
    lv_obj_set_style_pad_hor(status_bar_, 8, 0);
    lv_obj_set_style_pad_ver(status_bar_, 0, 0);
    lv_obj_remove_flag(status_bar_, LV_OBJ_FLAG_SCROLLABLE);

    status_rec_dot_ = lv_obj_create(status_bar_);
    lv_obj_set_size(status_rec_dot_, 8, 8);
    lv_obj_set_style_radius(status_rec_dot_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(status_rec_dot_, 0, 0);
    lv_obj_set_style_bg_color(status_rec_dot_, lv_color_hex(kColMuted), 0);
    lv_obj_align(status_rec_dot_, LV_ALIGN_LEFT_MID, 0, 0);

    status_rec_lbl_ = MakeZhLabel(status_bar_, "IDLE", kColMuted, &lv_font_montserrat_12);
    lv_obj_align(status_rec_lbl_, LV_ALIGN_LEFT_MID, 12, 0);

    status_time_lbl_ = MakeZhLabel(status_bar_, "00:00", kColText, &lv_font_montserrat_16);
    lv_obj_align(status_time_lbl_, LV_ALIGN_LEFT_MID, 54, 0);

    status_queue_lbl_ = MakeZhLabel(status_bar_, "", kColAmber, &lv_font_montserrat_12);
    lv_obj_align(status_queue_lbl_, LV_ALIGN_CENTER, 24, 0);
    lv_obj_add_flag(status_queue_lbl_, LV_OBJ_FLAG_HIDDEN);

    status_temp_lbl_ = MakeZhLabel(status_bar_, "--C", kColMuted, &lv_font_montserrat_12);
    lv_obj_align(status_temp_lbl_, LV_ALIGN_RIGHT_MID, -56, 0);

    status_wifi_dot_ = lv_obj_create(status_bar_);
    lv_obj_set_size(status_wifi_dot_, 7, 7);
    lv_obj_set_style_radius(status_wifi_dot_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(status_wifi_dot_, 0, 0);
    lv_obj_set_style_bg_color(status_wifi_dot_, lv_color_hex(kColBorder), 0);
    lv_obj_align(status_wifi_dot_, LV_ALIGN_RIGHT_MID, -42, 0);

    status_batt_lbl_ = MakeZhLabel(status_bar_, "--%", kColText, &lv_font_montserrat_14);
    lv_obj_align(status_batt_lbl_, LV_ALIGN_RIGHT_MID, 0, 0);
}

void E1UiApp::BuildLiveNotePage(lv_obj_t* parent) {
    // Auto-scrolling live transcript box (304x202 px)
    transcript_box_ = lv_obj_create(parent);
    StyleCard(transcript_box_, 0x0C1018, 10, 8);
    lv_obj_set_pos(transcript_box_, 8, 6);
    lv_obj_set_size(transcript_box_, 304, 200);
    lv_obj_set_flex_flow(transcript_box_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(transcript_box_, 4, 0);
    lv_obj_set_scroll_dir(transcript_box_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(transcript_box_, LV_SCROLLBAR_MODE_AUTO);

    transcript_empty_lbl_ = MakeZhLabel(
        transcript_box_,
        "按 REC 开始实时录音转写\n左右滑动切换 历史 / 设置",
        kColMuted, &font_e1_zh_20);
    lv_obj_set_width(transcript_empty_lbl_, 284);
    lv_label_set_long_mode(transcript_empty_lbl_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(transcript_empty_lbl_, LV_TEXT_ALIGN_CENTER, 0);

    partial_lbl_ = MakeZhLabel(transcript_box_, "", kColMuted, &font_e1_zh_20);
    lv_obj_set_width(partial_lbl_, 284);
    lv_label_set_long_mode(partial_lbl_, LV_LABEL_LONG_WRAP);
    lv_obj_add_flag(partial_lbl_, LV_OBJ_FLAG_HIDDEN);

    // Slim audio level meter bar
    level_bar_ = lv_bar_create(parent);
    lv_obj_set_pos(level_bar_, 8, 212);
    lv_obj_set_size(level_bar_, 304, 5);
    lv_bar_set_range(level_bar_, 0, 100);
    lv_bar_set_value(level_bar_, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(level_bar_, lv_color_hex(kColCardAlt), LV_PART_MAIN);
    lv_obj_set_style_bg_color(level_bar_, lv_color_hex(kColCyan), LV_PART_INDICATOR);
    lv_obj_set_style_radius(level_bar_, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(level_bar_, 3, LV_PART_INDICATOR);

    // Bottom 3-button dock: REC | MARK | STOP
    auto make_dock_btn = [&](int x, int w, const char* txt, uint32_t bg, uint32_t border) -> lv_obj_t* {
        lv_obj_t* b = lv_button_create(parent);
        lv_obj_set_pos(b, x, 223);
        lv_obj_set_size(b, w, 46);
        lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
        lv_obj_set_style_border_color(b, lv_color_hex(border), 0);
        lv_obj_set_style_border_width(b, 1, 0);
        lv_obj_set_style_radius(b, 12, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_t* l = MakeZhLabel(b, txt, kColText, &font_e1_zh_20);
        lv_obj_center(l);
        return b;
    };

    btn_rec_ = make_dock_btn(8, 104, "● 录音", 0x3A1214, kColRed);
    btn_rec_lbl_ = lv_obj_get_child(btn_rec_, 0);
    lv_obj_add_event_cb(btn_rec_, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self || self->hal_.LastTouchWasDrag()) return;
        self->MarkActivity();
        self->bridge_.RequestToggleRecording();
    }, LV_EVENT_CLICKED, this);

    btn_mark_ = make_dock_btn(118, 96, "★ 标记", 0x261E0A, kColAmber);
    lv_obj_set_style_text_color(lv_obj_get_child(btn_mark_, 0), lv_color_hex(kColAmber), 0);
    lv_obj_add_event_cb(btn_mark_, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self || self->hal_.LastTouchWasDrag()) return;
        self->MarkActivity();
        if (self->bridge_.RequestAddBookmark()) {
            const auto snap = self->bridge_.GetSnapshot();
            self->ShowToast("已标记 ★ " + FormatMmSs(snap.audio.elapsed_ms));
        } else {
            self->ShowToast("录音中才可添加标记");
        }
    }, LV_EVENT_CLICKED, this);

    btn_stop_ = make_dock_btn(220, 92, "■ 停止", kColCardAlt, kColBorder);
    lv_obj_add_event_cb(btn_stop_, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self || self->hal_.LastTouchWasDrag()) return;
        self->MarkActivity();
        self->bridge_.RequestStopRecording();
    }, LV_EVENT_CLICKED, this);
}

void E1UiApp::BuildHistoryPage(lv_obj_t* parent) {
    // Sub-view A: Note List
    history_list_wrap_ = lv_obj_create(parent);
    StylePlainBox(history_list_wrap_);
    lv_obj_set_pos(history_list_wrap_, 0, 0);
    lv_obj_set_size(history_list_wrap_, kScreenWidth, kPageH);
    lv_obj_remove_flag(history_list_wrap_, LV_OBJ_FLAG_SCROLLABLE);

    history_count_lbl_ = MakeZhLabel(history_list_wrap_, "历史笔记 (0)", kColText, &font_e1_zh_20);
    lv_obj_set_pos(history_count_lbl_, 10, 8);

    lv_obj_t* ref_btn = lv_button_create(history_list_wrap_);
    lv_obj_set_pos(ref_btn, 240, 4);
    lv_obj_set_size(ref_btn, 70, 30);
    lv_obj_set_style_bg_color(ref_btn, lv_color_hex(kColCardAlt), 0);
    lv_obj_set_style_border_color(ref_btn, lv_color_hex(kColBorder), 0);
    lv_obj_set_style_border_width(ref_btn, 1, 0);
    lv_obj_set_style_radius(ref_btn, 8, 0);
    lv_obj_set_style_shadow_width(ref_btn, 0, 0);
    lv_obj_t* rl = MakeZhLabel(ref_btn, "刷新", kColCyan, &font_e1_zh_20);
    lv_obj_center(rl);
    lv_obj_add_event_cb(ref_btn, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self || self->hal_.LastTouchWasDrag()) return;
        self->RefreshHistoryList();
        self->ShowToast("列表已刷新");
    }, LV_EVENT_CLICKED, this);

    history_list_box_ = lv_obj_create(history_list_wrap_);
    StylePlainBox(history_list_box_);
    lv_obj_set_pos(history_list_box_, 8, 40);
    lv_obj_set_size(history_list_box_, 304, kPageH - 54);
    lv_obj_set_flex_flow(history_list_box_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(history_list_box_, 6, 0);
    lv_obj_set_scroll_dir(history_list_box_, LV_DIR_VER);

    // Sub-view B: Note Detail Reader
    history_detail_wrap_ = lv_obj_create(parent);
    StylePlainBox(history_detail_wrap_);
    lv_obj_set_pos(history_detail_wrap_, 0, 0);
    lv_obj_set_size(history_detail_wrap_, kScreenWidth, kPageH);
    lv_obj_remove_flag(history_detail_wrap_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(history_detail_wrap_, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* back_btn = lv_button_create(history_detail_wrap_);
    lv_obj_set_pos(back_btn, 8, 4);
    lv_obj_set_size(back_btn, 66, 30);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(kColCardAlt), 0);
    lv_obj_set_style_radius(back_btn, 8, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_center(MakeZhLabel(back_btn, "←返回", kColCyan, &font_e1_zh_20));
    lv_obj_add_event_cb(back_btn, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self || self->hal_.LastTouchWasDrag()) return;
        self->CloseHistoryNote();
    }, LV_EVENT_CLICKED, this);

    history_detail_title_ = MakeZhLabel(history_detail_wrap_, "", kColText, &lv_font_montserrat_14);
    lv_obj_set_pos(history_detail_title_, 80, 10);
    lv_obj_set_width(history_detail_title_, 162);
    lv_label_set_long_mode(history_detail_title_, LV_LABEL_LONG_DOT);

    lv_obj_t* del_btn = lv_button_create(history_detail_wrap_);
    lv_obj_set_pos(del_btn, 246, 4);
    lv_obj_set_size(del_btn, 66, 30);
    lv_obj_set_style_bg_color(del_btn, lv_color_hex(0x3B1216), 0);
    lv_obj_set_style_border_color(del_btn, lv_color_hex(kColRed), 0);
    lv_obj_set_style_border_width(del_btn, 1, 0);
    lv_obj_set_style_radius(del_btn, 8, 0);
    lv_obj_set_style_shadow_width(del_btn, 0, 0);
    lv_obj_center(MakeZhLabel(del_btn, "删除", kColRed, &font_e1_zh_20));
    lv_obj_add_event_cb(del_btn, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self || self->hal_.LastTouchWasDrag() || self->selected_note_id_.empty()) return;
        self->OpenConfirmModal("删除笔记", "永久删除 " + self->selected_note_id_ + " ?", ConfirmAction::DeleteNote);
    }, LV_EVENT_CLICKED, this);

    // Bookmark chips horizontal row
    history_marks_row_ = lv_obj_create(history_detail_wrap_);
    StylePlainBox(history_marks_row_);
    lv_obj_set_pos(history_marks_row_, 8, 38);
    lv_obj_set_size(history_marks_row_, 304, 30);
    lv_obj_set_flex_flow(history_marks_row_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(history_marks_row_, 6, 0);
    lv_obj_set_scroll_dir(history_marks_row_, LV_DIR_HOR);

    history_text_scroll_ = lv_obj_create(history_detail_wrap_);
    StyleCard(history_text_scroll_, 0x0C1018, 10, 8);
    lv_obj_set_pos(history_text_scroll_, 8, 72);
    lv_obj_set_size(history_text_scroll_, 304, kPageH - 86);
    lv_obj_set_scroll_dir(history_text_scroll_, LV_DIR_VER);

    history_text_lbl_ = MakeZhLabel(history_text_scroll_, "", kColText, &font_e1_zh_20);
    lv_obj_set_width(history_text_lbl_, 284);
    lv_label_set_long_mode(history_text_lbl_, LV_LABEL_LONG_WRAP);
}

void E1UiApp::BuildSettingsPage(lv_obj_t* parent) {
    lv_obj_t* box = lv_obj_create(parent);
    StylePlainBox(box);
    lv_obj_set_pos(box, 8, 6);
    lv_obj_set_size(box, 304, kPageH - 18);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(box, 8, 0);
    lv_obj_set_scroll_dir(box, LV_DIR_VER);

    // Card 0: ASR Engine Mode Switch & SenseVoice Language Selector
    lv_obj_t* eng_card = lv_obj_create(box);
    StyleCard(eng_card, kColCard, 10, 10);
    lv_obj_set_width(eng_card, 292);
    lv_obj_set_height(eng_card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(eng_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(eng_card, 6, 0);

    MakeZhLabel(eng_card, "语音识别引擎", kColText, &font_e1_zh_20);

    engine_mode_btn_ = lv_button_create(eng_card);
    lv_obj_set_size(engine_mode_btn_, 270, 36);
    lv_obj_set_style_bg_color(engine_mode_btn_, lv_color_hex(0x0E2936), 0);
    lv_obj_set_style_border_color(engine_mode_btn_, lv_color_hex(kColCyan), 0);
    lv_obj_set_style_border_width(engine_mode_btn_, 1, 0);
    lv_obj_set_style_radius(engine_mode_btn_, 8, 0);
    lv_obj_set_style_shadow_width(engine_mode_btn_, 0, 0);
    engine_mode_lbl_ = MakeZhLabel(engine_mode_btn_, "SenseVoice 中英粤", kColCyan, &font_e1_zh_20);
    lv_obj_center(engine_mode_lbl_);
    lv_obj_add_event_cb(engine_mode_btn_, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self || self->hal_.LastTouchWasDrag()) return;
        self->MarkActivity();
        const auto snap = self->bridge_.GetSnapshot();
        const bool is_sv = (snap.system.active_engine_mode != "stream");
        self->modal_target_engine_mode_ = is_sv ? "stream" : "sensevoice";
        const std::string target_name = is_sv ? "Zipformer 极速流式" : "SenseVoice 中英粤";
        self->OpenConfirmModal("切换识别引擎",
                               "切换至 " + target_name + " 并重启生效？",
                               ConfirmAction::SwitchEngineMode);
    }, LV_EVENT_CLICKED, this);

    sv_lang_row_ = lv_obj_create(eng_card);
    StylePlainBox(sv_lang_row_);
    lv_obj_set_size(sv_lang_row_, 270, 32);
    lv_obj_set_flex_flow(sv_lang_row_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(sv_lang_row_, 5, 0);
    lv_obj_remove_flag(sv_lang_row_, LV_OBJ_FLAG_SCROLLABLE);

    static const char* kLangCodes[4] = {"auto", "zh", "yue", "en"};
    static const char* kLangLabels[4] = {"自动", "普通话", "粤语", "英语"};
    for (int i = 0; i < 4; ++i) {
        lv_obj_t* lb = lv_button_create(sv_lang_row_);
        lv_obj_set_size(lb, i == 1 ? 72 : 60, 30);
        lv_obj_set_style_bg_color(lb, lv_color_hex(kColCardAlt), 0);
        lv_obj_set_style_border_color(lb, lv_color_hex(kColBorder), 0);
        lv_obj_set_style_border_width(lb, 1, 0);
        lv_obj_set_style_radius(lb, 8, 0);
        lv_obj_set_style_shadow_width(lb, 0, 0);
        lv_obj_set_style_pad_all(lb, 0, 0);
        lv_obj_center(MakeZhLabel(lb, kLangLabels[i], kColText, &font_e1_zh_20));
        lv_obj_set_user_data(lb, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
        lv_obj_add_event_cb(lb, [](lv_event_t* e) {
            auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
            if (!self || self->hal_.LastTouchWasDrag()) return;
            self->MarkActivity();
            auto* tgt = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
            const size_t idx = reinterpret_cast<size_t>(lv_obj_get_user_data(tgt));
            if (idx < 4) {
                if (self->bridge_.SetSvLanguage(kLangCodes[idx])) {
                    self->ShowToast(std::string("语言: ") + kLangLabels[idx]);
                } else {
                    self->ShowToast("语言切换失败");
                }
                self->SyncFromSnapshot(true);
            }
        }, LV_EVENT_CLICKED, this);
        sv_lang_btns_[i] = lb;
    }

    // Card 1: WiFi HTTP Export + inline QR Code
    lv_obj_t* http_card = lv_obj_create(box);
    StyleCard(http_card, kColCard, 10, 10);
    lv_obj_set_width(http_card, 292);
    lv_obj_set_height(http_card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(http_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(http_card, 6, 0);

    lv_obj_t* http_top = lv_obj_create(http_card);
    StylePlainBox(http_top);
    lv_obj_set_width(http_top, 270);
    lv_obj_set_height(http_top, 32);
    lv_obj_t* http_title = MakeZhLabel(http_top, "WiFi 网页导出", kColText, &font_e1_zh_20);
    lv_obj_align(http_title, LV_ALIGN_LEFT_MID, 0, 0);

    http_switch_ = lv_switch_create(http_top);
    lv_obj_set_size(http_switch_, 50, 26);
    lv_obj_align(http_switch_, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(http_switch_, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self || self->updating_switch_ui_) return;
        self->MarkActivity();
        const bool want = lv_obj_has_state(self->http_switch_, LV_STATE_CHECKED);
        if (!self->bridge_.SetHttpExportEnabled(want)) {
            self->ShowToast("切换 HTTP 服务失败");
        }
        self->SyncFromSnapshot(true);
    }, LV_EVENT_VALUE_CHANGED, this);

    http_url_lbl_ = MakeZhLabel(http_card, "未开启（点击开关启动导出）", kColMuted, &font_e1_zh_20);
    lv_obj_set_width(http_url_lbl_, 270);
    lv_label_set_long_mode(http_url_lbl_, LV_LABEL_LONG_WRAP);

    http_qr_ = lv_qrcode_create(http_card);
    lv_qrcode_set_size(http_qr_, 104);
    lv_qrcode_set_dark_color(http_qr_, lv_color_hex(0x000000));
    lv_qrcode_set_light_color(http_qr_, lv_color_hex(0xFFFFFF));
    lv_obj_set_style_border_color(http_qr_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(http_qr_, 4, 0);
    lv_obj_add_flag(http_qr_, LV_OBJ_FLAG_HIDDEN);

    // Card 2: One-Tap RTC Clock Sync
    lv_obj_t* rtc_card = lv_obj_create(box);
    StyleCard(rtc_card, kColCard, 10, 10);
    lv_obj_set_width(rtc_card, 292);
    lv_obj_set_height(rtc_card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(rtc_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(rtc_card, 6, 0);

    rtc_status_lbl_ = MakeZhLabel(rtc_card, "RTC: 检测中...", kColAmber, &font_e1_zh_20);
    lv_obj_set_width(rtc_status_lbl_, 270);
    lv_label_set_long_mode(rtc_status_lbl_, LV_LABEL_LONG_WRAP);

    lv_obj_t* rtc_btn = lv_button_create(rtc_card);
    lv_obj_set_size(rtc_btn, 270, 36);
    lv_obj_set_style_bg_color(rtc_btn, lv_color_hex(0x0E2936), 0);
    lv_obj_set_style_border_color(rtc_btn, lv_color_hex(kColCyan), 0);
    lv_obj_set_style_border_width(rtc_btn, 1, 0);
    lv_obj_set_style_radius(rtc_btn, 8, 0);
    lv_obj_set_style_shadow_width(rtc_btn, 0, 0);
    lv_obj_center(MakeZhLabel(rtc_btn, "一键校对设备时钟", kColCyan, &font_e1_zh_20));
    lv_obj_add_event_cb(rtc_btn, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self || self->hal_.LastTouchWasDrag()) return;
        self->MarkActivity();
        // Try NTP if online, otherwise sync using current valid wall clock or prompt web sync
        int64_t now_sec = static_cast<int64_t>(std::time(nullptr));
#ifdef __linux__
        if (now_sec < 1700000000LL) {
            (void)std::system("timeout 3 ntpd -q -n -p ntp.aliyun.com >/dev/null 2>&1 || "
                              "timeout 3 ntpd -q -n -p pool.ntp.org >/dev/null 2>&1");
            now_sec = static_cast<int64_t>(std::time(nullptr));
        }
#endif
        if (now_sec >= 1700000000LL && self->bridge_.SyncRtcTime(now_sec)) {
            self->ShowToast("RTC 时钟已校对");
            self->SyncFromSnapshot(true);
        } else {
            self->ShowToast("请开启上方导出后在手机点校时");
        }
    }, LV_EVENT_CLICKED, this);

    // Card 3: One-Tap Restore Factory App & Reboot
    lv_obj_t* rst_card = lv_obj_create(box);
    StyleCard(rst_card, kColCard, 10, 10);
    lv_obj_set_width(rst_card, 292);
    lv_obj_set_height(rst_card, LV_SIZE_CONTENT);

    lv_obj_t* rst_btn = lv_button_create(rst_card);
    lv_obj_set_size(rst_btn, 270, 38);
    lv_obj_set_style_bg_color(rst_btn, lv_color_hex(0x3A1214), 0);
    lv_obj_set_style_border_color(rst_btn, lv_color_hex(kColRed), 0);
    lv_obj_set_style_border_width(rst_btn, 1, 0);
    lv_obj_set_style_radius(rst_btn, 8, 0);
    lv_obj_set_style_shadow_width(rst_btn, 0, 0);
    lv_obj_center(MakeZhLabel(rst_btn, "恢复原厂应用并重启", kColRed, &font_e1_zh_20));
    lv_obj_add_event_cb(rst_btn, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self || self->hal_.LastTouchWasDrag()) return;
        self->OpenConfirmModal("恢复原厂系统",
                               "将写回停用标记并重启回原厂 App，确认？",
                               ConfirmAction::FactoryRestore);
    }, LV_EVENT_CLICKED, this);

    // Card 4: Model & Storage Info
    model_info_lbl_ = MakeZhLabel(box, "模型: --  |  剩余: --", kColMuted, &font_e1_zh_20);
    lv_obj_set_width(model_info_lbl_, 290);
    lv_label_set_long_mode(model_info_lbl_, LV_LABEL_LONG_WRAP);
}

void E1UiApp::BuildConfirmModal(lv_obj_t* parent) {
    modal_backdrop_ = lv_obj_create(parent);
    lv_obj_set_pos(modal_backdrop_, 0, 0);
    lv_obj_set_size(modal_backdrop_, kScreenWidth, kScreenHeight);
    lv_obj_set_style_bg_color(modal_backdrop_, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(modal_backdrop_, LV_OPA_70, 0);
    lv_obj_set_style_border_width(modal_backdrop_, 0, 0);
    lv_obj_add_flag(modal_backdrop_, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* dlg = lv_obj_create(modal_backdrop_);
    StyleCard(dlg, kColCardAlt, 14, 14);
    lv_obj_set_size(dlg, 276, 156);
    lv_obj_center(dlg);
    lv_obj_remove_flag(dlg, LV_OBJ_FLAG_SCROLLABLE);

    modal_title_lbl_ = MakeZhLabel(dlg, "", kColText, &font_e1_zh_20);
    lv_obj_align(modal_title_lbl_, LV_ALIGN_TOP_LEFT, 0, 0);

    modal_body_lbl_ = MakeZhLabel(dlg, "", kColMuted, &font_e1_zh_20);
    lv_obj_set_width(modal_body_lbl_, 246);
    lv_label_set_long_mode(modal_body_lbl_, LV_LABEL_LONG_WRAP);
    lv_obj_align(modal_body_lbl_, LV_ALIGN_TOP_LEFT, 0, 30);

    lv_obj_t* cancel_btn = lv_button_create(dlg);
    lv_obj_set_size(cancel_btn, 114, 38);
    lv_obj_align(cancel_btn, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(cancel_btn, lv_color_hex(kColCard), 0);
    lv_obj_set_style_border_color(cancel_btn, lv_color_hex(kColBorder), 0);
    lv_obj_set_style_border_width(cancel_btn, 1, 0);
    lv_obj_set_style_radius(cancel_btn, 8, 0);
    lv_obj_center(MakeZhLabel(cancel_btn, "取消", kColText, &font_e1_zh_20));
    lv_obj_add_event_cb(cancel_btn, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (self) self->CloseConfirmModal();
    }, LV_EVENT_CLICKED, this);

    lv_obj_t* ok_btn = lv_button_create(dlg);
    lv_obj_set_size(ok_btn, 114, 38);
    lv_obj_align(ok_btn, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(ok_btn, lv_color_hex(kColRed), 0);
    lv_obj_set_style_radius(ok_btn, 8, 0);
    lv_obj_center(MakeZhLabel(ok_btn, "确认", kColText, &font_e1_zh_20));
    lv_obj_add_event_cb(ok_btn, [](lv_event_t* e) {
        auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
        if (!self) return;
        const ConfirmAction action = self->modal_action_;
        const std::string target_mode = self->modal_target_engine_mode_;
        self->CloseConfirmModal();
        if (action == ConfirmAction::FactoryRestore) {
            if (self->bridge_.RequestFactoryRestoreAndReboot()) {
                self->ShowToast("正在恢复原厂并重启...");
            } else {
                self->ShowToast("恢复操作未就绪");
            }
        } else if (action == ConfirmAction::SwitchEngineMode) {
            if (self->bridge_.SetEngineMode(target_mode)) {
                self->ShowToast("正在切换引擎并重启...");
            } else {
                self->ShowToast("引擎切换未就绪");
            }
        } else if (!self->selected_note_id_.empty()) {
            const std::string id = self->selected_note_id_;
            if (self->bridge_.DeleteNote(id)) {
                self->CloseHistoryNote();
                self->RefreshHistoryList();
                self->ShowToast("已删除 " + id);
            } else {
                self->ShowToast("删除失败");
            }
        }
    }, LV_EVENT_CLICKED, this);
}

void E1UiApp::OpenConfirmModal(const std::string& title,
                               const std::string& body,
                               ConfirmAction action) {
    modal_action_ = action;
    lv_label_set_text(modal_title_lbl_, title.c_str());
    lv_label_set_text(modal_body_lbl_, body.c_str());
    lv_obj_remove_flag(modal_backdrop_, LV_OBJ_FLAG_HIDDEN);
}

void E1UiApp::CloseConfirmModal() {
    if (modal_backdrop_) {
        lv_obj_add_flag(modal_backdrop_, LV_OBJ_FLAG_HIDDEN);
    }
}

void E1UiApp::ShowPage(ScreenPage page) {
    const int idx = static_cast<int>(page);
    if (idx < 0 || idx > 2) return;
    if (toast_box_) {
        lv_obj_add_flag(toast_box_, LV_OBJ_FLAG_HIDDEN);
    }
    current_page_ = page;
    for (int i = 0; i < 3; ++i) {
        if (!pages_[i]) continue;
        if (i == idx) {
            lv_obj_remove_flag(pages_[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(pages_[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    UpdatePageDots();
    if (page == ScreenPage::History && !history_detail_open_) {
        RefreshHistoryList();
    }
    if (page == ScreenPage::Settings) {
        SyncFromSnapshot(true);
    }
}

void E1UiApp::UpdatePageDots() {
    const int cur = static_cast<int>(current_page_);
    for (int i = 0; i < 3; ++i) {
        if (!dot_objs_[i]) continue;
        lv_obj_set_style_bg_color(dot_objs_[i],
                                  lv_color_hex(i == cur ? kColCyan : kColBorder), 0);
    }
}

void E1UiApp::ShowToast(const std::string& msg, uint32_t duration_ms) {
    if (!toast_box_ || !toast_lbl_) return;
    lv_label_set_text(toast_lbl_, msg.c_str());
    lv_obj_remove_flag(toast_box_, LV_OBJ_FLAG_HIDDEN);
    toast_hide_at_ms_ = lv_tick_get() + duration_ms;
}

void E1UiApp::SyncFromSnapshot(bool force) {
    const uint64_t ver = bridge_.GetStateVersion();
    if (!force && ver == last_state_version_) {
        return;
    }
    last_state_version_ = ver;
    const AppSnapshot snap = bridge_.GetSnapshot();

    UpdateStatusBar(snap);

    const bool is_rec = (snap.recording_state == RecordingState::Recording ||
                         snap.recording_state == RecordingState::Starting);
    if (is_rec != prev_recording_ || force) {
        prev_recording_ = is_rec;
        E1DisplayHal::SetStatusLed(is_rec,
                                   snap.system.thermal_state == ThermalState::Critical);
    }

    // Update audio meter & REC button only when changed (prevents idle fb0 writes)
    if (level_bar_) {
        const int pct = std::clamp(static_cast<int>(snap.audio.level_norm * 100.0f), 0, 100);
        if (pct != cached_level_pct_ || force) {
            cached_level_pct_ = pct;
            lv_bar_set_value(level_bar_, pct, LV_ANIM_OFF);
            const uint32_t bar_col = (pct > 85) ? kColRed : (pct > 65 ? kColAmber : kColCyan);
            lv_obj_set_style_bg_color(level_bar_, lv_color_hex(bar_col), LV_PART_INDICATOR);
        }
    }
    if (btn_rec_ && btn_rec_lbl_ && (snap.recording_state != cached_btn_rec_state_ || force)) {
        cached_btn_rec_state_ = snap.recording_state;
        if (snap.recording_state == RecordingState::Recording) {
            lv_obj_set_style_bg_color(btn_rec_, lv_color_hex(0x0D3B26), 0);
            lv_obj_set_style_border_color(btn_rec_, lv_color_hex(kColGreen), 0);
            lv_label_set_text(btn_rec_lbl_, "■ 录音中");
        } else if (snap.recording_state == RecordingState::Paused) {
            lv_obj_set_style_bg_color(btn_rec_, lv_color_hex(0x382809), 0);
            lv_obj_set_style_border_color(btn_rec_, lv_color_hex(kColAmber), 0);
            lv_label_set_text(btn_rec_lbl_, "▶ 继续");
        } else {
            lv_obj_set_style_bg_color(btn_rec_, lv_color_hex(0x3A1214), 0);
            lv_obj_set_style_border_color(btn_rec_, lv_color_hex(kColRed), 0);
            lv_label_set_text(btn_rec_lbl_, "● 录音");
        }
    }

    // Rebuild transcript segments if cleared or appended
    const bool note_changed = (snap.active_note_id != last_active_note_id_);
    if (note_changed || snap.committed_segments.size() < rendered_committed_count_) {
        last_active_note_id_ = snap.active_note_id;
        RebuildTranscriptWidgets(snap);
    } else if (snap.committed_segments.size() > rendered_committed_count_) {
        RebuildTranscriptWidgets(snap);
    }
    UpdateLivePartialWidget(snap);

    if (current_page_ == ScreenPage::Settings || force) {
        UpdateSettingsWidgets(snap);
    }
}

void E1UiApp::UpdateStatusBar(const AppSnapshot& snap) {
    if (!status_rec_dot_) return;

    if (snap.recording_state != cached_rec_state_) {
        cached_rec_state_ = snap.recording_state;
        uint32_t dot_col = kColMuted;
        const char* state_txt = "IDLE";
        switch (snap.recording_state) {
            case RecordingState::Recording: dot_col = kColRed; state_txt = "REC"; break;
            case RecordingState::Starting:  dot_col = kColAmber; state_txt = "INIT"; break;
            case RecordingState::Paused:    dot_col = kColAmber; state_txt = "PAUSE"; break;
            case RecordingState::Stopping:  dot_col = kColAmber; state_txt = "STOP"; break;
            case RecordingState::Error:     dot_col = kColRed; state_txt = "ERR"; break;
            case RecordingState::Idle:
            default: break;
        }
        lv_obj_set_style_bg_color(status_rec_dot_, lv_color_hex(dot_col), 0);
        lv_label_set_text(status_rec_lbl_, state_txt);
        lv_obj_set_style_text_color(status_rec_lbl_, lv_color_hex(dot_col), 0);
    }

    const uint64_t elapsed_sec = snap.audio.elapsed_ms / 1000ULL;
    if (elapsed_sec != cached_elapsed_sec_) {
        cached_elapsed_sec_ = elapsed_sec;
        lv_label_set_text(status_time_lbl_, FormatMmSs(snap.audio.elapsed_ms).c_str());
    }

    // Catch-up / SenseVoice utterance queue indicator
    std::string q_label;
    uint32_t q_col = kColAmber;
    if (snap.system.active_engine_mode == "sensevoice") {
        if (snap.system.asr_queued_utterances > 0) {
            q_label = "Q:" + std::to_string(snap.system.asr_queued_utterances);
            q_col = (snap.system.asr_queued_utterances > 1) ? kColAmber : kColCyan;
        } else if (snap.system.asr_state == AsrState::Transcribing) {
            q_label = "SV";
            q_col = kColCyan;
        }
    } else if (snap.system.asr_state == AsrState::CatchingUp || snap.system.asr_backlog_sec >= 0.3f) {
        char qbuf[32];
        std::snprintf(qbuf, sizeof(qbuf), "Q:%.1fs", static_cast<double>(snap.system.asr_backlog_sec));
        q_label = qbuf;
        q_col = kColAmber;
    }

    if (q_label != cached_queue_label_ || q_col != cached_queue_col_) {
        cached_queue_label_ = q_label;
        cached_queue_col_ = q_col;
        if (!q_label.empty()) {
            lv_label_set_text(status_queue_lbl_, q_label.c_str());
            lv_obj_set_style_text_color(status_queue_lbl_, lv_color_hex(q_col), 0);
            lv_obj_remove_flag(status_queue_lbl_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(status_queue_lbl_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    // Temperature
    const int temp_i = (snap.system.cpu_temp_c > 0.1f) ? static_cast<int>(snap.system.cpu_temp_c + 0.5f) : -1;
    if (temp_i != cached_temp_c_) {
        cached_temp_c_ = temp_i;
        if (temp_i >= 0) {
            char tbuf[16];
            std::snprintf(tbuf, sizeof(tbuf), "%dC", temp_i);
            lv_label_set_text(status_temp_lbl_, tbuf);
            const uint32_t tcol = (temp_i >= 76) ? kColRed : (temp_i >= 68 ? kColAmber : kColMuted);
            lv_obj_set_style_text_color(status_temp_lbl_, lv_color_hex(tcol), 0);
        } else {
            lv_label_set_text(status_temp_lbl_, "--C");
            lv_obj_set_style_text_color(status_temp_lbl_, lv_color_hex(kColMuted), 0);
        }
    }

    // Battery (prefer snapshot from core, fallback to sysfs)
    int batt = snap.system.battery_percent;
    bool chg = snap.system.battery_charging;
    if (batt < 0) {
        batt = E1DisplayHal::ReadBatteryPercent();
        chg = E1DisplayHal::ReadBatteryCharging();
    }
    if (batt != cached_batt_pct_ || chg != cached_batt_chg_) {
        cached_batt_pct_ = batt;
        cached_batt_chg_ = chg;
        if (batt >= 0) {
            char bbuf[16];
            std::snprintf(bbuf, sizeof(bbuf), "%d%%%s", batt, chg ? "+" : "");
            lv_label_set_text(status_batt_lbl_, bbuf);
            const uint32_t bcol = (batt <= 15 && !chg) ? kColRed : (chg ? kColGreen : kColText);
            lv_obj_set_style_text_color(status_batt_lbl_, lv_color_hex(bcol), 0);
        } else {
            lv_label_set_text(status_batt_lbl_, "--%");
            lv_obj_set_style_text_color(status_batt_lbl_, lv_color_hex(kColText), 0);
        }
    }

    // WiFi/HTTP dot
    const uint32_t wcol = snap.system.http_export_active ? kColCyan
                        : (snap.system.wifi_connected ? kColGreen : kColBorder);
    if (wcol != cached_wifi_col_) {
        cached_wifi_col_ = wcol;
        lv_obj_set_style_bg_color(status_wifi_dot_, lv_color_hex(wcol), 0);
    }
}

void E1UiApp::RebuildTranscriptWidgets(const AppSnapshot& snap) {
    if (!transcript_box_) return;
    for (lv_obj_t* lbl : segment_lbls_) {
        lv_obj_delete(lbl);
    }
    segment_lbls_.clear();

    const size_t total = snap.committed_segments.size();
    const size_t start_idx = (total > kMaxTranscriptChildren) ? (total - kMaxTranscriptChildren) : 0;

    for (size_t i = start_idx; i < total; ++i) {
        const auto& seg = snap.committed_segments[i];
        lv_obj_t* lbl = nullptr;
        if (seg.is_bookmark) {
            const std::string txt = !seg.bookmark_label.empty()
                                        ? seg.bookmark_label
                                        : ("[★ " + FormatMmSs(seg.start_ms) + "]");
            lbl = MakeZhLabel(transcript_box_, txt.c_str(), kColAmber, &font_e1_zh_20);
            lv_obj_set_style_bg_color(lbl, lv_color_hex(0x2B2007), 0);
            lv_obj_set_style_bg_opa(lbl, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(lbl, 6, 0);
            lv_obj_set_style_pad_hor(lbl, 6, 0);
            lv_obj_set_style_pad_ver(lbl, 2, 0);
        } else {
            const uint32_t col = (i + 1 == total) ? kColCyan : kColText;
            lbl = MakeZhLabel(transcript_box_, seg.text.c_str(), col, &font_e1_zh_20);
        }
        lv_obj_set_width(lbl, 284);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
        segment_lbls_.push_back(lbl);
    }
    rendered_committed_count_ = total;

    // Ensure partial_lbl_ stays as the last child in flex column
    if (partial_lbl_) {
        lv_obj_move_foreground(partial_lbl_);
    }
}

void E1UiApp::UpdateLivePartialWidget(const AppSnapshot& snap) {
    if (!transcript_box_ || !partial_lbl_ || !transcript_empty_lbl_) return;

    const bool has_committed = !snap.committed_segments.empty();
    std::string display_partial = snap.live_partial_text;
    uint32_t partial_col = kColMuted;

    if (display_partial.empty() &&
        snap.system.active_engine_mode == "sensevoice" &&
        snap.recording_state == RecordingState::Recording) {
        if (snap.system.asr_queued_utterances > 0 ||
            snap.system.asr_state == AsrState::Transcribing) {
            display_partial = "识别中 (排队 " +
                              std::to_string(snap.system.asr_queued_utterances) + " 句)";
            partial_col = (snap.system.asr_queued_utterances > 1) ? kColAmber : kColCyan;
        } else {
            display_partial = "聆听中…";
            partial_col = kColMuted;
        }
    }

    const bool has_partial = !display_partial.empty();

    if (has_committed == cached_has_committed_ &&
        has_partial == cached_has_partial_ &&
        display_partial == cached_partial_text_ &&
        partial_col == cached_partial_col_) {
        return;
    }
    cached_has_committed_ = has_committed;
    cached_has_partial_ = has_partial;
    cached_partial_text_ = display_partial;
    cached_partial_col_ = partial_col;

    if (!has_committed && !has_partial) {
        lv_obj_remove_flag(transcript_empty_lbl_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(partial_lbl_, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    lv_obj_add_flag(transcript_empty_lbl_, LV_OBJ_FLAG_HIDDEN);
    if (has_partial) {
        lv_label_set_text(partial_lbl_, display_partial.c_str());
        lv_obj_set_style_text_color(partial_lbl_, lv_color_hex(partial_col), 0);
        lv_obj_remove_flag(partial_lbl_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_scroll_to_view(partial_lbl_, LV_ANIM_OFF);
    } else {
        lv_obj_add_flag(partial_lbl_, LV_OBJ_FLAG_HIDDEN);
        if (!segment_lbls_.empty()) {
            lv_obj_scroll_to_view(segment_lbls_.back(), LV_ANIM_OFF);
        }
    }
}

void E1UiApp::RefreshHistoryList() {
    if (!history_list_box_ || !history_count_lbl_) return;
    lv_obj_clean(history_list_box_);
    cached_notes_ = bridge_.ListNotes();

    char hdr[48];
    std::snprintf(hdr, sizeof(hdr), "历史笔记 (%zu)", cached_notes_.size());
    lv_label_set_text(history_count_lbl_, hdr);

    if (cached_notes_.empty()) {
        lv_obj_t* empty = MakeZhLabel(history_list_box_, "暂无本地录音笔记", kColMuted, &font_e1_zh_20);
        lv_obj_set_width(empty, 284);
        return;
    }

    for (size_t i = 0; i < cached_notes_.size(); ++i) {
        const auto& n = cached_notes_[i];
        lv_obj_t* row = lv_button_create(history_list_box_);
        StyleCard(row, kColCard, 10, 8);
        lv_obj_set_width(row, 296);
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(row, 2, 0);

        const std::string title = n.title.empty() ? n.id : n.title;
        lv_obj_t* t_lbl = MakeZhLabel(row, title.c_str(), kColText, &font_e1_zh_20);
        lv_obj_set_width(t_lbl, 276);
        lv_label_set_long_mode(t_lbl, LV_LABEL_LONG_DOT);

        std::string meta = FormatMmSs(n.duration_ms);
        if (n.has_wav) meta += "  WAV";
        if (n.has_txt) meta += "  TXT";
        if (n.has_srt) meta += "  SRT";
        lv_obj_t* m_lbl = MakeZhLabel(row, meta.c_str(), kColCyan, &lv_font_montserrat_12);
        lv_obj_set_width(m_lbl, 276);

        lv_obj_set_user_data(row, reinterpret_cast<void*>(i));
        lv_obj_add_event_cb(row, [](lv_event_t* e) {
            auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
            if (!self || self->hal_.LastTouchWasDrag()) return;
            lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
            const size_t idx = reinterpret_cast<size_t>(lv_obj_get_user_data(target));
            if (idx < self->cached_notes_.size()) {
                self->OpenHistoryNote(self->cached_notes_[idx].id);
            }
        }, LV_EVENT_CLICKED, this);
    }
}

bool E1UiApp::OpenHistoryNote(const std::string& note_id) {
    auto detail = bridge_.GetNoteDetail(note_id);
    if (!detail.has_value()) {
        ShowToast("无法打开笔记");
        return false;
    }
    selected_note_id_ = note_id;
    selected_note_detail_ = std::move(detail);
    history_detail_open_ = true;

    const auto& d = *selected_note_detail_;
    const std::string title = (d.summary.title.empty() ? d.summary.id : d.summary.title) +
                              " (" + FormatMmSs(d.summary.duration_ms) + ")";
    lv_label_set_text(history_detail_title_, title.c_str());

    lv_obj_clean(history_marks_row_);
    if (d.bookmarks.empty()) {
        MakeZhLabel(history_marks_row_, "无书签标记", kColMuted, &font_e1_zh_20);
    } else {
        for (size_t i = 0; i < d.bookmarks.size(); ++i) {
            const auto& bm = d.bookmarks[i];
            const std::string lbl = !bm.label.empty() ? bm.label : ("★" + FormatMmSs(bm.offset_ms));
            lv_obj_t* chip = lv_button_create(history_marks_row_);
            lv_obj_set_size(chip, LV_SIZE_CONTENT, 26);
            lv_obj_set_style_bg_color(chip, lv_color_hex(0x2B2007), 0);
            lv_obj_set_style_border_color(chip, lv_color_hex(kColAmber), 0);
            lv_obj_set_style_border_width(chip, 1, 0);
            lv_obj_set_style_radius(chip, 8, 0);
            lv_obj_set_style_pad_hor(chip, 8, 0);
            lv_obj_set_style_pad_ver(chip, 2, 0);
            lv_obj_set_style_shadow_width(chip, 0, 0);
            lv_obj_center(MakeZhLabel(chip, lbl.c_str(), kColAmber, &font_e1_zh_20));

            lv_obj_set_user_data(chip, reinterpret_cast<void*>(i));
            lv_obj_add_event_cb(chip, [](lv_event_t* e) {
                auto* self = static_cast<E1UiApp*>(lv_event_get_user_data(e));
                if (!self || !self->selected_note_detail_.has_value()) return;
                lv_obj_t* tgt = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
                const size_t idx = reinterpret_cast<size_t>(lv_obj_get_user_data(tgt));
                const auto& det = *self->selected_note_detail_;
                if (idx >= det.bookmarks.size()) return;
                const auto& mark = det.bookmarks[idx];

                // Estimate vertical scroll offset by locating bookmark label or duration ratio
                lv_obj_update_layout(self->history_text_scroll_);
                const int32_t content_h = lv_obj_get_self_height(self->history_text_lbl_);
                const int32_t view_h = lv_obj_get_height(self->history_text_scroll_);
                const int32_t max_scroll = std::max<int32_t>(0, content_h - view_h);

                float frac = 0.0f;
                if (!det.full_text.empty()) {
                    const size_t pos = !mark.label.empty() ? det.full_text.find(mark.label) : std::string::npos;
                    if (pos != std::string::npos) {
                        frac = static_cast<float>(pos) / static_cast<float>(det.full_text.size());
                    } else if (det.summary.duration_ms > 0) {
                        frac = static_cast<float>(mark.offset_ms) / static_cast<float>(det.summary.duration_ms);
                    }
                }
                frac = std::clamp(frac, 0.0f, 1.0f);
                lv_obj_scroll_to_y(self->history_text_scroll_,
                                   static_cast<int32_t>(frac * max_scroll), LV_ANIM_OFF);
                self->ShowToast("跳转 " + (!mark.label.empty() ? mark.label : FormatMmSs(mark.offset_ms)));
            }, LV_EVENT_CLICKED, this);
        }
    }

    lv_label_set_text(history_text_lbl_,
                      d.full_text.empty() ? "（无转写文本）" : d.full_text.c_str());
    lv_obj_scroll_to_y(history_text_scroll_, 0, LV_ANIM_OFF);

    lv_obj_add_flag(history_list_wrap_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(history_detail_wrap_, LV_OBJ_FLAG_HIDDEN);
    return true;
}

void E1UiApp::CloseHistoryNote() {
    history_detail_open_ = false;
    selected_note_id_.clear();
    selected_note_detail_.reset();
    lv_obj_add_flag(history_detail_wrap_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(history_list_wrap_, LV_OBJ_FLAG_HIDDEN);
}

void E1UiApp::UpdateSettingsWidgets(const AppSnapshot& snap) {
    if (!http_switch_ || !http_url_lbl_ || !http_qr_ || !rtc_status_lbl_ || !model_info_lbl_) {
        return;
    }

    const std::string mode = snap.system.active_engine_mode.empty()
                                 ? "sensevoice"
                                 : snap.system.active_engine_mode;
    const std::string lang = snap.system.sv_language.empty()
                                 ? "auto"
                                 : snap.system.sv_language;

    if (engine_mode_btn_ && engine_mode_lbl_ && mode != cached_engine_mode_) {
        cached_engine_mode_ = mode;
        const bool is_sv = (mode != "stream");
        lv_label_set_text(engine_mode_lbl_,
                          is_sv ? "SenseVoice 中英粤" : "Zipformer 极速流式");
        lv_obj_set_style_text_color(engine_mode_lbl_,
                                    lv_color_hex(is_sv ? kColCyan : kColAmber), 0);
        lv_obj_set_style_bg_color(engine_mode_btn_,
                                  lv_color_hex(is_sv ? 0x0E2936 : 0x261E0A), 0);
        lv_obj_set_style_border_color(engine_mode_btn_,
                                      lv_color_hex(is_sv ? kColCyan : kColAmber), 0);
        if (sv_lang_row_) {
            if (is_sv) {
                lv_obj_remove_flag(sv_lang_row_, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(sv_lang_row_, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    if (lang != cached_sv_language_) {
        cached_sv_language_ = lang;
        static const char* kLangCodes[4] = {"auto", "zh", "yue", "en"};
        for (int i = 0; i < 4; ++i) {
            if (!sv_lang_btns_[i]) continue;
            const bool active = (lang == kLangCodes[i]);
            lv_obj_set_style_bg_color(sv_lang_btns_[i],
                                      lv_color_hex(active ? 0x0E2936 : kColCardAlt), 0);
            lv_obj_set_style_border_color(sv_lang_btns_[i],
                                          lv_color_hex(active ? kColCyan : kColBorder), 0);
            lv_obj_t* lbl = lv_obj_get_child(sv_lang_btns_[i], 0);
            if (lbl) {
                lv_obj_set_style_text_color(lbl,
                                            lv_color_hex(active ? kColCyan : kColText), 0);
            }
        }
    }

    const bool want_checked = snap.system.http_export_active;
    if (lv_obj_has_state(http_switch_, LV_STATE_CHECKED) != want_checked) {
        updating_switch_ui_ = true;
        if (want_checked) {
            lv_obj_add_state(http_switch_, LV_STATE_CHECKED);
        } else {
            lv_obj_clear_state(http_switch_, LV_STATE_CHECKED);
        }
        updating_switch_ui_ = false;
    }

    const std::string url = bridge_.GetHttpExportUrl();
    if (snap.system.http_export_active && !url.empty()) {
        if (url != last_qr_url_) {
            lv_label_set_text(http_url_lbl_, url.c_str());
            lv_obj_set_style_text_color(http_url_lbl_, lv_color_hex(kColCyan), 0);
            lv_qrcode_update(http_qr_, url.c_str(), static_cast<uint32_t>(url.size()));
            last_qr_url_ = url;
            lv_obj_remove_flag(http_qr_, LV_OBJ_FLAG_HIDDEN);
        }
    } else if (!last_qr_url_.empty() || lv_obj_has_flag(http_qr_, LV_OBJ_FLAG_HIDDEN) == false) {
        lv_label_set_text(http_url_lbl_, "未开启（点击开关启动导出）");
        lv_obj_set_style_text_color(http_url_lbl_, lv_color_hex(kColMuted), 0);
        lv_obj_add_flag(http_qr_, LV_OBJ_FLAG_HIDDEN);
        last_qr_url_.clear();
    }

    const int64_t now_sec = static_cast<int64_t>(std::time(nullptr));
    const std::string dt_str = FormatEpochTime(now_sec);
    const bool rtc_ok = (snap.system.rtc_valid || now_sec >= 1700000000LL);
    const std::string rtc_txt = rtc_ok ? ("RTC 已校准: " + dt_str) : ("RTC 异常(出厂时间): " + dt_str);
    if (rtc_txt != cached_rtc_text_) {
        cached_rtc_text_ = rtc_txt;
        lv_label_set_text(rtc_status_lbl_, rtc_txt.c_str());
        lv_obj_set_style_text_color(rtc_status_lbl_, lv_color_hex(rtc_ok ? kColGreen : kColAmber), 0);
    }

    char mbuf[128];
    const char* mname = snap.system.active_model_name.empty() ? "默认" : snap.system.active_model_name.c_str();
    std::snprintf(mbuf, sizeof(mbuf), "模型: %s | 空间: %lluMB",
                  mname, static_cast<unsigned long long>(snap.system.free_storage_mb));
    if (cached_model_info_ != mbuf) {
        cached_model_info_ = mbuf;
        lv_label_set_text(model_info_lbl_, mbuf);
    }
}

void E1UiApp::OnHardwareKey(HardwareKey key, bool pressed) {
    if (!pressed) {
        bridge_.HandleHardwareKey(key, false);
        return;
    }

    const bool was_off = !hal_.IsScreenOn();
    MarkActivity();
    if (was_off) {
        return;
    }

    switch (key) {
        case HardwareKey::Power:
            hal_.SetScreenOn(!hal_.IsScreenOn());
            bridge_.HandleHardwareKey(key, true);
            break;
        case HardwareKey::Rec:
            ShowPage(ScreenPage::LiveNote);
            bridge_.HandleHardwareKey(key, true);
            break;
        case HardwareKey::Mark:
            bridge_.HandleHardwareKey(key, true);
            break;
        case HardwareKey::Stop:
            if (current_page_ == ScreenPage::History && history_detail_open_) {
                CloseHistoryNote();
            } else {
                bridge_.HandleHardwareKey(key, true);
            }
            break;
        case HardwareKey::VolUp: {
            const int prev = (static_cast<int>(current_page_) + 2) % 3;
            ShowPage(static_cast<ScreenPage>(prev));
            bridge_.HandleHardwareKey(key, true);
            break;
        }
        case HardwareKey::VolDown: {
            const int next = (static_cast<int>(current_page_) + 1) % 3;
            ShowPage(static_cast<ScreenPage>(next));
            bridge_.HandleHardwareKey(key, true);
            break;
        }
    }
}

void E1UiApp::OnSwipe(int dx, int /*dy*/) {
    MarkActivity();
    if (dx < 0) {
        const int next = (static_cast<int>(current_page_) + 1) % 3;
        ShowPage(static_cast<ScreenPage>(next));
    } else if (dx > 0) {
        const int prev = (static_cast<int>(current_page_) + 2) % 3;
        ShowPage(static_cast<ScreenPage>(prev));
    }
}

void E1UiApp::MarkActivity() {
    if (initialized_) {
        last_activity_ms_ = lv_tick_get();
        if (!hal_.IsScreenOn()) {
            hal_.SetScreenOn(true);
        } else if (hal_.IsScreenDimmed()) {
            hal_.SetScreenDimmed(false);
        }
    }
}

void E1UiApp::CheckIdleScreenOff() {
    if (!hal_.IsScreenOn()) {
        return;
    }
    const auto& cfg = hal_.Config();
    const uint32_t idle_ms = lv_tick_get() - last_activity_ms_;
    if (cfg.idle_screen_off_sec > 0 &&
        idle_ms >= static_cast<uint32_t>(cfg.idle_screen_off_sec) * 1000U) {
        hal_.SetScreenOn(false);
    } else if (!hal_.IsScreenDimmed() && cfg.idle_dim_sec > 0 &&
               idle_ms >= static_cast<uint32_t>(cfg.idle_dim_sec) * 1000U) {
        hal_.SetScreenDimmed(true);
    }
}

}  // namespace sogou_e1
