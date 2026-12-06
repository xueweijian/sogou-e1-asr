#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sogou_e1 {

struct VadFrameResult {
    bool is_speech = false;          // Instantaneous speech activity
    bool should_feed_asr = true;     // Active speech + hangover (or true if VAD disabled)
    uint64_t silence_ms = 0;         // Continuous non-speech duration in ms
    float rms = 0.0f;
};

// Lightweight energy + zero-crossing VAD gate with pre-roll buffer and hangover.
// Cuts Cortex-A35 ASR CPU load by 60-80% during silent stretches while preserving
// word onsets and driving pause-based punctuation/line-break formatting.
class VadGate {
public:
    explicit VadGate(int sample_rate = 16000,
                     bool enabled = true,
                     uint64_t hangover_ms = 500,
                     uint64_t preroll_ms = 350);

    void Reset();
    void SetEnabled(bool enabled) { enabled_ = enabled; }
    bool IsEnabled() const { return enabled_; }

    // Processes a chunk of 16 kHz mono int16_t PCM and returns VAD status.
    // If transitioning from silence -> speech, prepends buffered pre-roll samples
    // into `out_samples_to_feed` (normalized float [-1, 1]).
    VadFrameResult ProcessChunk(const int16_t* samples,
                                size_t count,
                                std::vector<float>& out_samples_to_feed);

private:
    int sample_rate_ = 16000;
    bool enabled_ = true;
    uint64_t hangover_ms_ = 360;
    size_t preroll_capacity_ = 1920;

    std::vector<float> preroll_buf_;
    size_t preroll_write_ = 0;
    size_t preroll_count_ = 0;

    float noise_floor_rms_ = 0.0012f;
    bool in_speech_ = false;
    uint64_t hangover_remaining_ms_ = 0;
    uint64_t silence_ms_ = 0;
};

}  // namespace sogou_e1
