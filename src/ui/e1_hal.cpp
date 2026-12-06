#include "e1_hal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

#ifdef __linux__
  #include <errno.h>
  #include <fcntl.h>
  #include <linux/fb.h>
  #include <linux/input.h>
  #include <poll.h>
  #include <sys/ioctl.h>
  #include <unistd.h>
#endif

namespace sogou_e1 {

namespace {

E1DisplayHal* g_active_hal = nullptr;
std::atomic<uint32_t> g_tick_offset_ms{0};
const auto g_boot_time = std::chrono::steady_clock::now();

void WriteSysfsStr(const char* path, const char* val) {
#ifdef __linux__
    int fd = ::open(path, O_WRONLY);
    if (fd < 0) return;
    (void)::write(fd, val, std::strlen(val));
    ::close(fd);
#else
    (void)path;
    (void)val;
#endif
}

void WriteSysfsInt(const char* path, int val) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d\n", val);
    WriteSysfsStr(path, buf);
}

int ReadSysfsInt(const char* path) {
#ifdef __linux__
    FILE* f = std::fopen(path, "r");
    if (!f) return -1;
    int v = -1;
    if (std::fscanf(f, "%d", &v) != 1) v = -1;
    std::fclose(f);
    return v;
#else
    (void)path;
    return -1;
#endif
}

bool MapEvdevKeyCode(uint16_t code, HardwareKey& out) {
    switch (code) {
        case 2: out = HardwareKey::Mark; return true;     // KEY_1 (adc-keys)
        case 3: out = HardwareKey::Stop; return true;     // KEY_2 (adc-keys)
        case 4: out = HardwareKey::Rec; return true;      // KEY_3 (adc-keys)
        case 5: out = HardwareKey::VolUp; return true;    // KEY_4 (adc-keys)
        case 6: out = HardwareKey::VolDown; return true;  // KEY_5 (adc-keys)
        case 7:                                           // KEY_6 (rk8xx_pwrkey KEY=80)
        case 116:                                         // KEY_POWER fallback
            out = HardwareKey::Power;
            return true;
        default:
            return false;
    }
}

}  // namespace

E1DisplayHal::E1DisplayHal(UiHalConfig config)
    : config_(std::move(config)), current_brightness_(config_.active_brightness) {
    shadow_fb_.resize(static_cast<size_t>(kScreenWidth) * kScreenHeight, 0xFF090C12u);
    draw_buf_.resize(static_cast<size_t>(kScreenWidth) * 40 * 4, 0);
}

E1DisplayHal::~E1DisplayHal() {
    Shutdown();
}

bool E1DisplayHal::Init() {
    if (initialized_) {
        return true;
    }

    if (config_.backend == DisplayBackendKind::LinuxFbdev) {
        if (!InitFbdev()) {
            return false;
        }
    } else if (config_.backend == DisplayBackendKind::Auto) {
        // Best-effort /dev/fb0; gracefully falls back to headless memory framebuffer
        (void)InitFbdev();
    }

    if (config_.backend != DisplayBackendKind::Headless) {
        InitEvdev();
    }

#ifdef __linux__
    if (::pipe(wake_pipe_) == 0) {
        for (int i = 0; i < 2; ++i) {
            int flags = ::fcntl(wake_pipe_[i], F_GETFL, 0);
            if (flags >= 0) {
                ::fcntl(wake_pipe_[i], F_SETFL, flags | O_NONBLOCK);
            }
        }
    }
#endif

    lv_init();
    lv_tick_set_cb(&E1DisplayHal::TickCallback);

    g_active_hal = this;

    display_ = lv_display_create(kScreenWidth, kScreenHeight);
    if (!display_) {
        Shutdown();
        return false;
    }
    lv_display_set_user_data(display_, this);
    lv_display_set_flush_cb(display_, &E1DisplayHal::FlushCallback);
    lv_display_set_buffers(display_, draw_buf_.data(), nullptr,
                           static_cast<uint32_t>(draw_buf_.size()),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);

    pointer_indev_ = lv_indev_create();
    if (pointer_indev_) {
        lv_indev_set_type(pointer_indev_, LV_INDEV_TYPE_POINTER);
        lv_indev_set_user_data(pointer_indev_, this);
        lv_indev_set_read_cb(pointer_indev_, &E1DisplayHal::TouchReadCallback);
    }

    screen_on_ = true;
    screen_dimmed_ = false;
    ApplyBacklight(config_.active_brightness);

    initialized_ = true;
    return true;
}

void E1DisplayHal::Shutdown() {
    if (g_active_hal == this) {
        g_active_hal = nullptr;
    }
    CloseDevices();
    if (initialized_) {
        lv_deinit();
    }
    display_ = nullptr;
    pointer_indev_ = nullptr;
    initialized_ = false;
}

void E1DisplayHal::SetKeyCallback(KeyCallback cb) {
    key_cb_ = std::move(cb);
}

void E1DisplayHal::SetSwipeCallback(SwipeCallback cb) {
    swipe_cb_ = std::move(cb);
}

void E1DisplayHal::SetActivityCallback(ActivityCallback cb) {
    activity_cb_ = std::move(cb);
}

bool E1DisplayHal::InitFbdev() {
#ifdef __linux__
    int fd = ::open(config_.fb_device.c_str(), O_RDWR);
    if (fd < 0) {
        return false;
    }
    fb_fix_screeninfo fi{};
    fb_var_screeninfo vi{};
    if (::ioctl(fd, FBIOGET_FSCREENINFO, &fi) < 0 ||
        ::ioctl(fd, FBIOGET_VSCREENINFO, &vi) < 0) {
        ::close(fd);
        return false;
    }
    if (vi.bits_per_pixel != 32 || vi.xres < kScreenWidth || vi.yres < kScreenHeight) {
        ::close(fd);
        return false;
    }

    // Reclaim RK3308 VOP from u-boot logo / splash screen (freE1 proven sequence).
    fb_var_screeninfo v = vi;
    v.xoffset = 0;
    v.yoffset = 0;
    v.activate = FB_ACTIVATE_NOW;
    (void)::ioctl(fd, FBIOPUT_VSCREENINFO, &v);
    for (int i = 0; i < 2; ++i) {
        if (::ioctl(fd, FBIOPAN_DISPLAY, &v) == 0) {
            break;
        }
        ::usleep(30000);
    }
    (void)::ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK);

    fb_fd_ = fd;
    fb_line_length_ = fi.line_length ? fi.line_length : (kScreenWidth * 4);
    fb_xres_ = vi.xres;
    fb_yres_ = vi.yres;
    return true;
#else
    return false;
#endif
}

void E1DisplayHal::ReclaimFbdev() {
#ifdef __linux__
    if (fb_fd_ < 0) return;
    fb_var_screeninfo vi{};
    if (::ioctl(fb_fd_, FBIOGET_VSCREENINFO, &vi) == 0) {
        vi.xoffset = 0;
        vi.yoffset = 0;
        vi.activate = FB_ACTIVATE_NOW;
        (void)::ioctl(fb_fd_, FBIOPUT_VSCREENINFO, &vi);
        (void)::ioctl(fb_fd_, FBIOPAN_DISPLAY, &vi);
    }
    (void)::ioctl(fb_fd_, FBIOBLANK, FB_BLANK_UNBLANK);
#endif
}

void E1DisplayHal::InitEvdev() {
#ifdef __linux__
    for (int& id : mt_id_) {
        id = -1;
    }
    touch_fd_ = ::open(config_.touch_device.c_str(), O_RDONLY | O_NONBLOCK);
    adc_keys_fd_ = ::open(config_.adc_keys_device.c_str(), O_RDONLY | O_NONBLOCK);
    pwr_key_fd_ = ::open(config_.pwr_key_device.c_str(), O_RDONLY | O_NONBLOCK);
#endif
}

void E1DisplayHal::CloseDevices() {
#ifdef __linux__
    if (wake_pipe_[0] >= 0) { ::close(wake_pipe_[0]); wake_pipe_[0] = -1; }
    if (wake_pipe_[1] >= 0) { ::close(wake_pipe_[1]); wake_pipe_[1] = -1; }
    if (touch_fd_ >= 0) { ::close(touch_fd_); touch_fd_ = -1; }
    if (adc_keys_fd_ >= 0) { ::close(adc_keys_fd_); adc_keys_fd_ = -1; }
    if (pwr_key_fd_ >= 0) { ::close(pwr_key_fd_); pwr_key_fd_ = -1; }
    if (fb_fd_ >= 0) { ::close(fb_fd_); fb_fd_ = -1; }
#endif
}

void E1DisplayHal::ApplyBacklight(int level) {
    const int clamped = std::clamp(level, 0, 255);
    current_brightness_ = clamped;
    if (!config_.backlight_brightness_path.empty()) {
        WriteSysfsInt(config_.backlight_brightness_path.c_str(), clamped);
    }
}

void E1DisplayHal::SetScreenOn(bool on) {
    if (screen_on_ == on && (!on || !screen_dimmed_)) {
        return;
    }
    screen_on_ = on;
    if (on) {
        screen_dimmed_ = false;
        ApplyBacklight(config_.active_brightness);
        if (fb_fd_ >= 0) {
            ReclaimFbdev();
        }
        if (initialized_) {
            lv_obj_invalidate(lv_screen_active());
        }
    } else {
        screen_dimmed_ = false;
        for (int& id : mt_id_) {
            id = -1;
        }
        was_pressed_ = false;
        touch_is_down_ = false;
        ApplyBacklight(0);
    }
}

void E1DisplayHal::SetScreenDimmed(bool dimmed) {
    if (!screen_on_) {
        return;
    }
    if (screen_dimmed_ == dimmed) {
        return;
    }
    screen_dimmed_ = dimmed;
    ApplyBacklight(dimmed ? config_.dim_brightness : config_.active_brightness);
}

bool E1DisplayHal::PollHardwareEvents() {
    bool any = false;
#ifdef __linux__
    input_event ev{};
    int fds[2] = {adc_keys_fd_, pwr_key_fd_};
    for (int fd : fds) {
        if (fd < 0) continue;
        while (::read(fd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev))) {
            if (ev.type == EV_KEY && (ev.value == 0 || ev.value == 1)) {
                HardwareKey hk{};
                if (MapEvdevKeyCode(ev.code, hk)) {
                    any = true;
                    if (key_cb_) {
                        key_cb_(hk, ev.value == 1);
                    }
                }
            }
        }
    }
#endif
    return any;
}

void E1DisplayHal::DrainWakePipe() {
#ifdef __linux__
    if (wake_pipe_[0] < 0) return;
    char buf[64];
    while (::read(wake_pipe_[0], buf, sizeof(buf)) > 0) {
    }
#endif
}

void E1DisplayHal::Wakeup() {
#ifdef __linux__
    if (wake_pipe_[1] >= 0) {
        const char b = 1;
        (void)::write(wake_pipe_[1], &b, 1);
    }
#endif
}

bool E1DisplayHal::WaitForEvents(int timeout_ms) {
#ifdef __linux__
    pollfd pfds[4]{};
    nfds_t nfds = 0;
    auto add_fd = [&](int fd) {
        if (fd >= 0 && nfds < 4) {
            pfds[nfds].fd = fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            ++nfds;
        }
    };
    add_fd(wake_pipe_[0]);
    add_fd(touch_fd_);
    add_fd(adc_keys_fd_);
    add_fd(pwr_key_fd_);

    if (nfds == 0) {
        return false;
    }
    int rc = ::poll(pfds, nfds, timeout_ms);
    if (rc > 0) {
        DrainWakePipe();
        return true;
    }
    return false;
#else
    (void)timeout_ms;
    return false;
#endif
}

int E1DisplayHal::ReadBatteryPercent() {
    return ReadSysfsInt("/sys/class/power_supply/battery/capacity");
}

bool E1DisplayHal::ReadBatteryCharging() {
#ifdef __linux__
    FILE* f = std::fopen("/sys/class/power_supply/battery/status", "r");
    if (!f) return false;
    char buf[64] = {};
    if (!std::fgets(buf, sizeof(buf), f)) buf[0] = '\0';
    std::fclose(f);
    return std::strstr(buf, "Charging") != nullptr || std::strstr(buf, "Full") != nullptr;
#else
    return false;
#endif
}

void E1DisplayHal::SetStatusLed(bool recording, bool alert) {
#ifdef __linux__
    if (alert) {
        WriteSysfsInt("/proc/awled_color", 1);  // Red alert
        WriteSysfsInt("/proc/awled_pwm", 180);
        WriteSysfsInt("/proc/awled_enable", 1);
        WriteSysfsInt("/proc/leds_gpio", 1);
    } else if (recording) {
        WriteSysfsInt("/proc/awled_color", 1);  // Subtle dim red during recording
        WriteSysfsInt("/proc/awled_pwm", 48);
        WriteSysfsInt("/proc/awled_enable", 1);
        WriteSysfsInt("/proc/leds_gpio", 1);
    } else {
        WriteSysfsInt("/proc/awled_pwm", 0);
        WriteSysfsInt("/proc/awled_enable", 0);
        WriteSysfsInt("/proc/leds_gpio", 0);
    }
#else
    (void)recording;
    (void)alert;
#endif
}

void E1DisplayHal::InjectTouch(int16_t x, int16_t y, bool pressed) {
    injected_touch_active_ = true;
    injected_x_ = std::clamp<int16_t>(x, 0, kScreenWidth - 1);
    injected_y_ = std::clamp<int16_t>(y, 0, kScreenHeight - 1);
    injected_pressed_ = pressed;
    touch_is_down_ = pressed;
    if (pressed) {
        if (!screen_on_ || screen_dimmed_) {
            SetScreenOn(true);
        }
        if (activity_cb_) {
            activity_cb_();
        }
    }
    Wakeup();
}

void E1DisplayHal::InjectKey(HardwareKey key, bool pressed) {
    if (key_cb_) {
        key_cb_(key, pressed);
    }
    Wakeup();
}

void E1DisplayHal::InjectSwipe(int dx, int dy) {
    if (!screen_on_ || screen_dimmed_) {
        SetScreenOn(true);
    }
    if (activity_cb_) {
        activity_cb_();
    }
    if (swipe_cb_) {
        swipe_cb_(dx, dy);
    }
    Wakeup();
}

void E1DisplayHal::AdvanceTick(uint32_t ms) {
    g_tick_offset_ms.fetch_add(ms, std::memory_order_relaxed);
}

bool E1DisplayHal::DumpPpm(const std::string& path) const {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs.is_open()) {
        return false;
    }
    ofs << "P6\n" << kScreenWidth << " " << kScreenHeight << "\n255\n";
    for (uint32_t px : shadow_fb_) {
        const char rgb[3] = {
            static_cast<char>((px >> 16) & 0xFF),
            static_cast<char>((px >> 8) & 0xFF),
            static_cast<char>(px & 0xFF)
        };
        ofs.write(rgb, 3);
    }
    return ofs.good();
}

uint32_t E1DisplayHal::TickCallback() {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - g_boot_time);
    return static_cast<uint32_t>(elapsed.count()) +
           g_tick_offset_ms.load(std::memory_order_relaxed);
}

void E1DisplayHal::FlushCallback(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map) {
    auto* self = static_cast<E1DisplayHal*>(lv_display_get_user_data(disp));
    if (!self) {
        lv_display_flush_ready(disp);
        return;
    }

    const int32_t x1 = std::max<int32_t>(0, area->x1);
    const int32_t y1 = std::max<int32_t>(0, area->y1);
    const int32_t x2 = std::min<int32_t>(kScreenWidth - 1, area->x2);
    const int32_t y2 = std::min<int32_t>(kScreenHeight - 1, area->y2);
    const int32_t area_w = lv_area_get_width(area);

    if (x2 >= x1 && y2 >= y1 && area_w > 0) {
        self->flush_count_.fetch_add(1, std::memory_order_relaxed);
        const int32_t copy_w = x2 - x1 + 1;
        const auto* src32 = reinterpret_cast<const uint32_t*>(px_map);
        for (int32_t y = y1; y <= y2; ++y) {
            const int32_t src_row = y - area->y1;
            const int32_t src_col = x1 - area->x1;
            std::memcpy(&self->shadow_fb_[static_cast<size_t>(y) * kScreenWidth + x1],
                        src32 + static_cast<size_t>(src_row) * area_w + src_col,
                        static_cast<size_t>(copy_w) * 4);
        }

#ifdef __linux__
        if (self->fb_fd_ >= 0 && self->screen_on_) {
            const int32_t h = y2 - y1 + 1;
            if (self->fb_line_length_ == kScreenWidth * 4) {
                const off_t off = static_cast<off_t>(y1) * self->fb_line_length_;
                const size_t len = static_cast<size_t>(h) * self->fb_line_length_;
                if (::pwrite(self->fb_fd_,
                             &self->shadow_fb_[static_cast<size_t>(y1) * kScreenWidth],
                             len, off) < 0) {
                    for (int32_t y = y1; y <= y2; ++y) {
                        ::pwrite(self->fb_fd_,
                                 &self->shadow_fb_[static_cast<size_t>(y) * kScreenWidth],
                                 kScreenWidth * 4,
                                 static_cast<off_t>(y) * self->fb_line_length_);
                    }
                }
            } else {
                for (int32_t y = y1; y <= y2; ++y) {
                    ::pwrite(self->fb_fd_,
                             &self->shadow_fb_[static_cast<size_t>(y) * kScreenWidth],
                             kScreenWidth * 4,
                             static_cast<off_t>(y) * self->fb_line_length_);
                }
            }
        }
#endif
    }

    lv_display_flush_ready(disp);
}

void E1DisplayHal::TouchReadCallback(lv_indev_t* indev, lv_indev_data_t* data) {
    auto* self = static_cast<E1DisplayHal*>(lv_indev_get_user_data(indev));
    if (!self) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    if (self->injected_touch_active_) {
        data->point.x = self->injected_x_;
        data->point.y = self->injected_y_;
        data->state = self->injected_pressed_ ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        if (!self->injected_pressed_) {
            self->injected_touch_active_ = false;
        }
        return;
    }

#ifdef __linux__
    input_event ev{};
    while (self->touch_fd_ >= 0 &&
           ::read(self->touch_fd_, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev))) {
        if (ev.type == EV_ABS) {
            switch (ev.code) {
                case ABS_MT_SLOT:
                    self->mt_slot_ = std::clamp(ev.value, 0, 9);
                    break;
                case ABS_MT_TRACKING_ID:
                    self->mt_id_[self->mt_slot_] = ev.value;
                    if (ev.value >= 0) {
                        self->mt_cur_slot_ = self->mt_slot_;
                    }
                    break;
                case ABS_MT_POSITION_X:
                    self->mt_x_[self->mt_slot_] = static_cast<int16_t>(
                        std::clamp(ev.value, 0, kScreenWidth - 1));
                    break;
                case ABS_MT_POSITION_Y:
                    self->mt_y_[self->mt_slot_] = static_cast<int16_t>(
                        std::clamp(ev.value, 0, kScreenHeight - 1));
                    break;
                default:
                    break;
            }
        }
    }

    bool any_down = false;
    for (int id : self->mt_id_) {
        if (id >= 0) {
            any_down = true;
            break;
        }
    }
    self->touch_is_down_ = any_down;

    // Instant wake on touch when screen is off or dimmed, swallowing the waking tap
    if (!self->screen_on_) {
        if (any_down) {
            self->swallow_touch_until_release_ = true;
            self->SetScreenOn(true);
            if (self->activity_cb_) {
                self->activity_cb_();
            }
        }
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    if (self->swallow_touch_until_release_) {
        if (!any_down) {
            self->swallow_touch_until_release_ = false;
        }
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    if (any_down) {
        if (self->screen_dimmed_) {
            self->SetScreenDimmed(false);
        }
        if (self->activity_cb_) {
            self->activity_cb_();
        }
    }

    const int16_t cx = self->mt_x_[self->mt_cur_slot_];
    const int16_t cy = self->mt_y_[self->mt_cur_slot_];

    if (any_down && !self->was_pressed_) {
        self->down_x_ = cx;
        self->down_y_ = cy;
        self->max_disp_ = 0;
        self->last_touch_drag_ = false;
    }
    if (any_down) {
        const int16_t dx = static_cast<int16_t>(std::abs(cx - self->down_x_));
        const int16_t dy = static_cast<int16_t>(std::abs(cy - self->down_y_));
        self->max_disp_ = std::max(self->max_disp_, std::max(dx, dy));
    }
    if (!any_down && self->was_pressed_) {
        self->last_touch_drag_ = (self->max_disp_ > 10);
        const int dx = cx - self->down_x_;
        const int dy = cy - self->down_y_;
        if (std::abs(dx) >= 22 && std::abs(dx) >= std::abs(dy) && self->swipe_cb_) {
            self->swipe_cb_(dx, dy);
        }
    }

    self->was_pressed_ = any_down;
    data->point.x = cx;
    data->point.y = cy;
    data->state = any_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
#else
    data->state = LV_INDEV_STATE_RELEASED;
#endif
}

}  // namespace sogou_e1
