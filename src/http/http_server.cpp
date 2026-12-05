#include "http_server.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using sock_len_t = int;
  #define CLOSESOCK(s) closesocket(s)
  #define POLL_FN WSAPoll
#else
  #include <arpa/inet.h>
  #include <ifaddrs.h>
  #include <net/if.h>
  #include <netinet/in.h>
  #include <poll.h>
  #include <sys/socket.h>
  #include <sys/time.h>
  #include <sys/types.h>
  #include <unistd.h>
  using sock_len_t = socklen_t;
  #define CLOSESOCK(s) close(s)
  #define POLL_FN poll
#endif

namespace sogou_e1 {

namespace {

constexpr size_t kMaxRequestBytes = 64 * 1024;
constexpr size_t kFileChunkBytes = 32 * 1024;
constexpr int kMaxConcurrentWorkers = 8;

#ifdef _WIN32
struct WinsockInit {
    WinsockInit() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WinsockInit() { WSACleanup(); }
};
void EnsureWinsock() {
    static WinsockInit init;
    (void)init;
}
#endif

std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

std::string UrlDecode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() &&
            std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            char hex[3] = {s[i + 1], s[i + 2], '\0'};
            out.push_back(static_cast<char>(std::strtol(hex, nullptr, 16)));
            i += 2;
        } else if (s[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string ToLower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool SendAll(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags = MSG_NOSIGNAL;
#endif
#ifdef _WIN32
        int n = send(fd, data + sent, static_cast<int>(len - sent), flags);
#else
        ssize_t n = send(fd, data + sent, len - sent, flags);
#endif
        if (n <= 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

void SendResponse(int fd, int status, const char* reason,
                  const std::string& content_type,
                  const std::string& body,
                  const std::string& extra_headers = "") {
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << status << " " << reason << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: close\r\n"
        << extra_headers
        << "\r\n";
    const std::string h = hdr.str();
    if (SendAll(fd, h.data(), h.size()) && !body.empty()) {
        SendAll(fd, body.data(), body.size());
    }
}

void SendJson(int fd, int status, const char* reason, const std::string& json) {
    SendResponse(fd, status, reason, "application/json; charset=utf-8", json);
}

bool ParseInt64Field(const std::string& body, const std::string& key, int64_t& out) {
    const std::string quoted = "\"" + key + "\"";
    size_t pos = body.find(quoted);
    if (pos != std::string::npos) {
        pos = body.find(':', pos + quoted.size());
        if (pos != std::string::npos) {
            ++pos;
            while (pos < body.size() && (body[pos] == ' ' || body[pos] == '\t' || body[pos] == '\"')) {
                ++pos;
            }
            if (pos < body.size() && (std::isdigit(static_cast<unsigned char>(body[pos])) || body[pos] == '-')) {
                char* endp = nullptr;
                long long v = std::strtoll(body.c_str() + pos, &endp, 10);
                if (endp != body.c_str() + pos) {
                    out = static_cast<int64_t>(v);
                    return true;
                }
            }
        }
    }
    // Also support form/query style epoch_sec=1234567890
    const std::string kv = key + "=";
    pos = body.find(kv);
    if (pos != std::string::npos) {
        pos += kv.size();
        char* endp = nullptr;
        long long v = std::strtoll(body.c_str() + pos, &endp, 10);
        if (endp != body.c_str() + pos) {
            out = static_cast<int64_t>(v);
            return true;
        }
    }
    return false;
}

bool ParseByteRange(const std::string& header_val, uint64_t total_size,
                    uint64_t& start_out, uint64_t& end_out) {
    if (total_size == 0) {
        return false;
    }
    const std::string prefix = "bytes=";
    if (header_val.rfind(prefix, 0) != 0) {
        return false;
    }
    std::string spec = header_val.substr(prefix.size());
    auto comma = spec.find(',');
    if (comma != std::string::npos) {
        spec = spec.substr(0, comma);
    }
    auto dash = spec.find('-');
    if (dash == std::string::npos) {
        return false;
    }
    const std::string s_part = spec.substr(0, dash);
    const std::string e_part = spec.substr(dash + 1);
    if (s_part.empty() && e_part.empty()) {
        return false;
    }
    if (s_part.empty()) {
        // Suffix byte range: -N
        uint64_t suffix = std::strtoull(e_part.c_str(), nullptr, 10);
        if (suffix == 0) {
            return false;
        }
        start_out = (suffix >= total_size) ? 0 : (total_size - suffix);
        end_out = total_size - 1;
        return true;
    }
    start_out = std::strtoull(s_part.c_str(), nullptr, 10);
    if (start_out >= total_size) {
        return false;
    }
    if (e_part.empty()) {
        end_out = total_size - 1;
    } else {
        end_out = std::strtoull(e_part.c_str(), nullptr, 10);
        if (end_out >= total_size) {
            end_out = total_size - 1;
        }
    }
    return start_out <= end_out;
}

void ServeFileWithRange(int fd, const std::string& file_path,
                        const std::string& content_type,
                        const std::string& download_name,
                        bool as_attachment,
                        const std::string& range_header) {
    std::error_code ec;
    if (!std::filesystem::exists(file_path, ec) ||
        !std::filesystem::is_regular_file(file_path, ec)) {
        SendJson(fd, 404, "Not Found", "{\"error\":\"file not found\"}");
        return;
    }
    const uint64_t total_size = std::filesystem::file_size(file_path, ec);
    if (ec) {
        SendJson(fd, 500, "Internal Server Error", "{\"error\":\"stat failed\"}");
        return;
    }

    std::ifstream ifs(file_path, std::ios::binary);
    if (!ifs.is_open()) {
        SendJson(fd, 500, "Internal Server Error", "{\"error\":\"open failed\"}");
        return;
    }

    uint64_t start = 0;
    uint64_t end = total_size > 0 ? total_size - 1 : 0;
    bool partial = false;
    if (!range_header.empty() && total_size > 0) {
        if (!ParseByteRange(range_header, total_size, start, end)) {
            std::ostringstream extra;
            extra << "Content-Range: bytes */" << total_size << "\r\n";
            SendResponse(fd, 416, "Range Not Satisfiable", "text/plain", "", extra.str());
            return;
        }
        partial = true;
    }

    const uint64_t content_len = total_size == 0 ? 0 : (end - start + 1);
    std::ostringstream hdr;
    if (partial) {
        hdr << "HTTP/1.1 206 Partial Content\r\n"
            << "Content-Range: bytes " << start << "-" << end << "/" << total_size << "\r\n";
    } else {
        hdr << "HTTP/1.1 200 OK\r\n";
    }
    hdr << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << content_len << "\r\n"
        << "Accept-Ranges: bytes\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: close\r\n";
    if (as_attachment && !download_name.empty()) {
        hdr << "Content-Disposition: attachment; filename=\"" << download_name << "\"\r\n";
    }
    hdr << "\r\n";

    const std::string h = hdr.str();
    if (!SendAll(fd, h.data(), h.size())) {
        return;
    }
    if (content_len == 0) {
        return;
    }

    ifs.seekg(static_cast<std::streamoff>(start), std::ios::beg);
    std::vector<char> buf(kFileChunkBytes);
    uint64_t remaining = content_len;
    while (remaining > 0 && ifs.good()) {
        const size_t to_read = static_cast<size_t>(std::min<uint64_t>(remaining, buf.size()));
        ifs.read(buf.data(), static_cast<std::streamsize>(to_read));
        const std::streamsize got = ifs.gcount();
        if (got <= 0) {
            break;
        }
        if (!SendAll(fd, buf.data(), static_cast<size_t>(got))) {
            break;
        }
        remaining -= static_cast<uint64_t>(got);
    }
}

const char kIndexHtml[] = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0, maximum-scale=1.0">
<title>Sogou E1 录音笔记导出</title>
<style>
:root{
  --bg:#0b0f17; --card:#131a26; --card2:#1a2434; --line:#263248;
  --text:#f1f5f9; --muted:#94a3b8; --accent:#22d3ee; --ok:#34d399;
  --warn:#fbbf24; --danger:#f87171;
}
*{box-sizing:border-box}
body{
  margin:0; background:var(--bg); color:var(--text);
  font-family:-apple-system,BlinkMacSystemFont,"PingFang SC","Microsoft YaHei",sans-serif;
  line-height:1.55;
}
.wrap{max-width:960px; margin:0 auto; padding:16px}
header{
  display:flex; flex-wrap:wrap; gap:12px; align-items:center; justify-content:space-between;
  padding:14px 16px; background:var(--card); border:1px solid var(--line); border-radius:14px;
}
.brand{display:flex; flex-direction:column; gap:2px}
.brand h1{margin:0; font-size:18px; letter-spacing:.01em}
.status-row{display:flex; flex-wrap:wrap; gap:8px; font-size:12px; color:var(--muted)}
.pill{
  display:inline-flex; align-items:center; gap:5px; padding:3px 9px;
  border-radius:999px; background:var(--card2); border:1px solid var(--line);
}
.pill.ok{color:var(--ok); border-color:rgba(52,211,153,.35)}
.pill.warn{color:var(--warn); border-color:rgba(251,191,36,.35)}
.pill.rec{color:var(--danger); border-color:rgba(248,113,113,.45)}
.actions{display:flex; flex-wrap:wrap; gap:8px}
button, .btn{
  appearance:none; border:1px solid var(--line); background:var(--card2); color:var(--text);
  padding:8px 12px; border-radius:10px; font-size:13px; font-weight:600; cursor:pointer;
  text-decoration:none; display:inline-flex; align-items:center; gap:6px;
}
button:hover, .btn:hover{border-color:var(--accent)}
.btn-accent{background:rgba(34,211,238,.14); border-color:rgba(34,211,238,.45); color:var(--accent)}
.btn-danger{background:rgba(248,113,113,.12); border-color:rgba(248,113,113,.4); color:var(--danger)}
.rtc-banner{
  margin-top:12px; padding:12px 14px; border-radius:12px;
  background:rgba(251,191,36,.1); border:1px solid rgba(251,191,36,.4);
  display:none; align-items:center; justify-content:space-between; gap:12px; flex-wrap:wrap;
  font-size:13px; color:var(--warn);
}
.grid{display:grid; grid-template-columns:300px 1fr; gap:14px; margin-top:14px}
@media(max-width:760px){ .grid{grid-template-columns:1fr} }
.panel{
  background:var(--card); border:1px solid var(--line); border-radius:14px; overflow:hidden;
}
.panel-hd{
  padding:12px 14px; border-bottom:1px solid var(--line);
  display:flex; align-items:center; justify-content:space-between; font-size:14px; font-weight:600;
}
.note-list{max-height:70vh; overflow-y:auto}
.note-item{
  padding:12px 14px; border-bottom:1px solid var(--line); cursor:pointer;
  transition:background .15s;
}
.note-item:hover{background:var(--card2)}
.note-item.active{background:rgba(34,211,238,.1); border-left:3px solid var(--accent)}
.note-title{font-size:14px; font-weight:600; margin-bottom:4px; word-break:break-word}
.note-meta{font-size:12px; color:var(--muted); display:flex; gap:8px; flex-wrap:wrap}
.detail-body{padding:16px}
.empty{padding:40px 20px; text-align:center; color:var(--muted); font-size:14px}
audio{width:100%; margin:10px 0 14px; border-radius:8px}
.marks{display:flex; flex-wrap:wrap; gap:6px; margin-bottom:12px}
.mark-chip{
  padding:4px 9px; border-radius:8px; font-size:12px; cursor:pointer;
  background:rgba(251,191,36,.14); border:1px solid rgba(251,191,36,.4); color:var(--warn);
}
.transcript{
  background:var(--bg); border:1px solid var(--line); border-radius:12px;
  padding:14px; min-height:220px; max-height:52vh; overflow-y:auto;
  white-space:pre-wrap; word-break:break-word; font-size:15px; line-height:1.7;
}
.mk-line{color:var(--warn); font-weight:600}
.toast{
  position:fixed; bottom:20px; left:50%; transform:translateX(-50%);
  background:#1e293b; color:var(--text); border:1px solid var(--accent);
  padding:8px 16px; border-radius:999px; font-size:13px; display:none; z-index:99;
}
</style>
</head>
<body>
<div class="wrap">
  <header>
    <div class="brand">
      <h1>Sogou E1 语音笔记</h1>
      <div class="status-row" id="statusRow">
        <span class="pill" id="recPill">状态: --</span>
        <span class="pill" id="battPill">电量: --</span>
        <span class="pill" id="tempPill">温度: --</span>
        <span class="pill" id="storPill">剩余: --</span>
      </div>
    </div>
    <div class="actions">
      <button class="btn-accent" onclick="syncTime()">校对设备时间</button>
      <button onclick="refreshAll()">刷新</button>
    </div>
  </header>

  <div class="rtc-banner" id="rtcBanner">
    <span>检测到设备 RTC 为出厂时间（2019），建议立即同步浏览器当前时间以保证录音文件名准确。</span>
    <button class="btn-accent" onclick="syncTime()">一键校时</button>
  </div>

  <div class="grid">
    <section class="panel">
      <div class="panel-hd">
        <span>本地笔记列表</span>
        <span id="noteCount" style="color:var(--muted);font-size:12px">0 条</span>
      </div>
      <div class="note-list" id="noteList">
        <div class="empty">加载中...</div>
      </div>
    </section>

    <section class="panel">
      <div class="panel-hd">
        <span id="detailTitle">请选择左侧笔记</span>
        <div class="actions" id="detailActions" style="display:none">
          <button class="btn-accent" onclick="copyText()">复制全文</button>
          <a class="btn" id="dlWav" href="#">WAV</a>
          <a class="btn" id="dlTxt" href="#">TXT</a>
          <a class="btn" id="dlSrt" href="#">SRT</a>
          <button class="btn-danger" onclick="deleteSelected()">删除</button>
        </div>
      </div>
      <div class="detail-body" id="detailBody">
        <div class="empty">选择一条语音笔记以播放音频、复制转写或导出文件。</div>
      </div>
    </section>
  </div>
</div>
<div class="toast" id="toast"></div>

<script>
let notes = [];
let selectedId = null;
let selectedText = "";

function showToast(msg){
  const el = document.getElementById('toast');
  el.textContent = msg;
  el.style.display = 'block';
  clearTimeout(window._tt);
  window._tt = setTimeout(()=> el.style.display = 'none', 2200);
}
function fmtDur(ms){
  const s = Math.floor((ms||0)/1000);
  const m = Math.floor(s/60), r = s%60;
  return String(m).padStart(2,'0') + ':' + String(r).padStart(2,'0');
}
function fmtSize(b){
  if(!b) return '0B';
  if(b > 1048576) return (b/1048576).toFixed(1) + 'MB';
  if(b > 1024) return (b/1024).toFixed(0) + 'KB';
  return b + 'B';
}
function escHtml(s){
  return (s||'').replace(/[&<>"]/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));
}

async function fetchStatus(){
  try{
    const r = await fetch('/api/status');
    if(!r.ok) return;
    const st = await r.json();
    const rec = document.getElementById('recPill');
    rec.textContent = '状态: ' + st.recording_state;
    rec.className = 'pill ' + (st.recording_state === 'Recording' ? 'rec' : 'ok');
    document.getElementById('battPill').textContent =
      '电量: ' + (st.battery_percent >= 0 ? st.battery_percent + '%' + (st.battery_charging?'⚡':'') : '--');
    document.getElementById('tempPill').textContent = '温度: ' + st.cpu_temp_c.toFixed(1) + '°C';
    document.getElementById('storPill').textContent = '剩余: ' + st.free_storage_mb + 'MB';
    document.getElementById('rtcBanner').style.display = st.rtc_valid ? 'none' : 'flex';
  }catch(e){}
}

async function fetchNotes(){
  const listEl = document.getElementById('noteList');
  try{
    const r = await fetch('/api/notes');
    notes = await r.json();
    document.getElementById('noteCount').textContent = notes.length + ' 条';
    if(!notes.length){
      listEl.innerHTML = '<div class="empty">暂无录音笔记</div>';
      return;
    }
    listEl.innerHTML = notes.map(n => `
      <div class="note-item ${n.id===selectedId?'active':''}" onclick="selectNote('${escHtml(n.id)}')">
        <div class="note-title">${escHtml(n.title || n.id)}</div>
        <div class="note-meta">
          <span>${fmtDur(n.duration_ms)}</span>
          <span>${n.has_wav ? fmtSize(n.wav_size_bytes) : '无WAV'}</span>
          <span>${n.has_txt ? 'TXT' : ''} ${n.has_srt ? 'SRT' : ''}</span>
        </div>
      </div>
    `).join('');
    if(!selectedId && notes.length) selectNote(notes[0].id);
  }catch(e){
    listEl.innerHTML = '<div class="empty">获取列表失败</div>';
  }
}

async function selectNote(id){
  selectedId = id;
  document.querySelectorAll('.note-item').forEach(el => el.classList.remove('active'));
  const r = await fetch('/api/notes/' + encodeURIComponent(id));
  if(!r.ok){
    document.getElementById('detailBody').innerHTML = '<div class="empty">读取笔记失败</div>';
    return;
  }
  const d = await r.json();
  selectedText = d.full_text || '';
  document.getElementById('detailTitle').textContent = d.summary.title || id;
  const act = document.getElementById('detailActions');
  act.style.display = 'flex';
  const encId = encodeURIComponent(id);
  document.getElementById('dlWav').href = '/api/notes/' + encId + '/wav?download=1';
  document.getElementById('dlTxt').href = '/api/notes/' + encId + '/txt?download=1';
  document.getElementById('dlSrt').href = '/api/notes/' + encId + '/srt?download=1';
  document.getElementById('dlWav').style.display = d.summary.has_wav ? 'inline-flex' : 'none';
  document.getElementById('dlTxt').style.display = d.summary.has_txt ? 'inline-flex' : 'none';
  document.getElementById('dlSrt').style.display = d.summary.has_srt ? 'inline-flex' : 'none';

  const marksHtml = (d.bookmarks||[]).map(m =>
    `<button class="mark-chip" onclick="seekAudio(${(m.offset_ms||0)/1000})">${escHtml(m.label || ('★ '+fmtDur(m.offset_ms)))}</button>`
  ).join('');

  const formattedTxt = escHtml(selectedText).replace(/(\[★[^\]]*\])/g, '<span class="mk-line">$1</span>');
  document.getElementById('detailBody').innerHTML = `
    ${d.summary.has_wav ? `<audio id="player" controls preload="metadata" src="/api/notes/${encId}/wav"></audio>` : ''}
    ${marksHtml ? `<div class="marks">${marksHtml}</div>` : ''}
    <div class="transcript">${formattedTxt || '<span style="color:var(--muted)">（暂无转写文本）</span>'}</div>
  `;
  fetchNotesHighlight();
}

function fetchNotesHighlight(){
  const items = document.querySelectorAll('.note-item');
  notes.forEach((n, idx) => {
    if(items[idx]) items[idx].classList.toggle('active', n.id === selectedId);
  });
}

function seekAudio(sec){
  const p = document.getElementById('player');
  if(!p) return;
  p.currentTime = sec;
  p.play().catch(()=>{});
}

async function copyText(){
  if(!selectedText){ showToast('暂无可复制文本'); return; }
  try{
    if(navigator.clipboard && navigator.clipboard.writeText){
      await navigator.clipboard.writeText(selectedText);
    } else {
      const ta = document.createElement('textarea');
      ta.value = selectedText;
      document.body.appendChild(ta);
      ta.select();
      document.execCommand('copy');
      ta.remove();
    }
    showToast('已复制全文到剪贴板');
  }catch(e){
    showToast('复制失败，请手动长按选择');
  }
}

async function deleteSelected(){
  if(!selectedId) return;
  if(!confirm('确定永久删除笔记 ' + selectedId + '（含 WAV/TXT/SRT）？')) return;
  const r = await fetch('/api/notes/' + encodeURIComponent(selectedId) + '/delete', {method:'POST'});
  if(r.ok){
    showToast('已删除 ' + selectedId);
    selectedId = null;
    selectedText = '';
    document.getElementById('detailTitle').textContent = '请选择左侧笔记';
    document.getElementById('detailActions').style.display = 'none';
    document.getElementById('detailBody').innerHTML = '<div class="empty">已删除</div>';
    await fetchNotes();
  } else {
    showToast('删除失败');
  }
}

async function syncTime(){
  const epoch = Math.floor(Date.now()/1000);
  const r = await fetch('/api/sync-time', {
    method:'POST',
    headers:{'Content-Type':'application/json'},
    body: JSON.stringify({epoch_sec: epoch})
  });
  const res = await r.json().catch(()=>({ok:false}));
  showToast(res.ok ? '设备时间已同步' : '校时失败（需 root 权限）');
  fetchStatus();
}

function refreshAll(){ fetchStatus(); fetchNotes(); }
refreshAll();
setInterval(fetchStatus, 4000);
</script>
</body>
</html>
)HTML";

}  // namespace

HttpExportServer::HttpExportServer(UiBridge& bridge, std::string notes_dir, uint16_t default_port)
    : bridge_(bridge), notes_dir_(std::move(notes_dir)), default_port_(default_port) {
#ifdef _WIN32
    EnsureWinsock();
#endif
}

HttpExportServer::~HttpExportServer() {
    Stop();
}

bool HttpExportServer::IsValidNoteId(const std::string& id) {
    if (id.empty() || id.size() > 128) {
        return false;
    }
    if (id.find("..") != std::string::npos) {
        return false;
    }
    for (unsigned char c : id) {
        if (std::isalnum(c) || c == '_' || c == '-' || c == '.') {
            continue;
        }
        return false;
    }
    return id != "." && id != "..";
}

bool HttpExportServer::SyncSystemClock(int64_t epoch_sec) {
    if (epoch_sec < 1700000000LL || epoch_sec > 4102444800LL) {
        return false;
    }
#ifdef __linux__
    struct timeval tv{};
    tv.tv_sec = static_cast<time_t>(epoch_sec);
    tv.tv_usec = 0;
    if (settimeofday(&tv, nullptr) != 0) {
        // Fallback to `date -s @<epoch>` in case settimeofday differs in shell environment
        char cmd[96];
        std::snprintf(cmd, sizeof(cmd), "date -u -s '@%lld' >/dev/null 2>&1",
                      static_cast<long long>(epoch_sec));
        if (std::system(cmd) != 0) {
            return false;
        }
    }
    // Persist to hardware RTC (ignore non-zero on host containers without /dev/rtc0)
    (void)std::system("hwclock -u -w >/dev/null 2>&1 || hwclock -w >/dev/null 2>&1");
    return true;
#else
    (void)epoch_sec;
    return false;
#endif
}

bool HttpExportServer::Start(uint16_t port) {
    if (running_.load()) {
        return true;
    }
    const uint16_t target_port = (port != 0) ? port : default_port_;

    int fd = static_cast<int>(socket(AF_INET, SOCK_STREAM, 0));
    if (fd < 0) {
        return false;
    }

    int opt = 1;
#ifdef _WIN32
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));
#else
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(target_port);

    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        CLOSESOCK(fd);
        return false;
    }
    if (listen(fd, 16) != 0) {
        CLOSESOCK(fd);
        return false;
    }

    sockaddr_in bound{};
    sock_len_t blen = sizeof(bound);
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &blen) == 0) {
        bound_port_.store(ntohs(bound.sin_port));
    } else {
        bound_port_.store(target_port);
    }

    listen_fd_ = fd;
    stop_requested_.store(false);
    running_.store(true);
    accept_thread_ = std::thread(&HttpExportServer::AcceptLoop, this);
    return true;
}

void HttpExportServer::Stop() {
    if (!running_.load() && listen_fd_ < 0 && !accept_thread_.joinable()) {
        return;
    }
    stop_requested_.store(true);
    if (listen_fd_ >= 0) {
        CLOSESOCK(listen_fd_);
        listen_fd_ = -1;
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }

    std::vector<std::thread> workers;
    {
        std::lock_guard<std::mutex> lock(conn_mutex_);
        workers.swap(active_workers_);
    }
    for (auto& t : workers) {
        if (t.joinable()) {
            t.join();
        }
    }
    running_.store(false);
    bound_port_.store(0);
}

bool HttpExportServer::IsRunning() const {
    return running_.load();
}

uint16_t HttpExportServer::Port() const {
    return bound_port_.load();
}

std::string HttpExportServer::LocalIp() const {
#ifndef _WIN32
    struct ifaddrs* ifa = nullptr;
    if (getifaddrs(&ifa) == 0 && ifa) {
        std::string fallback_ip;
        for (struct ifaddrs* p = ifa; p != nullptr; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) {
                continue;
            }
            if ((p->ifa_flags & IFF_LOOPBACK) != 0 || (p->ifa_flags & IFF_UP) == 0) {
                continue;
            }
            char buf[INET_ADDRSTRLEN] = {};
            const auto* sin = reinterpret_cast<const sockaddr_in*>(p->ifa_addr);
            if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
                const std::string name = p->ifa_name ? p->ifa_name : "";
                if (name.rfind("wlan", 0) == 0 || name.rfind("wl", 0) == 0) {
                    freeifaddrs(ifa);
                    return buf;
                }
                if (fallback_ip.empty()) {
                    fallback_ip = buf;
                }
            }
        }
        freeifaddrs(ifa);
        if (!fallback_ip.empty()) {
            return fallback_ip;
        }
    }
#endif
    return "127.0.0.1";
}

std::string HttpExportServer::ExportUrl() const {
    if (!running_.load()) {
        return "";
    }
    std::ostringstream oss;
    oss << "http://" << LocalIp() << ":" << bound_port_.load();
    return oss.str();
}

void HttpExportServer::AcceptLoop() {
    while (!stop_requested_.load()) {
        int fd = listen_fd_;
        if (fd < 0) {
            break;
        }
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int rc = POLL_FN(&pfd, 1, 200);
        if (rc <= 0) {
            continue;
        }
        if ((pfd.revents & POLLIN) == 0) {
            continue;
        }
        sockaddr_in cli{};
        sock_len_t clen = sizeof(cli);
        int cfd = static_cast<int>(accept(fd, reinterpret_cast<sockaddr*>(&cli), &clen));
        if (cfd < 0) {
            if (stop_requested_.load()) {
                break;
            }
            continue;
        }

        // Reap finished worker threads before spawning or handling inline.
        std::lock_guard<std::mutex> lock(conn_mutex_);
        if (active_workers_.size() >= kMaxConcurrentWorkers) {
            // Avoid unbounded thread creation under load; handle inline after unlock?
            // Better: join finished or cap gracefully.
            for (auto it = active_workers_.begin(); it != active_workers_.end();) {
                if (it->joinable()) {
                    // Leave running workers; if still full, drop excess quickly or wait one.
                    ++it;
                } else {
                    it = active_workers_.erase(it);
                }
            }
            if (active_workers_.size() >= kMaxConcurrentWorkers) {
                active_workers_.front().join();
                active_workers_.erase(active_workers_.begin());
            }
        }
        active_workers_.emplace_back([this, cfd]() { HandleClient(cfd); });
    }
    running_.store(false);
}

void HttpExportServer::HandleClient(int client_fd) {
#ifdef _WIN32
    DWORD tv_ms = 5000;
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv_ms), sizeof(tv_ms));
#else
    timeval tv{};
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif

    std::string raw;
    raw.reserve(2048);
    char buf[2048];
    size_t header_end = std::string::npos;
    size_t content_length = 0;

    while (raw.size() < kMaxRequestBytes) {
#ifdef _WIN32
        int n = recv(client_fd, buf, sizeof(buf), 0);
#else
        ssize_t n = recv(client_fd, buf, sizeof(buf), 0);
#endif
        if (n <= 0) {
            break;
        }
        raw.append(buf, static_cast<size_t>(n));
        if (header_end == std::string::npos) {
            header_end = raw.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                const std::string hdrs = ToLower(raw.substr(0, header_end));
                auto cl_pos = hdrs.find("content-length:");
                if (cl_pos != std::string::npos) {
                    cl_pos += 15;
                    content_length = static_cast<size_t>(std::strtoul(hdrs.c_str() + cl_pos, nullptr, 10));
                    if (content_length > kMaxRequestBytes) {
                        SendJson(client_fd, 413, "Payload Too Large", "{\"error\":\"payload too large\"}");
                        CLOSESOCK(client_fd);
                        return;
                    }
                }
            }
        }
        if (header_end != std::string::npos && raw.size() >= header_end + 4 + content_length) {
            break;
        }
    }

    if (header_end == std::string::npos) {
        CLOSESOCK(client_fd);
        return;
    }

    const std::string header_block = raw.substr(0, header_end);
    const std::string body = raw.substr(header_end + 4, content_length);

    std::istringstream hss(header_block);
    std::string req_line;
    std::getline(hss, req_line);
    if (!req_line.empty() && req_line.back() == '\r') {
        req_line.pop_back();
    }

    std::istringstream rls(req_line);
    std::string method, target, version;
    rls >> method >> target >> version;

    std::string range_hdr;
    std::string line;
    while (std::getline(hss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        auto colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        const std::string key = ToLower(line.substr(0, colon));
        std::string val = line.substr(colon + 1);
        size_t first = val.find_first_not_of(" \t");
        val = (first == std::string::npos) ? "" : val.substr(first);
        if (key == "range") {
            range_hdr = val;
        }
    }

    std::string path = target;
    std::string query;
    auto qpos = target.find('?');
    if (qpos != std::string::npos) {
        path = target.substr(0, qpos);
        query = target.substr(qpos + 1);
    }
    const bool as_download = (query.find("download=1") != std::string::npos);

    if (method == "GET" && (path == "/" || path == "/index.html")) {
        SendResponse(client_fd, 200, "OK", "text/html; charset=utf-8", kIndexHtml);
        CLOSESOCK(client_fd);
        return;
    }

    if (method == "GET" && path == "/api/status") {
        const AppSnapshot snap = bridge_.GetSnapshot();
        std::ostringstream js;
        js << "{"
           << "\"state_version\":" << snap.state_version << ","
           << "\"recording_state\":\"" << ToString(snap.recording_state) << "\","
           << "\"active_note_id\":\"" << JsonEscape(snap.active_note_id) << "\","
           << "\"battery_percent\":" << snap.system.battery_percent << ","
           << "\"battery_charging\":" << (snap.system.battery_charging ? "true" : "false") << ","
           << "\"cpu_temp_c\":" << snap.system.cpu_temp_c << ","
           << "\"thermal_state\":\"" << ToString(snap.system.thermal_state) << "\","
           << "\"asr_state\":\"" << ToString(snap.system.asr_state) << "\","
           << "\"asr_rtf\":" << snap.system.asr_rtf << ","
           << "\"asr_backlog_sec\":" << snap.system.asr_backlog_sec << ","
           << "\"wifi_connected\":" << (snap.system.wifi_connected ? "true" : "false") << ","
           << "\"wifi_ip\":\"" << JsonEscape(snap.system.wifi_ip.empty() ? LocalIp() : snap.system.wifi_ip) << "\","
           << "\"http_export_active\":" << (running_.load() ? "true" : "false") << ","
           << "\"http_port\":" << bound_port_.load() << ","
           << "\"active_model_name\":\"" << JsonEscape(snap.system.active_model_name) << "\","
           << "\"free_storage_mb\":" << snap.system.free_storage_mb << ","
           << "\"rtc_valid\":" << (snap.system.rtc_valid ? "true" : "false") << ","
           << "\"server_epoch_sec\":" << static_cast<long long>(std::time(nullptr))
           << "}";
        SendJson(client_fd, 200, "OK", js.str());
        CLOSESOCK(client_fd);
        return;
    }

    if (method == "GET" && path == "/api/notes") {
        const auto notes = bridge_.ListNotes();
        std::ostringstream js;
        js << "[";
        for (size_t i = 0; i < notes.size(); ++i) {
            const auto& n = notes[i];
            if (i > 0) js << ",";
            js << "{"
               << "\"id\":\"" << JsonEscape(n.id) << "\","
               << "\"title\":\"" << JsonEscape(n.title) << "\","
               << "\"wav_size_bytes\":" << n.wav_size_bytes << ","
               << "\"txt_size_bytes\":" << n.txt_size_bytes << ","
               << "\"srt_size_bytes\":" << n.srt_size_bytes << ","
               << "\"duration_ms\":" << n.duration_ms << ","
               << "\"created_epoch_sec\":" << n.created_epoch_sec << ","
               << "\"has_wav\":" << (n.has_wav ? "true" : "false") << ","
               << "\"has_txt\":" << (n.has_txt ? "true" : "false") << ","
               << "\"has_srt\":" << (n.has_srt ? "true" : "false")
               << "}";
        }
        js << "]";
        SendJson(client_fd, 200, "OK", js.str());
        CLOSESOCK(client_fd);
        return;
    }

    if (method == "POST" && path == "/api/sync-time") {
        int64_t epoch_sec = 0;
        const bool parsed =
            ParseInt64Field(body, "epoch_sec", epoch_sec) ||
            ParseInt64Field(body, "epoch", epoch_sec) ||
            ParseInt64Field(body, "unix_epoch_sec", epoch_sec) ||
            ParseInt64Field(query, "epoch_sec", epoch_sec) ||
            ParseInt64Field(query, "epoch", epoch_sec);
        if (!parsed) {
            SendJson(client_fd, 400, "Bad Request", "{\"ok\":false,\"error\":\"missing epoch_sec\"}");
            CLOSESOCK(client_fd);
            return;
        }
        if (epoch_sec < 1700000000LL || epoch_sec > 4102444800LL) {
            SendJson(client_fd, 400, "Bad Request", "{\"ok\":false,\"error\":\"epoch_sec out of range\"}");
            CLOSESOCK(client_fd);
            return;
        }
        const bool ok = bridge_.SyncRtcTime(epoch_sec);
        std::ostringstream js;
        js << "{\"ok\":" << (ok ? "true" : "false") << ",\"epoch_sec\":" << epoch_sec << "}";
        SendJson(client_fd, ok ? 200 : 500, ok ? "OK" : "Internal Server Error", js.str());
        CLOSESOCK(client_fd);
        return;
    }

    const std::string notes_prefix = "/api/notes/";
    if (path.rfind(notes_prefix, 0) == 0) {
        const std::string rest = path.substr(notes_prefix.size());
        auto slash = rest.find('/');
        const std::string note_id = UrlDecode(slash == std::string::npos ? rest : rest.substr(0, slash));
        const std::string sub = (slash == std::string::npos) ? "" : rest.substr(slash + 1);

        if (!IsValidNoteId(note_id)) {
            SendJson(client_fd, 400, "Bad Request", "{\"error\":\"invalid note id\"}");
            CLOSESOCK(client_fd);
            return;
        }

        if (method == "GET" && sub.empty()) {
            auto detail = bridge_.GetNoteDetail(note_id);
            if (!detail.has_value()) {
                SendJson(client_fd, 404, "Not Found", "{\"error\":\"note not found\"}");
                CLOSESOCK(client_fd);
                return;
            }
            const auto& d = *detail;
            std::ostringstream js;
            js << "{"
               << "\"summary\":{"
               << "\"id\":\"" << JsonEscape(d.summary.id) << "\","
               << "\"title\":\"" << JsonEscape(d.summary.title) << "\","
               << "\"wav_size_bytes\":" << d.summary.wav_size_bytes << ","
               << "\"txt_size_bytes\":" << d.summary.txt_size_bytes << ","
               << "\"srt_size_bytes\":" << d.summary.srt_size_bytes << ","
               << "\"duration_ms\":" << d.summary.duration_ms << ","
               << "\"created_epoch_sec\":" << d.summary.created_epoch_sec << ","
               << "\"has_wav\":" << (d.summary.has_wav ? "true" : "false") << ","
               << "\"has_txt\":" << (d.summary.has_txt ? "true" : "false") << ","
               << "\"has_srt\":" << (d.summary.has_srt ? "true" : "false")
               << "},"
               << "\"full_text\":\"" << JsonEscape(d.full_text) << "\","
               << "\"bookmarks\":[";
            for (size_t i = 0; i < d.bookmarks.size(); ++i) {
                if (i > 0) js << ",";
                js << "{\"offset_ms\":" << d.bookmarks[i].offset_ms
                   << ",\"label\":\"" << JsonEscape(d.bookmarks[i].label) << "\"}";
            }
            js << "]}";
            SendJson(client_fd, 200, "OK", js.str());
            CLOSESOCK(client_fd);
            return;
        }

        if ((method == "DELETE" && sub.empty()) || (method == "POST" && sub == "delete")) {
            const bool ok = bridge_.DeleteNote(note_id);
            SendJson(client_fd, ok ? 200 : 404, ok ? "OK" : "Not Found",
                     ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"delete failed\"}");
            CLOSESOCK(client_fd);
            return;
        }

        if (method == "GET" && (sub == "wav" || sub == "txt" || sub == "srt")) {
            std::string file_path;
            auto detail = bridge_.GetNoteDetail(note_id);
            if (detail.has_value()) {
                if (sub == "wav") file_path = detail->summary.wav_path;
                else if (sub == "txt") file_path = detail->summary.txt_path;
                else file_path = detail->summary.srt_path;
            }
            if (file_path.empty()) {
                file_path = notes_dir_ + "/" + note_id + "." + sub;
            }
            const char* mime = (sub == "wav") ? "audio/wav" : "text/plain; charset=utf-8";
            ServeFileWithRange(client_fd, file_path, mime, note_id + "." + sub, as_download, range_hdr);
            CLOSESOCK(client_fd);
            return;
        }
    }

    SendJson(client_fd, 404, "Not Found", "{\"error\":\"not found\"}");
    CLOSESOCK(client_fd);
}

}  // namespace sogou_e1
