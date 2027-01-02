#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "core/log.h"
#ifndef _WIN32
#include "cpu/x86_binding.h"
#endif
#include "cpu/x86_ops.h"
#include "kernel/kernel.h"
#include "xdk/hle.h"

#ifdef _WIN32
#include <intrin.h>

#ifdef __MINGW32__
// The functions the game code DLL calls, which it has no runtime for. The C functions are passed on to ucrtbase.dll,
// which every Windows 10 and later has. The C++ exception functions and the type_info vtable are the executable's own,
// from the libstdc++ and libgcc it links statically.
#pragma comment(linker, "-export:memcpy=ucrtbase.memcpy")
#pragma comment(linker, "-export:memmove=ucrtbase.memmove")
#pragma comment(linker, "-export:memset=ucrtbase.memset")
#pragma comment(linker, "-export:sin=ucrtbase.sin")
#pragma comment(linker, "-export:cos=ucrtbase.cos")
#pragma comment(linker, "-export:tan=ucrtbase.tan")
#pragma comment(linker, "-export:atan2=ucrtbase.atan2")
#pragma comment(linker, "-export:fmod=ucrtbase.fmod")
#pragma comment(linker, "-export:remainder=ucrtbase.remainder")
#pragma comment(linker, "-export:sqrt=ucrtbase.sqrt")
#pragma comment(linker, "-export:sqrtf=ucrtbase.sqrtf")
#pragma comment(linker, "-export:log2=ucrtbase.log2")
#pragma comment(linker, "-export:exp2=ucrtbase.exp2")
#pragma comment(linker, "-export:ldexp=ucrtbase.ldexp")
#pragma comment(linker, "-export:frexp=ucrtbase.frexp")
#pragma comment(linker, "-export:__cxa_begin_catch")
#pragma comment(linker, "-export:__cxa_end_catch")
#pragma comment(linker, "-export:__cxa_rethrow")
#pragma comment(linker, "-export:__gxx_personality_seh0")
#pragma comment(linker, "-export:_Unwind_Resume")
#pragma comment(linker, "-export:_ZSt9terminatev")
#pragma comment(linker, "-export:_ZTVN10__cxxabiv117__class_type_infoE,data")
#else
// the C runtime functions the game code DLL calls, passed on to the DLLs that have them
#pragma comment(linker, "/EXPORT:memcpy=vcruntime140.memcpy")
#pragma comment(linker, "/EXPORT:memmove=vcruntime140.memmove")
#pragma comment(linker, "/EXPORT:memset=vcruntime140.memset")
#pragma comment(linker, "/EXPORT:__CxxFrameHandler3=vcruntime140.__CxxFrameHandler3")
#pragma comment(linker, "/EXPORT:_CxxThrowException=vcruntime140._CxxThrowException")
#pragma comment(linker, "/EXPORT:sin=ucrtbase.sin")
#pragma comment(linker, "/EXPORT:cos=ucrtbase.cos")
#pragma comment(linker, "/EXPORT:tan=ucrtbase.tan")
#pragma comment(linker, "/EXPORT:atan2=ucrtbase.atan2")
#pragma comment(linker, "/EXPORT:fmod=ucrtbase.fmod")
#pragma comment(linker, "/EXPORT:remainder=ucrtbase.remainder")
#pragma comment(linker, "/EXPORT:sqrt=ucrtbase.sqrt")
#pragma comment(linker, "/EXPORT:sqrtf=ucrtbase.sqrtf")
#pragma comment(linker, "/EXPORT:log2=ucrtbase.log2")
#pragma comment(linker, "/EXPORT:exp2=ucrtbase.exp2")
#pragma comment(linker, "/EXPORT:ldexp=ucrtbase.ldexp")
#pragma comment(linker, "/EXPORT:frexp=ucrtbase.frexp")
#endif
#endif

namespace {

std::vector<X86Func*> g_table;  // one slot per code byte
std::vector<bool> g_continuation;
uint32_t g_lo = 0, g_hi = 0;
// the recompiled code's tables, exported by the game code DLL
const X86FuncMapping* g_mappings = nullptr;
const uint32_t* g_continuations = nullptr;
uint32_t g_entry = 0;

struct Export {
    const char* name = nullptr;
    kernel::KernelFn fn = nullptr;
    uint32_t data = 0;
};
Export g_exports[400];

void RecordMiss(uint32_t target, uint32_t ret) {
    const std::string& log = logx::Path();
    if (log.empty()) return;
    auto path = std::filesystem::path(log).parent_path() / "icall-misses.txt";
    if (FILE* f = std::fopen(path.string().c_str(), "a")) {
        std::fprintf(f, "0x%X 0x%X\n", target, ret);
        std::fclose(f);
    }
}

}  // namespace

// synthetic guest addresses for kernel functions reached through a pointer
constexpr uint32_t kKernelThunkBase = 0xFE000000;

namespace dispatch {

#ifndef _WIN32
// the game code library, its tables and the two ends of cpu/x86_binding.h
bool Load(const std::filesystem::path& library) {
    void* m = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!m) {
        LOGE("game code: %s", dlerror());
        return false;
    }
    auto find = [&](const char* name) {
        void* p = dlsym(m, name);
        if (!p) LOGE("game code: %s has no %s", library.string().c_str(), name);
        return p;
    };
    g_mappings = static_cast<const X86FuncMapping*>(find("X86FuncMappings"));
    g_continuations = static_cast<const uint32_t*>(find("X86Continuations"));
    auto* lo = static_cast<const uint32_t*>(find("X86CodeBase"));
    auto* hi = static_cast<const uint32_t*>(find("X86CodeEnd"));
    auto* entry = static_cast<const uint32_t*>(find("X86EntryPoint"));
    auto* binding = static_cast<const X86LibraryBinding*>(find("X86Binding"));
    if (!g_mappings || !g_continuations || !lo || !hi || !entry || !binding) return false;
#ifdef IMAGE_NAMED
    auto* symbols = static_cast<const X86Symbol*>(find("X86Symbols"));
    if (!symbols) return false;
    hle::ResolveSymbols(symbols);
#endif
    const X86HostBinding& host = kX86HostBinding;
    if (binding->id != host.id) {
        LOGE("game code: %s was built for another executable (id %08X, this executable has %08X)",
             library.string().c_str(), binding->id, host.id);
        return false;
    }
    *binding->services = {x86_icall, x86_resume, x86_kernel, x86_trap, x86_priv, x86_trace, x86_rdtsc, x86_cpuid,
                          x86_debug_service};
    std::copy_n(host.overrides, host.override_count, binding->overrides);
    std::copy_n(host.hooks, host.hook_count, binding->hooks);
    std::copy_n(binding->imports, host.import_count, host.imports);
    g_lo = *lo;
    g_hi = *hi;
    g_entry = *entry;
    return true;
}
#else
#ifdef __MINGW32__
// The runtime pseudo relocations of a MinGW game code DLL, which cpu/x86_ops.h leaves to the executable, applied as
// the MinGW runtime applies them to its own module. Each one names a word of the DLL and the import address table
// entry of the data the word refers to. lld wrote the address of that entry into the word, so the distance from the
// entry to the data the loader put in it is added. The DLL exports the two ends of the list (add_xbe_image).
bool ApplyPseudoRelocations(HMODULE m, const std::filesystem::path& dll) {
    struct Relocation {
        uint32_t sym, target, flags;
    };
    auto* begin = reinterpret_cast<const uint32_t*>(GetProcAddress(m, "__RUNTIME_PSEUDO_RELOC_LIST__"));
    auto* end = reinterpret_cast<const uint32_t*>(GetProcAddress(m, "__RUNTIME_PSEUDO_RELOC_LIST_END__"));
    if (!begin || !end) {
        LOGE("game code: %ls has no pseudo relocation list", dll.c_str());
        return false;
    }
    if (end - begin < 3) return true;
    if (begin[0] != 0 || begin[1] != 0 || begin[2] != 1) {
        LOGE("game code: %ls has pseudo relocations of a version other than 2", dll.c_str());
        return false;
    }
    uint8_t* base = reinterpret_cast<uint8_t*>(m);
    for (auto* r = reinterpret_cast<const Relocation*>(begin + 3); reinterpret_cast<const uint32_t*>(r) < end; r++) {
        uint8_t* target = base + r->target;
        int64_t delta = int64_t(*reinterpret_cast<uintptr_t*>(base + r->sym) - uintptr_t(base + r->sym));
        uint32_t bits = r->flags & 0xFF;
        DWORD protect;
        if (!VirtualProtect(target, bits / 8, PAGE_EXECUTE_READWRITE, &protect)) {
            LOGE("game code: VirtualProtect failed on a pseudo relocation of %ls (error %lu)", dll.c_str(), GetLastError());
            return false;
        }
        if (bits == 64) {
            int64_t value;
            std::memcpy(&value, target, 8);
            value += delta;
            std::memcpy(target, &value, 8);
        } else if (bits == 32) {
            int32_t value;
            std::memcpy(&value, target, 4);
            int64_t moved = int64_t(value) + delta;
            if (moved < INT32_MIN || moved > INT32_MAX) {
                LOGE("game code: a 32-bit pseudo relocation of %ls is out of range", dll.c_str());
                return false;
            }
            value = int32_t(moved);
            std::memcpy(target, &value, 4);
        } else {
            LOGE("game code: %ls has a %u-bit pseudo relocation", dll.c_str(), bits);
            return false;
        }
        VirtualProtect(target, bits / 8, protect, &protect);
    }
    return true;
}
#endif

// the game code DLL and its tables; data comes by name, as the delay loaded imports carry only functions
bool Load(const std::filesystem::path& dll) {
    HMODULE m = LoadLibraryW(dll.c_str());
    if (!m) {
        DWORD error = GetLastError();
        LOGE("game code: %ls could not be loaded (error %lu)", dll.filename().c_str(), error);
        return false;
    }
#ifdef __MINGW32__
    if (!ApplyPseudoRelocations(m, dll)) return false;
#endif
    g_mappings = reinterpret_cast<const X86FuncMapping*>(GetProcAddress(m, "X86FuncMappings"));
    g_continuations = reinterpret_cast<const uint32_t*>(GetProcAddress(m, "X86Continuations"));
    auto* lo = reinterpret_cast<const uint32_t*>(GetProcAddress(m, "X86CodeBase"));
    auto* hi = reinterpret_cast<const uint32_t*>(GetProcAddress(m, "X86CodeEnd"));
    auto* entry = reinterpret_cast<const uint32_t*>(GetProcAddress(m, "X86EntryPoint"));
    if (!g_mappings || !g_continuations || !lo || !hi || !entry) {
        LOGE("game code: %ls lacks one of its tables", dll.filename().c_str());
        return false;
    }
#ifdef IMAGE_NAMED
    auto* symbols = reinterpret_cast<const X86Symbol*>(GetProcAddress(m, "X86Symbols"));
    if (!symbols) {
        LOGE("game code: %ls has no X86Symbols", dll.filename().c_str());
        return false;
    }
    hle::ResolveSymbols(symbols);
#endif
    g_lo = *lo;
    g_hi = *hi;
    g_entry = *entry;
    return true;
}
#endif

uint32_t EntryPoint() { return g_entry; }
bool InCode(uint32_t va) { return va >= g_lo && va < g_hi; }

void Init() {
    g_table.assign(g_hi - g_lo, nullptr);
    size_t n = 0;
    for (const X86FuncMapping* m = g_mappings; m->host; m++, n++)
        if (m->guest >= g_lo && m->guest < g_hi) g_table[m->guest - g_lo] = m->host;
    g_continuation.assign(g_hi - g_lo, false);
    for (const uint32_t* c = g_continuations; *c; c++)
        if (*c >= g_lo && *c < g_hi) g_continuation[*c - g_lo] = true;
    LOGI("dispatch: %zu functions over %08X..%08X", n, g_lo, g_hi);
}

X86Func* Find(uint32_t guest) {
    if (guest >= g_lo && guest < g_hi) return g_table[guest - g_lo];
    return nullptr;
}

// host code the guest may call through a pointer gets an address in this range
constexpr uint32_t kHostThunkBase = 0xFD000000;
static std::vector<X86Func*> g_host_thunks;
static std::mutex g_host_lock;

uint32_t HostThunk(X86Func* fn) {
    std::lock_guard<std::mutex> lock(g_host_lock);
    for (size_t i = 0; i < g_host_thunks.size(); i++)
        if (g_host_thunks[i] == fn) return kHostThunkBase + uint32_t(i) * 4;
    g_host_thunks.push_back(fn);
    return kHostThunkBase + uint32_t(g_host_thunks.size() - 1) * 4;
}

uint32_t KernelThunkAddress(uint32_t ordinal) { return kKernelThunkBase + ordinal * 4; }

}  // namespace dispatch

void x86_icall(X86Context& ctx, uint8_t* base, uint32_t target) {
    ctx.last_icall = target;
    if (target >= g_lo && target < g_hi && g_continuation[target - g_lo]) throw X86Resume{target, ctx.esp};
    if (X86Func* f = dispatch::Find(target)) {
        f(ctx, base);
        return;
    }
    if (target >= kKernelThunkBase && target < kKernelThunkBase + 400 * 4) {
        x86_kernel(ctx, base, (target - kKernelThunkBase) / 4);
        return;
    }
    if (target >= dispatch::kHostThunkBase) {
        size_t i = (target - dispatch::kHostThunkBase) / 4;
        X86Func* f = nullptr;
        {
            std::lock_guard<std::mutex> lock(dispatch::g_host_lock);
            if (i < dispatch::g_host_thunks.size()) f = dispatch::g_host_thunks[i];
        }
        if (f) {
            f(ctx, base);
            return;
        }
    }
    uint32_t ret = kernel::R32(ctx.esp);
    LOGE("indirect call to %08X has no recompiled function (return address %08X, esp %08X)", target, ret, ctx.esp);
    RecordMiss(target, ret);
    LOGE("run `blood run recomp.main -- config add-misses`, or add 0x%X to [functions] in the image's config/*.toml, "
         "and rebuild",
         target);
    x86_trap(ctx, ret, "indirect call to unknown code");
}

void x86_resume(X86Context& ctx, uint8_t* base, const X86Resume& r) {
    ctx.esp = r.esp;
    dispatch::Find(r.target)(ctx, base);
}

void x86_kernel(X86Context& ctx, uint8_t* base, uint32_t ordinal) {
    if (ordinal < 400 && g_exports[ordinal].fn) {
        g_exports[ordinal].fn(ctx, base);
        return;
    }
    LOGE("kernel export %u (%s) is not implemented, return address %08X", ordinal, kernel::ExportName(ordinal),
         kernel::R32(ctx.esp));
    x86_trap(ctx, kernel::R32(ctx.esp), "unimplemented kernel export");
}

namespace kernel {

void RegisterExport(uint32_t ordinal, const char* name, KernelFn fn) {
    g_exports[ordinal].name = name;
    g_exports[ordinal].fn = fn;
}

static uint32_t g_kdata_next = mem::kKernelDataBase + 0x1000;

uint32_t RegisterData(uint32_t ordinal, const char* name, uint32_t size) {
    static std::mutex m;
    std::lock_guard<std::mutex> lock(m);
    if (g_exports[ordinal].data) return g_exports[ordinal].data;
    uint32_t a = (g_kdata_next + 15) & ~15u;
    g_kdata_next = a + ((size + 15) & ~15u);
    g_exports[ordinal].name = name;
    g_exports[ordinal].data = a;
    return a;
}

uint32_t DataAddress(uint32_t ordinal) { return ordinal < 400 ? g_exports[ordinal].data : 0; }
const char* ExportName(uint32_t ordinal) { return ordinal < 400 && g_exports[ordinal].name ? g_exports[ordinal].name : OrdinalName(ordinal); }
bool HasExport(uint32_t ordinal) { return ordinal < 400 && (g_exports[ordinal].fn || g_exports[ordinal].data); }

uint32_t CallGuest(X86Context& ctx, uint32_t fn, const uint32_t* args, size_t count) {
    // the D3D and DirectSound hooks call this several times a draw: no heap, only the registers put back are kept
    struct {
        uint32_t eax, ecx, edx, ebx, esi, edi, ebp;
    } saved{ctx.eax, ctx.ecx, ctx.edx, ctx.ebx, ctx.esi, ctx.edi, ctx.ebp};
    uint32_t esp = ctx.esp;
    for (const uint32_t* p = args + count; p != args;) {
        ctx.esp -= 4;
        W32(ctx.esp, *--p);
    }
    ctx.esp -= 4;
    W32(ctx.esp, 0xFFFFFFF0u);  // never used as a target, calls return through the host stack
    x86_icall(ctx, g_base, fn);
    uint32_t result = ctx.eax;
    ctx.eax = saved.eax;
    ctx.ecx = saved.ecx;
    ctx.edx = saved.edx;
    ctx.ebx = saved.ebx;
    ctx.esi = saved.esi;
    ctx.edi = saved.edi;
    ctx.ebp = saved.ebp;
    ctx.esp = esp;
    return result;
}

}  // namespace kernel

namespace kernel {
// return addresses found on the guest stack, the cheapest way to place a guest event
void LogGuestStack(X86Context& ctx, int words) {
    LOGE("  eax %08X ecx %08X edx %08X ebx %08X esp %08X ebp %08X esi %08X edi %08X", ctx.eax, ctx.ecx, ctx.edx, ctx.ebx,
         ctx.esp, ctx.ebp, ctx.esi, ctx.edi);
    for (int i = 0; i < words; i++) {
        uint32_t a = ctx.esp + uint32_t(i) * 4;
        if (!mem::IsCommitted(a)) break;
        uint32_t v = R32(a);
        if (dispatch::InCode(v)) LOGE("  [esp+%03X] %08X", i * 4, v);
    }
}
}  // namespace kernel

void x86_trap(X86Context& ctx, uint32_t va, const char* what) {
    LOGE("guest trap at %08X: %s", va, what);
    kernel::LogGuestStack(ctx, 64);
    logx::Flush();
#ifdef _WIN32
    __debugbreak();
#endif
    std::abort();
}

uint32_t x86_trace(X86Context& ctx, uint32_t va, uint32_t ret) {
    using kernel::R32;
    if (!ret) {
        ret = R32(ctx.esp);
        LOGI("trace %08X from %08X (%08X, %08X, %08X, %08X) ecx %08X", va, ret, R32(ctx.esp + 4), R32(ctx.esp + 8),
             R32(ctx.esp + 12), R32(ctx.esp + 16), ctx.ecx);
    } else {
        LOGI("trace %08X returned %08X to %08X", va, ctx.eax, ret);
    }
    return ret;
}

void x86_priv(X86Context& ctx, uint32_t va, const char* what) {
    static std::mutex m;
    static std::unordered_set<uint32_t> seen;
    std::lock_guard<std::mutex> lock(m);
    if (seen.insert(va).second) LOGW("privileged instruction %s at %08X ignored", what, va);
    (void)ctx;
}

// debug titles print through OutputDebugString; the other services (prompt, symbol loads) have no debugger to answer
void x86_debug_service(X86Context& ctx) {
    constexpr uint32_t kPrint = 1;
    if (ctx.eax == kPrint) {
        std::string text = kernel::ReadAnsiString(ctx.ecx);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
        LOGR("debug print: %s", text.c_str());
    }
    ctx.eax = 0;
}

// the guest measured time against a 733.33 MHz time stamp counter
uint64_t x86_rdtsc() {
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    auto ns = duration_cast<nanoseconds>(steady_clock::now() - start).count();
    uint64_t sec = uint64_t(ns) / 1000000000ull, rem = uint64_t(ns) % 1000000000ull;
    return sec * 733333333ull + rem * 733333333ull / 1000000000ull;
}

void x86_cpuid(X86Context& ctx) {
    switch (ctx.eax) {
        case 0:
            ctx.eax = 2;
            ctx.ebx = 0x756E6547;  // GenuineIntel
            ctx.edx = 0x49656E69;
            ctx.ecx = 0x6C65746E;
            break;
        case 1:
            ctx.eax = 0x0000068A;  // family 6 model 8, Pentium III Coppermine
            ctx.ebx = 0;
            ctx.ecx = 0;
            ctx.edx = 0x0383F9FF;  // fpu tsc cx8 cmov mmx fxsr sse
            break;
        default:
            ctx.eax = ctx.ebx = ctx.ecx = ctx.edx = 0;
            break;
    }
}
