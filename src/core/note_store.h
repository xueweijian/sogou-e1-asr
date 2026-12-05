#pragma once

#include "app_state.h"

#include <optional>
#include <string>
#include <vector>

namespace sogou_e1 {

// Filesystem store for recorded notes in notes_dir (e.g. /mnt/sdcard/notes/).
// Pairs <id>.wav, <id>.txt, and <id>.srt by filename stem.
class NoteStore {
public:
    explicit NoteStore(std::string notes_dir);

    const std::string& NotesDir() const { return notes_dir_; }
    void SetNotesDir(std::string dir) { notes_dir_ = std::move(dir); }

    std::vector<NoteSummary> ListNotes() const;
    std::optional<NoteDetail> GetNoteDetail(const std::string& note_id) const;
    bool DeleteNote(const std::string& note_id) const;

    // Generates a unique timestamp stem YYYYMMDD_HHMMSS (with _N suffix if collision).
    std::string GenerateNoteId() const;

    // Checks whether system clock appears valid (year >= 2024; factory default is 2019-10-02).
    static bool IsRtcValid();

    // Returns free storage in MB for notes_dir (or 0 if unavailable).
    uint64_t GetFreeStorageMb() const;

private:
    static bool IsSafeNoteId(const std::string& note_id);
    static uint64_t ReadWavDurationMs(const std::string& wav_path);
    static std::vector<BookmarkEntry> ParseBookmarksFromText(const std::string& text);

    std::string notes_dir_;
};

}  // namespace sogou_e1
