#pragma once

#include "asr_backend.h"

#include <string>
#include <vector>

namespace sogou_e1 {

// Batch micro-utterance adapter for patched lovemefan/SenseVoice.cpp (GGUF Q4_K / Q4_0).
// Compiled with real SDK when SOGOU_ENABLE_SENSEVOICE_CPP is defined.
// Configures use_mmap=true, flash_attn=true, skip_vad=true, mask_ja_ko=true when available.
class SenseVoiceCppBackend : public IAsrBackend {
public:
    SenseVoiceCppBackend() = default;
    ~SenseVoiceCppBackend() override;

    bool Initialize(const AsrModelConfig& config) override;
    bool IsInitialized() const override { return ctx_ != nullptr; }
    std::string BackendName() const override { return "sensevoice-cpp"; }
    std::string ModelName() const override { return model_name_; }

    bool IsBatchUtteranceBackend() const override { return true; }
    std::string DecodeUtterance(const float* samples,
                                size_t count,
                                const std::string& language) override;

    // Fallback streaming interface (accumulates utterance and decodes on InputFinished/Endpoint).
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
    void Shutdown();

    AsrModelConfig config_;
    std::string model_name_;
    void* ctx_ = nullptr;  // struct sense_voice_context*

    std::vector<float> stream_buf_;
    std::string last_decoded_;
    bool stream_finished_ = false;
};

}  // namespace sogou_e1
