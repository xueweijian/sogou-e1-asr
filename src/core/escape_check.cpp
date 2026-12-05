#include "escape_check.h"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace sogou_e1 {

bool CheckPhysicalEscapeKeyHeld(uint32_t hold_ms) {
#ifdef _WIN32
    (void)hold_ms;
    return false;
#else
    namespace fs = std::filesystem;
    std::vector<int> fds;
    std::error_code ec;
    if (fs::exists("/dev/input", ec)) {
        for (const auto& entry : fs::directory_iterator("/dev/input", ec)) {
            const std::string name = entry.path().filename().string();
            if (name.rfind("event", 0) == 0) {
                int fd = ::open(entry.path().c_str(), O_RDONLY | O_NONBLOCK);
                if (fd >= 0) {
                    fds.push_back(fd);
                }
            }
        }
    }
    if (fds.empty()) {
        return false;
    }

    auto any_escape_key_down = [&]() -> bool {
        // Sogou E1 adc-keys maps MARK to KEY_1 (code 2); also check KEY_BOOKMARKS (156) fallback.
        static constexpr int kEscapeCodes[] = {
            KEY_1, 156
        };
        uint8_t key_bits[(KEY_MAX / 8) + 1]{};
        for (int fd : fds) {
            std::memset(key_bits, 0, sizeof(key_bits));
            if (::ioctl(fd, EVIOCGKEY(sizeof(key_bits)), key_bits) >= 0) {
                for (int code : kEscapeCodes) {
                    if ((key_bits[code / 8] & (1 << (code % 8))) != 0) {
                        return true;
                    }
                }
            }
        }
        return false;
    };

    // Quick initial check: if not pressed right now, return immediately (0ms boot delay).
    if (!any_escape_key_down()) {
        for (int fd : fds) ::close(fd);
        return false;
    }

    // Key is pressed at boot: require continuous hold for `hold_ms`.
    const auto start = std::chrono::steady_clock::now();
    while (true) {
        if (!any_escape_key_down()) {
            for (int fd : fds) ::close(fd);
            return false;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
        if (elapsed >= static_cast<long long>(hold_ms)) {
            for (int fd : fds) ::close(fd);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
#endif
}

}  // namespace sogou_e1
