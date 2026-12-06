#include "audio_dsp.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace sogou_e1 {

namespace {
constexpr double kPi = 3.14159265358979323846;

inline int16_t ClampS16(int64_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return static_cast<int16_t>(v);
}
}  // namespace

AudioDsp::AudioDsp() {
    // Design 31-tap Blackman-windowed sinc low-pass FIR for 48kHz -> 16kHz decimation.
    // Cutoff fc = 6800 Hz (0.14167 * fs) preserves voice band while attenuating >8kHz aliases.
    constexpr double fc = 6800.0 / static_cast<double>(kInputSampleRate);
    constexpr int M = static_cast<int>(kFirTaps) - 1;
    std::array<double, kFirTaps> h{};
    double sum = 0.0;
    for (int n = 0; n < static_cast<int>(kFirTaps); ++n) {
        const double w = 0.42 - 0.5 * std::cos(2.0 * kPi * n / M) +
                         0.08 * std::cos(4.0 * kPi * n / M);
        const double x = static_cast<double>(n) - static_cast<double>(M) * 0.5;
        const double sinc = (n == M / 2)
                                ? (2.0 * fc)
                                : (std::sin(2.0 * kPi * fc * x) / (kPi * x));
        h[n] = sinc * w;
        sum += h[n];
    }

    int32_t qsum = 0;
    for (size_t n = 0; n < kFirTaps; ++n) {
        fir_q15_[n] = static_cast<int32_t>(std::llround((h[n] / sum) * 32768.0));
        qsum += fir_q15_[n];
    }
    fir_q15_[kFirTaps / 2] += (32768 - qsum);

    // 2nd-order Butterworth High-Pass Filter at 120 Hz, fs = 16000 Hz.
    const double w0 = 2.0 * kPi * 120.0 / static_cast<double>(kOutputSampleRate);
    const double cos_w0 = std::cos(w0);
    const double sin_w0 = std::sin(w0);
    const double alpha = sin_w0 / std::sqrt(2.0);  // Q = 1 / sqrt(2)
    const double a0 = 1.0 + alpha;

    hpf_b0_ = ((1.0 + cos_w0) * 0.5) / a0;
    hpf_b1_ = -(1.0 + cos_w0) / a0;
    hpf_b2_ = hpf_b0_;
    hpf_a1_ = (-2.0 * cos_w0) / a0;
    hpf_a2_ = (1.0 - alpha) / a0;

    Reset();
}

void AudioDsp::Reset() {
    delay_line_.fill(0);
    delay_pos_ = 0;
    decim_phase_ = 0;
    hpf_z1_ = 0.0;
    hpf_z2_ = 0.0;
    agc_gain_ = 1.0f;
    agc_env_rms_ = 0.0f;
}

int32_t AudioDsp::ProcessHpfSample(int32_t x) {
    // Direct Form II Transposed in full double precision to avoid limit-cycles,
    // preserving headroom (>16-bit before limiter) for near-field peaks.
    const double xd = static_cast<double>(x);
    const double yd = hpf_b0_ * xd + hpf_z1_;
    hpf_z1_ = hpf_b1_ * xd - hpf_a1_ * yd + hpf_z2_;
    hpf_z2_ = hpf_b2_ * xd - hpf_a2_ * yd;
    return static_cast<int32_t>(std::llround(yd));
}

float AudioDsp::SoftKneeLimit(float x) {
    // Transparent linear pass-through below -2.5 dBFS (0.75); smooth soft-knee
    // saturation above 0.75 to prevent near-field -0.10 dBFS hard clipping.
    constexpr float kKneeStart = 0.75f;
    constexpr float kCeilingHeadroom = 0.20f;
    const float abs_x = std::fabs(x);
    if (abs_x <= kKneeStart) {
        return x;
    }
    const float excess = abs_x - kKneeStart;
    const float limited = kKneeStart + kCeilingHeadroom * std::tanh(excess / kCeilingHeadroom);
    return (x >= 0.0f) ? limited : -limited;
}

int16_t AudioDsp::ApplyAgcAndLimiter(int32_t x) {
    const float fx = static_cast<float>(x) / 32768.0f;
    float out = fx;

    if (agc_enabled_) {
        const float abs_x = std::fabs(fx);

        // Fast attack / slow release RMS-like envelope follower.
        constexpr float kAttack = 0.01f;    // ~6 ms at 16 kHz
        constexpr float kRelease = 0.0002f; // ~310 ms at 16 kHz
        const float alpha = (abs_x > agc_env_rms_) ? kAttack : kRelease;
        agc_env_rms_ = (1.0f - alpha) * agc_env_rms_ + alpha * abs_x;

        // Noise floor gate: -67 dBFS (~0.00045) since 120Hz HPF room floor is -75..-80 dBFS.
        constexpr float kNoiseFloor = 0.00045f;
        constexpr float kTargetLevel = 0.35f;  // ~ -9 dBFS RMS / -3 dBFS peaks (matches agc.conf)
        constexpr float kMaxGain = 24.0f;      // +27.6 dB max boost for 20cm-1.5m speech
        constexpr float kMinGain = 0.25f;      // -12 dB attenuation

        float desired_gain = 1.0f;
        if (agc_env_rms_ > kNoiseFloor) {
            desired_gain = std::clamp(kTargetLevel / agc_env_rms_, kMinGain, kMaxGain);
        }

        // Fast downward attack (0.02) and faster upward recovery (0.006) so soft speech
        // right after loud close speech recovers quickly.
        const float g_alpha = (desired_gain < agc_gain_) ? 0.02f : 0.006f;
        agc_gain_ = (1.0f - g_alpha) * agc_gain_ + g_alpha * desired_gain;
        out = fx * agc_gain_;
    }

    if (limiter_enabled_) {
        out = SoftKneeLimit(out);
    }

    return ClampS16(static_cast<int64_t>(std::llround(out * 32767.0f)));
}

void AudioDsp::Process48k8chTo16kMono(const int32_t* frames_8ch,
                                      size_t num_frames,
                                      std::vector<int16_t>& out_16k,
                                      AudioMetrics* out_metrics) {
    if (!frames_8ch || num_frames == 0) {
        return;
    }

    out_16k.reserve(out_16k.size() + (num_frames / kDecimationFactor) + 1);

    double sum_sq = 0.0;
    double peak = 0.0;
    size_t out_count = 0;

    for (size_t i = 0; i < num_frames; ++i) {
        const int32_t* frame = frames_8ch + i * kInputChannels;
        // Default: single front omnidirectional mic ch0 (360-deg pickup, zero comb filtering);
        // optional top directional ch6 or dual-mic ch6+ch7 mix.
        int64_t selected_s32 = static_cast<int64_t>(frame[0]);
        if (mic_mode_ == MicMode::TopCh6) {
            selected_s32 = static_cast<int64_t>(frame[6]);
        } else if (mic_mode_ == MicMode::DualTopCh6Ch7) {
            selected_s32 = (static_cast<int64_t>(frame[6]) + static_cast<int64_t>(frame[7])) >> 1;
        }
        const int32_t mono_s16 = static_cast<int32_t>((selected_s32 + 32768LL) >> 16);

        delay_line_[delay_pos_] = mono_s16;

        if (decim_phase_ == 0) {
            // Compute 31-tap Q15 FIR output once every 3 input samples.
            int64_t acc = 16384;  // +0.5 LSB rounding
            size_t idx = delay_pos_;
            for (size_t k = 0; k < kFirTaps; ++k) {
                acc += static_cast<int64_t>(delay_line_[idx]) * static_cast<int64_t>(fir_q15_[k]);
                idx = (idx == 0) ? (kFirTaps - 1) : (idx - 1);
            }
            const int32_t decimated = static_cast<int32_t>(acc >> 15);
            const int32_t filtered = hpf_enabled_ ? ProcessHpfSample(decimated) : decimated;
            const int16_t sample = ApplyAgcAndLimiter(filtered);

            out_16k.push_back(sample);
            const double norm = std::fabs(static_cast<double>(sample)) / 32768.0;
            sum_sq += norm * norm;
            if (norm > peak) {
                peak = norm;
            }
            ++out_count;
        }

        delay_pos_ = (delay_pos_ + 1) % kFirTaps;
        decim_phase_ = (decim_phase_ + 1) % kDecimationFactor;
    }

    if (out_metrics && out_count > 0) {
        const double rms = std::sqrt(sum_sq / static_cast<double>(out_count));
        const float rms_db = (rms > 1e-5) ? static_cast<float>(20.0 * std::log10(rms)) : -90.0f;
        const float peak_db = (peak > 1e-5) ? static_cast<float>(20.0 * std::log10(peak)) : -90.0f;
        out_metrics->rms_db = rms_db;
        out_metrics->peak_db = peak_db;
        // Map [-60 dB, -6 dB] -> [0.0, 1.0] for clean UI bar response.
        out_metrics->level_norm = std::clamp((rms_db + 60.0f) / 54.0f, 0.0f, 1.0f);
    }
}

}  // namespace sogou_e1
