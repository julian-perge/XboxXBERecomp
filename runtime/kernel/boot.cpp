#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <fstream>

#include "app/app.h"
#include "bridge/bridge.h"
#include "kernel/kernel.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <SDL3/SDL.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#if defined(__linux__)
// glibc 2.44 declares pidfd_open with C++ linkage under clang, so the system call is made by number.
#include <sys/syscall.h>
#endif
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>

#include "core/host.h"
#endif
#include "xbe/xbe.h"

namespace dispatch {
void Init();
uint32_t EntryPoint();
uint32_t KernelThunkAddress(uint32_t ordinal);
}  // namespace dispatch

namespace xnet {
void CloseSockets();  // xdk/xnet.cpp
}

namespace kernel {

uint8_t* g_base = nullptr;
std::string g_launch_file;

namespace {
uint32_t g_saved_data = 0;
bool g_mark = false, g_kept_marked = false;
std::string g_picture, g_kept_picture;  // the last picture the title showed, raw path string with its terminator
constexpr uint32_t kPersistMagic = 0x50535044;  // "DPSP"

std::string PersistFile() { return g_launch_file.substr(0, g_launch_file.find_last_of("/\\") + 1) + "display.bin"; }

// surface header (Common, Data, Lock, Format, Size) then the pixels at +0x40, as the XDK lays out its persisted copy
void LoadPersistedDisplay() {
    std::ifstream f(PersistFile(), std::ios::binary);
    uint32_t head[7] = {};
    if (!f.read(reinterpret_cast<char*>(head), sizeof head) || head[0] != kPersistMagic || !head[4] || head[4] > 0x800000 ||
        head[6] > 1040)
        return;
    uint32_t block = mem::AllocContiguous(0x40 + head[4], 0, 0xFFFFFFFF, 0x1000);
    if (!block || !f.read(static_cast<char*>(HostPtr(block + 0x40)), head[4])) return;
    g_kept_picture.resize(head[6]);
    if (!f.read(g_kept_picture.data(), head[6])) g_kept_picture.clear();
    W32(block, (head[1] & 0xFFFF0000) | 1);
    W32(block + 4, mem::PhysicalFromVirtual(block + 0x40));
    W32(block + 8, 0);
    W32(block + 0xC, head[2]);
    W32(block + 0x10, head[3]);
    g_saved_data = block;
    g_kept_marked = head[5] != 0;
    LOGI("boot: display kept from the previous run, %u bytes%s", head[4], g_kept_marked ? ", marked" : "");
}
}  // namespace

void SavePersistedDisplay(uint32_t common, uint32_t format, uint32_t size, const void* pixels, uint32_t bytes) {
    if (FILE* f = std::fopen(PersistFile().c_str(), "wb")) {
        uint32_t head[7] = {kPersistMagic, common, format, size, bytes, g_mark, uint32_t(g_picture.size())};
        std::fwrite(head, sizeof head, 1, f);
        std::fwrite(pixels, 1, bytes, f);
        std::fwrite(g_picture.data(), 1, g_picture.size(), f);
        std::fclose(f);
    }
}

void MarkPersistedDisplay() { g_mark = true; }
bool KeptDisplayMarked() { return g_kept_marked; }
void SetShownPicture(std::string path) { g_picture = std::move(path); }
const std::string& KeptPicture() { return g_kept_picture; }

uint32_t SavedDataAddress() { return g_saved_data; }
void SetSavedDataAddress(uint32_t surface) { g_saved_data = surface; }
const xbe::Image* g_image = nullptr;
static xbe::Image g_xbe;

bool Boot(std::vector<uint8_t> xbe, const std::string& xbe_name, const std::string& game_dir, const std::string& data_dir,
          const std::string& cache_dir) {
    if (!mem::Init()) return false;
    g_base = mem::Base();

    std::string err;
    if (!g_xbe.Parse(std::move(xbe), err)) {
        LOGE("boot: %s: %s", xbe_name.c_str(), err.c_str());
        return false;
    }
    g_image = &g_xbe;
    const xbe::Image& img = g_xbe;
    if (img.entry != dispatch::EntryPoint()) {
        LOGE("boot: %s entry %08X does not match the recompiled entry %08X, wrong executable", xbe_name.c_str(), img.entry,
             dispatch::EntryPoint());
        return false;
    }
    LOGI("boot: title %08X, entry %08X, %zu sections", img.title_id, img.entry, img.sections.size());
    for (auto& l : img.libraries) LOGI("boot: library %-8s %u.%u.%u", l.name.c_str(), l.major, l.minor, l.build);

    mem::ReserveImage(img.base, img.image_size);
    std::memcpy(g_base + img.base, img.file.data(), std::min<size_t>(img.header_size, img.file.size()));
    // XBE header 0x120 points at the section headers, 56 bytes each, +0x18 is the reference count that marks one loaded
    uint32_t sec_hdr = img.U32(0x120);
    for (size_t i = 0; i < img.sections.size(); i++) {
        auto& s = img.sections[i];
        if (!(s.flags & xbe::kPreload)) continue;
        std::memcpy(g_base + s.va, img.file.data() + s.raw, std::min(s.rsize, s.vsize));
        W32(sec_hdr + uint32_t(i) * 56 + 0x18, 1);
    }
    if (app::kGame.loaded) app::kGame.loaded();

    InitKernelData();
    dispatch::Init();

    uint32_t missing = 0;
    for (uint32_t slot = img.kernel_thunk;; slot += 4) {
        uint32_t v = R32(slot);
        if (!v) break;
        uint32_t ord = v & 0x7FFFFFFF;  // high bit flags an import by ordinal
        uint32_t data = DataAddress(ord);
        W32(slot, data ? data : dispatch::KernelThunkAddress(ord));
        if (!HasExport(ord)) {
            LOGW("boot: kernel import %u (%s) has no implementation", ord, ExportName(ord));
            missing++;
        }
    }
    LOGI("boot: kernel imports resolved, %u missing", missing);

    MountDefaults(game_dir, data_dir, cache_dir);

    // a quick reboot into this title left its launch data page behind
    g_launch_file = data_dir + "/launch.bin";
    std::ifstream lf(g_launch_file, std::ios::binary);
    if (lf) {
        uint32_t page = mem::AllocContiguous(0x1000, 0, 0xFFFFFFFF, 0x1000);
        lf.read(static_cast<char*>(HostPtr(page)), 0x1000);
        lf.close();
        std::remove(g_launch_file.c_str());
        W32(g_launch_data_page_va, page);
        LOGI("boot: launch data from the previous run, type %u", R32(page));
        LoadPersistedDisplay();
    }
    std::remove(PersistFile().c_str());

    uint32_t tls = 0;
    if (img.tls_addr) tls = ((img.tls.data_end - img.tls.data_start + img.tls.zero_fill + 15) & ~15u) + 4;
    ThreadRef t = CreateThread(std::max<uint32_t>(img.stack_commit, 0x10000), tls, 0, img.entry, 0, false);
    StartThread(t);
    return true;
}

const char* ImageExe(std::string xbe_path) {
    for (char& c : xbe_path) c = char(std::tolower(uint8_t(c)));
    // Xbox paths ignore case; a row keeps the xbe's own name, which the code DLL and config lookups compare exactly
    for (auto& [xbe, exe] : app::kGame.images) {
        std::string name = xbe;
        for (char& c : name) c = char(std::tolower(uint8_t(c)));
        size_t n = name.size();
        if (xbe_path.size() >= n && xbe_path.compare(xbe_path.size() - n, n, name) == 0 &&
            (xbe_path.size() == n || xbe_path[xbe_path.size() - n - 1] == '\\' || xbe_path[xbe_path.size() - n - 1] == ';'))
            return exe;
    }
    return nullptr;
}

std::wstring HandoverEvent(unsigned long process) {
    return L"Local\\" + std::wstring(app::kGame.name) + L"Handover-" + std::to_wstring(process);
}

namespace {

#ifdef _WIN32
constexpr wchar_t kWindowArgument[] = L" --window ";

// the arguments without one an earlier launch gave, " --name value"
std::wstring WithoutArgument(std::wstring args, const wchar_t* name) {
    size_t at = args.find(name);
    if (at == std::wstring::npos) return args;
    size_t end = args.find(L' ', at + std::wcslen(name));
    return args.erase(at, end == std::wstring::npos ? std::wstring::npos : end - at);
}

// the window's place, so the next instance opens on the same monitor (app/main.cpp)
std::wstring WindowArgument() {
    HWND hwnd = static_cast<HWND>(app::Window());
    RECT r;
    if (!hwnd || IsIconic(hwnd) || !GetWindowRect(hwnd, &r)) return L"";
    std::wstring rect = std::to_wstring(r.left) + L"," + std::to_wstring(r.top) + L"," + std::to_wstring(r.right) +
                        L"," + std::to_wstring(r.bottom);
    return kWindowArgument + rect;
}
#else
constexpr char kWindowArgument[] = "--window";

// The window's place as "left,top,right,bottom" in screen coordinates, so the next instance opens on the same
// monitor. Empty when there is no window or it is minimized.
std::string WindowRect() {
    auto read = [](void* out) {
        auto* window = static_cast<SDL_Window*>(app::Window());
        int x = 0, y = 0, w = 0, h = 0;
        if (!window || (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) || !SDL_GetWindowPosition(window, &x, &y) ||
            !SDL_GetWindowSize(window, &w, &h))
            return;
        *static_cast<std::string*>(out) =
            std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(x + w) + "," + std::to_string(y + h);
    };
    // SDL's video calls belong to the window thread, and a guest thread asks here.
    std::string rect;
    SDL_RunOnMainThread(read, &rect, true);
    return rect;
}

// The arguments of the next instance: this one's behind the new executable, with this window's place.
std::vector<std::string> RelaunchArguments(const std::string& path) {
    std::vector<std::string> args{path};
    std::vector<std::string> own = host::CommandLine();
    bool relaunched = false;
    for (size_t i = 1; i < own.size(); i++) {
        if (own[i] == kWindowArgument) {
            i++;
            continue;
        }
        relaunched = relaunched || own[i].find("--relaunched") != std::string::npos;
        args.push_back(own[i]);
    }
    if (std::string rect = WindowRect(); !rect.empty()) {
        args.emplace_back(kWindowArgument);
        args.push_back(rect);
    }
    if (!relaunched) args.emplace_back("--relaunched");
    return args;
}

void SetCloseOnExec(int fd) { fcntl(fd, F_SETFD, FD_CLOEXEC); }

// The socket that stands for the Windows handover event of the process: an abstract name on Linux, and a file in
// /tmp elsewhere. app/handover.cpp builds the same address.
bool HandoverAddress(pid_t process, sockaddr_un& addr, socklen_t& len, std::string& file) {
    std::string name = host::Utf8(HandoverEvent(static_cast<unsigned long>(process)));
    addr = {};
    addr.sun_family = AF_UNIX;
#if defined(__linux__)
    if (name.size() + 1 >= sizeof(addr.sun_path)) return false;
    std::memcpy(addr.sun_path + 1, name.data(), name.size());
    len = socklen_t(offsetof(sockaddr_un, sun_path) + 1 + name.size());
#else
    // The user id in the name keeps two users of one machine from blocking each other with a file that the other
    // cannot remove.
    for (char& c : name)
        if (c == '/' || c == '\\') c = '_';
    file = "/tmp/" + name + "-" + std::to_string(getuid());
    if (file.size() + 1 >= sizeof(addr.sun_path)) return false;
    std::memcpy(addr.sun_path, file.c_str(), file.size() + 1);
    len = socklen_t(sizeof(addr));
#endif
    return true;
}
#endif

}  // namespace

void Relaunch(const char* exe) {
    logx::Flush();
    bridge::Stop();
#ifdef _WIN32
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring path = self;
    path = path.substr(0, path.find_last_of(L'\\') + 1) + std::wstring(exe, exe + std::strlen(exe)) + L".exe";
    // the command line keeps its arguments (--instance) behind the new executable
    std::wstring line = GetCommandLineW();
    size_t args = line[0] == L'"' ? line.find(L'"', 1) + 1 : line.find(L' ');
    std::wstring rest = args == std::wstring::npos ? L"" : WithoutArgument(line.substr(args), kWindowArgument);
    line = L"\"" + path + L"\"" + rest + WindowArgument();
    if (line.find(L"--relaunched") == std::wstring::npos) line += L" --relaunched";  // no boot splash again
    // this process lives on through the handover: the new one binds the same ports
    xnet::CloseSockets();
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(path.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
        // this window stays up until the new instance shows its first frames (HandoverEvent), so no gap shows
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, HandoverEvent(pi.dwProcessId).c_str());
        AllowSetForegroundWindow(pi.dwProcessId);
        g_relaunching = true;
        ResumeThread(pi.hThread);
        HANDLE wait[] = {ready, pi.hProcess};
        if (ready) WaitForMultipleObjects(2, wait, FALSE, 15000);
        if (ready) ::CloseHandle(ready);
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
    } else {
        LOGE("relaunch: cannot start %s.exe (%lu)", exe, GetLastError());
    }
    logx::Exit(0);
#else
    std::string path = host::ExePath();
    if (path.empty()) {
        LOGE("relaunch: cannot find own executable");
        logx::Exit(0);
    }
    path = path.substr(0, path.find_last_of('/') + 1) + exe;
    std::vector<std::string> args = RelaunchArguments(path);
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    // This process lives on through the handover, and the new one binds the same ports.
    xnet::CloseSockets();

    // The handover socket carries the child's process id, which exists only after fork. The child waits on a pipe
    // until this process listens on the socket. A closed pipe releases the child too, so no failure below leaves
    // it blocked.
    int sync_pipe[2] = {-1, -1};
#if defined(__linux__)
    bool piped = pipe2(sync_pipe, O_CLOEXEC) == 0;
#else
    bool piped = pipe(sync_pipe) == 0;
    if (piped) {
        SetCloseOnExec(sync_pipe[0]);
        SetCloseOnExec(sync_pipe[1]);
    }
#endif
    pid_t child = piped ? fork() : -1;
    if (child < 0) {
        LOGE("relaunch: cannot start %s (%s)", exe, std::strerror(errno));
        logx::Exit(0);
    }
    if (child == 0) {
        // Between fork and exec only async-signal-safe calls are allowed: no allocation and no logging.
        close(sync_pipe[1]);
        char byte;
        ssize_t r;
        do {
            r = read(sync_pipe[0], &byte, 1);
        } while (r < 0 && errno == EINTR);
        execv(path.c_str(), argv.data());
        _Exit(127);
    }
    close(sync_pipe[0]);

    int listener = -1, pidfd = -1;
    bool listening = false;
    sockaddr_un addr;
    socklen_t addr_len = 0;
    std::string handover_file;
    if (!HandoverAddress(child, addr, addr_len, handover_file)) {
        LOGE("relaunch: handover socket name too long");
    } else if ((listener = socket(AF_UNIX, SOCK_STREAM, 0)) < 0) {
        LOGE("relaunch: handover socket failed (%s)", std::strerror(errno));
    } else {
        SetCloseOnExec(listener);
        if (!handover_file.empty()) unlink(handover_file.c_str());
        if (bind(listener, reinterpret_cast<const sockaddr*>(&addr), addr_len) != 0) {
            LOGE("relaunch: handover bind failed (%s)", std::strerror(errno));
        } else if (listen(listener, 1) != 0) {
            LOGE("relaunch: handover listen failed (%s)", std::strerror(errno));
        } else {
            listening = true;
#if defined(__linux__)
            pidfd = int(::syscall(SYS_pidfd_open, child, 0u));
            if (pidfd < 0) LOGW("relaunch: pidfd failed (%s), child exit will not cut the wait short", std::strerror(errno));
#endif
        }
    }

    g_relaunching = true;
    {
        // A child that died already must not end this process with SIGPIPE.
        auto prev = std::signal(SIGPIPE, SIG_IGN);
        const char go = 1;
        while (write(sync_pipe[1], &go, 1) < 0 && errno == EINTR) {
        }
        std::signal(SIGPIPE, prev);
    }
    close(sync_pipe[1]);

    bool reaped = false;
    if (listening) {
        // This window stays up until the new instance shows its first frames (one byte on the connection), the
        // child ends, or 15 s pass.
        int conn = -1;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        for (;;) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) break;
            int timeout_ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            // Without a pidfd the child's state is asked for every 100 ms.
            if (pidfd < 0) timeout_ms = std::min(timeout_ms, 100);
            pollfd fds[2] = {{conn >= 0 ? conn : listener, POLLIN, 0}, {pidfd, POLLIN, 0}};
            int ready = poll(fds, pidfd >= 0 ? 2 : 1, timeout_ms);
            if (ready < 0) {
                if (errno == EINTR) continue;
                LOGW("relaunch: handover wait failed (%s)", std::strerror(errno));
                break;
            }
            if (pidfd < 0) {
                reaped = waitpid(child, nullptr, WNOHANG) == child;
                if (reaped) break;
            } else if (fds[1].revents & (POLLIN | POLLERR | POLLHUP)) {
                reaped = waitpid(child, nullptr, 0) == child;
                break;
            }
            if (!(fds[0].revents & (POLLIN | POLLERR | POLLHUP))) continue;
            if (conn < 0) {
                conn = accept(listener, nullptr, nullptr);
                if (conn >= 0) {
                    SetCloseOnExec(conn);
                } else if (errno != EINTR && errno != EAGAIN) {
                    LOGW("relaunch: handover accept failed (%s)", std::strerror(errno));
                    break;
                }
                continue;
            }
            char byte;
            ssize_t r = read(conn, &byte, 1);
            if (r == 1) break;
            if (r < 0 && errno == EINTR) continue;
            // A peer that closed without the byte gave up. The listener waits for another one.
            close(conn);
            conn = -1;
        }
        if (conn >= 0) close(conn);
    }
    if (listener >= 0) close(listener);
    if (pidfd >= 0) close(pidfd);
    if (!handover_file.empty()) unlink(handover_file.c_str());
    // A child that still runs is left to run, as on Windows.
    if (!reaped) waitpid(child, nullptr, WNOHANG);
    logx::Exit(0);
#endif
}

void Shutdown(int code) {
    LOGR("Exit (%d)", code);
    bridge::Stop();
    logx::Exit(code);
}

}  // namespace kernel
