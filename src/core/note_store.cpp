#include "note_store.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>

namespace fs = std::filesystem;

namespace sogou_e1 {

namespace {
uint32_t ReadU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint16_t ReadU16LE(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

std::string ReadFileUtf8(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return "";
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::string ExtractPreviewTitle(const std::string& text, const std::string& fallback) {
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        // Trim leading whitespace
        size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos) {
            continue;
        }
        std::string trimmed = line.substr(start);
        if (trimmed.size() > 48) {
            // Safe UTF-8 truncation: avoid splitting multi-byte UTF-8 sequence.
            size_t cut = 48;
            while (cut > 0 && (static_cast<unsigned char>(trimmed[cut]) & 0xC0) == 0x80) {
                --cut;
            }
            return trimmed.substr(0, cut) + "...";
        }
        return trimmed;
    }
    return fallback;
}
}  // namespace

NoteStore::NoteStore(std::string notes_dir) : notes_dir_(std::move(notes_dir)) {}

bool NoteStore::IsSafeNoteId(const std::string& note_id) {
    if (note_id.empty()) {
        return false;
    }
    if (note_id.find("..") != std::string::npos ||
        note_id.find('/') != std::string::npos ||
        note_id.find('\\') != std::string::npos) {
        return false;
    }
    return true;
}

uint64_t NoteStore::ReadWavDurationMs(const std::string& wav_path) {
    std::ifstream ifs(wav_path, std::ios::binary);
    if (!ifs) {
        return 0;
    }
    uint8_t hdr[12]{};
    if (!ifs.read(reinterpret_cast<char*>(hdr), 12)) {
        return 0;
    }
    if (std::string(reinterpret_cast<char*>(hdr), 4) != "RIFF" ||
        std::string(reinterpret_cast<char*>(hdr + 8), 4) != "WAVE") {
        return 0;
    }

    uint32_t byte_rate = 0;
    uint32_t data_size = 0;
    uint8_t chunk_hdr[8]{};
    while (ifs.read(reinterpret_cast<char*>(chunk_hdr), 8)) {
        const std::string id(reinterpret_cast<char*>(chunk_hdr), 4);
        const uint32_t sz = ReadU32LE(chunk_hdr + 4);
        if (id == "fmt " && sz >= 16) {
            uint8_t fmt[16]{};
            if (!ifs.read(reinterpret_cast<char*>(fmt), 16)) break;
            (void)ReadU16LE(fmt + 0);
            byte_rate = ReadU32LE(fmt + 8);
            if (sz > 16) {
                ifs.seekg(sz - 16, std::ios::cur);
            }
        } else if (id == "data") {
            data_size = sz;
            break;
        } else {
            ifs.seekg(sz + (sz & 1), std::ios::cur);
        }
    }

    if (byte_rate == 0 || data_size == 0) {
        return 0;
    }
    return (static_cast<uint64_t>(data_size) * 1000ULL) / static_cast<uint64_t>(byte_rate);
}

std::vector<BookmarkEntry> NoteStore::ParseBookmarksFromText(const std::string& text) {
    std::vector<BookmarkEntry> out;
    const std::string prefix = "[★ ";
    size_t pos = 0;
    while ((pos = text.find(prefix, pos)) != std::string::npos) {
        const size_t close = text.find(']', pos + prefix.size());
        if (close == std::string::npos) {
            break;
        }
        const std::string time_str = text.substr(pos + prefix.size(), close - (pos + prefix.size()));
        const size_t colon = time_str.find(':');
        if (colon != std::string::npos) {
            try {
                const uint64_t mins = std::stoull(time_str.substr(0, colon));
                const uint64_t secs = std::stoull(time_str.substr(colon + 1));
                BookmarkEntry b;
                b.offset_ms = (mins * 60ULL + secs) * 1000ULL;
                b.label = text.substr(pos, close - pos + 1);
                out.push_back(std::move(b));
            } catch (...) {
            }
        }
        pos = close + 1;
    }
    return out;
}

std::vector<NoteSummary> NoteStore::ListNotes() const {
    std::error_code ec;
    if (!fs::exists(notes_dir_, ec)) {
        return {};
    }

    std::map<std::string, NoteSummary> by_id;
    for (const auto& entry : fs::directory_iterator(notes_dir_, ec)) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const fs::path p = entry.path();
        const std::string ext = p.extension().string();
        if (ext != ".wav" && ext != ".txt" && ext != ".srt") {
            continue;
        }
        const std::string id = p.stem().string();
        if (!IsSafeNoteId(id)) {
            continue;
        }

        auto& note = by_id[id];
        note.id = id;
        note.title = id;

        const uint64_t fsize = entry.file_size(ec);
        auto ftime = entry.last_write_time(ec);
        if (!ec) {
            auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
            const int64_t epoch = std::chrono::duration_cast<std::chrono::seconds>(
                                      sctp.time_since_epoch())
                                      .count();
            if (epoch > note.created_epoch_sec) {
                note.created_epoch_sec = epoch;
            }
        }

        if (ext == ".wav") {
            note.has_wav = true;
            note.wav_path = p.string();
            note.wav_size_bytes = fsize;
            note.duration_ms = ReadWavDurationMs(note.wav_path);
        } else if (ext == ".txt") {
            note.has_txt = true;
            note.txt_path = p.string();
            note.txt_size_bytes = fsize;
        } else if (ext == ".srt") {
            note.has_srt = true;
            note.srt_path = p.string();
            note.srt_size_bytes = fsize;
        }
    }

    std::vector<NoteSummary> result;
    result.reserve(by_id.size());
    for (auto& kv : by_id) {
        if (kv.second.has_txt) {
            const std::string txt = ReadFileUtf8(kv.second.txt_path);
            kv.second.title = ExtractPreviewTitle(txt, kv.second.id);
        }
        result.push_back(std::move(kv.second));
    }

    // Sort newest first by ID (YYYYMMDD_HHMMSS).
    std::sort(result.begin(), result.end(), [](const NoteSummary& a, const NoteSummary& b) {
        return a.id > b.id;
    });
    return result;
}

std::optional<NoteDetail> NoteStore::GetNoteDetail(const std::string& note_id) const {
    if (!IsSafeNoteId(note_id)) {
        return std::nullopt;
    }

    const fs::path base = fs::path(notes_dir_) / note_id;
    const fs::path wav_p = fs::path(base.string() + ".wav");
    const fs::path txt_p = fs::path(base.string() + ".txt");
    const fs::path srt_p = fs::path(base.string() + ".srt");

    std::error_code ec;
    const bool has_wav = fs::exists(wav_p, ec);
    const bool has_txt = fs::exists(txt_p, ec);
    const bool has_srt = fs::exists(srt_p, ec);
    if (!has_wav && !has_txt && !has_srt) {
        return std::nullopt;
    }

    NoteDetail detail;
    detail.summary.id = note_id;
    detail.summary.title = note_id;
    detail.summary.has_wav = has_wav;
    detail.summary.has_txt = has_txt;
    detail.summary.has_srt = has_srt;

    if (has_wav) {
        detail.summary.wav_path = wav_p.string();
        detail.summary.wav_size_bytes = fs::file_size(wav_p, ec);
        detail.summary.duration_ms = ReadWavDurationMs(detail.summary.wav_path);
    }
    if (has_txt) {
        detail.summary.txt_path = txt_p.string();
        detail.summary.txt_size_bytes = fs::file_size(txt_p, ec);
        detail.full_text = ReadFileUtf8(detail.summary.txt_path);
        detail.summary.title = ExtractPreviewTitle(detail.full_text, note_id);
        detail.bookmarks = ParseBookmarksFromText(detail.full_text);
    }
    if (has_srt) {
        detail.summary.srt_path = srt_p.string();
        detail.summary.srt_size_bytes = fs::file_size(srt_p, ec);
    }
    return detail;
}

bool NoteStore::DeleteNote(const std::string& note_id) const {
    if (!IsSafeNoteId(note_id)) {
        return false;
    }
    std::error_code ec;
    bool deleted_any = false;
    for (const char* ext : {".wav", ".txt", ".srt"}) {
        const fs::path p = fs::path(notes_dir_) / (note_id + ext);
        if (fs::exists(p, ec)) {
            if (fs::remove(p, ec)) {
                deleted_any = true;
            }
        }
    }
    return deleted_any;
}

std::string NoteStore::GenerateNoteId() const {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_now{};
#ifdef _WIN32
    localtime_s(&tm_now, &t);
#else
    localtime_r(&t, &tm_now);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_now, "%Y%m%d_%H%M%S");
    const std::string base = oss.str();

    std::error_code ec;
    if (!fs::exists(fs::path(notes_dir_) / (base + ".wav"), ec) &&
        !fs::exists(fs::path(notes_dir_) / (base + ".txt"), ec)) {
        return base;
    }
    for (int i = 1; i < 100; ++i) {
        const std::string candidate = base + "_" + std::to_string(i);
        if (!fs::exists(fs::path(notes_dir_) / (candidate + ".wav"), ec) &&
            !fs::exists(fs::path(notes_dir_) / (candidate + ".txt"), ec)) {
            return candidate;
        }
    }
    return base;
}

bool NoteStore::IsRtcValid() {
    const std::time_t t = std::time(nullptr);
    std::tm tm_now{};
#ifdef _WIN32
    localtime_s(&tm_now, &t);
#else
    localtime_r(&t, &tm_now);
#endif
    return (tm_now.tm_year + 1900) >= 2024;
}

uint64_t NoteStore::GetFreeStorageMb() const {
    std::error_code ec;
    fs::path p(notes_dir_);
    if (!fs::exists(p, ec) && p.has_parent_path()) {
        p = p.parent_path();
    }
    const auto space = fs::space(p, ec);
    if (ec) {
        return 0;
    }
    return static_cast<uint64_t>(space.available / (1024ULL * 1024ULL));
}

}  // namespace sogou_e1
