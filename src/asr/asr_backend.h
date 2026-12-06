#pragma once

#include "../core/app_state.h"

#include <cstddef>
#include <memory>
#include <string>

namespace sogou_e1 {

struct AsrModelConfig {
    AsrBackendKind kind = AsrBackendKind::Auto;
    std::string model_dir;
    std::string sv_model_path;       // Explicit GGUF file path for SenseVoice.cpp
    std::string sv_language = "auto";// "auto" | "zh" | "yue" | "en"
    std::string ncnn_chunk_dir = "64";
    int num_threads = 4;
    int sample_rate = 16000;
    bool use_greedy_search = true;
    std::string hotwords_file;

    // Endpointing defaults tuned for 1-15 min voice notes
    float rule1_min_trailing_silence = 2.4f;
    float rule2_min_trailing_silence = 1.2f;
    float rule3_min_utterance_length = 20.0f;
};

// Abstract ASR backend adapter (SenseVoice.cpp, sherpa-ncnn, sherpa-onnx, or Mock).
// Implementations load weights ONCE in Initialize() (pre-warmed at boot),
// then decode streams or micro-utterances per recording.
class IAsrBackend {
public:
    virtual ~IAsrBackend() = default;

    virtual bool Initialize(const AsrModelConfig& config) = 0;
    virtual bool IsInitialized() const = 0;
    virtual std::string BackendName() const = 0;
    virtual std::string ModelName() const = 0;

    // Batch micro-utterance capability (true for SenseVoice.cpp).
    virtual bool IsBatchUtteranceBackend() const { return false; }
    virtual std::string DecodeUtterance(const float* samples,
                                        size_t count,
                                        const std::string& language) {
        (void)samples;
        (void)count;
        (void)language;
        return "";
    }

    // Streaming lifecycle (<50ms wakeup on REC press).
    virtual void StartStream() = 0;
    virtual void AcceptWaveform(const float* samples, size_t count) = 0;
    virtual void InputFinished() = 0;
    virtual bool IsReadyToDecode() = 0;
    virtual void DecodeStep() = 0;
    virtual std::string GetPartialResult() = 0;
    virtual bool IsEndpoint() = 0;
    virtual void ResetEndpoint() = 0;
    virtual void EndStream() = 0;

    // Optional runtime thread count tuning for thermal throttling.
    virtual bool SetNumThreads(int num_threads) {
        (void)num_threads;
        return false;
    }
};

// Factory selecting SherpaNcnn, SherpaOnnx, or Mock backend based on config & compile flags.
std::unique_ptr<IAsrBackend> CreateAsrBackend(const AsrModelConfig& config);

}  // namespace sogou_e1
