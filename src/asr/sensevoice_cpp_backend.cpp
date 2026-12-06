#include "sensevoice_cpp_backend.h"
#include "transcript_writer.h"

#include <algorithm>
#include <filesystem>
#include <type_traits>

#ifdef SOGOU_ENABLE_SENSEVOICE_CPP
#include "sense-voice/sense-voice.h"
#include "sense-voice/silero-vad.h"
#endif

namespace fs = std::filesystem;

namespace sogou_e1 {

namespace {
#ifdef SOGOU_ENABLE_SENSEVOICE_CPP
template <typename T, typename = void>
struct HasUseMmap : std::false_type {};
template <typename T>
struct HasUseMmap<T, std::void_t<decltype(std::declval<T>().use_mmap)>> : std::true_type {};

template <typename T, typename = void>
struct HasSkipVad : std::false_type {};
template <typename T>
struct HasSkipVad<T, std::void_t<decltype(std::declval<T>().skip_vad)>> : std::true_type {};

template <typename T, typename = void>
struct HasMaskJaKo : std::false_type {};
template <typename T>
struct HasMaskJaKo<T, std::void_t<decltype(std::declval<T>().mask_ja_ko)>> : std::true_type {};

template <typename T>
void ConfigureE1PatchedParams(T& params) {
    params.use_gpu = false;
    params.use_itn = true;
    params.flash_attn = true;
    if constexpr (HasUseMmap<T>::value) {
        params.use_mmap = true;
    }
    if constexpr (HasSkipVad<T>::value) {
        params.skip_vad = true;
    }
    if constexpr (HasMaskJaKo<T>::value) {
        params.mask_ja_ko = true;
    }
}

std::string ResolveGgufPath(const AsrModelConfig& cfg) {
    std::error_code ec;
    if (!cfg.sv_model_path.empty() && fs::is_regular_file(cfg.sv_model_path, ec)) {
        return cfg.sv_model_path;
    }
    if (!cfg.model_dir.empty()) {
        const fs::path p(cfg.model_dir);
        if (fs::is_regular_file(p, ec)) {
            return p.string();
        }
        if (fs::is_directory(p, ec)) {
            for (const char* preferred : {"sense-voice-small-q4_k-ctc_q80.gguf",
                                          "sense-voice-small-q4_k.gguf",
                                          "sense-voice-small-q4_0.gguf"}) {
                const fs::path cand = p / preferred;
                if (fs::is_regular_file(cand, ec)) {
                    return cand.string();
                }
            }
            for (const auto& entry : fs::directory_iterator(p, ec)) {
                if (entry.is_regular_file(ec) && entry.path().extension() == ".gguf") {
                    return entry.path().string();
                }
            }
        }
    }
    return "";
}
#endif
}  // namespace

SenseVoiceCppBackend::~SenseVoiceCppBackend() {
    Shutdown();
}

void SenseVoiceCppBackend::Shutdown() {
#ifdef SOGOU_ENABLE_SENSEVOICE_CPP
    if (ctx_) {
        sense_voice_free(static_cast<sense_voice_context*>(ctx_));
        ctx_ = nullptr;
    }
#endif
}

bool SenseVoiceCppBackend::Initialize(const AsrModelConfig& config) {
    config_ = config;
#ifdef SOGOU_ENABLE_SENSEVOICE_CPP
    Shutdown();
    const std::string gguf_path = ResolveGgufPath(config);
    if (gguf_path.empty()) {
        return false;
    }
    model_name_ = fs::path(gguf_path).filename().string();

    sense_voice_context_params cparams = sense_voice_context_default_params();
    ConfigureE1PatchedParams(cparams);

    ctx_ = sense_voice_small_init_from_file_with_params(gguf_path.c_str(), cparams);
    return ctx_ != nullptr;
#else
    (void)config;
    return false;
#endif
}

std::string SenseVoiceCppBackend::DecodeUtterance(const float* samples,
                                                  size_t count,
                                                  const std::string& language) {
#ifdef SOGOU_ENABLE_SENSEVOICE_CPP
    if (!ctx_ || !samples || count == 0) {
        return "";
    }
    auto* ctx = static_cast<sense_voice_context*>(ctx_);
    if (!ctx->state) {
        return "";
    }

    sense_voice_full_params fparams =
        sense_voice_full_default_params(SENSE_VOICE_SAMPLING_GREEDY);
    fparams.n_threads = std::max(1, config_.num_threads);
    const std::string lang = language.empty() ? "auto" : language;
    fparams.language = lang.c_str();
    fparams.no_timestamps = true;
    fparams.single_segment = true;
    fparams.print_progress = false;
    fparams.print_timestamps = false;
    fparams.debug_mode = false;

    ctx->state->result_all.clear();
    ctx->state->segmentIDs.clear();

    sense_voice_segment seg;
    seg.t0 = 0;
    seg.t1 = count;
    seg.samples.assign(samples, samples + count);
    ctx->state->result_all.push_back(std::move(seg));
    ctx->state->segmentIDs.push_back(0);

    const int rc = sense_voice_batch_full(ctx, fparams);
    std::string raw;
    if (rc == 0 && !ctx->state->result_all.empty()) {
        const auto& tokens = ctx->state->result_all[0].tokens;
        for (size_t j = 0; j < tokens.size(); ++j) {
            const int id = tokens[j];
            if (id <= 0 || (j > 0 && tokens[j - 1] == id)) {
                continue;
            }
            auto it = ctx->vocab.id_to_token.find(id);
            if (it != ctx->vocab.id_to_token.end()) {
                raw += it->second;
            }
        }
    }

    ctx->state->result_all.clear();
    ctx->state->segmentIDs.clear();
    return TranscriptWriter::StripSenseVoiceTags(raw);
#else
    (void)samples;
    (void)count;
    (void)language;
    return "";
#endif
}

void SenseVoiceCppBackend::StartStream() {
    stream_buf_.clear();
    last_decoded_.clear();
    stream_finished_ = false;
}

void SenseVoiceCppBackend::AcceptWaveform(const float* samples, size_t count) {
    if (samples && count > 0) {
        stream_buf_.insert(stream_buf_.end(), samples, samples + count);
    }
}

void SenseVoiceCppBackend::InputFinished() {
    stream_finished_ = true;
}

bool SenseVoiceCppBackend::IsReadyToDecode() {
    return stream_finished_ && !stream_buf_.empty();
}

void SenseVoiceCppBackend::DecodeStep() {
    if (!IsReadyToDecode()) {
        return;
    }
    last_decoded_ = DecodeUtterance(stream_buf_.data(), stream_buf_.size(), config_.sv_language);
    stream_buf_.clear();
}

std::string SenseVoiceCppBackend::GetPartialResult() {
    return last_decoded_;
}

bool SenseVoiceCppBackend::IsEndpoint() {
    return stream_finished_ && !last_decoded_.empty();
}

void SenseVoiceCppBackend::ResetEndpoint() {
    stream_buf_.clear();
    last_decoded_.clear();
    stream_finished_ = false;
}

void SenseVoiceCppBackend::EndStream() {
    stream_buf_.clear();
    last_decoded_.clear();
    stream_finished_ = false;
}

}  // namespace sogou_e1
