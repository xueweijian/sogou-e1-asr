#include "vad_gate.h"

#include <algorithm>
#include <cmath>

namespace sogou_e1 {

VadGate::VadGate(int sample_rate, bool enabled, uint64_t hangover_ms, uint64_t preroll_ms)
    : sample_rate_(sample_rate),
      enabled_(enabled),
      hangover_ms_(hangover_ms),
      preroll_capacity_(static_cast<size_t>((sample_rate * preroll_ms) / 1000)) {
    if (preroll_capacity_ > 0) {
        preroll_buf_.resize(preroll_capacity_, 0.0f);
    }
    Reset();
}

void VadGate::Reset() {
    std::fill(preroll_buf_.begin(), preroll_buf_.end(), 0.0f);
    preroll_write_ = 0;
    preroll_count_ = 0;
    noise_floor_rms_ = 0.0012f;
    in_speech_ = false;
    hangover_remaining_ms_ = 0;
    silence_ms_ = 0;
}

VadFrameResult VadGate::ProcessChunk(const int16_t* samples,
                                     size_t count,
                                     std::vector<float>& out_samples_to_feed) {
    out_samples_to_feed.clear();
    VadFrameResult res{};
    if (!samples || count == 0) {
        res.should_feed_asr = false;
        res.silence_ms = silence_ms_;
        return res;
    }

    const uint64_t chunk_ms =
        std::max<uint64_t>(1, (static_cast<uint64_t>(count) * 1000ULL) / sample_rate_);

    double sum_sq = 0.0;
    size_t zcr_count = 0;
    int16_t prev = samples[0];
    for (size_t i = 0; i < count; ++i) {
        const float f = static_cast<float>(samples[i]) / 32768.0f;
        sum_sq += static_cast<double>(f) * static_cast<double>(f);
        if (i > 0 && ((samples[i] >= 0 && prev < 0) || (samples[i] < 0 && prev >= 0))) {
            ++zcr_count;
        }
        prev = samples[i];
    }

    const float rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(count)));
    const float zcr = static_cast<float>(zcr_count) / static_cast<float>(count);
    res.rms = rms;

    // -53.1 dBFS floor (0.0022) + adaptive 2.4x noise floor so soft 20cm-1.5m speech
    // (-41..-53 dBFS) is reliably captured above -75..-80 dBFS room floor.
    const float speech_thresh = std::max(0.0022f, noise_floor_rms_ * 2.4f);
    const bool speech_detected = (rms >= speech_thresh) && (zcr < 0.48f);
    res.is_speech = speech_detected;

    // Only adapt noise_floor_rms_ when !in_speech_ (fast downward 0.15, slow upward 0.02)
    // so active speech never drags the noise floor upward.
    if (!in_speech_ && !speech_detected) {
        const float alpha_nf = (rms < noise_floor_rms_) ? 0.15f : 0.02f;
        noise_floor_rms_ = (1.0f - alpha_nf) * noise_floor_rms_ + alpha_nf * rms;
        noise_floor_rms_ = std::clamp(noise_floor_rms_, 0.0003f, 0.015f);
    }

    if (speech_detected) {
        silence_ms_ = 0;
        hangover_remaining_ms_ = hangover_ms_;

        if (!in_speech_ && enabled_ && preroll_count_ > 0) {
            // Prepend pre-roll samples so word onset is preserved.
            out_samples_to_feed.reserve(preroll_count_ + count);
            const size_t start =
                (preroll_write_ + preroll_capacity_ - preroll_count_) % preroll_capacity_;
            for (size_t i = 0; i < preroll_count_; ++i) {
                out_samples_to_feed.push_back(preroll_buf_[(start + i) % preroll_capacity_]);
            }
            preroll_count_ = 0;
        }
        in_speech_ = true;
    } else {
        silence_ms_ += chunk_ms;
        if (hangover_remaining_ms_ > chunk_ms) {
            hangover_remaining_ms_ -= chunk_ms;
        } else {
            hangover_remaining_ms_ = 0;
            in_speech_ = false;
        }
    }

    res.silence_ms = silence_ms_;
    res.should_feed_asr = !enabled_ || in_speech_ || (hangover_remaining_ms_ > 0);

    if (res.should_feed_asr) {
        out_samples_to_feed.reserve(out_samples_to_feed.size() + count);
        for (size_t i = 0; i < count; ++i) {
            out_samples_to_feed.push_back(static_cast<float>(samples[i]) / 32768.0f);
        }
    } else if (preroll_capacity_ > 0) {
        // Store quiet samples in pre-roll ring buffer.
        for (size_t i = 0; i < count; ++i) {
            preroll_buf_[preroll_write_] = static_cast<float>(samples[i]) / 32768.0f;
            preroll_write_ = (preroll_write_ + 1) % preroll_capacity_;
            if (preroll_count_ < preroll_capacity_) {
                ++preroll_count_;
            }
        }
    }

    return res;
}

}  // namespace sogou_e1
