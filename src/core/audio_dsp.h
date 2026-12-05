#pragma once

#include "app_state.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sogou_e1 {

// Fixed-point DSP pipeline for Sogou E1 8-mic PDM array:
//   Input: 48 kHz, 8 channels, S32_LE interleaved
//   1) Extract top directional pair ch6 + ch7 -> mono average
//   2) Fixed-point 3:1 FIR anti-aliasing decimation (31-tap Q15 Blackman-sinc, fc=6.8kHz) -> 16 kHz
//   3) Fixed-point 80 Hz 2nd-order Butterworth high-pass filter (Q28 biquad)
//   4) Lightweight AGC + RMS/Peak metering -> 16 kHz S16_LE mono for ASR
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
    bool IsHpfEnabled() const { return hpf_enabled_; }
    bool IsAgcEnabled() const { return agc_enabled_; }

    // Processes `num_frames` of 48kHz 8ch S32_LE PCM into 16kHz mono int16_t samples.
    // Appends output samples to `out_16k` (caller may clear beforehand or reuse capacity).
    void Process48k8chTo16kMono(const int32_t* frames_8ch,
                                size_t num_frames,
                                std::vector<int16_t>& out_16k,
                                AudioMetrics* out_metrics = nullptr);

    // Exposes Q15 FIR coefficients (sum == 32768) for inspection/testing.
    const std::array<int32_t, kFirTaps>& FirCoeffsQ15() const { return fir_q15_; }

private:
    int16_t ProcessHpfSample(int32_t x);
    int16_t ApplyAgcSample(int16_t x);

    std::array<int32_t, kFirTaps> fir_q15_{};
    std::array<int32_t, kFirTaps> delay_line_{};
    size_t delay_pos_ = 0;
    int decim_phase_ = 0;

    // 80 Hz Butterworth HPF @ 16 kHz, double-precision Direct Form II Transposed
    // (avoids integer feedback quantization limit-cycle at low fc/fs = 0.005).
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
};

}  // namespace sogou_e1
