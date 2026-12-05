#pragma once

#include "../core/app_state.h"
#include "../core/ring_buffer.h"
#include "../core/ui_bridge.h"
#include "asr_backend.h"
#include "transcript_writer.h"
#include "vad_gate.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace sogou_e1 {

// Thread 2: Pre-warmed resident streaming ASR engine with 30s RingBuffer elastic catch-up,
// lightweight VAD gating, pause-based punctuation/line breaks, and real-time .txt/.srt output.
// Idle CPU = 0% when not recording; <50ms wakeup on REC press.
class AsrEngine {
public:
    AsrEngine(AudioRingBuffer<int16_t>& asr_ring, UiBridge& ui_bridge);
    ~AsrEngine();

    AsrEngine(const AsrEngine&) = delete;
    AsrEngine& operator=(const AsrEngine&) = delete;

    // Loads model once at boot and spawns sleeping worker thread.
    bool Prewarm(const AppConfig& config,
                 std::unique_ptr<IAsrBackend> custom_backend = nullptr);

    void Shutdown();

    // Wakes resident ASR thread (<50ms) for a new recording note.
    bool StartSession(const std::string& txt_path, const std::string& srt_path);

    // Signals end-of-recording, drains remaining buffered audio up to `drain_timeout_ms`,
    // closes .txt/.srt, and returns worker to 0% CPU Ready state.
    void StopSession(uint32_t drain_timeout_ms = 5000);

    // Inserts a [★ mm:ss] timestamp bookmark into .txt, .srt, and UI transcript.
    std::string AddBookmark(uint64_t offset_ms);

    // Called by ThermalGovernor (>76C throttle, >85C pause ASR while WAV keeps recording).
    void SetThermalThrottle(bool throttled, bool pause_asr);

    AsrState State() const { return asr_state_.load(std::memory_order_acquire); }
    float LastRtf() const { return last_rtf_.load(std::memory_order_relaxed); }
    float BacklogSeconds() const {
        return static_cast<float>(asr_ring_.AvailableRead()) / 16000.0f;
    }
    bool IsPrewarmed() const { return prewarmed_.load(std::memory_order_acquire); }
    std::string ActiveModelName() const;

private:
    void WorkerLoop();
    void ProcessAudioSession();
    void CommitUtterance(const std::string& raw_text,
                         uint64_t start_ms,
                         uint64_t end_ms,
                         uint64_t pause_ms,
                         bool final_line);
    void PublishAsrState(AsrState state);

    AudioRingBuffer<int16_t>& asr_ring_;
    UiBridge& ui_bridge_;
    AppConfig config_;

    std::unique_ptr<IAsrBackend> backend_;
    VadGate vad_;
    TranscriptWriter writer_;
    mutable std::mutex writer_mutex_;

    std::thread worker_thread_;
    std::mutex state_mutex_;
    std::condition_variable worker_cv_;
    std::condition_variable session_done_cv_;

    std::atomic<bool> prewarmed_{false};
    std::atomic<bool> stop_worker_{false};
    std::atomic<bool> session_active_{false};
    std::atomic<bool> drain_requested_{false};
    std::atomic<bool> thermal_throttled_{false};
    std::atomic<bool> thermal_paused_{false};
    std::atomic<AsrState> asr_state_{AsrState::Uninitialized};
    std::atomic<float> last_rtf_{0.0f};

    std::string pending_txt_path_;
    std::string pending_srt_path_;
    std::string last_partial_;
    uint64_t utterance_start_ms_ = 0;
    uint64_t processed_samples_ = 0;
    bool mid_pause_punctuated_ = false;
};

}  // namespace sogou_e1
