#include "asr/asr_engine.h"
#include "core/app_state.h"
#include "core/audio_capture.h"
#include "core/escape_check.h"
#include "core/note_store.h"
#include "core/ring_buffer.h"
#include "core/thermal_governor.h"
#include "core/ui_bridge.h"

#ifdef SOGOU_ENABLE_HTTP
#include "http_server.h"
#endif

#ifdef SOGOU_ENABLE_UI
#include "e1_ui.h"
#endif

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace sogou_e1;

namespace {

std::atomic<bool> g_stop_requested{false};

void HandleSignal(int) {
    g_stop_requested.store(true, std::memory_order_release);
}

AsrBackendKind ParseBackend(const std::string& val) {
    if (val == "sensevoice" || val == "sensevoice-cpp") return AsrBackendKind::SenseVoiceCpp;
    if (val == "ncnn" || val == "sherpa-ncnn") return AsrBackendKind::SherpaNcnn;
    if (val == "onnx" || val == "sherpa-onnx") return AsrBackendKind::SherpaOnnx;
    if (val == "mock") return AsrBackendKind::Mock;
    return AsrBackendKind::Auto;
}

std::string ReadModeConf(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) return "";
    std::string mode;
    std::getline(ifs, mode);
    while (!mode.empty() && (mode.back() == '\r' || mode.back() == '\n' || mode.back() == ' ')) {
        mode.pop_back();
    }
    return mode;
}

bool WriteModeConf(const std::string& path, const std::string& mode) {
    std::error_code ec;
    const fs::path p(path);
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs << mode << "\n";
    ofs.flush();
    return ofs.good();
}

// Lightweight parser for /mnt/sdcard/models/config.json (avoids heavy JSON deps).
void LoadSimpleConfigFile(const std::string& path, AppConfig& cfg) {
    std::ifstream ifs(path);
    if (!ifs) {
        return;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    const std::string text = oss.str();

    auto extract_str = [&](const std::string& key, std::string& out) {
        const std::string pat = "\"" + key + "\"";
        const size_t kpos = text.find(pat);
        if (kpos == std::string::npos) return;
        const size_t colon = text.find(':', kpos + pat.size());
        if (colon == std::string::npos) return;
        const size_t q1 = text.find('"', colon + 1);
        if (q1 == std::string::npos) return;
        const size_t q2 = text.find('"', q1 + 1);
        if (q2 == std::string::npos) return;
        out = text.substr(q1 + 1, q2 - q1 - 1);
    };

    auto extract_int = [&](const std::string& key, int& out) {
        const std::string pat = "\"" + key + "\"";
        const size_t kpos = text.find(pat);
        if (kpos == std::string::npos) return;
        const size_t colon = text.find(':', kpos + pat.size());
        if (colon == std::string::npos) return;
        const size_t start = text.find_first_of("-0123456789", colon + 1);
        if (start == std::string::npos) return;
        try {
            out = std::stoi(text.substr(start));
        } catch (...) {
        }
    };

    auto extract_bool = [&](const std::string& key, bool& out) {
        const std::string pat = "\"" + key + "\"";
        const size_t kpos = text.find(pat);
        if (kpos == std::string::npos) return;
        const size_t colon = text.find(':', kpos + pat.size());
        if (colon == std::string::npos) return;
        const size_t start = text.find_first_not_of(" \t\r\n", colon + 1);
        if (start == std::string::npos) return;
        if (text.compare(start, 4, "true") == 0) out = true;
        else if (text.compare(start, 5, "false") == 0) out = false;
    };

    std::string backend_str;
    extract_str("asr_backend", backend_str);
    if (!backend_str.empty()) {
        cfg.asr_backend = ParseBackend(backend_str);
    }
    extract_str("asr_model_dir", cfg.asr_model_dir);
    extract_str("sv_model_path", cfg.sv_model_path);
    extract_str("sv_language", cfg.sv_language);
    extract_str("engine_mode", cfg.engine_mode);
    extract_str("ncnn_chunk", cfg.ncnn_chunk_dir);
    extract_str("notes_dir", cfg.notes_dir);
    extract_str("models_dir", cfg.models_dir);
    extract_str("alsa_device", cfg.alsa_device);
    extract_int("asr_threads", cfg.asr_threads);
    std::string mic_mode_str;
    extract_str("mic_mode", mic_mode_str);
    if (mic_mode_str == "omni") cfg.mic_mode = MicMode::OmniCh0;
    else if (mic_mode_str == "top") cfg.mic_mode = MicMode::TopCh6;
    else if (mic_mode_str == "dual-top") cfg.mic_mode = MicMode::DualTopCh6Ch7;
    extract_bool("dual_mic_mix", cfg.dual_mic_mix);
    extract_bool("archive_raw_8ch_wav", cfg.archive_raw_8ch_wav);
}

std::string AutoDiscoverModelDir(const std::string& models_dir, AsrBackendKind kind) {
    std::error_code ec;
    if (!fs::exists(models_dir, ec)) {
        return "";
    }
#ifdef SOGOU_ENABLE_SENSEVOICE_CPP
    if (kind == AsrBackendKind::Auto || kind == AsrBackendKind::SenseVoiceCpp) {
        const fs::path sv_dir = fs::path(models_dir) / "sensevoice-gguf";
        if (fs::exists(sv_dir, ec) && fs::is_directory(sv_dir, ec)) {
            return sv_dir.string();
        }
    }
#endif
    // Prefer sherpa-ncnn bilingual zipformer when streaming or Auto without SenseVoice.
    if (kind == AsrBackendKind::Auto || kind == AsrBackendKind::SherpaNcnn) {
        const fs::path preferred =
            fs::path(models_dir) / "sherpa-ncnn-streaming-zipformer-small-bilingual-zh-en-2023-02-16";
        if (fs::exists(preferred, ec) && fs::is_directory(preferred, ec)) {
            return preferred.string();
        }
    }
    for (const auto& entry : fs::directory_iterator(models_dir, ec)) {
        if (!entry.is_directory(ec)) continue;
        const std::string name = entry.path().filename().string();
        if (kind == AsrBackendKind::SherpaNcnn && name.find("ncnn") != std::string::npos) {
            return entry.path().string();
        }
        if (kind == AsrBackendKind::SherpaOnnx && name.find("onnx") != std::string::npos) {
            return entry.path().string();
        }
        if (kind == AsrBackendKind::Auto &&
            (name.find("zipformer") != std::string::npos ||
             name.find("emformer") != std::string::npos ||
             name.find("sherpa") != std::string::npos)) {
            return entry.path().string();
        }
    }
    return "";
}

void PrintUsage(const char* argv0) {
    std::cout << "Usage: " << argv0 << " [options]\n"
              << "  --check-escape-key <ms>  Check if MARK key is held for <ms> and exit 42\n"
              << "  --config <path>          Config file path (default /mnt/sdcard/models/config.json)\n"
              << "  --notes-dir <dir>        Notes directory (default /mnt/sdcard/notes)\n"
              << "  --models-dir <dir>       Models directory (default /mnt/sdcard/models)\n"
              << "  --model <dir>            Explicit ASR model directory\n"
              << "  --backend <kind>         auto | sensevoice | ncnn | onnx | mock\n"
              << "  --sv-model <gguf>        SenseVoice GGUF model path\n"
              << "  --lang <auto|zh|yue|en>  SenseVoice language (default auto)\n"
              << "  --mode <sensevoice|stream> Engine mode label\n"
              << "  --chunk <64|96>          sherpa-ncnn encoder chunk subdir (default 64)\n"
              << "  --threads <n>            ASR CPU threads (default 4)\n"
              << "  --mic-mode <mode>        omni (ch0, default) | top (ch6) | dual-top (ch6+ch7)\n"
              << "  --dual-mic               Alias for --mic-mode dual-top\n"
              << "  --raw-8ch-wav            Archive raw 48kHz/8ch/S32_LE WAV instead of 16kHz mono\n"
              << "  --alsa-device <dev>      ALSA PCM device (default hw:2,0)\n"
              << "  --mock-audio [wav]       Use WAV file or synthetic signal instead of ALSA\n"
              << "  --headless               Run without LVGL display loop\n"
              << "  --http-port <port>       WiFi HTTP export port (default 8080)\n"
              << "  --http-on                Start HTTP export server on boot\n"
              << "  --smoke-sec <sec>        Run automated timed smoke cycle and exit 0\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    AppConfig config;
    std::string config_path = "/mnt/sdcard/models/config.json";
    int smoke_sec = 0;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            PrintUsage(argv[0]);
            return 0;
        }
        if (arg == "--check-escape-key") {
            uint32_t hold_ms = 3000;
            if (i + 1 < argc) {
                hold_ms = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            }
            return CheckPhysicalEscapeKeyHeld(hold_ms) ? 42 : 0;
        }
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        }
    }

    LoadSimpleConfigFile(config_path, config);

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            ++i;
        } else if (arg == "--notes-dir" && i + 1 < argc) {
            config.notes_dir = argv[++i];
        } else if (arg == "--models-dir" && i + 1 < argc) {
            config.models_dir = argv[++i];
        } else if (arg == "--model" && i + 1 < argc) {
            config.asr_model_dir = argv[++i];
        } else if (arg == "--backend" && i + 1 < argc) {
            config.asr_backend = ParseBackend(argv[++i]);
        } else if (arg == "--sv-model" && i + 1 < argc) {
            config.sv_model_path = argv[++i];
        } else if (arg == "--lang" && i + 1 < argc) {
            config.sv_language = argv[++i];
        } else if (arg == "--mode" && i + 1 < argc) {
            config.engine_mode = argv[++i];
        } else if (arg == "--chunk" && i + 1 < argc) {
            config.ncnn_chunk_dir = argv[++i];
        } else if (arg == "--threads" && i + 1 < argc) {
            config.asr_threads = std::max(1, std::atoi(argv[++i]));
        } else if (arg == "--mic-mode" && i + 1 < argc) {
            const std::string m = argv[++i];
            if (m == "omni") config.mic_mode = MicMode::OmniCh0;
            else if (m == "top") config.mic_mode = MicMode::TopCh6;
            else if (m == "dual-top") config.mic_mode = MicMode::DualTopCh6Ch7;
        } else if (arg == "--dual-mic") {
            config.dual_mic_mix = true;
            config.mic_mode = MicMode::DualTopCh6Ch7;
        } else if (arg == "--raw-8ch-wav") {
            config.archive_raw_8ch_wav = true;
        } else if (arg == "--alsa-device" && i + 1 < argc) {
            config.alsa_device = argv[++i];
        } else if (arg == "--mock-audio") {
            config.use_mock_audio = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                config.mock_wav_path = argv[++i];
            }
        } else if (arg == "--headless") {
            config.headless_ui = true;
        } else if (arg == "--http-port" && i + 1 < argc) {
            config.http_port = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--http-on") {
            config.auto_start_http = true;
        } else if (arg == "--smoke-sec" && i + 1 < argc) {
            smoke_sec = std::atoi(argv[++i]);
        }
    }

    const std::string mode_from_file = ReadModeConf(config.mode_conf_path);
    if (!mode_from_file.empty()) {
        config.engine_mode = mode_from_file;
    }
#ifdef SOGOU_ENABLE_SENSEVOICE_CPP
    config.engine_mode = "sensevoice";
    if (config.asr_backend == AsrBackendKind::Auto) {
        config.asr_backend = AsrBackendKind::SenseVoiceCpp;
    }
#elif defined(SOGOU_ENABLE_SHERPA_NCNN) || defined(SOGOU_ENABLE_SHERPA_ONNX)
    config.engine_mode = "stream";
#endif

    if (config.asr_model_dir.empty()) {
        config.asr_model_dir = AutoDiscoverModelDir(config.models_dir, config.asr_backend);
    }

    std::signal(SIGINT, HandleSignal);
    std::signal(SIGTERM, HandleSignal);

    std::error_code ec;
    fs::create_directories(config.notes_dir, ec);

    UiBridge ui_bridge;
    NoteStore note_store(config.notes_dir);
    AudioRingBuffer<int16_t> asr_ring(480000);  // 30s @ 16kHz (~960 KB)
    AudioCapturePipeline audio_pipeline(asr_ring, ui_bridge);
    AsrEngine asr_engine(asr_ring, ui_bridge);
    ThermalGovernor thermal_governor(ui_bridge, note_store, config);

#ifdef SOGOU_ENABLE_HTTP
    HttpExportServer http_server(ui_bridge, config.notes_dir, config.http_port);
#endif

    std::mutex session_mutex;
    std::string active_note_id;

    auto start_recording = [&]() -> bool {
        std::lock_guard<std::mutex> lock(session_mutex);
        if (audio_pipeline.IsRunning()) {
            return true;
        }
        const std::string note_id = note_store.GenerateNoteId();
        const fs::path base = fs::path(config.notes_dir) / note_id;
        const std::string wav_path = base.string() + ".wav";
        const std::string txt_path = base.string() + ".txt";
        const std::string srt_path = base.string() + ".srt";

        ui_bridge.ResetTranscript();
        ui_bridge.SetRecordingState(RecordingState::Starting, note_id);
        thermal_governor.SetRecordingActive(true);

        if (!asr_engine.StartSession(txt_path, srt_path)) {
            ui_bridge.NotifyError("ASR session start warning (recording continues)");
        }
        if (!audio_pipeline.Start(config, wav_path)) {
            asr_engine.StopSession(500);
            thermal_governor.SetRecordingActive(false);
            ui_bridge.SetRecordingState(RecordingState::Error, "");
            return false;
        }

        active_note_id = note_id;
        ui_bridge.SetRecordingState(RecordingState::Recording, note_id);
        return true;
    };

    auto stop_recording = [&]() -> bool {
        std::lock_guard<std::mutex> lock(session_mutex);
        if (!audio_pipeline.IsRunning() && active_note_id.empty()) {
            return false;
        }
        ui_bridge.SetRecordingState(RecordingState::Stopping, active_note_id);
        audio_pipeline.Stop();
        asr_engine.StopSession(30000);
        thermal_governor.SetRecordingActive(false);
        active_note_id.clear();
        ui_bridge.SetRecordingState(RecordingState::Idle, "");
        ui_bridge.NotifyNotesListChanged();
        return true;
    };

    auto add_bookmark = [&]() -> bool {
        if (!audio_pipeline.IsRunning()) {
            return false;
        }
        const uint64_t elapsed_ms = audio_pipeline.ElapsedMs();
        asr_engine.AddBookmark(elapsed_ms);
        return true;
    };

    UiBridge::CommandHandlers handlers;
    handlers.on_start_recording = start_recording;
    handlers.on_stop_recording = stop_recording;
    handlers.on_add_bookmark = add_bookmark;
    handlers.on_list_notes = [&]() { return note_store.ListNotes(); };
    handlers.on_get_note_detail = [&](const std::string& id) {
        return note_store.GetNoteDetail(id);
    };
    handlers.on_delete_note = [&](const std::string& id) {
        return note_store.DeleteNote(id);
    };
    handlers.on_set_http_export = [&](bool enabled) -> bool {
#ifdef SOGOU_ENABLE_HTTP
        if (enabled) {
            const bool ok = http_server.Start(config.http_port);
            ui_bridge.UpdateHttpStatus(ok, http_server.Port(), http_server.LocalIp());
            return ok;
        }
        http_server.Stop();
        ui_bridge.UpdateHttpStatus(false, config.http_port, "");
        return true;
#else
        (void)enabled;
        return false;
#endif
    };
    handlers.on_sync_rtc = [&](int64_t epoch_sec) -> bool {
#ifdef SOGOU_ENABLE_HTTP
        const bool ok = HttpExportServer::SyncSystemClock(epoch_sec);
        thermal_governor.EvaluateOnce();
        return ok;
#else
        (void)epoch_sec;
        return false;
#endif
    };
    handlers.on_factory_restore_and_reboot = [&]() -> bool {
        stop_recording();
        std::ofstream flag(config.factory_restore_flag, std::ios::binary);
        if (flag) {
            flag << "disabled_by_user\n";
            flag.close();
        }
#ifndef _WIN32
        ::sync();
        if (std::system("reboot") == 0) {
            return true;
        }
#endif
        g_stop_requested.store(true, std::memory_order_release);
        return true;
    };
    handlers.on_set_engine_mode = [&](const std::string& mode) -> bool {
        if (mode != "sensevoice" && mode != "stream") {
            return false;
        }
        if (!WriteModeConf(config.mode_conf_path, mode)) {
            return false;
        }
        // Clean exit (rc=0) lets SogouE1 wrapper + inittab respawn immediately into new engine.
        if (mode != config.engine_mode) {
            g_stop_requested.store(true, std::memory_order_release);
        }
        return true;
    };
    handlers.on_set_sv_language = [&](const std::string& lang) -> bool {
        if (lang != "auto" && lang != "zh" && lang != "yue" && lang != "en") {
            return false;
        }
        config.sv_language = lang;
        asr_engine.SetSvLanguage(lang);
        return true;
    };
    handlers.on_hardware_key = [&](HardwareKey key, bool pressed) {
        if (!pressed) return;
        switch (key) {
            case HardwareKey::Rec:
                ui_bridge.RequestToggleRecording();
                break;
            case HardwareKey::Stop:
                stop_recording();
                break;
            case HardwareKey::Mark:
                add_bookmark();
                break;
            default:
                break;
        }
    };

    ui_bridge.SetCommandHandlers(std::move(handlers));

    // Pre-warm ASR at boot (loads/mmaps model once, sleeps at 0% CPU until REC).
    asr_engine.SetDecodeBusyCallback([&](bool busy) {
        thermal_governor.SetAsrDecodingBusy(busy);
    });
    asr_engine.Prewarm(config);
    ui_bridge.UpdateEngineConfigStatus(config.engine_mode, config.sv_language);
    thermal_governor.Start([&](bool throttled, bool pause_asr) {
        asr_engine.SetThermalThrottle(throttled, pause_asr);
    });

    if (config.auto_start_http) {
        ui_bridge.SetHttpExportEnabled(true);
    }

    if (smoke_sec > 0) {
        ui_bridge.RequestStartRecording();
        std::this_thread::sleep_for(std::chrono::seconds(smoke_sec));
        ui_bridge.RequestAddBookmark();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        ui_bridge.RequestStopRecording();
    } else {
#ifdef SOGOU_ENABLE_UI
        if (!config.headless_ui) {
            UiHalConfig hal_cfg;
            hal_cfg.backend = DisplayBackendKind::Auto;
            E1UiApp ui_app(ui_bridge, hal_cfg);
            if (ui_app.Init()) {
                ui_app.RunLoop(g_stop_requested);
                ui_app.Shutdown();
            } else {
                std::cerr << "UI Init failed, running headless loop.\n";
                while (!g_stop_requested.load(std::memory_order_acquire)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
        } else {
            while (!g_stop_requested.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
#else
        while (!g_stop_requested.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
#endif
    }

    stop_recording();
#ifdef SOGOU_ENABLE_HTTP
    http_server.Stop();
#endif
    thermal_governor.Stop();
    asr_engine.Shutdown();
    return 0;
}
