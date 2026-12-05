#pragma once

#include "asr_backend.h"

#include <string>

namespace sogou_e1 {

// Adapter for k2-fsa/sherpa-onnx streaming C API (Transducer Zipformer & Zipformer2 CTC).
// Compiled with real SDK when SOGOU_ENABLE_SHERPA_ONNX is defined.
class SherpaOnnxBackend : public IAsrBackend {
public:
    SherpaOnnxBackend() = default;
    ~SherpaOnnxBackend() override;

    bool Initialize(const AsrModelConfig& config) override;
    bool IsInitialized() const override { return recognizer_ != nullptr; }
    std::string BackendName() const override { return "sherpa-onnx"; }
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
    void* recognizer_ = nullptr;  // const SherpaOnnxOnlineRecognizer*
    void* stream_ = nullptr;      // const SherpaOnnxOnlineStream*
};

}  // namespace sogou_e1
