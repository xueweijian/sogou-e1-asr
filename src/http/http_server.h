#pragma once

#include "ui_bridge.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace sogou_e1 {

// Embedded lightweight HTTP/1.1 server for on-demand WiFi note browsing,
// transcript copy, WAV/TXT/SRT download (with Range streaming), deletion,
// and browser-to-E1 RTC time synchronization.
class HttpExportServer {
public:
    HttpExportServer(UiBridge& bridge,
                     std::string notes_dir = "/mnt/sdcard/notes",
                     uint16_t default_port = 8080);
    ~HttpExportServer();

    HttpExportServer(const HttpExportServer&) = delete;
    HttpExportServer& operator=(const HttpExportServer&) = delete;

    // Starts the HTTP server on `port` (or `default_port` if 0).
    // Safe to call when already running (returns true if running on port).
    bool Start(uint16_t port = 0);

    // Stops the HTTP server and joins the accept thread.
    void Stop();

    bool IsRunning() const;
    uint16_t Port() const;
    std::string LocalIp() const;
    std::string ExportUrl() const;

    // Best-effort Linux system clock + RTC hardware clock sync helper.
    // Core `on_sync_rtc` handlers may invoke this directly.
    static bool SyncSystemClock(int64_t epoch_sec);

    // Validates that a note ID is safe for path construction (no '/', '\\', '..').
    static bool IsValidNoteId(const std::string& id);

private:
    void AcceptLoop();
    void HandleClient(int client_fd);

    UiBridge& bridge_;
    std::string notes_dir_;
    uint16_t default_port_ = 8080;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<uint16_t> bound_port_{0};
    int listen_fd_ = -1;
    std::thread accept_thread_;

    mutable std::mutex conn_mutex_;
    std::vector<std::thread> active_workers_;
};

}  // namespace sogou_e1
