#pragma once

#include "app_state.h"
#include "note_store.h"
#include "ui_bridge.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace sogou_e1 {

// Monitors RK3308 thermal_zone0, RK816 battery, CPU freq/cores, storage, and RTC status.
// Enforces >76 C auto-throttle (limits ASR pacing & optional cpufreq cap) and >85 C
// critical ASR pause while keeping WAV recording uninterrupted.
class ThermalGovernor {
public:
    using ThrottleCallback = std::function<void(bool throttled, bool pause_asr)>;

    ThermalGovernor(UiBridge& ui_bridge,
                    NoteStore& note_store,
                    AppConfig config,
                    std::string sysfs_prefix = "");
    ~ThermalGovernor();

    ThermalGovernor(const ThermalGovernor&) = delete;
    ThermalGovernor& operator=(const ThermalGovernor&) = delete;

    void Start(ThrottleCallback cb = nullptr, uint32_t poll_interval_ms = 2000);
    void Stop();

    // Evaluates one telemetry sample (exposed for deterministic unit testing).
    ThermalState EvaluateOnce();

    float LastTempC() const { return last_temp_c_.load(std::memory_order_relaxed); }
    ThermalState CurrentState() const { return thermal_state_.load(std::memory_order_acquire); }

private:
    void MonitorLoop(uint32_t poll_interval_ms);
    float ReadCpuTempC() const;
    void ReadBattery(int& out_percent, bool& out_charging) const;
    int ReadCpuFreqMhz() const;
    int ReadOnlineCores() const;
    void ApplyCpuGovernorLimits(bool limit);

    UiBridge& ui_bridge_;
    NoteStore& note_store_;
    AppConfig config_;
    std::string sysfs_prefix_;
    ThrottleCallback throttle_cb_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<float> last_temp_c_{0.0f};
    std::atomic<ThermalState> thermal_state_{ThermalState::Normal};
    bool cpu_limited_ = false;

    std::mutex cv_mutex_;
    std::condition_variable cv_;
    std::thread monitor_thread_;
};

}  // namespace sogou_e1
