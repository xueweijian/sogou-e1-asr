#pragma once

#include "app_state.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sogou_e1 {

// Fixed-point DSP pipeline for Sogou E1 8-mic PDM array:
//   Input: 48 kHz, 8 channels, S32_LE interleaved
//   1) Extract front omnidirectional mic ch0 (default, 360-deg pickup, zero comb filtering)
//      or optional top directional ch6 / ch6+ch7 mix
//   2) Fixed-point 3:1 FIR anti-aliasing decimation (31-tap Q15 Blackman-sinc, fc=6.8kHz) -> 16 kHz
//   3) 120 Hz 2nd-order Butterworth high-pass filter (double-precision biquad)
//   4) High-target fast-recovery AGC (-9 dBFS RMS / -3 dBFS peak target) + soft-knee limiter -> 16 kHz S16_LE
class AudioDsp {
public:
    static constexpr int kInputSampleRate = 48000;
    static constexpr int kOutputSampleRate = 16000;
    static constexpr int kInputChannels = 8;
    static constexpr int kDecimationFactor = 3;
    static constexpr size_t kFirTaps = 31;

    AudioDsp();

    void Reset();

    void SetHpfEnabled(bool enabled) { hpf_enabled_ = enabled; }
    void SetAgcEnabled(bool enabled) { agc_enabled_ = enabled; }
    void SetMicMode(MicMode mode) { mic_mode_ = mode; }
    void SetDualMicMix(bool enabled) {
        mic_mode_ = enabled ? MicMode::DualTopCh6Ch7 : MicMode::OmniCh0;
    }
    void SetLimiterEnabled(bool enabled) { limiter_enabled_ = enabled; }
    bool IsHpfEnabled() const { return hpf_enabled_; }
    bool IsAgcEnabled() const { return agc_enabled_; }
    MicMode GetMicMode() const { return mic_mode_; }
    bool IsDualMicMix() const { return mic_mode_ == MicMode::DualTopCh6Ch7; }
    bool IsLimiterEnabled() const { return limiter_enabled_; }

    // Processes `num_frames` of 48kHz 8ch S32_LE PCM into 16kHz mono int16_t samples.
    // Appends output samples to `out_16k` (caller may clear beforehand or reuse capacity).
    void Process48k8chTo16kMono(const int32_t* frames_8ch,
                                size_t num_frames,
                                std::vector<int16_t>& out_16k,
                                AudioMetrics* out_metrics = nullptr);

    // Exposes Q15 FIR coefficients (sum == 32768) for inspection/testing.
    const std::array<int32_t, kFirTaps>& FirCoeffsQ15() const { return fir_q15_; }

private:
    int32_t ProcessHpfSample(int32_t x);
    int16_t ApplyAgcAndLimiter(int32_t x);
    static float SoftKneeLimit(float x);

    std::array<int32_t, kFirTaps> fir_q15_{};
    std::array<int32_t, kFirTaps> delay_line_{};
    size_t delay_pos_ = 0;
    int decim_phase_ = 0;

    // 120 Hz Butterworth HPF @ 16 kHz, double-precision Direct Form II Transposed
    // (avoids integer feedback quantization limit-cycle at low fc/fs).
    double hpf_z1_ = 0.0;
    double hpf_z2_ = 0.0;
    double hpf_b0_ = 0.0;
    double hpf_b1_ = 0.0;
    double hpf_b2_ = 0.0;
    double hpf_a1_ = 0.0;
    double hpf_a2_ = 0.0;

    // Lightweight AGC state
    float agc_gain_ = 1.0f;
    float agc_env_rms_ = 0.0f;

    bool hpf_enabled_ = true;
    bool agc_enabled_ = true;
    MicMode mic_mode_ = MicMode::OmniCh0;
    bool limiter_enabled_ = true;
};

}  // namespace sogou_e1
