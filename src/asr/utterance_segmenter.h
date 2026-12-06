#pragma once

#include "vad_gate.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sogou_e1 {

struct UtteranceSegmenterConfig {
    int sample_rate = 16000;
    uint64_t preroll_ms = 350;
    uint64_t min_speech_ms = 350;
    uint64_t end_silence_ms = 450;
    uint64_t max_utterance_ms = 5000;
    uint64_t valley_search_start_ms = 4000;

    // Silence folding compression: collapse internal low-energy pauses > 120 ms
    // down to 70 ms before feeding SenseVoice to shrink sequence length T (~25-35%).
    bool enable_silence_folding = true;
    uint64_t fold_pause_trigger_ms = 120;
    uint64_t fold_pause_target_ms = 70;
};

struct UtteranceChunk {
    uint64_t start_ms = 0;
    uint64_t end_ms = 0;
    std::vector<float> samples_16k;
    bool ended_by_pause = false;
};

// Micro-utterance segmenter for SenseVoice.cpp:
// - Uses VadGate (-53.1 dBFS, 350 ms pre-roll)
// - Cuts on 450 ms silence or at the lowest-energy valley in [4000 ms, 5000 ms]
// - Discards noise bursts shorter than min_speech_ms (350 ms)
// - Folds internal low-energy pauses > 120 ms down to 70 ms
class UtteranceSegmenter {
public:
    explicit UtteranceSegmenter(UtteranceSegmenterConfig cfg = {});

    void Reset();

    // Feeds 16 kHz mono int16_t PCM and appends any completed micro-utterances to `out`.
    void Feed(const int16_t* samples, size_t count, std::vector<UtteranceChunk>& out);

    // Flushes any buffered speech at end-of-recording.
    void Flush(std::vector<UtteranceChunk>& out);

    bool IsInUtterance() const { return in_utterance_; }

    // Exposed helper for deterministic unit testing of silence folding.
    static std::vector<float> FoldInternalSilences(const std::vector<float>& samples,
                                                   const std::vector<bool>& frame_is_speech,
                                                   size_t frame_samples,
                                                   uint64_t trigger_ms,
                                                   uint64_t target_ms,
                                                   int sample_rate);

private:
    struct Frame {
        std::vector<float> pcm;
        float rms = 0.0f;
        bool is_speech = false;
    };

    void ProcessFrame(const int16_t* frame_samples,
                      size_t count,
                      std::vector<UtteranceChunk>& out);
    void EmitRange(size_t end_frame_idx, bool ended_by_pause, std::vector<UtteranceChunk>& out);

    UtteranceSegmenterConfig cfg_;
    VadGate vad_;
    size_t frame_samples_ = 320;  // 20 ms at 16 kHz

    std::vector<int16_t> pending_pcm_;
    std::vector<Frame> preroll_frames_;
    std::vector<Frame> active_frames_;

    bool in_utterance_ = false;
    uint64_t stream_ms_ = 0;
    uint64_t utt_start_ms_ = 0;
    uint64_t active_speech_ms_ = 0;
    uint64_t trailing_silence_ms_ = 0;
    std::vector<float> vad_scratch_;
};

}  // namespace sogou_e1
