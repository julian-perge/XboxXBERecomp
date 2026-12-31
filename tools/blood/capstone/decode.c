#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <capstone/capstone.h>

struct x86_line {
    uint32_t address;
    uint32_t size;
    uint32_t defines;
    uint32_t undefines;
    uint32_t groups;
    uint32_t operands;
};

struct x86_operand {
    int64_t immediate;
    uint32_t kind;
    uint32_t size;
};

enum { CF = 0x1, PF = 0x4, ZF = 0x40, SF = 0x80, OF = 0x800 };

static uint32_t defined_flags(uint64_t eflags) {
    uint32_t out = 0;
    if (eflags & (X86_EFLAGS_MODIFY_CF | X86_EFLAGS_SET_CF | X86_EFLAGS_RESET_CF)) out |= CF;
    if (eflags & (X86_EFLAGS_MODIFY_PF | X86_EFLAGS_SET_PF | X86_EFLAGS_RESET_PF)) out |= PF;
    if (eflags & (X86_EFLAGS_MODIFY_ZF | X86_EFLAGS_SET_ZF | X86_EFLAGS_RESET_ZF)) out |= ZF;
    if (eflags & (X86_EFLAGS_MODIFY_SF | X86_EFLAGS_SET_SF | X86_EFLAGS_RESET_SF)) out |= SF;
    if (eflags & (X86_EFLAGS_MODIFY_OF | X86_EFLAGS_SET_OF | X86_EFLAGS_RESET_OF)) out |= OF;
    return out;
}

static uint32_t undefined_flags(uint64_t eflags) {
    uint32_t out = 0;
    if (eflags & X86_EFLAGS_UNDEFINED_CF) out |= CF;
    if (eflags & X86_EFLAGS_UNDEFINED_PF) out |= PF;
    if (eflags & X86_EFLAGS_UNDEFINED_ZF) out |= ZF;
    if (eflags & X86_EFLAGS_UNDEFINED_SF) out |= SF;
    if (eflags & X86_EFLAGS_UNDEFINED_OF) out |= OF;
    return out;
}

uint64_t x86_decoder(void) {
    csh handle = 0;
    if (cs_open(CS_ARCH_X86, CS_MODE_32, &handle) != CS_ERR_OK) return 0;
    if (cs_option(handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK) {
        cs_close(&handle);
        return 0;
    }
    return handle;
}

void x86_close(uint64_t decoder) {
    csh handle = (csh)decoder;
    cs_close(&handle);
}

uint32_t x86_decode(uint64_t decoder, const uint8_t *code, size_t code_size, uint32_t address, struct x86_line *line, struct x86_operand *operands, size_t operands_size,
                    char *text, size_t text_size) {
    csh handle = (csh)decoder;
    const uint8_t *at = code + address;
    size_t left = code_size - address;
    uint64_t next = address;
    int used = 0;
    cs_insn *insn = cs_malloc(handle);
    if (insn == NULL) return 0;
    if (cs_disasm_iter(handle, &at, &left, &next, insn)) {
        const cs_x86 *x86 = &insn->detail->x86;
        line->address = address;
        line->size = insn->size;
        line->defines = defined_flags(x86->eflags);
        line->undefines = undefined_flags(x86->eflags);
        line->groups = (cs_insn_group(handle, insn, X86_GRP_SSE1) ? 1u : 0u) | (cs_insn_group(handle, insn, X86_GRP_SSE2) ? 2u : 0u) | (cs_insn_group(handle, insn, X86_GRP_MMX) ? 4u : 0u);
        line->operands = x86->op_count;
        used = snprintf(text, text_size, "%s\n%s", insn->mnemonic, insn->op_str);
        for (size_t i = 0; i < x86->op_count && i < operands_size; i++) {
            const cs_x86_op *op = &x86->operands[i];
            operands[i].kind = op->type;
            operands[i].size = op->size;
            operands[i].immediate = op->type == X86_OP_IMM ? op->imm : 0;
            if (used >= 0 && (size_t)used < text_size) used += snprintf(text + used, text_size - (size_t)used, "\n%s", op->type == X86_OP_REG ? cs_reg_name(handle, op->reg) : "");
        }
        if (x86->op_count > operands_size || used < 0 || (size_t)used >= text_size) used = 0;
    }
    cs_free(insn, 1);
    return (uint32_t)used;
}
