#pragma once

#include "asr_backend.h"

#include <string>

namespace sogou_e1 {

// Adapter for k2-fsa/sherpa-ncnn streaming C API.
// Compiled with real SDK when SOGOU_ENABLE_SHERPA_NCNN is defined.
class SherpaNcnnBackend : public IAsrBackend {
public:
    SherpaNcnnBackend() = default;
    ~SherpaNcnnBackend() override;

    bool Initialize(const AsrModelConfig& config) override;
    bool IsInitialized() const override { return recognizer_ != nullptr; }
    std::string BackendName() const override { return "sherpa-ncnn"; }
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

private:
    AsrModelConfig config_;
    std::string model_name_;
    void* recognizer_ = nullptr;  // SherpaNcnnRecognizer*
    void* stream_ = nullptr;      // SherpaNcnnStream*
};

}  // namespace sogou_e1
