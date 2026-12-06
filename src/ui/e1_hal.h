#pragma once

#include "app_state.h"
#include "lvgl.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sogou_e1 {

inline constexpr int kScreenWidth = 320;
inline constexpr int kScreenHeight = 320;

enum class DisplayBackendKind {
    Auto = 0,       // Try /dev/fb0 on Linux, fallback to Headless memory buffer
    LinuxFbdev,     // Require /dev/fb0
    Headless        // Pure memory framebuffer (host tests / CI)
};

struct UiHalConfig {
    DisplayBackendKind backend = DisplayBackendKind::Auto;
    std::string fb_device = "/dev/fb0";
    std::string touch_device = "/dev/input/event0";
    std::string adc_keys_device = "/dev/input/event3";
    std::string pwr_key_device = "/dev/input/event1";
    std::string backlight_brightness_path = "/sys/class/backlight/backlight/brightness";
    int active_brightness = 180;
    int dim_brightness = 25;
    int idle_dim_sec = 30;
    int idle_screen_off_sec = 60;
};

class E1DisplayHal {
public:
    using KeyCallback = std::function<void(HardwareKey key, bool pressed)>;
    using SwipeCallback = std::function<void(int dx, int dy)>;
    using ActivityCallback = std::function<void()>;

    explicit E1DisplayHal(UiHalConfig config = {});
    ~E1DisplayHal();

    E1DisplayHal(const E1DisplayHal&) = delete;
    E1DisplayHal& operator=(const E1DisplayHal&) = delete;

    bool Init();
    void Shutdown();

    bool IsInitialized() const { return initialized_; }
    bool UsingFbdev() const { return fb_fd_ >= 0; }
    const UiHalConfig& Config() const { return config_; }
    lv_display_t* Display() const { return display_; }
    lv_indev_t* PointerIndev() const { return pointer_indev_; }

    void SetKeyCallback(KeyCallback cb);
    void SetSwipeCallback(SwipeCallback cb);
    void SetActivityCallback(ActivityCallback cb);

    // Poll Linux evdev hardware inputs (safe no-op on non-Linux or headless).
    // Returns true if any input event was processed.
    bool PollHardwareEvents();

    // Event-driven sleep: blocks in poll() until evdev input arrives, Wakeup() is called,
    // or timeout_ms expires (-1 = infinite). Returns true if woken before timeout.
    bool WaitForEvents(int timeout_ms);
    void Wakeup();

    // Screen power / backlight control (0..255).
    void SetScreenOn(bool on);
    void SetScreenDimmed(bool dimmed);
    bool IsScreenOn() const { return screen_on_; }
    bool IsScreenDimmed() const { return screen_dimmed_; }
    int BacklightLevel() const { return current_brightness_; }
    bool IsTouchDown() const { return touch_is_down_; }
    bool LastTouchWasDrag() const { return last_touch_drag_; }

    // Dirty-rect flush telemetry (useful for verifying zero idle redraws).
    uint64_t FlushCount() const { return flush_count_.load(std::memory_order_relaxed); }

    // Hardware status helpers (return -1 / false when sysfs is unavailable).
    static int ReadBatteryPercent();
    static bool ReadBatteryCharging();
    static void SetStatusLed(bool recording, bool alert = false);

    // Host / Headless test injection & inspection API.
    void InjectTouch(int16_t x, int16_t y, bool pressed);
    void InjectKey(HardwareKey key, bool pressed);
    void InjectSwipe(int dx, int dy);
    void AdvanceTick(uint32_t ms);

    // 320x320 ARGB8888/XRGB8888 shadow framebuffer.
    const uint32_t* Framebuffer() const { return shadow_fb_.data(); }
    bool DumpPpm(const std::string& path) const;

private:
    static void FlushCallback(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map);
    static void TouchReadCallback(lv_indev_t* indev, lv_indev_data_t* data);
    static uint32_t TickCallback();

    bool InitFbdev();
    void ReclaimFbdev();
    void InitEvdev();
    void CloseDevices();
    void ApplyBacklight(int level);
    void DrainWakePipe();

    UiHalConfig config_;
    bool initialized_ = false;
    bool screen_on_ = true;
    bool screen_dimmed_ = false;
    int current_brightness_ = 180;

    int fb_fd_ = -1;
    uint32_t fb_line_length_ = kScreenWidth * 4;
    uint32_t fb_yres_ = kScreenHeight;
    uint32_t fb_xres_ = kScreenWidth;

    int touch_fd_ = -1;
    int adc_keys_fd_ = -1;
    int pwr_key_fd_ = -1;
    int wake_pipe_[2] = {-1, -1};

    lv_display_t* display_ = nullptr;
    lv_indev_t* pointer_indev_ = nullptr;

    std::vector<uint32_t> shadow_fb_;
    std::vector<uint8_t> draw_buf_;
    std::atomic<uint64_t> flush_count_{0};

    // MT-B touch state
    int mt_slot_ = 0;
    int mt_id_[10] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    int16_t mt_x_[10] = {};
    int16_t mt_y_[10] = {};
    int mt_cur_slot_ = 0;
    bool was_pressed_ = false;
    bool touch_is_down_ = false;
    bool swallow_touch_until_release_ = false;
    int16_t down_x_ = 0;
    int16_t down_y_ = 0;
    int16_t max_disp_ = 0;
    bool last_touch_drag_ = false;

    // Host-injected pointer state
    bool injected_touch_active_ = false;
    int16_t injected_x_ = 0;
    int16_t injected_y_ = 0;
    bool injected_pressed_ = false;

    KeyCallback key_cb_;
    SwipeCallback swipe_cb_;
    ActivityCallback activity_cb_;
};

}  // namespace sogou_e1
