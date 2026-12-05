#include "thermal_governor.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>

namespace sogou_e1 {

namespace {
bool ReadFirstLine(const std::string& path, std::string& out) {
    std::ifstream ifs(path);
    if (!ifs) {
        return false;
    }
    std::getline(ifs, out);
    while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' ')) {
        out.pop_back();
    }
    return !out.empty();
}

bool WriteTextFile(const std::string& path, const std::string& value) {
    std::ofstream ofs(path);
    if (!ofs) {
        return false;
    }
    ofs << value << "\n";
    return ofs.good();
}
}  // namespace

ThermalGovernor::ThermalGovernor(UiBridge& ui_bridge,
                                 NoteStore& note_store,
                                 AppConfig config,
                                 std::string sysfs_prefix)
    : ui_bridge_(ui_bridge),
      note_store_(note_store),
      config_(std::move(config)),
      sysfs_prefix_(std::move(sysfs_prefix)) {}

ThermalGovernor::~ThermalGovernor() {
    Stop();
}

void ThermalGovernor::Start(ThrottleCallback cb, uint32_t poll_interval_ms) {
    Stop();
    throttle_cb_ = std::move(cb);
    stop_requested_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    EvaluateOnce();
    monitor_thread_ = std::thread(&ThermalGovernor::MonitorLoop, this, poll_interval_ms);
}

void ThermalGovernor::Stop() {
    stop_requested_.store(true, std::memory_order_release);
    cv_.notify_all();
    if (monitor_thread_.joinable()) {
        monitor_thread_.join();
    }
    if (cpu_limited_) {
        ApplyCpuGovernorLimits(false);
    }
    running_.store(false, std::memory_order_release);
}

float ThermalGovernor::ReadCpuTempC() const {
    std::string line;
    if (ReadFirstLine(sysfs_prefix_ + "/sys/class/thermal/thermal_zone0/temp", line)) {
        try {
            const float raw = std::stof(line);
            return raw > 200.0f ? (raw / 1000.0f) : raw;
        } catch (...) {
        }
    }
    return 42.0f;  // Host fallback nominal temperature
}

void ThermalGovernor::ReadBattery(int& out_percent, bool& out_charging) const {
    out_percent = -1;
    out_charging = false;

    static const char* kBatteryDirs[] = {
        "/sys/class/power_supply/battery",
        "/sys/class/power_supply/rk816-battery",
        "/sys/class/power_supply/cw2015-battery",
        "/sys/class/power_supply/BAT0"
    };

    std::string line;
    for (const char* dir : kBatteryDirs) {
        if (ReadFirstLine(sysfs_prefix_ + dir + "/capacity", line)) {
            try {
                out_percent = std::clamp(std::stoi(line), 0, 100);
            } catch (...) {
            }
            if (ReadFirstLine(sysfs_prefix_ + dir + "/status", line)) {
                out_charging = (line == "Charging" || line == "Full");
            }
            return;
        }
    }
}

int ThermalGovernor::ReadCpuFreqMhz() const {
    std::string line;
    if (ReadFirstLine(sysfs_prefix_ + "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", line)) {
        try {
            return std::stoi(line) / 1000;
        } catch (...) {
        }
    }
    return 1200;
}

int ThermalGovernor::ReadOnlineCores() const {
    std::string line;
    if (ReadFirstLine(sysfs_prefix_ + "/sys/devices/system/cpu/online", line)) {
        // Parse formats like "0-3" or "0-1" or "0,1"
        if (line == "0-3") return 4;
        if (line == "0-2") return 3;
        if (line == "0-1") return 2;
        if (line == "0") return 1;
    }
    return 4;
}

void ThermalGovernor::ApplyCpuGovernorLimits(bool limit) {
    if (!sysfs_prefix_.empty()) {
        // Unit test mode: do not touch real host sysfs.
        cpu_limited_ = limit;
        return;
    }
#ifndef _WIN32
    if (limit && !cpu_limited_) {
        (void)WriteTextFile("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq", "1008000");
        (void)WriteTextFile("/sys/devices/system/cpu/cpu3/online", "0");
        cpu_limited_ = true;
    } else if (!limit && cpu_limited_) {
        (void)WriteTextFile("/sys/devices/system/cpu/cpu3/online", "1");
        (void)WriteTextFile("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq", "1296000");
        cpu_limited_ = false;
    }
#else
    cpu_limited_ = limit;
#endif
}

ThermalState ThermalGovernor::EvaluateOnce() {
    const float temp_c = ReadCpuTempC();
    last_temp_c_.store(temp_c, std::memory_order_relaxed);

    const ThermalState prev = thermal_state_.load(std::memory_order_relaxed);
    ThermalState next = ThermalState::Normal;

    // Hysteresis prevents rapid flapping around thresholds.
    if (temp_c >= config_.thermal_critical_c ||
        (prev == ThermalState::Critical && temp_c >= (config_.thermal_critical_c - 6.0f))) {
        next = ThermalState::Critical;
    } else if (temp_c >= config_.thermal_throttle_c ||
               (prev == ThermalState::Throttled && temp_c >= (config_.thermal_throttle_c - 5.0f))) {
        next = ThermalState::Throttled;
    } else if (temp_c >= 68.0f) {
        next = ThermalState::Warm;
    }

    thermal_state_.store(next, std::memory_order_release);

    const bool throttled = (next == ThermalState::Throttled || next == ThermalState::Critical);
    const bool pause_asr = (next == ThermalState::Critical);

    ApplyCpuGovernorLimits(throttled);
    if (throttle_cb_) {
        throttle_cb_(throttled, pause_asr);
    }

    int batt_pct = -1;
    bool batt_chg = false;
    ReadBattery(batt_pct, batt_chg);

    ui_bridge_.UpdateThermalAndPower(batt_pct,
                                     batt_chg,
                                     temp_c,
                                     next,
                                     ReadCpuFreqMhz(),
                                     ReadOnlineCores(),
                                     throttled,
                                     note_store_.GetFreeStorageMb(),
                                     NoteStore::IsRtcValid());
    return next;
}

void ThermalGovernor::MonitorLoop(uint32_t poll_interval_ms) {
    while (!stop_requested_.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> lock(cv_mutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(poll_interval_ms), [&]() {
            return stop_requested_.load(std::memory_order_acquire);
        });
        if (stop_requested_.load(std::memory_order_acquire)) {
            break;
        }
        EvaluateOnce();
    }
}

}  // namespace sogou_e1
