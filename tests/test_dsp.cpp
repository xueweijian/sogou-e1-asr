#include "audio_dsp.h"
#include "test_common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <vector>

using namespace sogou_e1;
using namespace sogou_e1_test;

namespace {

constexpr double kTwoPi = 6.28318530717958647692;

std::vector<int32_t> Generate8chSine(double freq_hz,
                                     double amp_norm,
                                     size_t num_frames_48k,
                                     bool on_ch0,
                                     double interferer_other_ch_amp = 0.0,
                                     double dc_offset_norm = 0.0) {
    std::vector<int32_t> frames(num_frames_48k * 8, 0);
    for (size_t i = 0; i < num_frames_48k; ++i) {
        const double t = static_cast<double>(i) / 48000.0;
        const double main_sig = amp_norm * std::sin(kTwoPi * freq_hz * t) + dc_offset_norm;
        const int32_t s_main = static_cast<int32_t>(
            std::clamp(main_sig, -0.9999, 0.9999) * 2147483647.0);
        const int32_t s_interf = static_cast<int32_t>(
            std::clamp(interferer_other_ch_amp * std::sin(kTwoPi * 700.0 * t), -0.9999, 0.9999) *
            2147483647.0);
        if (interferer_other_ch_amp > 0.0) {
            for (int c = 1; c < 8; ++c) {
                frames[i * 8 + c] = s_interf;
            }
        }
        if (on_ch0) {
            frames[i * 8 + 0] = s_main;
        }
    }
    return frames;
}

double ComputeRms(const std::vector<int16_t>& samples, size_t skip_head) {
    if (samples.size() <= skip_head) return 0.0;
    double sum_sq = 0.0;
    const size_t n = samples.size() - skip_head;
    for (size_t i = skip_head; i < samples.size(); ++i) {
        const double x = static_cast<double>(samples[i]) / 32768.0;
        sum_sq += x * x;
    }
    return std::sqrt(sum_sq / static_cast<double>(n));
}

// Fits a single-frequency sinusoid A*cos(w*n) + B*sin(w*n) to compute true passband SNR
// independent of FIR/IIR phase delay.
double MeasureSingleToneSnrDb(const std::vector<int16_t>& samples,
                              size_t skip_head,
                              double freq_hz,
                              double sample_rate_hz) {
    const size_t n = samples.size() - skip_head;
    const double w = kTwoPi * freq_hz / sample_rate_hz;
    double sc = 0.0;
    double ss = 0.0;
    double cc = 0.0;
    double s2 = 0.0;
    for (size_t k = 0; k < n; ++k) {
        const double x = static_cast<double>(samples[skip_head + k]) / 32768.0;
        const double c = std::cos(w * static_cast<double>(k));
        const double s = std::sin(w * static_cast<double>(k));
        sc += x * c;
        ss += x * s;
        cc += c * c;
        s2 += s * s;
    }
    const double a = sc / cc;
    const double b = ss / s2;

    double sig_pow = 0.0;
    double err_pow = 0.0;
    for (size_t k = 0; k < n; ++k) {
        const double x = static_cast<double>(samples[skip_head + k]) / 32768.0;
        const double ref = a * std::cos(w * static_cast<double>(k)) +
                           b * std::sin(w * static_cast<double>(k));
        const double err = x - ref;
        sig_pow += ref * ref;
        err_pow += err * err;
    }
    if (err_pow <= 1e-18) return 120.0;
    return 10.0 * std::log10(sig_pow / err_pow);
}

void TestFirProperties() {
    AudioDsp dsp;
    const auto& coeffs = dsp.FirCoeffsQ15();
    int64_t sum = std::accumulate(coeffs.begin(), coeffs.end(), int64_t{0});
    ASSERT_EQ(sum, 32768);
    // Symmetric linear-phase check (allowing +-1 LSB on center tap rounding)
    for (size_t i = 0; i < AudioDsp::kFirTaps / 2; ++i) {
        ASSERT_EQ(coeffs[i], coeffs[AudioDsp::kFirTaps - 1 - i]);
    }
}

void TestChannelExtractionOmniCh0AndModes() {
    AudioDsp dsp;
    ASSERT_EQ(dsp.GetMicMode(), MicMode::OmniCh0);
    ASSERT_FALSE(dsp.IsDualMicMix());
    dsp.SetHpfEnabled(false);
    dsp.SetAgcEnabled(false);
    dsp.SetLimiterEnabled(false);

    // Default OmniCh0: full-scale interference on ch1..ch7, silence on ch0 -> 0 output.
    const auto frames = Generate8chSine(1000.0, 0.0, 4800, false, 0.8);
    std::vector<int16_t> out;
    AudioMetrics metrics{};
    dsp.Process48k8chTo16kMono(frames.data(), 4800, out, &metrics);

    ASSERT_EQ(out.size(), 1600u);
    for (int16_t s : out) {
        ASSERT_EQ(s, 0);
    }
    ASSERT_LE(metrics.rms_db, -89.0f);

    // TopCh6 and DualTopCh6Ch7 modes remain selectable and behave accurately.
    std::vector<int32_t> ch7_only(4800 * 8, 0);
    for (size_t i = 0; i < 4800; ++i) {
        const double t = static_cast<double>(i) / 48000.0;
        ch7_only[i * 8 + 7] = static_cast<int32_t>(0.4 * std::sin(kTwoPi * 1000.0 * t) * 2147483647.0);
    }
    dsp.SetMicMode(MicMode::TopCh6);
    dsp.Reset();
    std::vector<int16_t> out_top;
    dsp.Process48k8chTo16kMono(ch7_only.data(), 4800, out_top);
    ASSERT_NEAR(ComputeRms(out_top, 100), 0.0, 1e-4);

    dsp.SetDualMicMix(true);
    ASSERT_EQ(dsp.GetMicMode(), MicMode::DualTopCh6Ch7);
    dsp.Reset();
    std::vector<int16_t> out_dual;
    dsp.Process48k8chTo16kMono(ch7_only.data(), 4800, out_dual);
    ASSERT_NEAR(ComputeRms(out_dual, 100), 0.2 / std::sqrt(2.0), 0.01);
}

void TestPassbandSineSnrAndDecimation() {
    AudioDsp dsp;
    dsp.SetHpfEnabled(true);
    dsp.SetAgcEnabled(false);
    dsp.SetLimiterEnabled(false);

    // 0.5s of 1000 Hz sine at 48 kHz -> 8000 samples at 16 kHz.
    const size_t num_frames = 24000;
    const auto frames = Generate8chSine(1000.0, 0.35, num_frames, true, 0.5);
    std::vector<int16_t> out;
    AudioMetrics metrics{};
    dsp.Process48k8chTo16kMono(frames.data(), num_frames, out, &metrics);

    ASSERT_EQ(out.size(), 8000u);
    const double snr_db = MeasureSingleToneSnrDb(out, 400, 1000.0, 16000.0);
    const double rms = ComputeRms(out, 400);
    std::cout << "  [DSP] 1kHz passband SNR = " << snr_db << " dB, RMS = " << rms << "\n";
    ASSERT_GE(snr_db, 40.0);
    ASSERT_NEAR(rms, 0.35 / std::sqrt(2.0), 0.02);
    ASSERT_GE(metrics.level_norm, 0.5f);
    ASSERT_LE(metrics.level_norm, 1.0f);
}

void TestAntiAliasingRejectionAboveNyquist() {
    AudioDsp dsp;
    dsp.SetHpfEnabled(true);
    dsp.SetAgcEnabled(false);

    // 14 kHz tone is well above 16kHz Nyquist (8 kHz) and would alias to 2 kHz without LPF.
    const size_t num_frames = 24000;
    const auto frames = Generate8chSine(14000.0, 0.5, num_frames, true);
    std::vector<int16_t> out;
    dsp.Process48k8chTo16kMono(frames.data(), num_frames, out);

    const double rms_alias = ComputeRms(out, 200);
    const double expected_in_rms = 0.5 / std::sqrt(2.0);
    const double atten_db = 20.0 * std::log10(expected_in_rms / std::max(rms_alias, 1e-9));
    std::cout << "  [DSP] 14kHz alias attenuation = " << atten_db << " dB\n";
    ASSERT_GE(atten_db, 45.0);
}

void TestHighPassFilter120Hz() {
    // 20 Hz rumble + 0.25 DC offset + 60 Hz hum should be strongly attenuated by 120 Hz 2nd-order Butterworth HPF.
    const size_t num_frames = 48000;  // 1.0s
    const auto frames_20hz = Generate8chSine(20.0, 0.3, num_frames, true, 0.0, 0.25);

    AudioDsp dsp_no_hpf;
    dsp_no_hpf.SetHpfEnabled(false);
    dsp_no_hpf.SetAgcEnabled(false);
    dsp_no_hpf.SetLimiterEnabled(false);
    std::vector<int16_t> out_no_hpf;
    dsp_no_hpf.Process48k8chTo16kMono(frames_20hz.data(), num_frames, out_no_hpf);

    AudioDsp dsp_hpf;
    dsp_hpf.SetHpfEnabled(true);
    dsp_hpf.SetAgcEnabled(false);
    dsp_hpf.SetLimiterEnabled(false);
    std::vector<int16_t> out_hpf;
    dsp_hpf.Process48k8chTo16kMono(frames_20hz.data(), num_frames, out_hpf);

    // Skip 0.4s for HPF settling.
    const double rms_before = ComputeRms(out_no_hpf, 6400);
    const double rms_after = ComputeRms(out_hpf, 6400);
    const double atten_db = 20.0 * std::log10(rms_before / std::max(rms_after, 1e-9));
    std::cout << "  [DSP] 20Hz + DC 120Hz-HPF attenuation = " << atten_db << " dB\n";
    ASSERT_GE(atten_db, 30.0);
}

void TestAgcBoostAndSoftKneeLimiter() {
    AudioDsp dsp;
    dsp.SetHpfEnabled(true);
    dsp.SetAgcEnabled(true);
    dsp.SetLimiterEnabled(true);

    // High-target AGC (kTargetLevel=0.35, kMaxGain=24): loud close speech followed by soft 20cm speech
    // must attenuate loud speech first and then quickly recover upward for soft speech.
    const auto loud_speech = Generate8chSine(1000.0, 0.50, 24000, true);  // 0.5s loud
    std::vector<int16_t> out_loud_phase;
    dsp.Process48k8chTo16kMono(loud_speech.data(), 24000, out_loud_phase);

    const auto soft_speech = Generate8chSine(1000.0, 0.008, 72000, true);  // 1.5s soft (-42 dBFS)
    std::vector<int16_t> out_soft_phase;
    dsp.Process48k8chTo16kMono(soft_speech.data(), 72000, out_soft_phase);
    // Measure RMS in final 0.3s (samples 19200..24000) after recovery from loud speech
    const double recovered_rms = ComputeRms(out_soft_phase, 19200);
    std::cout << "  [DSP] High-target AGC recovered soft RMS (after 0.50 FS loud) = " << recovered_rms << "\n";
    ASSERT_GE(recovered_rms, 0.08);

    // Near-field -0.10 dBFS peak (0.988 FS) with AGC disabled: soft-knee limiter (>0.75)
    // must smoothly compress peak below 0.96 FS without hard wrapping/clipping.
    dsp.Reset();
    dsp.SetAgcEnabled(false);
    dsp.SetLimiterEnabled(true);
    const auto nearfield_frames = Generate8chSine(1000.0, 0.988, 24000, true);
    std::vector<int16_t> out_loud;
    dsp.Process48k8chTo16kMono(nearfield_frames.data(), 24000, out_loud);
    int16_t max_abs = 0;
    for (size_t i = 400; i < out_loud.size(); ++i) {
        const int32_t a = std::abs(static_cast<int32_t>(out_loud[i]));
        if (a > max_abs) max_abs = static_cast<int16_t>(a);
    }
    std::cout << "  [DSP] Soft-knee limited peak (0.988 FS in) = "
              << (static_cast<double>(max_abs) / 32768.0) << "\n";
    ASSERT_LE(max_abs, static_cast<int16_t>(0.96 * 32767));
    ASSERT_GE(max_abs, static_cast<int16_t>(0.78 * 32767));
}

}  // namespace

int main() {
    std::cout << "Running DSP unit tests...\n";
    TestFirProperties();
    TestChannelExtractionOmniCh0AndModes();
    TestPassbandSineSnrAndDecimation();
    TestAntiAliasingRejectionAboveNyquist();
    TestHighPassFilter120Hz();
    TestAgcBoostAndSoftKneeLimiter();

    if (FailureCount() == 0) {
        std::cout << "All DSP tests PASSED.\n";
        return 0;
    }
    std::cerr << FailureCount() << " DSP assertion(s) FAILED.\n";
    return 1;
}
