#include "transcript_writer.h"

#include <cctype>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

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

bool IsAsciiAlpha(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool IsAsciiAlnum(char c) {
    return IsAsciiAlpha(c) || (c >= '0' && c <= '9');
}

bool IsAllUpperWord(const std::string& w) {
    bool has_alpha = false;
    for (char c : w) {
        if (c >= 'a' && c <= 'z') return false;
        if (c >= 'A' && c <= 'Z') has_alpha = true;
    }
    return has_alpha && w.size() >= 2;
}

std::string ToLowerAscii(const std::string& w) {
    std::string out = w;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string ToTitleAscii(const std::string& w) {
    std::string out = ToLowerAscii(w);
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') {
        out[0] = static_cast<char>(out[0] - 'a' + 'A');
    }
    return out;
}

std::string FormatEnglishWord(const std::string& word, bool sentence_start) {
    if (!IsAllUpperWord(word)) {
        return word;
    }

    static const std::unordered_map<std::string, std::string> kSpecialCase = {
        {"WIFI", "WiFi"}, {"IOS", "iOS"}, {"MACOS", "macOS"}, {"CMAKE", "CMake"}
    };
    auto sp = kSpecialCase.find(word);
    if (sp != kSpecialCase.end()) {
        return sp->second;
    }

    static const std::unordered_set<std::string> kUpperAcronyms = {
        "API", "CPU", "GPU", "NPU", "RAM", "ROM", "SSD", "USB", "HTTP", "HTTPS",
        "URL", "URI", "JSON", "HTML", "CSS", "CI", "CD", "ASR", "TTS", "VAD",
        "SDK", "NDK", "UI", "UX", "OS", "ADB", "OK", "ID", "IP", "DNS", "TCP",
        "UDP", "SSH", "RK3308", "E1", "WAV", "SRT", "TXT", "MP3", "PDF", "AI",
        "ML", "LLM", "NLP", "PC", "RTF", "RSS", "RTC", "NTP", "MIC", "PDM",
        "ALSA", "DSP", "FIR", "HPF", "AGC", "ITN", "OTA", "LED", "GPIO", "LVGL"
    };
    if (kUpperAcronyms.count(word) > 0) {
        return word;
    }

    static const std::unordered_set<std::string> kProperNouns = {
        "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY", "SUNDAY",
        "JANUARY", "FEBRUARY", "MARCH", "APRIL", "MAY", "JUNE",
        "JULY", "AUGUST", "SEPTEMBER", "OCTOBER", "NOVEMBER", "DECEMBER"
    };
    if (sentence_start || kProperNouns.count(word) > 0) {
        return ToTitleAscii(word);
    }
    return ToLowerAscii(word);
}

bool IsAsciiPunctChar(char c) {
    return c == '.' || c == ',' || c == '?' || c == '!' ||
           c == ';' || c == ':' || c == ')' || c == ']' || c == '"';
}

size_t Utf8CharLen(unsigned char lead) {
    if ((lead & 0x80) == 0) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

bool IsUtf8CjkLead(unsigned char lead) {
    return lead >= 0xE4 && lead <= 0xE9;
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

std::string TranscriptWriter::StripSenseVoiceTags(const std::string& raw_text) {
    std::string out;
    out.reserve(raw_text.size());
    size_t i = 0;
    while (i < raw_text.size()) {
        if (i + 1 < raw_text.size() && raw_text[i] == '<' && raw_text[i + 1] == '|') {
            const size_t close = raw_text.find("|>", i + 2);
            if (close != std::string::npos) {
                i = close + 2;
                continue;
            }
        }
        // SentencePiece word boundary U+2581 ('▁' = E2 96 81) -> ASCII space
        if (i + 2 < raw_text.size() &&
            static_cast<unsigned char>(raw_text[i]) == 0xE2 &&
            static_cast<unsigned char>(raw_text[i + 1]) == 0x96 &&
            static_cast<unsigned char>(raw_text[i + 2]) == 0x81) {
            out.push_back(' ');
            i += 3;
            continue;
        }
        out.push_back(raw_text[i]);
        ++i;
    }
    return TrimWhitespace(out);
}

std::string TranscriptWriter::FormatBilingualItn(const std::string& raw_text) {
    const std::string trimmed = StripSenseVoiceTags(raw_text);
    if (trimmed.empty()) {
        return "";
    }

    enum class TokenKind { None, Cjk, Word, Punct };
    std::string out;
    out.reserve(trimmed.size() + 16);

    TokenKind prev_kind = TokenKind::None;
    bool sentence_start = true;
    size_t i = 0;

    while (i < trimmed.size()) {
        const unsigned char c = static_cast<unsigned char>(trimmed[i]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++i;
            continue;
        }

        if (IsAsciiAlnum(static_cast<char>(c))) {
            size_t j = i + 1;
            while (j < trimmed.size() &&
                   (IsAsciiAlnum(trimmed[j]) || trimmed[j] == '\'' || trimmed[j] == '-')) {
                ++j;
            }
            const std::string word = trimmed.substr(i, j - i);
            const bool after_open_punct =
                !out.empty() &&
                (out.back() == '(' || out.back() == '[' || out.back() == '"' || out.back() == '/');
            if (prev_kind == TokenKind::Cjk || prev_kind == TokenKind::Word ||
                (prev_kind == TokenKind::Punct && !out.empty() && out.back() != ' ' &&
                 !after_open_punct)) {
                out.push_back(' ');
            }
            out += FormatEnglishWord(word, sentence_start);
            prev_kind = TokenKind::Word;
            sentence_start = false;
            i = j;
            continue;
        }

        if (c < 0x80) {
            // ASCII punctuation or symbol
            const char ch = static_cast<char>(c);
            if (!IsAsciiPunctChar(ch) && prev_kind == TokenKind::Cjk) {
                out.push_back(' ');
            }
            out.push_back(ch);
            prev_kind = TokenKind::Punct;
            if (ch == '.' || ch == '!' || ch == '?') {
                sentence_start = true;
            }
            ++i;
            continue;
        }

        const size_t len = std::min(Utf8CharLen(c), trimmed.size() - i);
        const std::string sym = trimmed.substr(i, len);
        const bool is_cjk = IsUtf8CjkLead(c);
        if (is_cjk) {
            if (prev_kind == TokenKind::Word) {
                out.push_back(' ');
            }
            out += sym;
            prev_kind = TokenKind::Cjk;
            sentence_start = false;
        } else {
            out += sym;
            prev_kind = TokenKind::Punct;
            if (sym == "。" || sym == "！" || sym == "？") {
                sentence_start = true;
            }
        }
        i += len;
    }

    return out;
}

std::string TranscriptWriter::FormatPauseText(const std::string& raw_text,
                                              uint64_t pause_ms,
                                              bool is_final_line) {
    std::string text = FormatBilingualItn(raw_text);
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
