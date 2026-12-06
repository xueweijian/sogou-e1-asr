#include "asr_backend.h"
#include "mock_asr_backend.h"
#include "sensevoice_cpp_backend.h"
#include "sherpa_ncnn_backend.h"
#include "sherpa_onnx_backend.h"

#include <filesystem>

namespace fs = std::filesystem;

namespace sogou_e1 {

namespace {
bool DirHasFilesWithExt(const std::string& dir, const std::string& ext) {
    std::error_code ec;
    if (dir.empty() || !fs::exists(dir, ec)) {
        return false;
    }
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.is_regular_file(ec) && entry.path().extension() == ext) {
            return true;
        }
    }
    return false;
}
}  // namespace

std::unique_ptr<IAsrBackend> CreateAsrBackend(const AsrModelConfig& config) {
    if (config.kind == AsrBackendKind::Mock) {
        return std::make_unique<MockAsrBackend>();
    }

    if (config.kind == AsrBackendKind::SherpaNcnn) {
#ifdef SOGOU_ENABLE_SHERPA_NCNN
        return std::make_unique<SherpaNcnnBackend>();
#else
        return std::make_unique<MockAsrBackend>();
#endif
    }

    if (config.kind == AsrBackendKind::SherpaOnnx) {
#ifdef SOGOU_ENABLE_SHERPA_ONNX
        return std::make_unique<SherpaOnnxBackend>();
#else
        return std::make_unique<MockAsrBackend>();
#endif
    }

    if (config.kind == AsrBackendKind::SenseVoiceCpp) {
#ifdef SOGOU_ENABLE_SENSEVOICE_CPP
        return std::make_unique<SenseVoiceCppBackend>();
#else
        return std::make_unique<MockAsrBackend>();
#endif
    }

    // Auto selection based on compiled SDKs & model files on disk.
#ifdef SOGOU_ENABLE_SENSEVOICE_CPP
    if (!config.sv_model_path.empty() || DirHasFilesWithExt(config.model_dir, ".gguf")) {
        return std::make_unique<SenseVoiceCppBackend>();
    }
#endif
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (DirHasFilesWithExt(config.model_dir, ".param")) {
        return std::make_unique<SherpaNcnnBackend>();
    }
#endif
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (DirHasFilesWithExt(config.model_dir, ".onnx")) {
        return std::make_unique<SherpaOnnxBackend>();
    }
#endif
#ifdef SOGOU_ENABLE_SHERPA_NCNN
    if (!config.model_dir.empty()) {
        auto b = std::make_unique<SherpaNcnnBackend>();
        if (b->Initialize(config)) {
            return b;
        }
    }
#endif
#ifdef SOGOU_ENABLE_SHERPA_ONNX
    if (!config.model_dir.empty()) {
        auto b = std::make_unique<SherpaOnnxBackend>();
        if (b->Initialize(config)) {
            return b;
        }
    }
#endif
    return std::make_unique<MockAsrBackend>();
}

}  // namespace sogou_e1
