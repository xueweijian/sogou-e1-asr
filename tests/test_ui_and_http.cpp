#include "test_common.h"
#include "ui_bridge.h"

#ifdef SOGOU_ENABLE_UI
#include "e1_ui.h"
#endif

#ifdef SOGOU_ENABLE_HTTP
#include "http_server.h"
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#endif

#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace sogou_e1;
using namespace sogou_e1_test;

namespace {

#ifdef SOGOU_ENABLE_HTTP
std::string SendLocalHttpRequest(uint16_t port, const std::string& raw_req) {
#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) return "";
#else
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return "";
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
#ifdef _WIN32
        ::closesocket(fd);
#else
        ::close(fd);
#endif
        return "";
    }

    ::send(fd, raw_req.data(), static_cast<int>(raw_req.size()), 0);
    std::string resp;
    char buf[2048];
    while (true) {
#ifdef _WIN32
        const int n = ::recv(fd, buf, sizeof(buf), 0);
#else
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
#endif
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
    }

#ifdef _WIN32
    ::closesocket(fd);
#else
    ::close(fd);
#endif
    return resp;
}

void TestHttpServerEndpoints() {
    ASSERT_TRUE(HttpExportServer::IsValidNoteId("20261205_210000"));
    ASSERT_FALSE(HttpExportServer::IsValidNoteId(""));
    ASSERT_FALSE(HttpExportServer::IsValidNoteId("../secret"));
    ASSERT_FALSE(HttpExportServer::IsValidNoteId("foo/bar"));
    ASSERT_FALSE(HttpExportServer::IsValidNoteId("foo\\bar"));

    TempDir tmp("http");
    {
        std::ofstream ofs(tmp.Path() / "20261205_210000.txt", std::ios::binary);
        ofs << "测试HTTP导出文本。\n";
    }

    UiBridge bridge;
    UiBridge::CommandHandlers handlers;
    handlers.on_list_notes = [&]() {
        NoteSummary s;
        s.id = "20261205_210000";
        s.title = "测试笔记";
        s.has_txt = true;
        s.txt_path = (tmp.Path() / "20261205_210000.txt").string();
        s.txt_size_bytes = 24;
        return std::vector<NoteSummary>{s};
    };
    int64_t synced_epoch = 0;
    handlers.on_sync_rtc = [&](int64_t epoch) {
        synced_epoch = epoch;
        return true;
    };
    bridge.SetCommandHandlers(std::move(handlers));

    HttpExportServer srv(bridge, tmp.Str(), 0);
    // Use a high non-privileged test port.
    ASSERT_TRUE(srv.Start(18931));
    ASSERT_TRUE(srv.IsRunning());
    ASSERT_EQ(srv.Port(), 18931);

    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const std::string notes_resp = SendLocalHttpRequest(
        18931, "GET /api/notes HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    ASSERT_TRUE(notes_resp.find("200 OK") != std::string::npos);
    ASSERT_TRUE(notes_resp.find("20261205_210000") != std::string::npos);

    const std::string txt_resp = SendLocalHttpRequest(
        18931, "GET /api/notes/20261205_210000/txt HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    ASSERT_TRUE(txt_resp.find("200 OK") != std::string::npos);
    ASSERT_TRUE(txt_resp.find("测试HTTP导出文本") != std::string::npos);

    const std::string body = "{\"epoch_sec\":1796515200}";
    const std::string sync_req =
        "POST /api/sync-time HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    const std::string sync_resp = SendLocalHttpRequest(18931, sync_req);
    ASSERT_TRUE(sync_resp.find("200 OK") != std::string::npos);
    ASSERT_EQ(synced_epoch, 1796515200);

    // Traversal must be rejected.
    const std::string bad_resp = SendLocalHttpRequest(
        18931, "GET /api/notes/..%2Fsecret/txt HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    ASSERT_TRUE(bad_resp.find("400") != std::string::npos ||
                bad_resp.find("404") != std::string::npos);

    srv.Stop();
    ASSERT_FALSE(srv.IsRunning());
}
#endif

#ifdef SOGOU_ENABLE_UI
void TestLvglHeadlessUi() {
    UiBridge bridge;
    UiHalConfig hal_cfg;
    hal_cfg.backend = DisplayBackendKind::Headless;

    E1UiApp app(bridge, hal_cfg);
    ASSERT_TRUE(app.Init());

    bridge.SetRecordingState(RecordingState::Recording, "20261205_210000");
    bridge.UpdatePartialTranscript("正在录音测试", 500);
    TranscriptSegment seg;
    seg.id = 1;
    seg.start_ms = 0;
    seg.end_ms = 1200;
    seg.text = "第一段中文识别结果。";
    seg.is_final = true;
    bridge.AppendFinalSegment(seg);
    bridge.AppendBookmark(1500, "[★ 00:01]");

    for (int i = 0; i < 5; ++i) {
        app.Step(25);
    }

    // Verify framebuffer has rendered non-zero pixels
    const uint32_t* fb = app.Hal().Framebuffer();
    ASSERT_TRUE(fb != nullptr);
    bool any_nonzero = false;
    for (int i = 0; i < kScreenWidth * kScreenHeight; ++i) {
        if ((fb[i] & 0x00FFFFFFU) != 0U) {
            any_nonzero = true;
            break;
        }
    }
    ASSERT_TRUE(any_nonzero);

    app.ShowPage(ScreenPage::History);
    app.Step(25);
    ASSERT_EQ(app.CurrentPage(), ScreenPage::History);

    app.ShowPage(ScreenPage::Settings);
    app.Step(25);
    ASSERT_EQ(app.CurrentPage(), ScreenPage::Settings);

    app.ShowPage(ScreenPage::LiveNote);
    app.Step(25);
    ASSERT_EQ(app.CurrentPage(), ScreenPage::LiveNote);

    TempDir tmp("ui_ppm");
    const std::string ppm_path = (tmp.Path() / "screen.ppm").string();
    ASSERT_TRUE(app.Hal().DumpPpm(ppm_path));
    ASSERT_TRUE(std::filesystem::exists(ppm_path));

    app.Shutdown();
}
#endif

}  // namespace

int main() {
    std::cout << "Running UI & HTTP tests...\n";
#ifdef SOGOU_ENABLE_HTTP
    TestHttpServerEndpoints();
#endif
#ifdef SOGOU_ENABLE_UI
    TestLvglHeadlessUi();
#endif
    if (FailureCount() == 0) {
        std::cout << "All UI & HTTP tests PASSED.\n";
        return 0;
    }
    std::cerr << FailureCount() << " UI/HTTP assertion(s) FAILED.\n";
    return 1;
}
