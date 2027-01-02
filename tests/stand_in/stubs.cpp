#include <cstdarg>
#include <cstdio>

#include "core/log.h"
#include "kernel/kernel.h"

namespace kernel {
static uint8_t memory[64u << 20];
uint8_t* g_base = memory;
}  // namespace kernel
namespace mem {
uint32_t VirtualFromPhysical(uint32_t pa) { return pa; }
bool IsCommitted(uint32_t va) { return va < sizeof(kernel::memory); }
}  // namespace mem
namespace logx {
void Write(Level lv, const char* fmt, ...) {
    if (lv < Level::Error) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
}  // namespace logx
