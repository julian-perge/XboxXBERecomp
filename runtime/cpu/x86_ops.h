#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

#include "x86_context.h"

typedef uint16_t __attribute__((aligned(1), may_alias)) x86_u16u;
typedef uint32_t __attribute__((aligned(1), may_alias)) x86_u32u;
typedef uint64_t __attribute__((aligned(1), may_alias)) x86_u64u;
typedef float __attribute__((aligned(1), may_alias)) x86_f32u;
typedef double __attribute__((aligned(1), may_alias)) x86_f64u;

#define X86_MEM8(a) (*(uint8_t*)(base + (uint32_t)(a)))
#define X86_MEM16(a) (*(x86_u16u*)(base + (uint32_t)(a)))
#define X86_MEM32(a) (*(x86_u32u*)(base + (uint32_t)(a)))
#define X86_MEM64(a) (*(x86_u64u*)(base + (uint32_t)(a)))
#define X86_MEMF32(a) (*(x86_f32u*)(base + (uint32_t)(a)))
#define X86_MEMF64(a) (*(x86_f64u*)(base + (uint32_t)(a)))
#define X86_PTR(T, a) ((T*)(base + (uint32_t)(a)))

// The recompiled code is built on the player's PC into a DLL beside the executable (app/game_code.cpp). The executable
// exports the runtime and its overrides, which the DLL imports; a function with no override links to its body.
#if defined(X86_GAME_CODE) && defined(__MINGW32__)
// The MinGW form of the DLL below. A catch clause reads the vtable of the type_info class, which is data in the
// executable's C++ runtime, so lld makes a runtime pseudo relocation for it. lld wants the MinGW function that applies
// those, and the DLL has no C runtime to bring it: this empty one satisfies lld, and dispatch::Load applies the
// relocations instead.
#define X86_HOST_API __declspec(dllimport)
#define X86_HOST_EXPORT
#define X86_WEAK_FUNC(name, impl) __pragma(comment(linker, "/alternatename:" #name "=" #impl))
extern "C" __attribute__((used)) inline void _pei386_runtime_relocator() {}
#elif defined(X86_GAME_CODE) && defined(_WIN32)
#define X86_HOST_API __declspec(dllimport)
#define X86_HOST_EXPORT
#define X86_WEAK_FUNC(name, impl) __pragma(comment(linker, "/alternatename:" #name "=" #impl))
// the DLL links without a C runtime: the two symbols clang expects from one
extern "C" __attribute__((used)) inline int _fltused = 0;
#pragma comment(linker, "/alternatename:??_7type_info@@6B@=_fltused")  // catch clauses only compare type names
#elif defined(_WIN32)
#define X86_HOST_API __declspec(dllexport)
#define X86_HOST_EXPORT __declspec(dllexport)
#elif defined(X86_GAME_CODE)
// Off Windows the recompiled code is a shared library beside the executable, built on the player's machine too
// (app/game_code_sdl.cpp). The two share no symbol names: cpu/x86_binding.h says how each reaches the other. A
// recompiled function is a weak symbol in the library. For a function that the executable overrides, the library's
// <exe>_host.cpp has a function of the same name that calls the override, and it replaces the weak one when the
// library is linked. That file defines the runtime services below too.
#define X86_HOST_API
#define X86_HOST_EXPORT
#define X86_WEAK_FUNC(name, impl) \
    extern "C" __attribute__((weak, noinline)) void name(X86Context& __restrict ctx, uint8_t* base) { impl(ctx, base); }
#else
// The executable off Windows. Its overrides are hidden, so a release, which is linked without local symbols, holds
// no sub_ name: a package check then shows that it carries no recompiled function.
#define X86_HOST_API
#define X86_HOST_EXPORT __attribute__((visibility("hidden")))
#endif

#define X86_FUNC(name) extern "C" X86_HOST_EXPORT void name(X86Context& __restrict ctx, uint8_t* base)
#define X86_EXTERN_FUNC(name) extern "C" void name(X86Context& __restrict ctx, uint8_t* base)
// [xbe] trace: logs the caller and arguments on entry, eax on return
#define X86_TRACED_FUNC(name, impl, va)                                       \
    extern "C" void name##_traced(X86Context& __restrict ctx, uint8_t* base) { \
        uint32_t x86_ret = x86_trace(ctx, va, 0);                             \
        impl(ctx, base);                                                      \
        x86_trace(ctx, va, x86_ret);                                          \
    }                                                                         \
    X86_WEAK_FUNC(name, name##_traced)

#define X86_PUSH32(v)            \
    do {                         \
        uint32_t _v = (v);       \
        ctx.esp -= 4;            \
        X86_MEM32(ctx.esp) = _v; \
    } while (0)

#define X86_SAVE_FLAGS() (ctx.cf = cf, ctx.zf = zf, ctx.sf = sf, ctx.of = of, ctx.pf = pf)
#define X86_LOAD_FLAGS() uint32_t cf = ctx.cf, zf = ctx.zf, sf = ctx.sf, of = ctx.of, pf = ctx.pf
#define X86_BARRIER() __asm__ volatile("" ::: "memory")
#define X86_PARITY(r) ((uint32_t)(__builtin_parity((uint32_t)(r)&0xFF) ^ 1))

#define X87_ST(i) ctx.st[(ctx.top + (i)) & 7]

// runtime services, implemented in cpu/dispatch.cpp
X86_HOST_API void x86_icall(X86Context& ctx, uint8_t* base, uint32_t target);
// a jump to a C++ catch continuation unwinds the host stack to the frame that resumes there (esp as the CRT set it)
#ifdef _WIN32
#define X86_THROWN
#else
// The executable throws it and the game code library catches it. The two compare the type by its name only when it
// has default visibility. As a hidden type each would have its own, and the catch would not match.
#define X86_THROWN __attribute__((visibility("default")))
#endif
struct X86_THROWN X86Resume {
    uint32_t target, esp;
};
X86_HOST_API void x86_resume(X86Context& ctx, uint8_t* base, const X86Resume& r);
X86_HOST_API void x86_kernel(X86Context& ctx, uint8_t* base, uint32_t ordinal);
[[noreturn]] X86_HOST_API void x86_trap(X86Context& ctx, uint32_t va, const char* what);
X86_HOST_API void x86_priv(X86Context& ctx, uint32_t va, const char* what);
// ret 0 on entry, returns the return address
X86_HOST_API uint32_t x86_trace(X86Context& ctx, uint32_t va, uint32_t ret);
X86_HOST_API uint64_t x86_rdtsc();
X86_HOST_API void x86_cpuid(X86Context& ctx);

// An arm64 CPU faults on an atomic access that crosses a 16-byte boundary, and one without FEAT_LSE2 faults on each
// atomic access whose address is not a multiple of its size, where x86 runs both (issue #10).
#if defined(__x86_64__) || defined(_M_X64)
inline bool x86_atomic_faults(const void*, size_t) { return false; }
#elif defined(__APPLE__)
inline bool x86_atomic_faults(const void* p, size_t size) { return (uintptr_t(p) & 15) + size > 16; }
#else
inline bool x86_atomic_faults(const void* p, size_t size) { return (uintptr_t(p) & (size - 1)) != 0; }
#endif

inline bool x86_split_lock_held;
struct X86SplitLock {
    X86SplitLock() {
        while (__atomic_test_and_set(&x86_split_lock_held, __ATOMIC_ACQUIRE)) {}
    }
    ~X86SplitLock() { __atomic_clear(&x86_split_lock_held, __ATOMIC_RELEASE); }
};

template <typename T, typename F>
inline T x86_split_update(T* p, F next) {
    X86SplitLock lock;
    T old;
    std::memcpy(&old, p, sizeof(T));
    T now = next(old);
    std::memcpy(p, &now, sizeof(T));
    return old;
}

template <typename T>
inline T x86_atomic_load(T* p) {
    if (x86_atomic_faults(p, sizeof(T))) {
        X86SplitLock lock;
        T v;
        std::memcpy(&v, p, sizeof(T));
        return v;
    }
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}
template <typename T>
inline bool x86_atomic_cas(T* p, T* expected, T desired) {
    if (x86_atomic_faults(p, sizeof(T))) {
        T want = *expected;
        *expected = x86_split_update(p, [want, desired](T a) { return a == want ? desired : a; });
        return *expected == want;
    }
    return __atomic_compare_exchange_n(p, expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
template <typename T>
inline T x86_atomic_exchange(T* p, T v) {
    if (x86_atomic_faults(p, sizeof(T))) return x86_split_update(p, [v](T) { return v; });
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}
template <typename T>
inline T x86_atomic_fetch_add(T* p, T v) {
    if (x86_atomic_faults(p, sizeof(T))) return x86_split_update(p, [v](T a) { return T(a + v); });
    return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);
}
template <typename T>
inline T x86_atomic_fetch_or(T* p, T v) {
    if (x86_atomic_faults(p, sizeof(T))) return x86_split_update(p, [v](T a) { return T(a | v); });
    return __atomic_fetch_or(p, v, __ATOMIC_SEQ_CST);
}
template <typename T>
inline T x86_atomic_fetch_and(T* p, T v) {
    if (x86_atomic_faults(p, sizeof(T))) return x86_split_update(p, [v](T a) { return T(a & v); });
    return __atomic_fetch_and(p, v, __ATOMIC_SEQ_CST);
}
template <typename T>
inline T x86_atomic_fetch_xor(T* p, T v) {
    if (x86_atomic_faults(p, sizeof(T))) return x86_split_update(p, [v](T a) { return T(a ^ v); });
    return __atomic_fetch_xor(p, v, __ATOMIC_SEQ_CST);
}

inline void x87_push(X86Context& ctx, double v) {
    ctx.top = (ctx.top - 1) & 7;
    ctx.st[ctx.top] = v;
}
inline void x87_pop(X86Context& ctx) { ctx.top = (ctx.top + 1) & 7; }

// precision control: results round to 24 bits when the control word asks for it
inline double x87_prec(X86Context& ctx, double v) { return (ctx.fcw & 0x300) ? v : double(float(v)); }

// C0 bit 8, C2 bit 10, C3 bit 14
inline void x87_compare(X86Context& ctx, double a, double b) {
    uint16_t c;
    if (std::isnan(a) || std::isnan(b)) c = 0x4500;
    else if (a > b) c = 0;
    else if (a < b) c = 0x0100;
    else c = 0x4000;
    ctx.fsw = uint16_t((ctx.fsw & ~0x4500) | c);
}

// TOP lives in status word bits 11 to 13
inline uint16_t x87_status(X86Context& ctx) { return uint16_t((ctx.fsw & ~0x3800) | ((ctx.top & 7) << 11)); }

inline double x87_round(X86Context& ctx, double v) {
    switch ((ctx.fcw >> 10) & 3) {  // control word RC field
        case 0: return std::nearbyint(v);
        case 1: return std::floor(v);
        case 2: return std::ceil(v);
        default: return std::trunc(v);
    }
}

// out of range gives the integer indefinite value, as the FPU does
inline int32_t x87_to_i32(X86Context& ctx, double v) {
    double r = x87_round(ctx, v);
    if (!(r >= -2147483648.0 && r <= 2147483647.0)) return INT32_MIN;
    return int32_t(r);
}
inline int16_t x87_to_i16(X86Context& ctx, double v) {
    double r = x87_round(ctx, v);
    if (!(r >= -32768.0 && r <= 32767.0)) return INT16_MIN;
    return int16_t(r);
}
inline int64_t x87_to_i64(X86Context& ctx, double v) {
    double r = x87_round(ctx, v);
    if (!(r >= -9223372036854775808.0 && r < 9223372036854775808.0)) return INT64_MIN;
    return int64_t(r);
}

inline double x87_load80(const uint8_t* p) {
    uint64_t mant;
    uint16_t se;
    std::memcpy(&mant, p, 8);
    std::memcpy(&se, p + 8, 2);
    int sign = se >> 15;
    int exp = se & 0x7FFF;
    double v;
    if (exp == 0 && mant == 0) v = 0.0;
    else if (exp == 0x7FFF) v = (mant << 1) ? NAN : INFINITY;
    else v = std::ldexp(double(mant), exp - 16383 - 63);
    return sign ? -v : v;
}

inline void x87_store80(uint8_t* p, double v) {
    uint64_t mant = 0;
    uint16_t se = std::signbit(v) ? 0x8000 : 0;
    double a = std::fabs(v);
    if (std::isnan(v)) {
        se |= 0x7FFF;
        mant = 0xC000000000000000ull;
    } else if (std::isinf(v)) {
        se |= 0x7FFF;
        mant = 0x8000000000000000ull;
    } else if (a != 0.0) {
        int e;
        double m = std::frexp(a, &e);  // a = m * 2^e, m in [0.5,1)
        mant = uint64_t(std::ldexp(m, 64));
        se |= uint16_t(e - 1 + 16383);
    }
    std::memcpy(p, &mant, 8);
    std::memcpy(p + 8, &se, 2);
}

inline uint32_t x87_examine(X86Context& ctx) {
    // FXAM class into C3 C2 C0, C1 = sign
    double v = X87_ST(0);
    uint16_t c;
    if (std::isnan(v)) c = 0x0100;
    else if (std::isinf(v)) c = 0x0500;
    else if (v == 0.0) c = 0x4000;
    else if (std::fpclassify(v) == FP_SUBNORMAL) c = 0x4400;
    else c = 0x0400;
    if (std::signbit(v)) c |= 0x0200;
    ctx.fsw = uint16_t((ctx.fsw & ~0x4700) | c);
    return 0;
}

#if defined(__x86_64__) || defined(_M_X64) || defined(X86_NAN_FIXUP_OFF)
inline float sse_invalid(float r, float, float) { return r; }
inline void sse_invalid4(X86Xmm&, const X86Xmm&, const X86Xmm&) {}
#else
__attribute__((noinline, cold)) inline float sse_invalid_sign(float r, float a, float b) {
    if (a == a && b == b) {
        uint32_t u;
        std::memcpy(&u, &r, 4);
        u |= 0x80000000u;
        std::memcpy(&r, &u, 4);
    }
    return r;
}
inline float sse_invalid(float r, float a, float b) {
    if (__builtin_expect(r != r, 0)) return sse_invalid_sign(r, a, b);
    return r;
}
__attribute__((noinline, cold)) inline void sse_invalid4_sign(X86Xmm& r, const X86Xmm& a, const X86Xmm& b) {
    for (int i = 0; i < 4; i++) r.f[i] = sse_invalid(r.f[i], a.f[i], b.f[i]);
}
inline void sse_invalid4(X86Xmm& r, const X86Xmm& a, const X86Xmm& b) {
    typedef uint32_t Lanes __attribute__((vector_size(16)));
    typedef float FloatLanes __attribute__((vector_size(16), aligned(4)));
    FloatLanes v = *(const FloatLanes*)r.f;
    Lanes ordered = (Lanes)(v == v);
    if (__builtin_expect(__builtin_reduce_and(ordered) == 0, 0)) sse_invalid4_sign(r, a, b);
}
#endif

inline float sse_min(float a, float b) { return a < b ? a : b; }
inline float sse_max(float a, float b) { return a > b ? a : b; }

inline uint32_t sse_cmp(float a, float b, int pred) {
    bool r;
    switch (pred & 7) {
        case 0: r = a == b; break;
        case 1: r = a < b; break;
        case 2: r = a <= b; break;
        case 3: r = std::isnan(a) || std::isnan(b); break;
        case 4: r = !(a == b); break;
        case 5: r = !(a < b); break;
        case 6: r = !(a <= b); break;
        default: r = !(std::isnan(a) || std::isnan(b)); break;
    }
    return r ? 0xFFFFFFFFu : 0u;
}

inline int32_t sse_cvt(float v) {
    float r = std::nearbyint(v);
    if (!(r >= -2147483648.0f && r < 2147483648.0f)) return INT32_MIN;
    return int32_t(r);
}
inline int32_t sse_cvtt(float v) {
    if (!(v >= -2147483648.0f && v < 2147483648.0f)) return INT32_MIN;
    return int32_t(v);
}

template <typename T>
constexpr T sat(int64_t v) {
    constexpr int64_t lo = std::numeric_limits<T>::min(), hi = std::numeric_limits<T>::max();
    return T(v < lo ? lo : v > hi ? hi : v);
}
static_assert(sat<int16_t>(-300) == -300 && sat<int16_t>(40000) == 32767 && sat<int8_t>(-5) == -5);

// lane wise helpers on 64 bit MMX values
template <typename T, typename F>
inline uint64_t mmx_map2(uint64_t a, uint64_t b, F f) {
    constexpr int n = 8 / sizeof(T);
    T x[n], y[n], r[n];
    std::memcpy(x, &a, 8);
    std::memcpy(y, &b, 8);
    for (int i = 0; i < n; i++) r[i] = T(f(x[i], y[i]));
    uint64_t out;
    std::memcpy(&out, r, 8);
    return out;
}

// rep movs: element by element semantics, fast path when the ranges cannot interfere
inline void x86_rep_movs(X86Context& ctx, uint8_t* base, uint32_t w) {
    uint32_t n = ctx.ecx;
    if (!n) return;
    uint32_t bytes = n * w;
    if (!ctx.df && (ctx.edi - ctx.esi >= bytes || ctx.edi <= ctx.esi)) {
        std::memmove(base + ctx.edi, base + ctx.esi, bytes);
        ctx.esi += bytes;
        ctx.edi += bytes;
        ctx.ecx = 0;
        return;
    }
    int32_t d = ctx.df ? -int32_t(w) : int32_t(w);
    for (; n; n--) {
        std::memcpy(base + ctx.edi, base + ctx.esi, w);
        ctx.esi += d;
        ctx.edi += d;
    }
    ctx.ecx = 0;
}

inline void x86_rep_stos(X86Context& ctx, uint8_t* base, uint32_t w) {
    uint32_t n = ctx.ecx;
    if (!n) return;
    if (!ctx.df && w == 1) {
        std::memset(base + ctx.edi, uint8_t(ctx.eax), n);
        ctx.edi += n;
        ctx.ecx = 0;
        return;
    }
    int32_t d = ctx.df ? -int32_t(w) : int32_t(w);
    uint32_t v = ctx.eax;
    for (; n; n--) {
        std::memcpy(base + ctx.edi, &v, w);
        ctx.edi += d;
    }
    ctx.ecx = 0;
}
