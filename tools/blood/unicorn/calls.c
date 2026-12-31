#include <stddef.h>
#include <stdint.h>

#include <unicorn/unicorn.h>

static uint32_t *steps;
static size_t steps_size;
static size_t steps_used;

static void on_instruction(uc_engine *uc, uint64_t address, uint32_t size, void *user_data) {
    uint32_t ecx = 0;
    (void)size;
    (void)user_data;
    if (steps_used + 2 > steps_size) return;
    uc_reg_read(uc, UC_X86_REG_ECX, &ecx);
    steps[steps_used++] = (uint32_t)address;
    steps[steps_used++] = ecx;
}

uc_err x86_record(uc_engine *uc) {
    uc_hook hook;
    return uc_hook_add(uc, &hook, UC_HOOK_CODE, (void *)on_instruction, NULL, 1, 0);
}

uc_err x86_start(uc_engine *uc, uint64_t begin, uint64_t until, uint64_t count, uint32_t *trace, size_t trace_size, uint64_t *trace_used) {
    uc_err error;
    steps = trace;
    steps_size = trace_size;
    steps_used = 0;
    error = uc_emu_start(uc, begin, until, 0, (size_t)count);
    *trace_used = steps_used;
    steps = NULL;
    steps_size = 0;
    return error;
}

uc_err x86_forget_code(uc_engine *uc, uint64_t begin, uint64_t end) { return uc_ctl_remove_cache(uc, begin, end); }
