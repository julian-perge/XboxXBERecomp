#ifdef _WIN32
// rand_s is declared only when _CRT_RAND_S is defined before the first C runtime header
// (https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/rand-s).
#define _CRT_RAND_S
#endif
#include "bridge.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

namespace bridge {

namespace {

const size_t kRingLines = 4096;
const size_t kReplyLines = 1000;
const size_t kRequestBytes = 4096;
const int kPollMs = 100;
const int kIoTimeoutMs = 1000;
const char kHex[] = "0123456789abcdef";

#ifdef _WIN32
typedef SOCKET Socket;
typedef std::wstring Path;
const Socket kNoSocket = INVALID_SOCKET;

void CloseSocket(Socket s) { closesocket(s); }

bool SetBlocking(Socket s, bool blocking) {
    u_long nonblocking = blocking ? 0 : 1;
    return ioctlsocket(s, FIONBIO, &nonblocking) == 0;
}

void Prepare(Socket s) {
    SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
    DWORD ms = kIoTimeoutMs;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
}

bool Readable(Socket s, int ms) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(s, &set);
    timeval tv = {0, ms * 1000};
    return select(0, &set, nullptr, nullptr, &tv) > 0;
}

const int kSendFlags = 0;
const int kShutSend = SD_SEND;

unsigned long Pid() { return GetCurrentProcessId(); }

bool RandomBytes(unsigned char* out, size_t n) {
    for (size_t i = 0; i < n; i += sizeof(unsigned int)) {
        unsigned int value;
        if (rand_s(&value) != 0) return false;
        std::memcpy(out + i, &value, std::min(n - i, sizeof(value)));
    }
    return true;
}

Path Widen(const std::string& text) {
    int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    Path wide(size_t(n), L'\0');
    if (n) MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), &wide[0], n);
    return wide;
}

bool SessionDir(Path& dir) {
    const wchar_t* base = _wgetenv(L"LOCALAPPDATA");
    if (!base || !*base) return false;
    dir = Path(base) + L"\\xbe-drive";
    CreateDirectoryW(dir.c_str(), nullptr);
    dir += L"\\sessions";
    CreateDirectoryW(dir.c_str(), nullptr);
    DWORD attributes = GetFileAttributesW(dir.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

Path Join(const Path& dir, const std::string& name) { return dir + L"\\" + Widen(name); }

bool WriteText(const Path& path, const std::string& text) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    return std::fclose(f) == 0 && ok;
}

bool Replace(const Path& from, const Path& to) {
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

void RemoveFile(const Path& path) { DeleteFileW(path.c_str()); }
#else
typedef int Socket;
typedef std::string Path;
const Socket kNoSocket = -1;

void CloseSocket(Socket s) { close(s); }

bool SetBlocking(Socket s, bool blocking) {
    int flags = fcntl(s, F_GETFL);
    return flags >= 0 && fcntl(s, F_SETFL, blocking ? flags & ~O_NONBLOCK : flags | O_NONBLOCK) == 0;
}

void Prepare(Socket s) {
    fcntl(s, F_SETFD, FD_CLOEXEC);
    timeval tv = {kIoTimeoutMs / 1000, (kIoTimeoutMs % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#ifdef SO_NOSIGPIPE
    // macOS has no MSG_NOSIGNAL: without this, a send to a client that has gone raises SIGPIPE and ends the game.
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

bool Readable(Socket s, int ms) {
    pollfd p = {s, POLLIN, 0};
    return poll(&p, 1, ms) > 0;
}

#ifdef MSG_NOSIGNAL
const int kSendFlags = MSG_NOSIGNAL;
#else
const int kSendFlags = 0;
#endif
const int kShutSend = SHUT_WR;

unsigned long Pid() { return static_cast<unsigned long>(getpid()); }

bool RandomBytes(unsigned char* out, size_t n) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = read(fd, out, n) == ssize_t(n);
    close(fd);
    return ok;
}

bool SessionDir(Path& dir) {
    const char* home = std::getenv("HOME");
    if (!home || !*home) return false;
    dir = std::string(home) + "/.xbe-drive";
    mkdir(dir.c_str(), 0700);
    dir += "/sessions";
    mkdir(dir.c_str(), 0700);
    struct stat st;
    return stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

Path Join(const Path& dir, const std::string& name) { return dir + "/" + name; }

bool WriteText(const Path& path, const std::string& text) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = write(fd, text.data(), text.size()) == ssize_t(text.size());
    return close(fd) == 0 && ok;
}

bool Replace(const Path& from, const Path& to) { return std::rename(from.c_str(), to.c_str()) == 0; }

void RemoveFile(const Path& path) { unlink(path.c_str()); }
#endif

struct Ring {
    std::mutex mutex;
    std::vector<std::string> lines;
    unsigned long long newest;
    Ring() : lines(kRingLines), newest(0) {}
};

Ring& TheRing() {
    static Ring* ring = new Ring();
    return *ring;
}

std::mutex g_life;
bool g_running = false;
std::atomic<bool> g_stopping(false);
Socket g_listener = kNoSocket;
std::thread g_thread;
Path g_session_file;
std::string g_token;
std::string (*g_status_json)() = nullptr;

size_t Utf8Length(const unsigned char* p, size_t left) {
    unsigned c = p[0], low = 0x80, high = 0xBF;
    size_t n;
    if (c >= 0xC2 && c <= 0xDF) {
        n = 2;
    } else if (c >= 0xE0 && c <= 0xEF) {
        n = 3;
        if (c == 0xE0) low = 0xA0;
        if (c == 0xED) high = 0x9F;
    } else if (c >= 0xF0 && c <= 0xF4) {
        n = 4;
        if (c == 0xF0) low = 0x90;
        if (c == 0xF4) high = 0x8F;
    } else {
        return 0;
    }
    if (left < n || p[1] < low || p[1] > high) return 0;
    for (size_t i = 2; i < n; i++)
        if ((p[i] & 0xC0) != 0x80) return 0;
    return n;
}

std::string Error(const std::string& message) { return "{\"error\":" + JsonString(message) + "}"; }

bool ParseSequence(const std::string& word, unsigned long long& value) {
    if (word.empty() || word.size() > 19 || word.find_first_not_of("0123456789") != std::string::npos) return false;
    value = std::strtoull(word.c_str(), nullptr, 10);
    return true;
}

std::string LogReply(unsigned long long since) {
    std::vector<std::string> lines;
    unsigned long long first = 0, newest;
    {
        Ring& ring = TheRing();
        std::lock_guard<std::mutex> lock(ring.mutex);
        newest = ring.newest;
        if (since < newest) {
            unsigned long long oldest = newest > kRingLines ? newest - kRingLines + 1 : 1;
            first = std::max(since + 1, oldest);
            unsigned long long last = std::min(newest, first + kReplyLines - 1);
            for (unsigned long long seq = first; seq <= last; seq++) lines.push_back(ring.lines[seq % kRingLines]);
        }
    }
    unsigned long long next = lines.empty() ? std::min(since, newest) : first + lines.size() - 1;
    std::string reply = "{\"lines\":[";
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) reply += ',';
        reply += "{\"seq\":" + std::to_string(first + i) + ",\"text\":" + JsonString(lines[i]) + "}";
    }
    unsigned long long dropped = newest > kRingLines ? newest - kRingLines : 0;
    return reply + "],\"next\":" + std::to_string(next) + ",\"dropped\":" + std::to_string(dropped) + "}";
}

std::string Answer(const std::string& request) {
    std::vector<std::string> words;
    size_t at = 0;
    while ((at = request.find_first_not_of(' ', at)) != std::string::npos) {
        size_t end = std::min(request.find(' ', at), request.size());
        words.push_back(request.substr(at, end - at));
        at = end;
    }
    if (words.empty() || words[0] != g_token) return Error("bad token");
    if (words.size() < 2) return Error("no command");
    if (words[1] == "status") return g_status_json();
    if (words[1] == "log") {
        unsigned long long since = 0;
        if (words.size() > 2 && !ParseSequence(words[2], since)) return Error("bad sequence " + words[2]);
        return LogReply(since);
    }
    return Error("unknown command " + words[1]);
}

void Serve(Socket client) {
    std::string request;
    size_t end;
    while ((end = request.find('\n')) == std::string::npos && request.size() < kRequestBytes) {
        char buffer[1024];
        int got = int(recv(client, buffer, int(sizeof(buffer)), 0));
        if (got <= 0) return;
        request.append(buffer, size_t(got));
    }
    std::string reply;
    if (end == std::string::npos || end >= kRequestBytes) {
        reply = Error("request longer than 4096 bytes");
    } else {
        request.resize(end);
        if (!request.empty() && request[request.size() - 1] == '\r') request.resize(request.size() - 1);
        reply = Answer(request);
    }
    reply += '\n';
    for (size_t sent = 0; sent < reply.size();) {
        int n = int(send(client, reply.data() + sent, int(reply.size() - sent), kSendFlags));
        if (n <= 0) return;
        sent += size_t(n);
    }
    // A socket closed with unread input sends a reset, which can discard the reply before the client reads it.
    shutdown(client, kShutSend);
    char rest[1024];
    for (size_t drained = 0; drained < 16 * kRequestBytes;) {
        int n = int(recv(client, rest, int(sizeof(rest)), 0));
        if (n <= 0) break;
        drained += size_t(n);
    }
}

void Run() {
    while (!g_stopping.load()) {
        if (!Readable(g_listener, kPollMs)) continue;
        Socket client = accept(g_listener, nullptr, nullptr);
        if (client == kNoSocket) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
            continue;
        }
        Prepare(client);
        if (SetBlocking(client, true)) Serve(client);
        CloseSocket(client);
    }
}

Socket Listen(unsigned& port) {
    Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kNoSocket) return kNoSocket;
    Prepare(s);
    sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(addr);
    sockaddr* name = reinterpret_cast<sockaddr*>(&addr);
    if (bind(s, name, sizeof(addr)) != 0 || listen(s, 16) != 0 || getsockname(s, name, &length) != 0 ||
        !SetBlocking(s, false)) {
        CloseSocket(s);
        return kNoSocket;
    }
    port = ntohs(addr.sin_port);
    return s;
}

bool NewToken(std::string& token) {
    unsigned char bytes[16];
    if (!RandomBytes(bytes, sizeof(bytes))) return false;
    token.clear();
    for (size_t i = 0; i < sizeof(bytes); i++) {
        token += kHex[bytes[i] >> 4];
        token += kHex[bytes[i] & 15];
    }
    return true;
}

bool WriteSession(const std::string& game, unsigned port) {
    Path dir;
    if (!SessionDir(dir)) return false;
    std::string name = game + "-" + std::to_string(Pid()) + ".json";
    std::string text = "{\"game\":" + JsonString(game) + ",\"pid\":" + std::to_string(Pid()) +
                       ",\"port\":" + std::to_string(port) + ",\"token\":\"" + g_token +
                       "\",\"started\":" + std::to_string(static_cast<long long>(std::time(nullptr))) + "}\n";
    Path file = Join(dir, name), temp = Join(dir, name + ".tmp");
    if (!WriteText(temp, text) || !Replace(temp, file)) {
        RemoveFile(temp);
        return false;
    }
    g_session_file = file;
    return true;
}

void Close() {
    if (g_listener != kNoSocket) CloseSocket(g_listener);
    g_listener = kNoSocket;
    if (!g_session_file.empty()) RemoveFile(g_session_file);
    g_session_file.clear();
#ifdef _WIN32
    WSACleanup();
#endif
}

}  // namespace

std::string JsonString(const std::string& text) {
    std::string out = "\"";
    const unsigned char* p = reinterpret_cast<const unsigned char*>(text.data());
    for (size_t i = 0, n = text.size(); i < n;) {
        unsigned char c = p[i];
        if (c >= 0x80) {
            size_t length = Utf8Length(p + i, n - i);
            if (length) out.append(text, i, length);
            else out += "\xEF\xBF\xBD";
            i += length ? length : 1;
            continue;
        }
        i++;
        if (c == '"' || c == '\\') {
            out += '\\';
            out += char(c);
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20) {
            out += "\\u00";
            out += kHex[c >> 4];
            out += kHex[c & 15];
        } else {
            out += char(c);
        }
    }
    return out + "\"";
}

bool Start(const Config& config) {
    std::lock_guard<std::mutex> lock(g_life);
    if (g_running || !config.status_json) return false;
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
#endif
    unsigned port = 0;
    g_listener = Listen(port);
    if (g_listener == kNoSocket || !NewToken(g_token) || !WriteSession(config.game, port)) {
        Close();
        return false;
    }
    g_status_json = config.status_json;
    g_stopping = false;
    try {
        g_thread = std::thread(Run);
    } catch (const std::system_error&) {
        Close();
        return false;
    }
    static bool registered = std::atexit(Stop) == 0;
    (void)registered;
    g_running = true;
    return true;
}

void AddLogLine(const char* text, size_t n) {
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r')) n--;
    Ring& ring = TheRing();
    std::lock_guard<std::mutex> lock(ring.mutex);
    ring.newest++;
    ring.lines[ring.newest % kRingLines].assign(text, n);
}

void Stop() {
    std::lock_guard<std::mutex> lock(g_life);
    if (!g_running) return;
    g_stopping = true;
    g_thread.join();
    Close();
    g_running = false;
}

}  // namespace bridge
