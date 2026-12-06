#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace sogou_e1 {

// Real-time .txt and .srt writer with pause-based punctuation/line-break formatting
// and [★ mm:ss] timestamp bookmarking.
class TranscriptWriter {
public:
    TranscriptWriter() = default;
    ~TranscriptWriter();

    TranscriptWriter(const TranscriptWriter&) = delete;
    TranscriptWriter& operator=(const TranscriptWriter&) = delete;

    bool Open(const std::string& txt_path, const std::string& srt_path);
    void Close();
    bool IsOpen() const { return txt_fp_ != nullptr || srt_fp_ != nullptr; }

    // Strips SenseVoice special tags (<|zh|>, <|en|>, <|yue|>, <|NEUTRAL|>, <|Speech|>,
    // <|withitn|>, etc.) and SentencePiece '▁' prefixes.
    static std::string StripSenseVoiceTags(const std::string& raw_text);

    // Zero-CPU bilingual ITN: CJK-English spacing + readable casing
    // (preserves acronyms like API/CPU/GPU/RAM/USB/WiFi/HTTP/CI/CD/ASR/SDK/UI/OS/ADB/OK,
    // formats regular uppercase words like MONDAY -> Monday or TODAY -> today).
    static std::string FormatBilingualItn(const std::string& raw_text);

    // Formats partial/final utterance text with ITN + pause rules:
    //   - 400-800 ms pause: mid-sentence comma/space
    //   - >1000 ms pause or endpoint: sentence-ending punctuation + newline
    static std::string FormatPauseText(const std::string& raw_text,
                                       uint64_t pause_ms,
                                       bool is_final_line);

    static std::string FormatBookmarkLabel(uint64_t offset_ms);

    // Writes a finalized utterance segment to .txt and .srt and flushes to disk.
    void WriteSegment(uint64_t start_ms,
                      uint64_t end_ms,
                      const std::string& text,
                      bool end_paragraph = true);

    // Writes a [★ mm:ss] timestamp bookmark to .txt and .srt and flushes to disk.
    std::string WriteBookmark(uint64_t offset_ms);

private:
    static std::string FormatSrtTime(uint64_t ms);
    static bool ContainsCjk(const std::string& s);
    static bool EndsWithPunctuation(const std::string& s);

    std::FILE* txt_fp_ = nullptr;
    std::FILE* srt_fp_ = nullptr;
    uint64_t srt_index_ = 1;
    bool line_open_ = false;
};

}  // namespace sogou_e1
