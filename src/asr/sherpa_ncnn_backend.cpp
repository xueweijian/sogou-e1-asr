#include "sherpa_ncnn_backend.h"

#include <cstring>
#include <filesystem>
#include <vector>

#ifdef SOGOU_ENABLE_SHERPA_NCNN
#include "sherpa-ncnn/c-api/c-api.h"
#endif

namespace fs = std::filesystem;

namespace sogou_e1 {

namespace {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
std::string FindModelFile(const fs::path& dir,
                          const std::vector<std::string>& patterns,
                          const std::string& ext) {
    std::error_code ec;
    if (!fs::exists(dir, ec)) {
        return "";
    }
    for (const auto& pat : patterns) {
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::string name = entry.path().filename().string();
            if (name.find(pat) != std::string::npos && entry.path().extension() == ext) {
                return entry.path().string();
            }
        }
    }
    return "";
}
#endif
}  // namespace

SherpaNcnnBackend::~SherpaNcnnBackend() {
    EndStream();
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (recognizer_) {
        ::DestroyRecognizer(static_cast<SherpaNcnnRecognizer*>(recognizer_));
        recognizer_ = nullptr;
    }
#endif
}

bool SherpaNcnnBackend::Initialize(const AsrModelConfig& config) {
    config_ = config;
    model_name_ = fs::path(config.model_dir).filename().string();
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    EndStream();
    if (recognizer_) {
        ::DestroyRecognizer(static_cast<SherpaNcnnRecognizer*>(recognizer_));
        recognizer_ = nullptr;
    }

    const fs::path dir(config.model_dir);
    // Prefer chunk subdir (e.g. 96/ or fallback 64/) for encoder, then root model_dir.
    std::string enc_param;
    std::string enc_bin;
    std::vector<fs::path> enc_dirs;
    if (!config.ncnn_chunk_dir.empty()) {
        enc_dirs.push_back(dir / config.ncnn_chunk_dir);
    }
    if (config.ncnn_chunk_dir != "64") {
        enc_dirs.push_back(dir / "64");
    }
    enc_dirs.push_back(dir);

    for (const auto& ed : enc_dirs) {
        enc_param = FindModelFile(ed, {"encoder_jit_trace", "encoder"}, ".param");
        enc_bin = FindModelFile(ed, {"encoder_jit_trace", "encoder"}, ".bin");
        if (!enc_param.empty() && !enc_bin.empty()) {
            break;
        }
    }

    const std::string dec_param = FindModelFile(dir, {"decoder_jit_trace", "decoder"}, ".param");
    const std::string dec_bin = FindModelFile(dir, {"decoder_jit_trace", "decoder"}, ".bin");
    const std::string join_param = FindModelFile(dir, {"joiner_jit_trace", "joiner"}, ".param");
    const std::string join_bin = FindModelFile(dir, {"joiner_jit_trace", "joiner"}, ".bin");
    const std::string tokens = FindModelFile(dir, {"tokens"}, ".txt");

    if (enc_param.empty() || enc_bin.empty() || dec_param.empty() || dec_bin.empty() ||
        join_param.empty() || join_bin.empty() || tokens.empty()) {
        return false;
    }

    SherpaNcnnRecognizerConfig cfg{};
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.feat_config.sampling_rate = static_cast<float>(config.sample_rate);
    cfg.feat_config.feature_dim = 80;

    cfg.model_config.encoder_param = enc_param.c_str();
    cfg.model_config.encoder_bin = enc_bin.c_str();
    cfg.model_config.decoder_param = dec_param.c_str();
    cfg.model_config.decoder_bin = dec_bin.c_str();
    cfg.model_config.joiner_param = join_param.c_str();
    cfg.model_config.joiner_bin = join_bin.c_str();
    cfg.model_config.tokens = tokens.c_str();
    cfg.model_config.num_threads = config.num_threads;
    cfg.model_config.use_vulkan_compute = 0;

    cfg.decoder_config.decoding_method = config.use_greedy_search ? "greedy_search" : "modified_beam_search";
    cfg.decoder_config.num_active_paths = 4;

    cfg.enable_endpoint = 1;
    cfg.rule1_min_trailing_silence = config.rule1_min_trailing_silence;
    cfg.rule2_min_trailing_silence = config.rule2_min_trailing_silence;
    cfg.rule3_min_utterance_length = config.rule3_min_utterance_length;

    if (!config.hotwords_file.empty()) {
        cfg.hotwords_file = config.hotwords_file.c_str();
        cfg.hotwords_score = 1.5f;
    }

    recognizer_ = ::CreateRecognizer(&cfg);
    return recognizer_ != nullptr;
#else
    return false;
#endif
}

void SherpaNcnnBackend::StartStream() {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    EndStream();
    if (recognizer_) {
        stream_ = ::CreateStream(static_cast<SherpaNcnnRecognizer*>(recognizer_));
    }
#endif
}

void SherpaNcnnBackend::AcceptWaveform(const float* samples, size_t count) {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (stream_ && samples && count > 0) {
        ::AcceptWaveform(static_cast<SherpaNcnnStream*>(stream_),
                         static_cast<float>(config_.sample_rate),
                         samples,
                         static_cast<int32_t>(count));
    }
#else
    (void)samples;
    (void)count;
#endif
}

void SherpaNcnnBackend::InputFinished() {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (stream_) {
        ::InputFinished(static_cast<SherpaNcnnStream*>(stream_));
    }
#endif
}

bool SherpaNcnnBackend::IsReadyToDecode() {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (recognizer_ && stream_) {
        return ::IsReady(static_cast<SherpaNcnnRecognizer*>(recognizer_),
                         static_cast<SherpaNcnnStream*>(stream_)) != 0;
    }
#endif
    return false;
}

void SherpaNcnnBackend::DecodeStep() {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (recognizer_ && stream_) {
        ::Decode(static_cast<SherpaNcnnRecognizer*>(recognizer_),
                 static_cast<SherpaNcnnStream*>(stream_));
    }
#endif
}

std::string SherpaNcnnBackend::GetPartialResult() {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (recognizer_ && stream_) {
        const SherpaNcnnResult* res =
            ::GetResult(static_cast<SherpaNcnnRecognizer*>(recognizer_),
                        static_cast<SherpaNcnnStream*>(stream_));
        if (res) {
            std::string text = res->text ? res->text : "";
            ::DestroyResult(res);
            return text;
        }
    }
#endif
    return "";
}

bool SherpaNcnnBackend::IsEndpoint() {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (recognizer_ && stream_) {
        return ::IsEndpoint(static_cast<SherpaNcnnRecognizer*>(recognizer_),
                            static_cast<SherpaNcnnStream*>(stream_)) != 0;
    }
#endif
    return false;
}

void SherpaNcnnBackend::ResetEndpoint() {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (recognizer_ && stream_) {
        ::Reset(static_cast<SherpaNcnnRecognizer*>(recognizer_),
                static_cast<SherpaNcnnStream*>(stream_));
    }
#endif
}

void SherpaNcnnBackend::EndStream() {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (stream_) {
        ::DestroyStream(static_cast<SherpaNcnnStream*>(stream_));
        stream_ = nullptr;
    }
#endif
}

}  // namespace sogou_e1
