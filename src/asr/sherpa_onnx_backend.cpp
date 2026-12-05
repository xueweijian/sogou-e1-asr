#include "sherpa_onnx_backend.h"

#include <cstring>
#include <filesystem>
#include <vector>

#ifdef SOGOU_ENABLE_SHERPA_ONNX
#include "sherpa-onnx/c-api/c-api.h"
#endif

namespace fs = std::filesystem;

namespace sogou_e1 {

namespace {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
std::string FindOnnxFile(const fs::path& dir,
                         const std::vector<std::string>& patterns,
                         const std::string& ext,
                         bool prefer_int8) {
    std::error_code ec;
    if (!fs::exists(dir, ec)) {
        return "";
    }
    std::string fallback;
    for (const auto& pat : patterns) {
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::string name = entry.path().filename().string();
            if (name.find(pat) != std::string::npos && entry.path().extension() == ext) {
                const bool is_int8 = (name.find("int8") != std::string::npos);
                if (is_int8 == prefer_int8) {
                    return entry.path().string();
                }
                if (fallback.empty()) {
                    fallback = entry.path().string();
                }
            }
        }
    }
    return fallback;
}
#endif
}  // namespace

SherpaOnnxBackend::~SherpaOnnxBackend() {
    EndStream();
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (recognizer_) {
        SherpaOnnxDestroyOnlineRecognizer(
            static_cast<const SherpaOnnxOnlineRecognizer*>(recognizer_));
        recognizer_ = nullptr;
    }
#endif
}

bool SherpaOnnxBackend::Initialize(const AsrModelConfig& config) {
    config_ = config;
    model_name_ = fs::path(config.model_dir).filename().string();
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    EndStream();
    if (recognizer_) {
        SherpaOnnxDestroyOnlineRecognizer(
            static_cast<const SherpaOnnxOnlineRecognizer*>(recognizer_));
        recognizer_ = nullptr;
    }

    const fs::path dir(config.model_dir);
    const std::string tokens = FindOnnxFile(dir, {"tokens"}, ".txt", false);
    const std::string encoder = FindOnnxFile(dir, {"encoder"}, ".onnx", true);
    const std::string decoder = FindOnnxFile(dir, {"decoder"}, ".onnx", true);
    const std::string joiner = FindOnnxFile(dir, {"joiner"}, ".onnx", true);
    const std::string ctc_model = FindOnnxFile(dir, {"model"}, ".onnx", true);

    if (tokens.empty()) {
        return false;
    }

    SherpaOnnxOnlineRecognizerConfig cfg{};
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.feat_config.sample_rate = config.sample_rate;
    cfg.feat_config.feature_dim = 80;

    if (!encoder.empty() && !decoder.empty() && !joiner.empty()) {
        cfg.model_config.transducer.encoder = encoder.c_str();
        cfg.model_config.transducer.decoder = decoder.c_str();
        cfg.model_config.transducer.joiner = joiner.c_str();
    } else if (!ctc_model.empty()) {
        cfg.model_config.zipformer2_ctc.model = ctc_model.c_str();
    } else {
        return false;
    }

    cfg.model_config.tokens = tokens.c_str();
    cfg.model_config.num_threads = config.num_threads;
    cfg.model_config.provider = "cpu";
    cfg.model_config.debug = 0;

    cfg.decoding_method = config.use_greedy_search ? "greedy_search" : "modified_beam_search";
    cfg.max_active_paths = 4;
    cfg.enable_endpoint = 1;
    cfg.rule1_min_trailing_silence = config.rule1_min_trailing_silence;
    cfg.rule2_min_trailing_silence = config.rule2_min_trailing_silence;
    cfg.rule3_min_utterance_length = config.rule3_min_utterance_length;

    if (!config.hotwords_file.empty()) {
        cfg.hotwords_file = config.hotwords_file.c_str();
        cfg.hotwords_score = 1.5f;
    }

    recognizer_ = const_cast<SherpaOnnxOnlineRecognizer*>(SherpaOnnxCreateOnlineRecognizer(&cfg));
    return recognizer_ != nullptr;
#else
    return false;
#endif
}

void SherpaOnnxBackend::StartStream() {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    EndStream();
    if (recognizer_) {
        stream_ = const_cast<SherpaOnnxOnlineStream*>(
            SherpaOnnxCreateOnlineStream(static_cast<const SherpaOnnxOnlineRecognizer*>(recognizer_)));
    }
#endif
}

void SherpaOnnxBackend::AcceptWaveform(const float* samples, size_t count) {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (stream_ && samples && count > 0) {
        SherpaOnnxOnlineStreamAcceptWaveform(static_cast<const SherpaOnnxOnlineStream*>(stream_),
                                             config_.sample_rate,
                                             samples,
                                             static_cast<int32_t>(count));
    }
#else
    (void)samples;
    (void)count;
#endif
}

void SherpaOnnxBackend::InputFinished() {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (stream_) {
        SherpaOnnxOnlineStreamInputFinished(static_cast<const SherpaOnnxOnlineStream*>(stream_));
    }
#endif
}

bool SherpaOnnxBackend::IsReadyToDecode() {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (recognizer_ && stream_) {
        return SherpaOnnxIsOnlineStreamReady(
                   static_cast<const SherpaOnnxOnlineRecognizer*>(recognizer_),
                   static_cast<const SherpaOnnxOnlineStream*>(stream_)) != 0;
    }
#endif
    return false;
}

void SherpaOnnxBackend::DecodeStep() {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (recognizer_ && stream_) {
        SherpaOnnxDecodeOnlineStream(
            static_cast<const SherpaOnnxOnlineRecognizer*>(recognizer_),
            static_cast<const SherpaOnnxOnlineStream*>(stream_));
    }
#endif
}

std::string SherpaOnnxBackend::GetPartialResult() {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (recognizer_ && stream_) {
        const SherpaOnnxOnlineRecognizerResult* res = SherpaOnnxGetOnlineStreamResult(
            static_cast<const SherpaOnnxOnlineRecognizer*>(recognizer_),
            static_cast<const SherpaOnnxOnlineStream*>(stream_));
        if (res) {
            std::string text = res->text ? res->text : "";
            SherpaOnnxDestroyOnlineRecognizerResult(res);
            return text;
        }
    }
#endif
    return "";
}

bool SherpaOnnxBackend::IsEndpoint() {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (recognizer_ && stream_) {
        return SherpaOnnxOnlineStreamIsEndpoint(
                   static_cast<const SherpaOnnxOnlineRecognizer*>(recognizer_),
                   static_cast<const SherpaOnnxOnlineStream*>(stream_)) != 0;
    }
#endif
    return false;
}

void SherpaOnnxBackend::ResetEndpoint() {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (recognizer_ && stream_) {
        SherpaOnnxOnlineStreamReset(
            static_cast<const SherpaOnnxOnlineRecognizer*>(recognizer_),
            static_cast<const SherpaOnnxOnlineStream*>(stream_));
    }
#endif
}

void SherpaOnnxBackend::EndStream() {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (stream_) {
        SherpaOnnxDestroyOnlineStream(static_cast<const SherpaOnnxOnlineStream*>(stream_));
        stream_ = nullptr;
    }
#endif
}

}  // namespace sogou_e1
