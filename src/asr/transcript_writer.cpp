#include "transcript_writer.h"

#include <filesystem>
#include <iomanip>
#include <sstream>

namespace fs = std::filesystem;

namespace sogou_e1 {

namespace {
std::string TrimWhitespace(const std::string& s) {
    const size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return "";
    }
    const size_t last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}
}  // namespace

TranscriptWriter::~TranscriptWriter() {
    Close();
}

bool TranscriptWriter::Open(const std::string& txt_path, const std::string& srt_path) {
    Close();
    std::error_code ec;
    if (!txt_path.empty()) {
        const fs::path p(txt_path);
        if (p.has_parent_path()) {
            fs::create_directories(p.parent_path(), ec);
        }
        txt_fp_ = std::fopen(txt_path.c_str(), "wb");
    }
    if (!srt_path.empty()) {
        const fs::path p(srt_path);
        if (p.has_parent_path()) {
            fs::create_directories(p.parent_path(), ec);
        }
        srt_fp_ = std::fopen(srt_path.c_str(), "wb");
    }
    srt_index_ = 1;
    line_open_ = false;
    return txt_fp_ != nullptr || srt_fp_ != nullptr;
}

void TranscriptWriter::Close() {
    if (txt_fp_) {
        if (line_open_) {
            std::fputc('\n', txt_fp_);
            line_open_ = false;
        }
        std::fflush(txt_fp_);
        std::fclose(txt_fp_);
        txt_fp_ = nullptr;
    }
    if (srt_fp_) {
        std::fflush(srt_fp_);
        std::fclose(srt_fp_);
        srt_fp_ = nullptr;
    }
}

bool TranscriptWriter::ContainsCjk(const std::string& s) {
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        // UTF-8 CJK Unified Ideographs typically start with 0xE4..0xE9
        if (c >= 0xE4 && c <= 0xE9) {
            return true;
        }
    }
    return false;
}

bool TranscriptWriter::EndsWithPunctuation(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    const char back = s.back();
    if (back == '.' || back == ',' || back == '?' || back == '!' ||
        back == ';' || back == ':') {
        return true;
    }
    static const char* kUtf8Punct[] = {"。", "，", "？", "！", "；", "：", "、"};
    for (const char* p : kUtf8Punct) {
        const std::string ps(p);
        if (s.size() >= ps.size() &&
            s.compare(s.size() - ps.size(), ps.size(), ps) == 0) {
            return true;
        }
    }
    return false;
}

std::string TranscriptWriter::FormatPauseText(const std::string& raw_text,
                                              uint64_t pause_ms,
                                              bool is_final_line) {
    std::string text = TrimWhitespace(raw_text);
    if (text.empty()) {
        return "";
    }
    const bool cjk = ContainsCjk(text);

    if (!EndsWithPunctuation(text)) {
        if (is_final_line || pause_ms > 1000) {
            text += cjk ? "。" : ".";
        } else if (pause_ms >= 400 && pause_ms <= 800) {
            text += cjk ? "，" : ", ";
        }
    }
    return text;
}

std::string TranscriptWriter::FormatBookmarkLabel(uint64_t offset_ms) {
    const uint64_t total_sec = offset_ms / 1000ULL;
    const uint64_t mins = total_sec / 60ULL;
    const uint64_t secs = total_sec % 60ULL;
    std::ostringstream oss;
    oss << "[★ " << std::setw(2) << std::setfill('0') << mins << ":"
        << std::setw(2) << std::setfill('0') << secs << "]";
    return oss.str();
}

std::string TranscriptWriter::FormatSrtTime(uint64_t ms) {
    const uint64_t hours = ms / 3600000ULL;
    const uint64_t mins = (ms % 3600000ULL) / 60000ULL;
    const uint64_t secs = (ms % 60000ULL) / 1000ULL;
    const uint64_t millis = ms % 1000ULL;
    std::ostringstream oss;
    oss << std::setw(2) << std::setfill('0') << hours << ":"
        << std::setw(2) << std::setfill('0') << mins << ":"
        << std::setw(2) << std::setfill('0') << secs << ","
        << std::setw(3) << std::setfill('0') << millis;
    return oss.str();
}

void TranscriptWriter::WriteSegment(uint64_t start_ms,
                                    uint64_t end_ms,
                                    const std::string& text,
                                    bool end_paragraph) {
    const std::string clean = TrimWhitespace(text);
    if (clean.empty()) {
        return;
    }

    if (txt_fp_) {
        std::fwrite(clean.data(), 1, clean.size(), txt_fp_);
        if (end_paragraph) {
            std::fputc('\n', txt_fp_);
            line_open_ = false;
        } else {
            line_open_ = true;
        }
        std::fflush(txt_fp_);
    }

    if (srt_fp_) {
        const uint64_t safe_end = (end_ms > start_ms) ? end_ms : (start_ms + 500ULL);
        std::ostringstream oss;
        oss << srt_index_++ << "\n"
            << FormatSrtTime(start_ms) << " --> " << FormatSrtTime(safe_end) << "\n"
            << clean << "\n\n";
        const std::string cue = oss.str();
        std::fwrite(cue.data(), 1, cue.size(), srt_fp_);
        std::fflush(srt_fp_);
    }
}

std::string TranscriptWriter::WriteBookmark(uint64_t offset_ms) {
    const std::string label = FormatBookmarkLabel(offset_ms);
    if (txt_fp_) {
        if (line_open_) {
            std::fputc('\n', txt_fp_);
            line_open_ = false;
        }
        const std::string line = label + "\n";
        std::fwrite(line.data(), 1, line.size(), txt_fp_);
        std::fflush(txt_fp_);
    }
    if (srt_fp_) {
        std::ostringstream oss;
        oss << srt_index_++ << "\n"
            << FormatSrtTime(offset_ms) << " --> " << FormatSrtTime(offset_ms + 1000ULL) << "\n"
            << label << "\n\n";
        const std::string cue = oss.str();
        std::fwrite(cue.data(), 1, cue.size(), srt_fp_);
        std::fflush(srt_fp_);
    }
    return label;
}

}  // namespace sogou_e1
