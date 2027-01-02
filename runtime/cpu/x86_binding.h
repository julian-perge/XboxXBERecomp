#pragma once
// Off Windows the executable and its game code library share no symbol names, so the executable can be shipped
// without the names of the functions it overrides. The library exports one X86LibraryBinding. After dlopen the
// executable (cpu/dispatch.cpp) writes into it what the library calls, and reads from it what the executable calls.
// cmake/XbeBinding.cmake writes both ends from the objects of the executable: <exe>_binding.cpp is linked into the
// executable, and compiler/<exe>_host.cpp is compiled into the library. The lists of the two files have one order,
// and both files carry one id, so an executable does not load a library that was made for another build of it.
#include "x86_ops.h"

// the runtime services that x86_ops.h declares
struct X86HostServices {
    void (*icall)(X86Context& ctx, uint8_t* base, uint32_t target);
    void (*resume)(X86Context& ctx, uint8_t* base, const X86Resume& r);
    void (*kernel)(X86Context& ctx, uint8_t* base, uint32_t ordinal);
    void (*trap)(X86Context& ctx, uint32_t va, const char* what);
    void (*priv)(X86Context& ctx, uint32_t va, const char* what);
    uint32_t (*trace)(X86Context& ctx, uint32_t va, uint32_t ret);
    uint64_t (*rdtsc)();
    void (*cpuid)(X86Context& ctx);
    void (*debug_service)(X86Context& ctx);
};

// the library's end, exported as X86Binding
struct X86LibraryBinding {
    uint32_t id;                // of one build of the executable: a library made for another build has another
    X86HostServices* services;  // the executable fills these three
    X86Func** overrides;        // its function for each recompiled function it replaces
    void** hooks;               // its function for each [[hook]] of the config
    X86Func* const* imports;    // the library's functions that the executable calls by name
};

// the executable's end
struct X86HostBinding {
    uint32_t id;
    X86Func* const* overrides;
    void* const* hooks;
    X86Func** imports;  // the functions of the executable that call these are in <exe>_binding.cpp
    uint32_t override_count, hook_count, import_count;
};
extern const X86HostBinding kX86HostBinding;

#ifdef X86_DEFINE_HOST_SERVICES
// <exe>_host.cpp alone: the runtime services, as calls into the executable
static X86HostServices x86_host;
void x86_icall(X86Context& ctx, uint8_t* base, uint32_t target) { x86_host.icall(ctx, base, target); }
void x86_resume(X86Context& ctx, uint8_t* base, const X86Resume& r) { x86_host.resume(ctx, base, r); }
void x86_kernel(X86Context& ctx, uint8_t* base, uint32_t ordinal) { x86_host.kernel(ctx, base, ordinal); }
void x86_trap(X86Context& ctx, uint32_t va, const char* what) {
    x86_host.trap(ctx, va, what);
    __builtin_unreachable();
}
void x86_priv(X86Context& ctx, uint32_t va, const char* what) { x86_host.priv(ctx, va, what); }
uint32_t x86_trace(X86Context& ctx, uint32_t va, uint32_t ret) { return x86_host.trace(ctx, va, ret); }
uint64_t x86_rdtsc() { return x86_host.rdtsc(); }
void x86_cpuid(X86Context& ctx) { x86_host.cpuid(ctx); }
void x86_debug_service(X86Context& ctx) { x86_host.debug_service(ctx); }
#endif
