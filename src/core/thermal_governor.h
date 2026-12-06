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

    // Notifies governor whether recording/ASR is active so it can uncap CPU to 1296 MHz
    // during active decoding (<76 C) and drop to 408 MHz power-save when idle or between
    // SenseVoice utterances to keep SoC under the 55 C passive trip point.
    void SetRecordingActive(bool active);
    void SetAsrDecodingBusy(bool busy);
    bool IsRecordingActive() const { return recording_active_.load(std::memory_order_acquire); }
    bool IsAsrDecodingBusy() const { return asr_decoding_busy_.load(std::memory_order_acquire); }
    int TargetMaxFreqKhz() const { return target_max_freq_khz_.load(std::memory_order_relaxed); }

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
    void ApplyCpuGovernorPolicy(ThermalState state, bool recording_active);

    UiBridge& ui_bridge_;
    NoteStore& note_store_;
    AppConfig config_;
    std::string sysfs_prefix_;
    ThrottleCallback throttle_cb_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> recording_active_{false};
    std::atomic<bool> asr_decoding_busy_{true};
    std::atomic<float> last_temp_c_{0.0f};
    std::atomic<int> target_max_freq_khz_{408000};
    std::atomic<ThermalState> thermal_state_{ThermalState::Normal};
    bool cpu_limited_ = false;
    int last_applied_freq_khz_ = 0;

    std::mutex cv_mutex_;
    std::condition_variable cv_;
    std::thread monitor_thread_;
};

}  // namespace sogou_e1
