#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "cpu/x86_ops.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/resource.h>
#endif

namespace {

constexpr uint64_t kGuestSpan = (1ull << 32) + (1ull << 16);

struct Trap {
    uint32_t va;
    std::string what;
};

std::vector<uint32_t> g_icalls;

#ifdef __linux__
void RaiseAddressLimitByGuest() {
    rlimit limit;
    if (getrlimit(RLIMIT_AS, &limit) != 0 || limit.rlim_cur == RLIM_INFINITY) return;
    limit.rlim_cur = std::min<rlim_t>(limit.rlim_cur + kGuestSpan, limit.rlim_max);
    setrlimit(RLIMIT_AS, &limit);
}
#endif

uint8_t* ReserveGuest() {
#ifdef _WIN32
    return static_cast<uint8_t*>(VirtualAlloc(nullptr, kGuestSpan, MEM_RESERVE, PAGE_NOACCESS));
#else
#ifdef __linux__
    RaiseAddressLimitByGuest();
#endif
    void* p = mmap(nullptr, kGuestSpan, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
#endif
}

bool CommitGuest(uint8_t* at, size_t size) {
#ifdef _WIN32
    return VirtualAlloc(at, size, MEM_COMMIT, PAGE_READWRITE) != nullptr;
#else
    return mprotect(at, size, PROT_READ | PROT_WRITE) == 0;
#endif
}

std::vector<std::string> Split(const std::string& line) {
    std::vector<std::string> out;
    std::istringstream in(line);
    for (std::string t; in >> t;) out.push_back(t);
    return out;
}

uint64_t Hex(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 16); }

std::vector<uint8_t> HexBytes(const std::string& s) {
    std::vector<uint8_t> out(s.size() / 2);
    for (size_t i = 0; i < out.size(); i++) out[i] = uint8_t(std::strtoul(s.substr(i * 2, 2).c_str(), nullptr, 16));
    return out;
}

[[noreturn]] void Die(const char* what) {
    std::fprintf(stderr, "x86_oracle_host: %s\n", what);
    std::exit(2);
}

}

void x86_icall(X86Context&, uint8_t*, uint32_t target) { g_icalls.push_back(target); }
void x86_resume(X86Context&, uint8_t*, const X86Resume& r) { throw Trap{r.target, "resume"}; }
void x86_kernel(X86Context&, uint8_t*, uint32_t ordinal) { throw Trap{ordinal, "kernel call"}; }
void x86_trap(X86Context&, uint32_t va, const char* what) { throw Trap{va, what}; }
void x86_priv(X86Context&, uint32_t va, const char* what) { throw Trap{va, what}; }
uint32_t x86_trace(X86Context&, uint32_t, uint32_t) { return 0; }
uint64_t x86_rdtsc() { return 0; }
void x86_cpuid(X86Context&) {}

int main(int argc, char** argv) {
    if (argc < 2) Die("usage: x86_oracle_host <runs file> [first run]");
    std::ifstream in(argv[1]);
    if (!in) Die("cannot open the runs file");
    size_t first = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 0;
    uint8_t* base = ReserveGuest();
    if (!base) Die("cannot reserve the guest address space");

    std::unordered_map<uint32_t, X86Func*> functions;
    for (const X86FuncMapping* m = X86FuncMappings; m->host; m++) functions[m->guest] = m->host;

    uint32_t data_at = 0, data_size = 0, stop = 0;
    std::unordered_map<uint32_t, std::vector<uint8_t>> fills;
    std::vector<uint8_t> before;
    size_t index = 0;
    for (std::string line; std::getline(in, line);) {
        std::vector<std::string> t = Split(line);
        if (t.empty()) continue;
        if (t[0] == "M") {
            if (!CommitGuest(base + Hex(t[1]), Hex(t[2]))) Die("cannot commit guest memory");
        } else if (t[0] == "I") {
            std::vector<uint8_t> bytes = HexBytes(t[2]);
            std::memcpy(base + Hex(t[1]), bytes.data(), bytes.size());
        } else if (t[0] == "D") {
            data_at = uint32_t(Hex(t[1]));
            data_size = uint32_t(Hex(t[2]));
        } else if (t[0] == "S") {
            stop = uint32_t(Hex(t[1]));
        } else if (t[0] == "F") {
            std::vector<uint8_t>& fill = fills[uint32_t(Hex(t[1]))];
            fill.assign(data_size, 0);
            uint32_t x = uint32_t(Hex(t[2]));
            if (x)
                for (uint8_t& b : fill) {
                    x = x * 1664525u + 1013904223u;
                    b = uint8_t(x >> 24);
                }
            for (size_t i = 3; i + 1 < t.size(); i += 2) {
                std::vector<uint8_t> bytes = HexBytes(t[i + 1]);
                std::memcpy(fill.data() + (Hex(t[i]) - data_at), bytes.data(), bytes.size());
            }
        } else if (t[0] == "R") {
            if (index++ < first) continue;
            size_t k = 1;
            uint32_t id = uint32_t(Hex(t[k++]));
            uint32_t fn = uint32_t(Hex(t[k++]));
            auto fill = fills.find(uint32_t(Hex(t[k++])));
            auto func = functions.find(fn);
            if (fill == fills.end()) Die("run names an unknown fill");
            X86Context ctx{};
            uint32_t* regs[8] = {&ctx.eax, &ctx.ecx, &ctx.edx, &ctx.ebx, &ctx.esp, &ctx.ebp, &ctx.esi, &ctx.edi};
            for (uint32_t* r : regs) *r = uint32_t(Hex(t[k++]));
            uint32_t flags = uint32_t(Hex(t[k++]));
            ctx.cf = flags & 1;
            ctx.zf = (flags >> 1) & 1;
            ctx.sf = (flags >> 2) & 1;
            ctx.of = (flags >> 3) & 1;
            ctx.pf = (flags >> 4) & 1;
            ctx.df = (flags >> 5) & 1;
            ctx.fcw = uint16_t(Hex(t[k++]));
            ctx.mxcsr = 0x1F80;
            for (uint64_t& m : ctx.mm) m = Hex(t[k++]);
            for (X86Xmm& x : ctx.xmm)
                for (uint32_t& u : x.u) u = uint32_t(Hex(t[k++]));
            before = fill->second;
            size_t patches = Hex(t[k++]);
            for (size_t i = 0; i < patches; i++, k += 2) {
                std::vector<uint8_t> bytes = HexBytes(t[k + 1]);
                std::memcpy(before.data() + (Hex(t[k]) - data_at), bytes.data(), bytes.size());
            }
            std::memcpy(base + data_at, before.data(), data_size);
            g_icalls.clear();
            std::string status = "ok";
            if (func == functions.end()) {
                status = "nofunction";
            } else {
                try {
                    func->second(ctx, base);
                    if (g_icalls.size() != 1 || g_icalls[0] != stop) status = "icall";
                } catch (const Trap& trap) {
                    char va[16];
                    std::snprintf(va, sizeof(va), "%X", trap.va);
                    status = "trap:" + std::string(va) + ":" + trap.what;
                    for (char& c : status)
                        if (c == ' ') c = '_';
                }
            }
            std::printf("%X %s", id, status.c_str());
            for (uint32_t* r : regs) std::printf(" %X", *r);
            std::printf(" %X %X %X %X", ctx.cf | ctx.zf << 1 | ctx.sf << 2 | ctx.of << 3 | ctx.pf << 4 | ctx.df << 5, ctx.top & 7,
                        unsigned(ctx.fsw), unsigned(ctx.fcw));
            for (int i = 0; i < 8; i++) {
                uint64_t bits;
                std::memcpy(&bits, &X87_ST(i), 8);
                std::printf(" %" PRIX64, bits);
            }
            for (uint64_t m : ctx.mm) std::printf(" %" PRIX64, m);
            for (const X86Xmm& x : ctx.xmm)
                for (uint32_t u : x.u) std::printf(" %X", u);
            const uint8_t* now = base + data_at;
            for (uint32_t i = 0; i < data_size; i++)
                if (now[i] != before[i]) std::printf(" %X:%X", data_at + i, unsigned(now[i]));
            std::printf("\n");
            std::fflush(stdout);
        }
    }
    return 0;
}
