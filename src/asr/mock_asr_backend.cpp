#include "mock_asr_backend.h"

#include <chrono>
#include <cmath>
#include <sstream>
#include <thread>

namespace sogou_e1 {

MockAsrBackend::MockAsrBackend(uint32_t simulated_decode_delay_ms_per_sec)
    : simulated_delay_ms_per_sec_(simulated_decode_delay_ms_per_sec) {}

bool MockAsrBackend::Initialize(const AsrModelConfig& config) {
    if (!config.model_dir.empty()) {
        model_name_ = "mock:" + config.model_dir;
    }
    initialized_ = true;
    return true;
}

void MockAsrBackend::StartStream() {
    stream_active_ = true;
    input_finished_ = false;
    buffered_samples_ = 0;
    decoded_samples_ = 0;
    utterance_samples_ = 0;
    utterance_index_ = 0;
    endpoint_ready_ = false;
    current_text_.clear();
}

void MockAsrBackend::AcceptWaveform(const float* samples, size_t count) {
    if (!stream_active_ || !samples || count == 0) {
        return;
    }
    buffered_samples_ += count;
    utterance_samples_ += count;
}

void MockAsrBackend::InputFinished() {
    input_finished_ = true;
    if (!current_text_.empty()) {
        endpoint_ready_ = true;
    }
}

bool MockAsrBackend::IsReadyToDecode() {
    return stream_active_ && buffered_samples_ >= 1600;  // 100ms chunks
}

void MockAsrBackend::DecodeStep() {
    if (!IsReadyToDecode()) {
        return;
    }
    const size_t chunk = buffered_samples_;
    buffered_samples_ = 0;
    decoded_samples_ += chunk;

    if (simulated_rtf_ > 0.0f) {
        const double audio_ms = (static_cast<double>(chunk) * 1000.0) / 16000.0;
        const auto sleep_us = static_cast<long long>(audio_ms * simulated_rtf_ * 1000.0);
        if (sleep_us > 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(sleep_us));
        }
    } else if (simulated_delay_ms_per_sec_ > 0) {
        const auto sleep_ms = static_cast<long long>(
            (chunk * static_cast<size_t>(simulated_delay_ms_per_sec_)) / 16000);
        if (sleep_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
        }
    }

    const uint64_t sec = decoded_samples_ / 16000;
    std::ostringstream oss;
    oss << "语音识别测试第" << (utterance_index_ + 1) << "句 (" << sec << "s)";
    current_text_ = oss.str();

    if (utterance_samples_ >= 16000 * 3) {  // Emit mock endpoint every ~3s of active speech
        endpoint_ready_ = true;
    }
}

std::string MockAsrBackend::GetPartialResult() {
    return current_text_;
}

bool MockAsrBackend::IsEndpoint() {
    return endpoint_ready_;
}

void MockAsrBackend::ResetEndpoint() {
    endpoint_ready_ = false;
    utterance_samples_ = 0;
    ++utterance_index_;
    current_text_.clear();
}

void MockAsrBackend::EndStream() {
    stream_active_ = false;
    buffered_samples_ = 0;
    current_text_.clear();
}

}  // namespace sogou_e1
