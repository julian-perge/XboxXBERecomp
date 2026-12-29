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
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

namespace bridge {

namespace {

const size_t kRingLines = 4096;
const size_t kReplyLines = 1000;
const size_t kRequestBytes = 4096;
const unsigned long long kReadBytes = 4096;
const unsigned long long kMaxFrames = 36000;
const size_t kMaxHops = 8;
const int kPollMs = 100;
const int kPressPollMs = 5;
const int kIoTimeoutMs = 1000;
const int kFrameWaitMs = 10000;
const char kHex[] = "0123456789abcdef";
const char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
const char* const kButtons[] = {"a",  "b",    "x",    "y",     "black", "white", "lt", "rt",
                                "up", "down", "left", "right", "start", "back",  "ls", "rs"};
const char* const kTypes[] = {"u8", "u16", "u32", "i32", "f32"};
const uint32_t kTypeBytes[] = {1, 2, 4, 4, 4};
const char* const kOps[] = {"==", "!=", "<=", ">=", "<", ">"};

enum Type { kU8, kU16, kU32, kI32, kF32 };
enum Op { kEqual, kNotEqual, kAtMost, kAtLeast, kBelow, kAbove };
enum Phase { kIdle, kPending, kHolding, kDone };
enum FramePhase { kNoFrame, kWanted, kDelivered };

struct Condition {
    bool set;
    std::string name;
    Type type;
    uint32_t address;
    std::vector<uint32_t> offsets;
    Op op;
    double number;
};

struct Frame {
    FramePhase phase;
    std::vector<unsigned char> bgra;
    uint32_t width, height;
    std::chrono::steady_clock::time_point deadline;
};

struct Press {
    Phase phase;
    PadState pad;
    unsigned long long limit, frames;
    Condition condition;
    bool matched, has_value;
    double value;
    std::chrono::steady_clock::time_point deadline;
};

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
bool (*g_read_guest)(uint32_t, uint32_t, unsigned char*) = nullptr;
bool (*g_named_value)(const std::string&, double*) = nullptr;
void (*g_set_pad)(const PadState&) = nullptr;
std::mutex g_press_lock;
Press g_press;
std::mutex g_frame_lock;
Frame g_frame;
std::atomic<bool> g_frame_wanted(false);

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

std::string Hex(const unsigned char* bytes, size_t n) {
    std::string hex;
    for (size_t i = 0; i < n; i++) {
        hex += kHex[bytes[i] >> 4];
        hex += kHex[bytes[i] & 15];
    }
    return hex;
}

bool ParseDecimal(const std::string& word, unsigned long long& value) {
    if (word.empty() || word.size() > 19 || word.find_first_not_of("0123456789") != std::string::npos) return false;
    value = std::strtoull(word.c_str(), nullptr, 10);
    return true;
}

bool ParseCount(const std::string& word, unsigned long long high, unsigned long long& value) {
    return ParseDecimal(word, value) && value >= 1 && value <= high;
}

bool ParseAddress(const std::string& word, uint32_t& address) {
    std::string digits = word.compare(0, 2, "0x") == 0 || word.compare(0, 2, "0X") == 0 ? word.substr(2) : word;
    if (digits.empty() || digits.size() > 8 || digits.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
        return false;
    address = uint32_t(std::strtoul(digits.c_str(), nullptr, 16));
    return true;
}

bool ParseNumber(const std::string& word, double& value) {
    if (word.empty() || word.find_first_not_of("0123456789+-.eE") != std::string::npos) return false;
    char* end = nullptr;
    value = std::strtod(word.c_str(), &end);
    return end == word.c_str() + word.size() && std::isfinite(value);
}

bool ParseButtons(const std::string& list, PadState& pad) {
    pad = PadState();
    pad.held = true;
    if (list == "none") return true;
    for (size_t at = 0; at <= list.size();) {
        size_t end = std::min(list.find(',', at), list.size());
        const char* const* found = std::find(std::begin(kButtons), std::end(kButtons), list.substr(at, end - at));
        if (found == std::end(kButtons)) return false;
        size_t i = size_t(found - kButtons);
        if (i < 8) pad.analog[i] = 0xFF;
        else pad.buttons = uint16_t(pad.buttons | 1u << (i - 8));
        at = end + 1;
    }
    return true;
}

bool ParseChain(const std::string& text, Condition& condition) {
    size_t at = text.find_first_not_of('[');
    if (at == std::string::npos || at > kMaxHops) return false;
    size_t end = std::min(text.find(']', at), text.size());
    if (!ParseAddress(text.substr(at, end - at), condition.address)) return false;
    condition.offsets.assign(at, 0);
    for (size_t i = 0; i < condition.offsets.size(); i++) {
        if (end == text.size()) return false;
        at = end + 1;
        end = std::min(text.find(']', at), text.size());
        if (at == end) continue;
        if (text[at] != '+' || !ParseAddress(text.substr(at + 1, end - at - 1), condition.offsets[i])) return false;
    }
    return end == text.size();
}

bool ParseCondition(const std::string& text, Condition& condition) {
    size_t at = text.find_first_of("=!<>");
    if (at == std::string::npos) return false;
    const char* const* op = kOps;
    while (op != std::end(kOps) && text.compare(at, std::strlen(*op), *op) != 0) op++;
    if (op == std::end(kOps) || !ParseNumber(text.substr(at + std::strlen(*op)), condition.number)) return false;
    condition.set = true;
    condition.op = Op(op - kOps);
    std::string left = text.substr(0, at);
    if (left.compare(0, 6, "value:") == 0) {
        condition.name = left.substr(6);
        return !condition.name.empty();
    }
    size_t sign = left.find('@');
    if (sign == std::string::npos) return false;
    const char* const* type = std::find(std::begin(kTypes), std::end(kTypes), left.substr(0, sign));
    if (type == std::end(kTypes)) return false;
    condition.type = Type(type - kTypes);
    if (condition.type == kF32) {
        condition.number = std::strtof(text.c_str() + at + std::strlen(*op), nullptr);
        if (!std::isfinite(condition.number)) return false;
    }
    return ParseChain(left.substr(sign + 1), condition);
}

bool ReadGuest(uint32_t address, uint32_t size, unsigned char* out) {
    return uint64_t(address) + size <= 0x100000000ull && g_read_guest(address, size, out);
}

uint32_t Little(const unsigned char* bytes) {
    return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
}

bool ReadValue(const Condition& condition, double& value) {
    if (!condition.name.empty()) return g_named_value(condition.name, &value);
    uint32_t address = condition.address;
    for (size_t i = 0; i < condition.offsets.size(); i++) {
        unsigned char pointer[4];
        if (!ReadGuest(address, 4, pointer) || Little(pointer) == 0) return false;
        uint64_t next = uint64_t(Little(pointer)) + condition.offsets[i];
        if (next > 0xFFFFFFFFull) return false;
        address = uint32_t(next);
    }
    unsigned char bytes[4] = {};
    if (!ReadGuest(address, kTypeBytes[condition.type], bytes)) return false;
    uint32_t raw = Little(bytes);
    if (condition.type == kI32) {
        int32_t number;
        std::memcpy(&number, &raw, 4);
        value = number;
    } else if (condition.type == kF32) {
        float number;
        std::memcpy(&number, &raw, 4);
        value = number;
    } else {
        value = raw;
    }
    return true;
}

bool Holds(Op op, double value, double number) {
    switch (op) {
    case kEqual: return value == number;
    case kNotEqual: return value != number;
    case kAtMost: return value <= number;
    case kAtLeast: return value >= number;
    case kBelow: return value < number;
    case kAbove: return value > number;
    }
    return false;
}

std::string Number(double value, bool single) {
    if (!std::isfinite(value)) return "null";
    char text[32];
    std::snprintf(text, sizeof(text), single ? "%.9g" : "%.17g", value);
    return text;
}

std::string PressReply(const Press& press) {
    bool single = press.condition.name.empty() && press.condition.type == kF32;
    return "{\"frames\":" + std::to_string(press.frames) + ",\"matched\":" + (press.matched ? "true" : "false") +
           ",\"value\":" + (press.has_value ? Number(press.value, single) : "null") + "}";
}

std::string Base64(const std::vector<unsigned char>& bytes) {
    std::string text;
    text.reserve((bytes.size() + 2) / 3 * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        size_t n = std::min<size_t>(3, bytes.size() - i);
        uint32_t group = uint32_t(bytes[i]) << 16;
        if (n > 1) group |= uint32_t(bytes[i + 1]) << 8;
        if (n > 2) group |= bytes[i + 2];
        for (size_t k = 0; k < 4; k++) text += k <= n ? kBase64[(group >> (18 - 6 * k)) & 63] : '=';
    }
    return text;
}

std::string FrameReply(const Frame& frame) {
    if (!frame.width || !frame.height) return Error("the frame could not be read back");
    return "{\"width\":" + std::to_string(frame.width) + ",\"height\":" + std::to_string(frame.height) +
           ",\"bgra\":\"" + Base64(frame.bgra) + "\"}";
}

void ReleaseFrame() {
    g_frame_wanted = false;
    g_frame = Frame();
}

void Release(Press& press) {
    if (press.phase == kHolding) g_set_pad(PadState());
    press = Press();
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

std::string AnswerRead(const std::vector<std::string>& words) {
    uint32_t address;
    unsigned long long size;
    if (!g_read_guest) return Error("no guest memory");
    if (words.size() != 4 || !ParseAddress(words[2], address) || !ParseCount(words[3], kReadBytes, size))
        return Error("usage: read <hex address> <size 1 to 4096>");
    std::vector<unsigned char> bytes(size_t(size), 0);
    if (!ReadGuest(address, uint32_t(size), &bytes[0])) return Error("unreadable");
    char at[16];
    std::snprintf(at, sizeof(at), "0x%08x", unsigned(address));
    return "{\"address\":\"" + std::string(at) + "\",\"bytes\":\"" + Hex(&bytes[0], bytes.size()) + "\"}";
}

std::string AnswerPress(std::vector<std::string> words, bool busy, bool& parked) {
    const bool wait = words[1] == "wait";
    if (wait) words.insert(words.begin() + 2, "none");
    const bool until = words.size() == 6 && words[4] == "until";
    if (!until && (wait || words.size() != 4))
        return Error(wait ? "usage: wait <frames> until <condition>"
                          : "usage: press <buttons> <frames> [until <condition>]");
    Press press = Press();
    if (!ParseButtons(words[2], press.pad)) return Error("bad buttons " + words[2]);
    if (!ParseCount(words[3], kMaxFrames, press.limit)) return Error("bad frames " + words[3] + ", 1 to 36000");
    if (until && !ParseCondition(words[5], press.condition)) return Error("bad condition " + words[5]);
    if (!press.condition.name.empty() && !g_named_value) return Error("no named values");
    if (press.condition.set && press.condition.name.empty() && !g_read_guest) return Error("no guest memory");
    if (busy) return Error("busy");
    press.phase = kPending;
    long long cap_ms = static_cast<long long>(press.limit) * 1000 / 30 + 10000;
    press.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(cap_ms);
    std::lock_guard<std::mutex> lock(g_press_lock);
    g_press = press;
    parked = true;
    return std::string();
}

std::string AnswerFrame(const std::vector<std::string>& words, bool busy, bool& parked) {
    if (words.size() != 2) return Error("usage: frame");
    if (busy) return Error("busy");
    std::lock_guard<std::mutex> lock(g_frame_lock);
    g_frame = Frame();
    g_frame.phase = kWanted;
    g_frame.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kFrameWaitMs);
    g_frame_wanted = true;
    parked = true;
    return std::string();
}

std::string Answer(const std::string& request, bool busy, bool& parked) {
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
        if (words.size() > 2 && !ParseDecimal(words[2], since)) return Error("bad sequence " + words[2]);
        return LogReply(since);
    }
    if (words[1] == "read") return AnswerRead(words);
    if (words[1] == "press" || words[1] == "wait") return AnswerPress(words, busy, parked);
    if (words[1] == "frame") return AnswerFrame(words, busy, parked);
    return Error("unknown command " + words[1]);
}

std::chrono::steady_clock::time_point IoDeadline() {
    return std::chrono::steady_clock::now() + std::chrono::milliseconds(kIoTimeoutMs);
}

bool Expired(std::chrono::steady_clock::time_point deadline) {
    return g_stopping.load() || std::chrono::steady_clock::now() >= deadline;
}

void Reply(Socket client, std::string reply) {
    reply += '\n';
    for (size_t sent = 0; sent < reply.size();) {
        if (g_stopping.load()) return;
        int n = int(send(client, reply.data() + sent, int(std::min(reply.size() - sent, kRequestBytes)), kSendFlags));
        if (n <= 0) return;
        sent += size_t(n);
    }
    shutdown(client, kShutSend);
    const std::chrono::steady_clock::time_point deadline = IoDeadline();
    char rest[1024];
    for (size_t drained = 0; drained < 16 * kRequestBytes && !Expired(deadline);) {
        int n = int(recv(client, rest, int(sizeof(rest)), 0));
        if (n <= 0) break;
        drained += size_t(n);
    }
}

bool Serve(Socket client, bool busy) {
    const std::chrono::steady_clock::time_point deadline = IoDeadline();
    std::string request;
    size_t end;
    while ((end = request.find('\n')) == std::string::npos && request.size() < kRequestBytes) {
        if (Expired(deadline)) return false;
        char buffer[1024];
        int got = int(recv(client, buffer, int(sizeof(buffer)), 0));
        if (got <= 0) return false;
        request.append(buffer, size_t(got));
    }
    std::string reply;
    bool parked = false;
    if (end == std::string::npos || end >= kRequestBytes) {
        reply = Error("request longer than 4096 bytes");
    } else {
        request.resize(end);
        if (!request.empty() && request[request.size() - 1] == '\r') request.resize(request.size() - 1);
        reply = Answer(request, busy, parked);
    }
    if (!parked) Reply(client, reply);
    return parked;
}

bool Gone(Socket client) {
    char rest[1024];
    return Readable(client, 0) && recv(client, rest, int(sizeof(rest)), 0) <= 0;
}

bool Finished(bool gone, std::string& reply) {
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(g_frame_lock);
        if (g_frame.phase != kNoFrame) {
            if (g_frame.phase == kDelivered) reply = FrameReply(g_frame);
            else if (!gone && now < g_frame.deadline) return false;
            else reply = Error("no frames");
            ReleaseFrame();
            return true;
        }
    }
    std::lock_guard<std::mutex> lock(g_press_lock);
    if (g_press.phase == kDone) reply = PressReply(g_press);
    else if (!gone && now < g_press.deadline) return false;
    else reply = "{\"error\":\"no frames\",\"frames\":" + std::to_string(g_press.frames) + "}";
    Release(g_press);
    return true;
}

Socket Tend(Socket client) {
    const bool gone = Gone(client);
    std::string reply;
    if (!Finished(gone, reply)) return client;
    if (!gone) Reply(client, reply);
    CloseSocket(client);
    return kNoSocket;
}

void Run() {
    Socket parked = kNoSocket;
    while (!g_stopping.load()) {
        if (parked != kNoSocket) parked = Tend(parked);
        if (!Readable(g_listener, parked == kNoSocket ? kPollMs : kPressPollMs)) continue;
        Socket client = accept(g_listener, nullptr, nullptr);
        if (client == kNoSocket) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
            continue;
        }
        Prepare(client);
        if (SetBlocking(client, true) && Serve(client, parked != kNoSocket)) parked = client;
        else CloseSocket(client);
    }
    if (parked == kNoSocket) return;
    {
        std::lock_guard<std::mutex> lock(g_frame_lock);
        ReleaseFrame();
    }
    {
        std::lock_guard<std::mutex> lock(g_press_lock);
        Release(g_press);
    }
    CloseSocket(parked);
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
    token = Hex(bytes, sizeof(bytes));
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
    if (g_running || !config.status_json || !config.set_pad) return false;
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
    g_read_guest = config.read_guest;
    g_named_value = config.named_value;
    g_set_pad = config.set_pad;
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

void OnFrame() {
    std::lock_guard<std::mutex> lock(g_press_lock);
    Press& press = g_press;
    if (press.phase == kPending) {
        g_set_pad(press.pad);
        press.phase = kHolding;
        return;
    }
    if (press.phase != kHolding) return;
    press.frames++;
    if (press.condition.set) {
        press.has_value = ReadValue(press.condition, press.value);
        press.matched = press.has_value && Holds(press.condition.op, press.value, press.condition.number);
    } else {
        press.matched = press.frames == press.limit;
    }
    if (!press.matched && press.frames < press.limit) return;
    g_set_pad(PadState());
    press.phase = kDone;
}

bool FrameWanted() { return g_frame_wanted.load(); }

void DeliverFrame(std::vector<unsigned char> bgra, uint32_t width, uint32_t height) {
    std::lock_guard<std::mutex> lock(g_frame_lock);
    if (g_frame.phase != kWanted) return;
    g_frame_wanted = false;
    bool whole = bgra.size() == size_t(width) * height * 4;
    g_frame.bgra.swap(bgra);
    g_frame.width = whole ? width : 0;
    g_frame.height = whole ? height : 0;
    g_frame.phase = kDelivered;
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
