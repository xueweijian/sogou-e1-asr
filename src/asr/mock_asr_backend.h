#pragma once

#include "asr_backend.h"

#include <cstdint>
#include <string>

namespace sogou_e1 {

// Deterministic mock streaming ASR backend for host testing and CI without model blobs.
// Optionally simulates slow decoding (artificial delay per audio chunk) to verify
// 30-second RingBuffer elastic catch-up behavior when RTF > 1.0.
class MockAsrBackend : public IAsrBackend {
public:
    explicit MockAsrBackend(uint32_t simulated_decode_delay_ms_per_sec = 0);

    bool Initialize(const AsrModelConfig& config) override;
    bool IsInitialized() const override { return initialized_; }
    std::string BackendName() const override { return "mock"; }
    std::string ModelName() const override { return model_name_; }

    void StartStream() override;
    void AcceptWaveform(const float* samples, size_t count) override;
    void InputFinished() override;
    bool IsReadyToDecode() override;
    void DecodeStep() override;
    std::string GetPartialResult() override;
    bool IsEndpoint() override;
    void ResetEndpoint() override;
    void EndStream() override;

    void SetSimulatedRtf(float rtf) { simulated_rtf_ = rtf; }

private:
    bool initialized_ = false;
    bool stream_active_ = false;
    bool input_finished_ = false;
    std::string model_name_ = "mock-bilingual-zh-en";
    float simulated_rtf_ = 0.0f;
    uint32_t simulated_delay_ms_per_sec_ = 0;

    size_t buffered_samples_ = 0;
    size_t decoded_samples_ = 0;
    size_t utterance_samples_ = 0;
    size_t utterance_index_ = 0;
    bool endpoint_ready_ = false;
    std::string current_text_;
};

}  // namespace sogou_e1
