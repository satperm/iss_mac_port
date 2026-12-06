/* Prototype, step 4: step 3 plus AVX (simd.inc). Earlier notes:
 * Prototype, step 3: integer functions with memory *and calls* (docs/STATIC_RECOMPILATION_PLAN.md).
 * As step 2 (lift2.c), plus: registers live in a context struct shared by all lifted functions;
 * `call rel32` pushes the guest return address on the guest stack (as the original does when it
 * runs in place) and calls the callee's C function; `jmp rel32` to another function's start is a
 * tail call. A function is accepted when it and everything it calls fit the integer subset.
 *
 * Step 2 notes follow.
 *
 * Guest addresses are host addresses: both this tool (x86-64, under Rosetta 2) and check2.c
 * (arm64) map the game image at IMAGE_BASE and a 64 KiB buffer of random bytes at DATA_BASE, at
 * the same virtual addresses. The original functions run in place in the image; their lifted C
 * reads and writes the same addresses. Arguments are mostly pointers into the buffer. Per case
 * the buffer is restored, the function runs, and rax plus a hash of the buffer are compared.
 *
 * Accepted functions: no calls, no indirect jumps, no SSE/x87; integer instructions from the
 * subset below with register, immediate or memory operands (rip-relative included); rsp is an
 * ordinary register pointing into a local stack.
 *
 * usage: lift4 image.bin funcs.txt outdir [max functions]
 */
#include <Zydis/Zydis.h>
#include <ctype.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>

#define IMAGE_BASE 0x200000000000ull
#define CODE_END 0xcc6000ull /* inFAMOUS Second Son 1.07 eboot text */
#define DATA_BASE 0x210000000000ull
#define DATA_SIZE 65536
#define CASES 16
#ifndef MAX_INSNS
#define MAX_INSNS 600
#endif

typedef struct {
    uint64_t addr;
    ZydisDecodedInstruction in;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
} Insn;

static uint8_t *img;
static size_t size;
static ZydisDecoder dec;
static FILE *out;
/* Whole-program mode (liftall.c): calls/jumps to code that is not lifted, indirect calls and
 * jumps go through rt_dispatch; fs:, lock, rep movs/stos, rdtsc, pause, traps, fences supported. */
static int lift_all;
static int g_need_jt;
/* image-relative address: a constant in the test harness, g_ib + offset in whole-program mode */
#define IBP (lift_all ? "g_ib + " : "")
#define IBV(off) ((unsigned long long)((lift_all ? 0 : IMAGE_BASE) + (off)))
static int (*is_lifted)(uint64_t start);
static long (*lifted_index)(uint64_t start);

static int gpr_index(ZydisRegister r) {
    ZydisRegister big = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, r);
    if (big < ZYDIS_REGISTER_RAX || big > ZYDIS_REGISTER_R15) return -1;
    return (int)(big - ZYDIS_REGISTER_RAX);
}
static int is_high8(ZydisRegister r) { return r >= ZYDIS_REGISTER_AH && r <= ZYDIS_REGISTER_BH; }
static const char *cname(int idx) {
    static const char *n[16] = {"c->rax", "c->rcx", "c->rdx", "c->rbx", "c->rsp", "c->rbp", "c->rsi", "c->rdi",
                                "c->r8", "c->r9", "c->r10", "c->r11", "c->r12", "c->r13", "c->r14", "c->r15"};
    return n[idx];
}
static const char *mask_of(unsigned bits) {
    return bits == 8 ? "0xffull" : bits == 16 ? "0xffffull" : bits == 32 ? "0xffffffffull" : "~0ull";
}
static const char *sign_of(unsigned bits) {
    return bits == 8 ? "0x80ull" : bits == 16 ? "0x8000ull" : bits == 32 ? "0x80000000ull" : "0x8000000000000000ull";
}

static int mem_ok(const Insn *x, const ZydisDecodedOperand *o) {
    if (o->mem.segment == ZYDIS_REGISTER_GS)
        return lift_all && x->in.mnemonic == ZYDIS_MNEMONIC_MOV && o == &x->ops[1] && o->mem.base == ZYDIS_REGISTER_NONE &&
               o->mem.index == ZYDIS_REGISTER_NONE && o->mem.disp.value == 0xc00 && o->size == 64; /* the loader's TLS base slot */
    if (o->mem.segment == ZYDIS_REGISTER_FS && !lift_all) return 0;
    if (x->in.address_width != 64) return 0;
    if (o->mem.base != ZYDIS_REGISTER_NONE && o->mem.base != ZYDIS_REGISTER_RIP && gpr_index(o->mem.base) < 0) return 0;
    if (o->mem.index != ZYDIS_REGISTER_NONE && gpr_index(o->mem.index) < 0) return 0;
    return 1;
}

/* Switch tables from discovery (out/disc.switches: jmp table entries lo hi), loaded by main. */
typedef struct { uint64_t jmp, table; int entries; } Switch;
static Switch *switches; static size_t nswitches;
static const Switch *switch_at(uint64_t a) {
    size_t lo = 0, hi = nswitches;
    while (lo < hi) { size_t m = (lo + hi) / 2; if (switches[m].jmp < a) lo = m + 1; else hi = m; }
    return lo < nswitches && switches[lo].jmp == a ? &switches[lo] : NULL;
}
static uint64_t switch_target(const Switch *w, int i) {
    int32_t rel; memcpy(&rel, img + w->table + 4 * (uint64_t)i, 4);
    return w->table + (uint64_t)(int64_t)rel;
}
static int cmp_switch(const void *a, const void *b) {
    const Switch *x = a, *y = b; return x->jmp < y->jmp ? -1 : x->jmp > y->jmp;
}
static int simd_supported(const Insn *x);
static int vreg(ZydisRegister r);
static int supported(const Insn *x) {
    const ZydisDecodedInstruction *in = &x->in;
    if (in->encoding == ZYDIS_INSTRUCTION_ENCODING_VEX) return simd_supported(x);
    if (lift_all) {
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_PAUSE: case ZYDIS_MNEMONIC_RDTSC: case ZYDIS_MNEMONIC_INT3: case ZYDIS_MNEMONIC_UD2:
        case ZYDIS_MNEMONIC_HLT: case ZYDIS_MNEMONIC_INT: case ZYDIS_MNEMONIC_INT1: case ZYDIS_MNEMONIC_MFENCE:
        case ZYDIS_MNEMONIC_LFENCE: case ZYDIS_MNEMONIC_SFENCE: case ZYDIS_MNEMONIC_PREFETCHNTA: case ZYDIS_MNEMONIC_PREFETCHT0:
        case ZYDIS_MNEMONIC_PREFETCHT1: case ZYDIS_MNEMONIC_PREFETCHT2: case ZYDIS_MNEMONIC_PREFETCHW: case ZYDIS_MNEMONIC_CPUID:
            return 1;
        case ZYDIS_MNEMONIC_FLD: case ZYDIS_MNEMONIC_FSTP: case ZYDIS_MNEMONIC_FST: case ZYDIS_MNEMONIC_FXCH: case ZYDIS_MNEMONIC_FMUL:
        case ZYDIS_MNEMONIC_FLDZ: case ZYDIS_MNEMONIC_FADDP: case ZYDIS_MNEMONIC_FADD: case ZYDIS_MNEMONIC_FMULP: case ZYDIS_MNEMONIC_FCHS:
        case ZYDIS_MNEMONIC_FLD1: case ZYDIS_MNEMONIC_FSUB: case ZYDIS_MNEMONIC_FSUBRP: case ZYDIS_MNEMONIC_FSUBP: case ZYDIS_MNEMONIC_FABS:
        case ZYDIS_MNEMONIC_FDIVRP: case ZYDIS_MNEMONIC_FCMOVNE: case ZYDIS_MNEMONIC_FSUBR: case ZYDIS_MNEMONIC_FDIVP: case ZYDIS_MNEMONIC_FDIVR:
        case ZYDIS_MNEMONIC_FILD: case ZYDIS_MNEMONIC_FCMOVNBE: case ZYDIS_MNEMONIC_FNSTSW: case ZYDIS_MNEMONIC_FCMOVNB:
        case ZYDIS_MNEMONIC_FWAIT: case ZYDIS_MNEMONIC_FNSTENV: case ZYDIS_MNEMONIC_FCMOVE: case ZYDIS_MNEMONIC_FLDCW: case ZYDIS_MNEMONIC_FDIV:
        case ZYDIS_MNEMONIC_FPREM1: case ZYDIS_MNEMONIC_FLDENV: case ZYDIS_MNEMONIC_FSQRT: case ZYDIS_MNEMONIC_FSCALE: case ZYDIS_MNEMONIC_FNCLEX:
        case ZYDIS_MNEMONIC_FISTP: case ZYDIS_MNEMONIC_FCMOVU: case ZYDIS_MNEMONIC_FCMOVB: case ZYDIS_MNEMONIC_FCMOVBE: case ZYDIS_MNEMONIC_FCMOVNU:
        case ZYDIS_MNEMONIC_FXTRACT: case ZYDIS_MNEMONIC_FRNDINT:
        case ZYDIS_MNEMONIC_FUCOMI: case ZYDIS_MNEMONIC_FUCOMIP: case ZYDIS_MNEMONIC_FCOMI: case ZYDIS_MNEMONIC_FCOMIP: case ZYDIS_MNEMONIC_FISTTP:
            for (int i = 0; i < in->operand_count_visible; ++i)
                if (x->ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY && !mem_ok(x, &x->ops[i])) return 0;
            return 1;
        case ZYDIS_MNEMONIC_BSWAP: return x->ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && gpr_index(x->ops[0].reg.value) >= 0 && x->ops[0].size >= 32;
        case ZYDIS_MNEMONIC_EXTRQ: case ZYDIS_MNEMONIC_INSERTQ:
            for (int i = 0; i < in->operand_count_visible; ++i) if (x->ops[i].type == ZYDIS_OPERAND_TYPE_REGISTER && vreg(x->ops[i].reg.value) < 0) return 0;
            return 1;
        case ZYDIS_MNEMONIC_PUSHFQ: case ZYDIS_MNEMONIC_POPFQ: return 1;
        case ZYDIS_MNEMONIC_POP:
            if (x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && x->ops[0].size == 64) return mem_ok(x, &x->ops[0]);
            break;
        case ZYDIS_MNEMONIC_MOV: /* mov [mem], cs/ss/ds/es (getcontext) */
            if (x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && x->ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                (x->ops[1].reg.value == ZYDIS_REGISTER_CS || x->ops[1].reg.value == ZYDIS_REGISTER_SS ||
                 x->ops[1].reg.value == ZYDIS_REGISTER_DS || x->ops[1].reg.value == ZYDIS_REGISTER_ES))
                return mem_ok(x, &x->ops[0]);
            break;
        case ZYDIS_MNEMONIC_ADDSS: case ZYDIS_MNEMONIC_ADDSD: case ZYDIS_MNEMONIC_SUBSS: case ZYDIS_MNEMONIC_SUBSD:
        case ZYDIS_MNEMONIC_MULSS: case ZYDIS_MNEMONIC_MULSD: case ZYDIS_MNEMONIC_DIVSS: case ZYDIS_MNEMONIC_DIVSD:
        case ZYDIS_MNEMONIC_ANDPS: case ZYDIS_MNEMONIC_ANDPD: case ZYDIS_MNEMONIC_ORPS: case ZYDIS_MNEMONIC_ORPD:
        case ZYDIS_MNEMONIC_XORPS: case ZYDIS_MNEMONIC_XORPD:
            return in->encoding == ZYDIS_INSTRUCTION_ENCODING_LEGACY && vreg(x->ops[0].reg.value) >= 0 &&
                   (x->ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY ? mem_ok(x, &x->ops[1]) : vreg(x->ops[1].reg.value) >= 0);
        case ZYDIS_MNEMONIC_FXSAVE: case ZYDIS_MNEMONIC_FXRSTOR: case ZYDIS_MNEMONIC_FXSAVE64: case ZYDIS_MNEMONIC_FXRSTOR64:
            return x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && mem_ok(x, &x->ops[0]);
        case ZYDIS_MNEMONIC_CMPSB: case ZYDIS_MNEMONIC_CMPSW: case ZYDIS_MNEMONIC_CMPSQ:
        case ZYDIS_MNEMONIC_SCASB: case ZYDIS_MNEMONIC_SCASW: case ZYDIS_MNEMONIC_SCASD: case ZYDIS_MNEMONIC_SCASQ:
            return in->address_width == 64 && in->encoding == ZYDIS_INSTRUCTION_ENCODING_LEGACY;
        case ZYDIS_MNEMONIC_CMPSD:
            if (in->operand_count_visible == 0) return in->address_width == 64;
            break;
        case ZYDIS_MNEMONIC_MOVD: case ZYDIS_MNEMONIC_MOVQ:
            if (in->encoding != ZYDIS_INSTRUCTION_ENCODING_LEGACY) break;
            for (int i = 0; i < 2; ++i) {
                const ZydisDecodedOperand *op = &x->ops[i];
                if (op->type == ZYDIS_OPERAND_TYPE_MEMORY) { if (!mem_ok(x, op)) return 0; }
                else if (op->type != ZYDIS_OPERAND_TYPE_REGISTER || (vreg(op->reg.value) < 0 && gpr_index(op->reg.value) < 0)) return 0;
            }
            return (x->ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && vreg(x->ops[0].reg.value) >= 0) ||
                   (x->ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && vreg(x->ops[1].reg.value) >= 0);
        case ZYDIS_MNEMONIC_CVTSI2SS: case ZYDIS_MNEMONIC_CVTSI2SD:
            return in->encoding == ZYDIS_INSTRUCTION_ENCODING_LEGACY && vreg(x->ops[0].reg.value) >= 0 &&
                   (x->ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY ? mem_ok(x, &x->ops[1]) : gpr_index(x->ops[1].reg.value) >= 0);
        case ZYDIS_MNEMONIC_SQRTSD: case ZYDIS_MNEMONIC_SQRTSS:
            return vreg(x->ops[0].reg.value) >= 0 && (x->ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY ? mem_ok(x, &x->ops[1]) : vreg(x->ops[1].reg.value) >= 0);
        case ZYDIS_MNEMONIC_CLD: case ZYDIS_MNEMONIC_CMC: case ZYDIS_MNEMONIC_LAHF: case ZYDIS_MNEMONIC_SAHF: case ZYDIS_MNEMONIC_XLAT: return 1;
        case ZYDIS_MNEMONIC_LDMXCSR: return x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && mem_ok(x, &x->ops[0]);
        case ZYDIS_MNEMONIC_CVTSD2SI: case ZYDIS_MNEMONIC_CVTTSD2SI: case ZYDIS_MNEMONIC_CVTSS2SI: case ZYDIS_MNEMONIC_CVTTSS2SI:
            return gpr_index(x->ops[0].reg.value) >= 0 && (x->ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY ? mem_ok(x, &x->ops[1]) : vreg(x->ops[1].reg.value) >= 0);
        case ZYDIS_MNEMONIC_MOVSS: sse_movs:
            if (in->encoding == ZYDIS_INSTRUCTION_ENCODING_LEGACY && in->operand_count_visible == 2) /* SSE movss/movsd (F3/F2), not the string movsd */
                return (x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY ? mem_ok(x, &x->ops[0]) : vreg(x->ops[0].reg.value) >= 0) &&
                       (x->ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY ? mem_ok(x, &x->ops[1]) : vreg(x->ops[1].reg.value) >= 0);
            break;
        case ZYDIS_MNEMONIC_STMXCSR: case ZYDIS_MNEMONIC_FNSTCW:
            return x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && mem_ok(x, &x->ops[0]);
        case ZYDIS_MNEMONIC_CMPXCHG16B:
            return x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && mem_ok(x, &x->ops[0]);
        case ZYDIS_MNEMONIC_DIV: case ZYDIS_MNEMONIC_IDIV:
            if (x->ops[0].size < 32) return (x->ops[0].type != ZYDIS_OPERAND_TYPE_MEMORY || mem_ok(x, &x->ops[0])) &&
                                            (x->ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER || gpr_index(x->ops[0].reg.value) >= 0);
            break;
        case ZYDIS_MNEMONIC_IMUL: case ZYDIS_MNEMONIC_MUL:
            if (in->operand_count_visible == 1) return (x->ops[0].type != ZYDIS_OPERAND_TYPE_MEMORY || mem_ok(x, &x->ops[0])) &&
                                                        (x->ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER || gpr_index(x->ops[0].reg.value) >= 0);
            break;
        case ZYDIS_MNEMONIC_SHLD: case ZYDIS_MNEMONIC_SHRD:
            return x->ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && gpr_index(x->ops[1].reg.value) >= 0 && x->ops[0].size >= 32 &&
                   (x->ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER ? gpr_index(x->ops[0].reg.value) >= 0 : mem_ok(x, &x->ops[0]));
        case ZYDIS_MNEMONIC_MOVBE:
            return x->ops[0].size >= 16 && (x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY ? mem_ok(x, &x->ops[0]) && gpr_index(x->ops[1].reg.value) >= 0
                                                                                      : gpr_index(x->ops[0].reg.value) >= 0 && mem_ok(x, &x->ops[1]));
        case ZYDIS_MNEMONIC_MOVSB: case ZYDIS_MNEMONIC_MOVSD: case ZYDIS_MNEMONIC_MOVSQ:
        case ZYDIS_MNEMONIC_STOSB: case ZYDIS_MNEMONIC_STOSD: case ZYDIS_MNEMONIC_STOSQ:
            if (in->mnemonic == ZYDIS_MNEMONIC_MOVSD && in->operand_count_visible == 2) goto sse_movs;
            return (in->attributes & ZYDIS_ATTRIB_HAS_REP) && in->address_width == 64 && in->operand_count_visible == 0;
        case ZYDIS_MNEMONIC_XADD: case ZYDIS_MNEMONIC_CMPXCHG:
            return x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && mem_ok(x, &x->ops[0]) && x->ops[0].size >= 8 &&
                   x->ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && gpr_index(x->ops[1].reg.value) >= 0 && !is_high8(x->ops[1].reg.value);
        case ZYDIS_MNEMONIC_XCHG:
            if (x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY || x->ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                const int m = x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY ? 0 : 1;
                return mem_ok(x, &x->ops[m]) && gpr_index(x->ops[1 - m].reg.value) >= 0 && !is_high8(x->ops[1 - m].reg.value);
            }
            break;
        default:
            break;
        }
        if (in->attributes & ZYDIS_ATTRIB_HAS_LOCK) {
            switch (in->mnemonic) {
            case ZYDIS_MNEMONIC_ADD: case ZYDIS_MNEMONIC_SUB: case ZYDIS_MNEMONIC_AND: case ZYDIS_MNEMONIC_OR:
            case ZYDIS_MNEMONIC_XOR: case ZYDIS_MNEMONIC_INC: case ZYDIS_MNEMONIC_DEC:
                if (x->ops[0].type != ZYDIS_OPERAND_TYPE_MEMORY || !mem_ok(x, &x->ops[0])) return 0;
                if (in->operand_count_visible > 1 && x->ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                    (gpr_index(x->ops[1].reg.value) < 0 || is_high8(x->ops[1].reg.value))) return 0;
                return 1;
            default: return 0;
            }
        }
        if ((in->meta.category == ZYDIS_CATEGORY_CALL || in->meta.category == ZYDIS_CATEGORY_UNCOND_BR) &&
            x->ops[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            if (x->ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) return gpr_index(x->ops[0].reg.value) >= 0 && x->ops[0].size == 64;
            return x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && mem_ok(x, &x->ops[0]) && x->ops[0].size == 64;
        }
    }
    if (in->attributes & (ZYDIS_ATTRIB_HAS_LOCK | ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE | ZYDIS_ATTRIB_HAS_REPNE))
        return 0;
    for (int i = 0; i < in->operand_count_visible; ++i) {
        const ZydisDecodedOperand *o = &x->ops[i];
        if (o->type == ZYDIS_OPERAND_TYPE_REGISTER) {
            if (gpr_index(o->reg.value) < 0) return 0;
        } else if (o->type == ZYDIS_OPERAND_TYPE_MEMORY) {
            if (!mem_ok(x, o)) return 0;
        } else if (o->type != ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            return 0;
        }
    }
    switch (in->mnemonic) {
    case ZYDIS_MNEMONIC_MOV: case ZYDIS_MNEMONIC_MOVZX: case ZYDIS_MNEMONIC_MOVSX: case ZYDIS_MNEMONIC_MOVSXD:
    case ZYDIS_MNEMONIC_LEA: case ZYDIS_MNEMONIC_ADD: case ZYDIS_MNEMONIC_SUB: case ZYDIS_MNEMONIC_AND:
    case ZYDIS_MNEMONIC_OR: case ZYDIS_MNEMONIC_XOR: case ZYDIS_MNEMONIC_NOT: case ZYDIS_MNEMONIC_NEG:
    case ZYDIS_MNEMONIC_INC: case ZYDIS_MNEMONIC_DEC: case ZYDIS_MNEMONIC_SHL: case ZYDIS_MNEMONIC_SHR:
    case ZYDIS_MNEMONIC_SAR: case ZYDIS_MNEMONIC_IMUL: case ZYDIS_MNEMONIC_CMP: case ZYDIS_MNEMONIC_TEST:
    case ZYDIS_MNEMONIC_CDQE: case ZYDIS_MNEMONIC_CDQ: case ZYDIS_MNEMONIC_CQO:
    case ZYDIS_MNEMONIC_NOP: case ZYDIS_MNEMONIC_RET: case ZYDIS_MNEMONIC_PUSH: case ZYDIS_MNEMONIC_POP:
    case ZYDIS_MNEMONIC_LEAVE:
        break;
    /* lift5 additions */
    case ZYDIS_MNEMONIC_ADC: case ZYDIS_MNEMONIC_SBB: case ZYDIS_MNEMONIC_ROL: case ZYDIS_MNEMONIC_ROR:
    case ZYDIS_MNEMONIC_CWDE: case ZYDIS_MNEMONIC_LZCNT: case ZYDIS_MNEMONIC_TZCNT: case ZYDIS_MNEMONIC_POPCNT:
        break;
    case ZYDIS_MNEMONIC_MUL: case ZYDIS_MNEMONIC_DIV: case ZYDIS_MNEMONIC_IDIV:
        if (x->ops[0].size < 32) return 0;
        break;
    case ZYDIS_MNEMONIC_BT:
        if (x->ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && x->ops[1].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) return 0;
        break;
    case ZYDIS_MNEMONIC_XCHG:
        if (x->ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER || x->ops[1].type != ZYDIS_OPERAND_TYPE_REGISTER) return 0;
        break;
    default:
        if (in->meta.category == ZYDIS_CATEGORY_COND_BR || in->meta.category == ZYDIS_CATEGORY_UNCOND_BR ||
            in->meta.category == ZYDIS_CATEGORY_CALL) {
            if (x->ops[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                if (in->meta.category == ZYDIS_CATEGORY_UNCOND_BR && x->ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                    x->ops[0].size == 64 && switch_at(x->addr))
                    break;
                return 0;
            }
            break;
        }
        if (in->meta.category == ZYDIS_CATEGORY_CMOV || in->meta.category == ZYDIS_CATEGORY_SETCC) break;
        return 0;
    }
    if (in->mnemonic == ZYDIS_MNEMONIC_IMUL && in->operand_count_visible == 1 && !lift_all) return 0;
    if ((in->mnemonic == ZYDIS_MNEMONIC_PUSH || in->mnemonic == ZYDIS_MNEMONIC_POP) &&
        (x->ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER || x->ops[0].size != 64))
        return 0;
    return 1;
}

static const char *cond_expr(ZydisMnemonic m) {
    switch (m) {
    case ZYDIS_MNEMONIC_JZ: case ZYDIS_MNEMONIC_CMOVZ: case ZYDIS_MNEMONIC_SETZ: return "zf";
    case ZYDIS_MNEMONIC_JNZ: case ZYDIS_MNEMONIC_CMOVNZ: case ZYDIS_MNEMONIC_SETNZ: return "!zf";
    case ZYDIS_MNEMONIC_JB: case ZYDIS_MNEMONIC_CMOVB: case ZYDIS_MNEMONIC_SETB: return "cf";
    case ZYDIS_MNEMONIC_JNB: case ZYDIS_MNEMONIC_CMOVNB: case ZYDIS_MNEMONIC_SETNB: return "!cf";
    case ZYDIS_MNEMONIC_JBE: case ZYDIS_MNEMONIC_CMOVBE: case ZYDIS_MNEMONIC_SETBE: return "(cf || zf)";
    case ZYDIS_MNEMONIC_JNBE: case ZYDIS_MNEMONIC_CMOVNBE: case ZYDIS_MNEMONIC_SETNBE: return "(!cf && !zf)";
    case ZYDIS_MNEMONIC_JS: case ZYDIS_MNEMONIC_CMOVS: case ZYDIS_MNEMONIC_SETS: return "sf";
    case ZYDIS_MNEMONIC_JNS: case ZYDIS_MNEMONIC_CMOVNS: case ZYDIS_MNEMONIC_SETNS: return "!sf";
    case ZYDIS_MNEMONIC_JO: case ZYDIS_MNEMONIC_CMOVO: case ZYDIS_MNEMONIC_SETO: return "of";
    case ZYDIS_MNEMONIC_JNO: case ZYDIS_MNEMONIC_CMOVNO: case ZYDIS_MNEMONIC_SETNO: return "!of";
    case ZYDIS_MNEMONIC_JL: case ZYDIS_MNEMONIC_CMOVL: case ZYDIS_MNEMONIC_SETL: return "(sf != of)";
    case ZYDIS_MNEMONIC_JNL: case ZYDIS_MNEMONIC_CMOVNL: case ZYDIS_MNEMONIC_SETNL: return "(sf == of)";
    case ZYDIS_MNEMONIC_JLE: case ZYDIS_MNEMONIC_CMOVLE: case ZYDIS_MNEMONIC_SETLE: return "(zf || sf != of)";
    case ZYDIS_MNEMONIC_JNLE: case ZYDIS_MNEMONIC_CMOVNLE: case ZYDIS_MNEMONIC_SETNLE: return "(!zf && sf == of)";
    case ZYDIS_MNEMONIC_JP: case ZYDIS_MNEMONIC_CMOVP: case ZYDIS_MNEMONIC_SETP: return "pf";
    case ZYDIS_MNEMONIC_JNP: case ZYDIS_MNEMONIC_CMOVNP: case ZYDIS_MNEMONIC_SETNP: return "!pf";
    default: return NULL;
    }
}

/* Live sites (whole-program variants): immediates and rip displacements of instructions inside these
 * ranges are read from the running image, which the loader patches (native resolution presets). */
static uint64_t live_lo[64], live_hi[64]; static int nlive = -1, g_live_on;
static int in_live(uint64_t a) {
    if (!g_live_on) return 0;
    if (nlive < 0) { nlive = 0; const char *p = getenv("LIFT_LIVE"); FILE *f = p ? fopen(p, "r") : NULL; unsigned long long s0, l0;
        while (f && nlive < 64 && fscanf(f, "%llx %llx", &s0, &l0) == 2) { live_lo[nlive] = s0; live_hi[nlive] = s0 + l0; ++nlive; } if (f) fclose(f); }
    for (int i = 0; i < nlive; ++i) if (a >= live_lo[i] && a < live_hi[i]) return 1;
    return 0;
}
static const char *g_name_suffix = "";
/* LIFT_HOOKS=<file>: "address name" lines; before the instruction at address the lifted code calls
 * name(Ctx *) with the registers synced (the port's hooks: exposure fix, ...). */
static uint64_t hook_at[64], hook_target[64]; static char hook_name[64][48]; static int nhooks = -1;
/* lines "address name [target]": with a target the hook returns int, nonzero = go to target */
static int hook_index(uint64_t a) {
    if (nhooks < 0) { nhooks = 0; const char *p = getenv("LIFT_HOOKS"); FILE *f = p ? fopen(p, "r") : NULL; char line[160];
        while (f && nhooks < 64 && fgets(line, sizeof(line), f)) { unsigned long long h, t = 0; char nm[48];
            int k = sscanf(line, "%llx %47s %llx", &h, nm, &t); if (k < 2) continue;
            hook_at[nhooks] = h; hook_target[nhooks] = k == 3 ? t : 0; snprintf(hook_name[nhooks], 48, "%s", nm); ++nhooks; }
        if (f) fclose(f); }
    if (!lift_all) return -1;
    for (int i = 0; i < nhooks; ++i) if (hook_at[i] == a) return i;
    return -1;
}
static const char *hook_for(uint64_t a) { const int i = hook_index(a); return i >= 0 ? hook_name[i] : NULL; }
/* Address expression of a memory operand (guest address = host address). */
static void addr_expr(const Insn *x, const ZydisDecodedOperand *o, char *buf, size_t n) {
    if (o->mem.base == ZYDIS_REGISTER_RIP && lift_all && in_live(x->addr) && x->in.raw.disp.size == 32) {
        snprintf(buf, n, "(g_ib + 0x%llxull + (uint64_t)(int64_t)*(const int32_t *)(g_ib + 0x%llxull))",
                 (unsigned long long)(x->addr + x->in.length), (unsigned long long)(x->addr + x->in.raw.disp.offset));
        return;
    }
    if (o->mem.base == ZYDIS_REGISTER_RIP) {
        uint64_t target = x->addr + x->in.length + (uint64_t)o->mem.disp.value;
        snprintf(buf, n, "(%s0x%llxull)", IBP, IBV(target));
        return;
    }
    int len = snprintf(buf, n, "(%s0x%llxull", o->mem.segment == ZYDIS_REGISTER_FS ? "c->fs_base + " : "",
                       (unsigned long long)o->mem.disp.value);
    if (o->mem.base != ZYDIS_REGISTER_NONE) len += snprintf(buf + len, n - (size_t)len, " + %s", cname(gpr_index(o->mem.base)));
    if (o->mem.index != ZYDIS_REGISTER_NONE)
        len += snprintf(buf + len, n - (size_t)len, " + %s * %u", cname(gpr_index(o->mem.index)), o->mem.scale);
    snprintf(buf + len, n - (size_t)len, ")");
}

/* Accesses through rsp/rbp are the function's own frame: plain (non-volatile) loads/stores the compiler
 * may keep in registers. LIFT_STACK_VOLATILE=1 restores volatile. */
/* Polling loops of the function being emitted: [target, branch] of a backward branch whose body has no
 * store, call, pause or lock: loads there stay volatile (the compiler must not hoist them). */
static uint64_t poll_lo[256], poll_hi[256]; static int npoll;
static int plain_all(void) { static int v = -1; if (v < 0) { const char *e = getenv("LIFT_PLAIN_MEMORY"); v = !e || *e != '0'; } return v; }
static int in_poll_loop(uint64_t a) { for (int i = 0; i < npoll; ++i) if (a >= poll_lo[i] && a <= poll_hi[i]) return 1; return 0; }
static void find_poll_loops(const Insn *xs, int n) {
    npoll = 0;
    for (int k = 0; k < n; ++k) {
        const ZydisDecodedInstruction *in = &xs[k].in;
        if ((in->meta.category != ZYDIS_CATEGORY_COND_BR && in->meta.category != ZYDIS_CATEGORY_UNCOND_BR) || xs[k].ops[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) continue;
        const uint64_t t = xs[k].addr + in->length + (uint64_t)xs[k].ops[0].imm.value.s;
        if (t > xs[k].addr) continue; /* forward */
        int quiet = 1;
        for (int j = 0; j <= k && quiet; ++j) {
            if (xs[j].addr < t) continue;
            const ZydisDecodedInstruction *bi = &xs[j].in;
            if (bi->meta.category == ZYDIS_CATEGORY_CALL || bi->mnemonic == ZYDIS_MNEMONIC_PAUSE || (bi->attributes & ZYDIS_ATTRIB_HAS_LOCK) ||
                bi->mnemonic == ZYDIS_MNEMONIC_XCHG || bi->mnemonic == ZYDIS_MNEMONIC_CMPXCHG || bi->mnemonic == ZYDIS_MNEMONIC_XADD) quiet = 0;
            for (int q = 0; q < bi->operand_count_visible && quiet; ++q)
                if (xs[j].ops[q].type == ZYDIS_OPERAND_TYPE_MEMORY && (xs[j].ops[q].actions & ZYDIS_OPERAND_ACTION_MASK_WRITE)) quiet = 0;
        }
        if (quiet && npoll < 256) { poll_lo[npoll] = t; poll_hi[npoll] = xs[k].addr; ++npoll; }
    }
}
static const Insn *cur_insn;
static int stack_mem(const ZydisDecodedOperand *o) {
    if (lift_all && plain_all() && o->type == ZYDIS_OPERAND_TYPE_MEMORY && o->mem.segment != ZYDIS_REGISTER_FS && o->mem.segment != ZYDIS_REGISTER_GS &&
        !(cur_insn && in_poll_loop(cur_insn->addr)))
        return 1; /* LIFT_PLAIN_MEMORY (default on in whole-program mode): plain except polling loops */
    static int off = -1; if (off < 0) { const char *e = getenv("LIFT_STACK_VOLATILE"); off = e && *e == '1'; }
    return !off && o->type == ZYDIS_OPERAND_TYPE_MEMORY && o->mem.segment != ZYDIS_REGISTER_FS && o->mem.segment != ZYDIS_REGISTER_GS &&
           (o->mem.base == ZYDIS_REGISTER_RSP || o->mem.base == ZYDIS_REGISTER_RBP);
}
static void read_op(const Insn *x, int i, char *buf, size_t n) {
    const ZydisDecodedOperand *o = &x->ops[i]; cur_insn = x;
    if (o->type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
        unsigned bits = x->ops[0].size ? x->ops[0].size : 64;
        if (lift_all && in_live(x->addr) && x->in.raw.imm[0].size >= 8) { /* the immediate as the loader patched it */
            const unsigned isz = x->in.raw.imm[0].size;
            snprintf(buf, n, "((uint64_t)(%s)*(const %s%u_t *)(g_ib + 0x%llxull) & %s)", o->imm.is_signed ? "int64_t" : "uint64_t",
                     o->imm.is_signed ? "int" : "uint", isz, (unsigned long long)(x->addr + x->in.raw.imm[0].offset), mask_of(bits));
            return;
        }
        uint64_t v = o->imm.is_signed ? (uint64_t)o->imm.value.s : o->imm.value.u;
        if (bits < 64) v &= (1ull << bits) - 1;
        snprintf(buf, n, "0x%llxull", (unsigned long long)v);
        return;
    }
    if (o->type == ZYDIS_OPERAND_TYPE_MEMORY && o->mem.segment == ZYDIS_REGISTER_GS) { snprintf(buf, n, "c->fs_base"); return; }
    if (o->type == ZYDIS_OPERAND_TYPE_MEMORY) {
        char a[200];
        addr_expr(x, o, a, sizeof(a));
        /* LIFT_LOAD_FENCE=1 (experiment): x86 load-load/load-store order for loads outside the frame (dmb ishld). */
        static int lfence = -1; if (lfence < 0) { const char *e = getenv("LIFT_LOAD_FENCE"); lfence = e && *e == '1'; }
        const int own_frame = o->mem.base == ZYDIS_REGISTER_RSP || o->mem.base == ZYDIS_REGISTER_RBP;
        if (lfence && !own_frame) {
            snprintf(buf, n, "({ uint64_t lv_ = (uint64_t)*(volatile u%uu *)(uintptr_t)%s; __builtin_arm_dmb(9); lv_; })", o->size, a);
            return;
        }
        if (stack_mem(o)) snprintf(buf, n, "(uint64_t)*(u%uu *)(uintptr_t)%s", o->size, a);
        else snprintf(buf, n, "(uint64_t)*(volatile uint%u_t *)(uintptr_t)%s", o->size, a);
        return;
    }
    int r = gpr_index(o->reg.value);
    if (is_high8(o->reg.value)) { snprintf(buf, n, "((%s >> 8) & 0xff)", cname(r)); return; }
    switch (o->size) {
    case 8: snprintf(buf, n, "(%s & 0xff)", cname(r)); break;
    case 16: snprintf(buf, n, "(%s & 0xffff)", cname(r)); break;
    case 32: snprintf(buf, n, "(%s & 0xffffffffull)", cname(r)); break;
    default: snprintf(buf, n, "%s", cname(r)); break;
    }
}
/* x86 is TSO, arm64 is not: a lock released by a plain store (`lock cmpxchg [m]` ... `mov [m], 0`) lets the
 * critical section's stores become visible after the release on arm64 (2026-12-01: the free-list pop in
 * L_385a10 read a garbage head, native SIGSEGV every ~10 min). Plain stores to a location that a locked
 * instruction of the same function also accesses are store-releases. LIFT_RELEASE_LOCKED=0: off. */
#define MAX_REL 256
static char rel_keys[MAX_REL][48]; static int nrel; static unsigned long long n_release_stores, n_imm_fences;
static void mem_key(const Insn *x, const ZydisDecodedOperand *o, char *buf, size_t n) {
    if (o->mem.base == ZYDIS_REGISTER_RIP)
        snprintf(buf, n, "A%llx", (unsigned long long)(x->addr + x->in.length + (uint64_t)o->mem.disp.value));
    else
        snprintf(buf, n, "R%d,%d,%d,%llx,%d", (int)o->mem.base, (int)o->mem.index, (int)o->mem.scale,
                 (unsigned long long)o->mem.disp.value, (int)o->mem.segment);
}
static int release_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("LIFT_RELEASE_LOCKED"); on = !(e && *e == '0'); } return on; }
static void note_locked_out(uint64_t a);
/* Cross-function lock words (lock in A through a pointer, `mov [reg+disp], 0` release in B): pass 1 writes the
 * (disp, size) of every pointer-based locked operand to LIFT_LOCKDISP_OUT; pass 2 (LIFT_LOCKDISP=<file>) makes a
 * store of immediate 0 with the same disp and size, outside the frame, a store-release (2026-12-01 day). */
static void note_lockdisp_out(long long disp, unsigned size) {
    static FILE *o; static int tried;
    if (!tried) { tried = 1; const char *f = getenv("LIFT_LOCKDISP_OUT"); if (f) o = fopen(f, "a"); }
    if (o) fprintf(o, "%llx %u\n", (unsigned long long)disp, size);
}
static struct { long long disp; unsigned size; } g_ld[4096]; static int g_nld;
static int is_lockdisp_release(const Insn *x, const ZydisDecodedOperand *o, unsigned size) {
    static int done; if (!done) { done = 1; const char *f = getenv("LIFT_LOCKDISP");
        FILE *in = f && release_on() ? fopen(f, "r") : NULL; unsigned long long d; unsigned sz;
        if (in) { while (g_nld < 4096 && fscanf(in, "%llx %u", &d, &sz) == 2) { int dup = 0;
                for (int j = 0; j < g_nld && !dup; ++j) dup = g_ld[j].disp == (long long)d && g_ld[j].size == sz;
                if (!dup) { g_ld[g_nld].disp = (long long)d; g_ld[g_nld].size = sz; ++g_nld; } } fclose(in); } }
    if (!g_nld || o->mem.base == ZYDIS_REGISTER_RIP || o->mem.base == ZYDIS_REGISTER_RSP || o->mem.base == ZYDIS_REGISTER_RBP) return 0;
    if (x->in.mnemonic != ZYDIS_MNEMONIC_MOV || x->in.operand_count_visible < 2) return 0;
    const ZydisDecodedOperand *src = &x->ops[1];
    if (src->type != ZYDIS_OPERAND_TYPE_IMMEDIATE || src->imm.value.u != 0) return 0;
    for (int j = 0; j < g_nld; ++j) if (g_ld[j].disp == (long long)o->mem.disp.value && g_ld[j].size == size) return 1;
    return 0;
}
static void collect_locked(const Insn *xs, int n) {
    nrel = 0;
    if (!release_on()) return;
    for (int i = 0; i < n; ++i) {
        const ZydisDecodedInstruction *in = &xs[i].in;
        const int locked = (in->attributes & ZYDIS_ATTRIB_HAS_LOCK) || in->mnemonic == ZYDIS_MNEMONIC_XCHG;
        if (!locked) continue;
        for (int k = 0; k < in->operand_count_visible; ++k) {
            const ZydisDecodedOperand *o = &xs[i].ops[k];
            if (o->type != ZYDIS_OPERAND_TYPE_MEMORY || o->mem.segment == ZYDIS_REGISTER_FS || o->mem.segment == ZYDIS_REGISTER_GS) continue;
            if (o->mem.base == ZYDIS_REGISTER_RSP) continue;
            char key[48]; mem_key(&xs[i], o, key, sizeof(key));
            int dup = 0; for (int j = 0; j < nrel && !dup; ++j) dup = !strcmp(rel_keys[j], key);
            if (!dup && nrel < MAX_REL) strcpy(rel_keys[nrel++], key);
            if (o->mem.base == ZYDIS_REGISTER_RIP && o->mem.index == ZYDIS_REGISTER_NONE)
                note_locked_out(xs[i].addr + xs[i].in.length + (uint64_t)o->mem.disp.value);
            else if (in->mnemonic == ZYDIS_MNEMONIC_CMPXCHG || in->mnemonic == ZYDIS_MNEMONIC_XCHG || in->mnemonic == ZYDIS_MNEMONIC_BTS)
                note_lockdisp_out((long long)o->mem.disp.value, o->size); /* lock acquire shapes only: xadd/inc/dec are counters */
        }
    }
}
/* Whole program: static (RIP-relative) lock words from any function. LIFT_LOCKED_OUT=<file> appends the static
 * locked addresses seen; LIFT_LOCKED_ADDRS=<file> (one hex address a line) makes stores to them releases too. */
static uint64_t *g_locked; static size_t g_nlocked;
static int cmp_u64(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static void load_locked(void) {
    static int done; if (done) return; done = 1;
    const char *f = getenv("LIFT_LOCKED_ADDRS"); if (!f || !release_on()) return;
    FILE *in = fopen(f, "r"); if (!in) return;
    size_t cap = 4096; g_locked = malloc(cap * sizeof(uint64_t));
    unsigned long long v;
    while (fscanf(in, "%llx", &v) == 1) { if (g_nlocked == cap) g_locked = realloc(g_locked, (cap *= 2) * sizeof(uint64_t)); g_locked[g_nlocked++] = v; }
    fclose(in); qsort(g_locked, g_nlocked, sizeof(uint64_t), cmp_u64);
}
static void note_locked_out(uint64_t a) {
    static FILE *o; static int tried;
    if (!tried) { tried = 1; const char *f = getenv("LIFT_LOCKED_OUT"); if (f) o = fopen(f, "a"); }
    if (o) fprintf(o, "%llx\n", (unsigned long long)a);
}
/* LIFT_RELEASE_SITES=<file> (hex instruction addresses): stores at these instructions are store-releases too:
 * completion flags found by hand (job state `= 2` after the job ran: 0x243ce4, 0x243f20; 2026-12-01). */
static uint64_t *g_rsites; static size_t g_nrsites;
static int is_release_site(uint64_t a) {
    static int done; if (!done) { done = 1; const char *f = getenv("LIFT_RELEASE_SITES"); FILE *in = f ? fopen(f, "r") : NULL;
        if (in) { size_t cap = 64; g_rsites = malloc(cap * sizeof(uint64_t)); unsigned long long v;
            while (fscanf(in, "%llx", &v) == 1) { if (g_nrsites == cap) g_rsites = realloc(g_rsites, (cap *= 2) * sizeof(uint64_t)); g_rsites[g_nrsites++] = v; }
            fclose(in); qsort(g_rsites, g_nrsites, sizeof(uint64_t), cmp_u64); } }
    return g_nrsites && bsearch(&a, g_rsites, g_nrsites, sizeof(uint64_t), cmp_u64) != NULL;
}
static int is_locked_location(const Insn *x, const ZydisDecodedOperand *o) {
    if (!release_on()) return 0;
    if (is_release_site(x->addr)) return 1;
    if (o->mem.base == ZYDIS_REGISTER_RIP && o->mem.index == ZYDIS_REGISTER_NONE) {
        load_locked();
        const uint64_t a = x->addr + x->in.length + (uint64_t)o->mem.disp.value;
        if (g_nlocked && bsearch(&a, g_locked, g_nlocked, sizeof(uint64_t), cmp_u64)) return 1;
    }
    if (!nrel) return 0;
    char key[48]; mem_key(x, o, key, sizeof(key));
    for (int j = 0; j < nrel; ++j) if (!strcmp(rel_keys[j], key)) return 1;
    return 0;
}
/* Writes val (low `size` bits) to operand i of x: register (merge/zero-extend) or memory. */
static void write_op(const Insn *x, int i, unsigned size, const char *val) {
    const ZydisDecodedOperand *o = &x->ops[i]; cur_insn = x;
    if (o->type == ZYDIS_OPERAND_TYPE_MEMORY) {
        char a[200];
        addr_expr(x, o, a, sizeof(a));
        if (size >= 8 && size <= 64 && (is_locked_location(x, o) || is_lockdisp_release(x, o, size))) {
            ++n_release_stores;
            /* A release fence and a plain store, not stlr: x86 code stores to unaligned lock words too (stlr of a
             * misaligned address is SIGBUS: L_78ae10 at boot, 2026-12-01). */
            fprintf(out, "    __atomic_thread_fence(__ATOMIC_RELEASE); *(volatile u%uu *)(uintptr_t)%s = (uint%u_t)(%s);\n", size, a, size, val);
            return;
        }
        /* LIFT_STORE_FENCE=1 (experiment): x86 store-store order for every store outside the frame (dmb ishst). */
        static int sfence = -1; if (sfence < 0) { const char *e = getenv("LIFT_STORE_FENCE"); sfence = e && *e == '1'; }
        const int own_frame = o->mem.base == ZYDIS_REGISTER_RSP || o->mem.base == ZYDIS_REGISTER_RBP;
        if (sfence && !own_frame) fprintf(out, "    __builtin_arm_dmb(10);\n");
        /* LIFT_IMM_STORE_FENCE=1 (experiment): store-store order before `mov [mem], imm` outside the frame only: the
         * shape of x86 completion/state flags (`job->state = 2` after the job's results), cheaper than all stores. */
        static int ifence = -1; if (ifence < 0) { const char *e = getenv("LIFT_IMM_STORE_FENCE"); ifence = e && *e == '1'; }
        if (ifence && !sfence && !own_frame && x->in.mnemonic == ZYDIS_MNEMONIC_MOV && x->in.operand_count_visible >= 2 &&
            x->ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && o->mem.segment != ZYDIS_REGISTER_FS && o->mem.segment != ZYDIS_REGISTER_GS) {
            ++n_imm_fences; fprintf(out, "    __builtin_arm_dmb(10);\n");
        }
        if (stack_mem(o)) fprintf(out, "    *(u%uu *)(uintptr_t)%s = (uint%u_t)(%s);\n", size, a, size, val);
        else fprintf(out, "    *(volatile uint%u_t *)(uintptr_t)%s = (uint%u_t)(%s);\n", size, a, size, val);
        return;
    }
    ZydisRegister reg = o->reg.value;
    int r = gpr_index(reg);
    if (is_high8(reg)) fprintf(out, "    %s = (%s & ~0xff00ull) | (((%s) & 0xff) << 8);\n", cname(r), cname(r), val);
    else if (size == 8) fprintf(out, "    %s = (%s & ~0xffull) | ((%s) & 0xff);\n", cname(r), cname(r), val);
    else if (size == 16) fprintf(out, "    %s = (%s & ~0xffffull) | ((%s) & 0xffff);\n", cname(r), cname(r), val);
    else if (size == 32) fprintf(out, "    %s = (%s) & 0xffffffffull;\n", cname(r), val);
    else fprintf(out, "    %s = (%s);\n", cname(r), val);
}
static void zps(const char *res, unsigned bits) {
    fprintf(out, "      zf = ((%s) & %s) == 0; sf = ((%s) & %s) != 0; pf = !__builtin_parity((unsigned)((%s) & 0xff));\n",
            res, mask_of(bits), res, sign_of(bits), res);
}

#include "simd5.inc"

/* x87 on a double stack (g_x87, per thread): ST(i) = X87ST(i). Memory operands m32/m64/m80. */
static int st_index(ZydisRegister r) { return (r >= ZYDIS_REGISTER_ST0 && r <= ZYDIS_REGISTER_ST7) ? (int)(r - ZYDIS_REGISTER_ST0) : -1; }
static void x87_mem_load(const Insn *x, const ZydisDecodedOperand *o, int integer, char *buf, size_t n) {
    char ad[256]; addr_expr(x, o, ad, sizeof(ad));
    if (integer) snprintf(buf, n, "(double)*(volatile int%u_t *)(uintptr_t)%s", o->size, ad);
    else if (o->size == 32) snprintf(buf, n, "(double)*(volatile float *)(uintptr_t)%s", ad);
    else if (o->size == 64) snprintf(buf, n, "*(volatile double *)(uintptr_t)%s", ad);
    else snprintf(buf, n, "X80TOD((const void *)(uintptr_t)%s)", ad);
}
static int emit_x87(const Insn *x) {
    const ZydisDecodedInstruction *in = &x->in;
    const ZydisDecodedOperand *o = x->ops;
    const int nv = in->operand_count_visible;
    char a[300], ad[256];
    switch (in->mnemonic) {
    case ZYDIS_MNEMONIC_FWAIT: case ZYDIS_MNEMONIC_FNCLEX: case ZYDIS_MNEMONIC_FLDCW: case ZYDIS_MNEMONIC_FLDENV: return 1;
    case ZYDIS_MNEMONIC_FNSTSW:
        if (o[0].type == ZYDIS_OPERAND_TYPE_MEMORY) { addr_expr(x, &o[0], ad, sizeof(ad)); fprintf(out, "    *(volatile uint16_t *)(uintptr_t)%s = (uint16_t)(g_x87.top << 11);\n", ad); }
        else fprintf(out, "    c->rax = (c->rax & ~0xffffull) | (uint16_t)(g_x87.top << 11);\n");
        return 1;
    case ZYDIS_MNEMONIC_FNSTENV: addr_expr(x, &o[0], ad, sizeof(ad));
        fprintf(out, "    { uint32_t e[7] = {0x037f, (uint32_t)(g_x87.top << 11), 0xffff, 0, 0, 0, 0}; memcpy((void *)(uintptr_t)%s, e, 28); }\n", ad);
        return 1;
    case ZYDIS_MNEMONIC_FLDZ: fprintf(out, "    X87PUSH(0.0);\n"); return 1;
    case ZYDIS_MNEMONIC_FLD1: fprintf(out, "    X87PUSH(1.0);\n"); return 1;
    case ZYDIS_MNEMONIC_FLD: case ZYDIS_MNEMONIC_FILD:
        if (o[0].type == ZYDIS_OPERAND_TYPE_MEMORY) x87_mem_load(x, &o[0], in->mnemonic == ZYDIS_MNEMONIC_FILD, a, sizeof(a));
        else snprintf(a, sizeof(a), "X87ST(%d)", st_index(o[0].reg.value));
        fprintf(out, "    { double v = %s; X87PUSH(v); }\n", a);
        return 1;
    case ZYDIS_MNEMONIC_FISTTP: { addr_expr(x, &o[0], ad, sizeof(ad)); const unsigned b = o[0].size;
        fprintf(out, "    { double d = trunc(X87ST(0)); int%u_t v = (d != d || d >= %s || d < -%s) ? (int%u_t)((uint%u_t)1 << %u) : (int%u_t)d; *(volatile int%u_t *)(uintptr_t)%s = v; X87POP(); }\n",
                b, b == 64 ? "9223372036854775808.0" : b == 32 ? "2147483648.0" : "32768.0", b == 64 ? "9223372036854775808.0" : b == 32 ? "2147483648.0" : "32768.0", b, b, b - 1, b, b, ad);
        return 1; }
    case ZYDIS_MNEMONIC_FST: case ZYDIS_MNEMONIC_FSTP: case ZYDIS_MNEMONIC_FISTP: {
        const int pop = in->mnemonic != ZYDIS_MNEMONIC_FST;
        if (o[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            addr_expr(x, &o[0], ad, sizeof(ad));
            if (in->mnemonic == ZYDIS_MNEMONIC_FISTP) {
                const unsigned b = o[0].size;
                fprintf(out, "    { double d = rint(X87ST(0)); int%u_t v = (d != d || d >= %s || d < -%s) ? (int%u_t)((uint%u_t)1 << %u) : (int%u_t)d; *(volatile int%u_t *)(uintptr_t)%s = v; }\n",
                        b, b == 64 ? "9223372036854775808.0" : b == 32 ? "2147483648.0" : "32768.0", b == 64 ? "9223372036854775808.0" : b == 32 ? "2147483648.0" : "32768.0",
                        b, b, b - 1, b, b, ad);
            } else if (o[0].size == 32) fprintf(out, "    *(volatile float *)(uintptr_t)%s = (float)X87ST(0);\n", ad);
            else if (o[0].size == 64) fprintf(out, "    *(volatile double *)(uintptr_t)%s = X87ST(0);\n", ad);
            else fprintf(out, "    DTOX80((void *)(uintptr_t)%s, X87ST(0));\n", ad);
        } else fprintf(out, "    X87ST(%d) = X87ST(0);\n", st_index(o[0].reg.value));
        if (pop) fprintf(out, "    X87POP();\n");
        return 1;
    }
    case ZYDIS_MNEMONIC_FXCH: { const int i = nv ? (st_index(o[0].reg.value) ? st_index(o[0].reg.value) : st_index(o[1].reg.value)) : 1;
        fprintf(out, "    { double t = X87ST(0); X87ST(0) = X87ST(%d); X87ST(%d) = t; }\n", i, i); return 1; }
    case ZYDIS_MNEMONIC_FUCOMI: case ZYDIS_MNEMONIC_FUCOMIP: case ZYDIS_MNEMONIC_FCOMI: case ZYDIS_MNEMONIC_FCOMIP: {
        const int i = st_index(o[1].reg.value);
        fprintf(out, "    { double a = X87ST(0), b = X87ST(%d); int un = a != a || b != b; zf = un || a == b; pf = un; cf = un || a < b; of = sf = 0; }\n", i);
        if (in->mnemonic == ZYDIS_MNEMONIC_FUCOMIP || in->mnemonic == ZYDIS_MNEMONIC_FCOMIP) fprintf(out, "    X87POP();\n");
        return 1; }
    case ZYDIS_MNEMONIC_FCHS: fprintf(out, "    X87ST(0) = -X87ST(0);\n"); return 1;
    case ZYDIS_MNEMONIC_FABS: fprintf(out, "    X87ST(0) = fabs(X87ST(0));\n"); return 1;
    case ZYDIS_MNEMONIC_FSQRT: fprintf(out, "    X87ST(0) = sqrt(X87ST(0));\n"); return 1;
    case ZYDIS_MNEMONIC_FRNDINT: fprintf(out, "    X87ST(0) = rint(X87ST(0));\n"); return 1;
    case ZYDIS_MNEMONIC_FPREM1: fprintf(out, "    X87ST(0) = remainder(X87ST(0), X87ST(1));\n"); return 1;
    case ZYDIS_MNEMONIC_FSCALE: fprintf(out, "    X87ST(0) = ldexp(X87ST(0), (int)trunc(X87ST(1)));\n"); return 1;
    case ZYDIS_MNEMONIC_FXTRACT: fprintf(out, "    { int e; double m = frexp(X87ST(0), &e); X87ST(0) = (double)(e - 1); X87PUSH(m * 2.0); }\n"); return 1;
    case ZYDIS_MNEMONIC_FCMOVNE: case ZYDIS_MNEMONIC_FCMOVE: case ZYDIS_MNEMONIC_FCMOVNBE: case ZYDIS_MNEMONIC_FCMOVBE:
    case ZYDIS_MNEMONIC_FCMOVNB: case ZYDIS_MNEMONIC_FCMOVB: case ZYDIS_MNEMONIC_FCMOVU: case ZYDIS_MNEMONIC_FCMOVNU: {
        const char *cnd = in->mnemonic == ZYDIS_MNEMONIC_FCMOVNE ? "!zf" : in->mnemonic == ZYDIS_MNEMONIC_FCMOVE ? "zf" :
                          in->mnemonic == ZYDIS_MNEMONIC_FCMOVNBE ? "(!cf && !zf)" : in->mnemonic == ZYDIS_MNEMONIC_FCMOVBE ? "(cf || zf)" :
                          in->mnemonic == ZYDIS_MNEMONIC_FCMOVNB ? "!cf" : in->mnemonic == ZYDIS_MNEMONIC_FCMOVB ? "cf" :
                          in->mnemonic == ZYDIS_MNEMONIC_FCMOVU ? "pf" : "!pf";
        fprintf(out, "    if (%s) X87ST(0) = X87ST(%d);\n", cnd, st_index(o[1].reg.value));
        return 1;
    }
    default: break;
    }
    /* arithmetic: fadd/fsub/fsubr/fmul/fdiv/fdivr and the p forms */
    const char *op; int rev = 0, pop = 0;
    switch (in->mnemonic) {
    case ZYDIS_MNEMONIC_FADD: op = "+"; break;   case ZYDIS_MNEMONIC_FADDP: op = "+"; pop = 1; break;
    case ZYDIS_MNEMONIC_FSUB: op = "-"; break;   case ZYDIS_MNEMONIC_FSUBP: op = "-"; pop = 1; break;
    case ZYDIS_MNEMONIC_FSUBR: op = "-"; rev = 1; break; case ZYDIS_MNEMONIC_FSUBRP: op = "-"; rev = 1; pop = 1; break;
    case ZYDIS_MNEMONIC_FMUL: op = "*"; break;   case ZYDIS_MNEMONIC_FMULP: op = "*"; pop = 1; break;
    case ZYDIS_MNEMONIC_FDIV: op = "/"; break;   case ZYDIS_MNEMONIC_FDIVP: op = "/"; pop = 1; break;
    case ZYDIS_MNEMONIC_FDIVR: op = "/"; rev = 1; break; case ZYDIS_MNEMONIC_FDIVRP: op = "/"; rev = 1; pop = 1; break;
    default: return 0;
    }
    int di = 0; char src[300];
    if (nv >= 1 && o[0].type == ZYDIS_OPERAND_TYPE_MEMORY) { x87_mem_load(x, &o[0], 0, src, sizeof(src)); di = 0; }
    else if (nv >= 2 && o[1].type == ZYDIS_OPERAND_TYPE_MEMORY) { x87_mem_load(x, &o[1], 0, src, sizeof(src)); di = 0; }
    else if (nv >= 2) { di = st_index(o[0].reg.value); snprintf(src, sizeof(src), "X87ST(%d)", st_index(o[1].reg.value)); }
    else { di = 1; snprintf(src, sizeof(src), "X87ST(0)"); } /* faddp with no operands: st(1) op= st(0) */
    if (rev) fprintf(out, "    X87ST(%d) = (%s) %s X87ST(%d);\n", di, src, op, di);
    else fprintf(out, "    X87ST(%d) = X87ST(%d) %s (%s);\n", di, di, op, src);
    if (pop) fprintf(out, "    X87POP();\n");
    return 1;
}

/* lift_all: instructions that need the runtime. Returns 1 when it emitted x. */
static int emit_runtime_insn(const Insn *x, const Insn *xs, int n) {
    (void)xs; (void)n;
    const ZydisDecodedInstruction *in = &x->in;
    const ZydisDecodedOperand *o = x->ops;
    const unsigned bits = o[0].size;
    char a[256], b[256], ad[256];
    switch (in->mnemonic) {
    case ZYDIS_MNEMONIC_PAUSE: fprintf(out, "    RT_PAUSE();\n"); return 1;
    case ZYDIS_MNEMONIC_FLD: case ZYDIS_MNEMONIC_FSTP: case ZYDIS_MNEMONIC_FST: case ZYDIS_MNEMONIC_FXCH: case ZYDIS_MNEMONIC_FMUL:
    case ZYDIS_MNEMONIC_FLDZ: case ZYDIS_MNEMONIC_FADDP: case ZYDIS_MNEMONIC_FADD: case ZYDIS_MNEMONIC_FMULP: case ZYDIS_MNEMONIC_FCHS:
    case ZYDIS_MNEMONIC_FLD1: case ZYDIS_MNEMONIC_FSUB: case ZYDIS_MNEMONIC_FSUBRP: case ZYDIS_MNEMONIC_FSUBP: case ZYDIS_MNEMONIC_FABS:
    case ZYDIS_MNEMONIC_FDIVRP: case ZYDIS_MNEMONIC_FCMOVNE: case ZYDIS_MNEMONIC_FSUBR: case ZYDIS_MNEMONIC_FDIVP: case ZYDIS_MNEMONIC_FDIVR:
    case ZYDIS_MNEMONIC_FILD: case ZYDIS_MNEMONIC_FCMOVNBE: case ZYDIS_MNEMONIC_FNSTSW: case ZYDIS_MNEMONIC_FCMOVNB:
    case ZYDIS_MNEMONIC_FWAIT: case ZYDIS_MNEMONIC_FNSTENV: case ZYDIS_MNEMONIC_FCMOVE: case ZYDIS_MNEMONIC_FLDCW: case ZYDIS_MNEMONIC_FDIV:
    case ZYDIS_MNEMONIC_FPREM1: case ZYDIS_MNEMONIC_FLDENV: case ZYDIS_MNEMONIC_FSQRT: case ZYDIS_MNEMONIC_FSCALE: case ZYDIS_MNEMONIC_FNCLEX:
    case ZYDIS_MNEMONIC_FISTP: case ZYDIS_MNEMONIC_FCMOVU: case ZYDIS_MNEMONIC_FCMOVB: case ZYDIS_MNEMONIC_FCMOVBE: case ZYDIS_MNEMONIC_FCMOVNU:
    case ZYDIS_MNEMONIC_FXTRACT: case ZYDIS_MNEMONIC_FRNDINT:
    case ZYDIS_MNEMONIC_FUCOMI: case ZYDIS_MNEMONIC_FUCOMIP: case ZYDIS_MNEMONIC_FCOMI: case ZYDIS_MNEMONIC_FCOMIP: case ZYDIS_MNEMONIC_FISTTP:
        return emit_x87(x);
    case ZYDIS_MNEMONIC_BSWAP: { const int r = gpr_index(o[0].reg.value);
        if (bits == 64) fprintf(out, "    %s = __builtin_bswap64(%s);\n", cname(r), cname(r));
        else fprintf(out, "    %s = __builtin_bswap32((uint32_t)%s);\n", cname(r), cname(r));
        return 1; }
    case ZYDIS_MNEMONIC_EXTRQ: case ZYDIS_MNEMONIC_INSERTQ: {
        const int nv = in->operand_count_visible;
        if (o[nv - 1].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) { /* register forms: fields from the second register */
            const int d = vreg(o[0].reg.value), sr = vreg(o[1].reg.value);
            if (in->mnemonic == ZYDIS_MNEMONIC_EXTRQ)
                fprintf(out, "    { uint64_t v, f; memcpy(&v, c->v[%d], 8); memcpy(&f, c->v[%d], 8); unsigned len = f & 63, idx = (f >> 8) & 63;\n"
                             "      uint64_t m = len ? ((1ull << len) - 1) : ~0ull; v = (v >> idx) & m; memcpy(c->v[%d], &v, 8); }\n", d, sr, d);
            else
                fprintf(out, "    { uint64_t dd, s2, f; memcpy(&dd, c->v[%d], 8); memcpy(&s2, c->v[%d], 8); memcpy(&f, &c->v[%d][2], 8); unsigned len = f & 63, idx = (f >> 8) & 63;\n"
                             "      uint64_t m = len ? ((1ull << len) - 1) : ~0ull; dd = (dd & ~(m << idx)) | ((s2 & m) << idx); memcpy(c->v[%d], &dd, 8); }\n", d, sr, sr, d);
            return 1;
        }
        const unsigned len = (unsigned)(o[nv - 2].imm.value.u & 63), idx = (unsigned)(o[nv - 1].imm.value.u & 63);
        const unsigned L2 = len ? len : 64;
        const unsigned long long mask = L2 >= 64 ? ~0ull : ((1ull << L2) - 1);
        if (in->mnemonic == ZYDIS_MNEMONIC_EXTRQ)
            fprintf(out, "    { uint64_t v; memcpy(&v, c->v[%d], 8); v = (v >> %u) & 0x%llxull; memcpy(c->v[%d], &v, 8); }\n", vreg(o[0].reg.value), idx, mask, vreg(o[0].reg.value));
        else
            fprintf(out, "    { uint64_t d, s2; memcpy(&d, c->v[%d], 8); memcpy(&s2, c->v[%d], 8); d = (d & ~(0x%llxull << %u)) | ((s2 & 0x%llxull) << %u); memcpy(c->v[%d], &d, 8); }\n",
                    vreg(o[0].reg.value), vreg(o[1].reg.value), mask, idx, mask, idx, vreg(o[0].reg.value));
        return 1; }
    case ZYDIS_MNEMONIC_MOV:
        if (o[0].type == ZYDIS_OPERAND_TYPE_MEMORY && o[1].type == ZYDIS_OPERAND_TYPE_REGISTER &&
            (o[1].reg.value == ZYDIS_REGISTER_CS || o[1].reg.value == ZYDIS_REGISTER_SS || o[1].reg.value == ZYDIS_REGISTER_DS || o[1].reg.value == ZYDIS_REGISTER_ES)) {
            addr_expr(x, &o[0], ad, sizeof(ad));
            fprintf(out, "    *(volatile uint16_t *)(uintptr_t)%s = 0x%x;\n", ad, o[1].reg.value == ZYDIS_REGISTER_CS ? 0x43 : 0x3b);
            return 1;
        }
        return 0;
    case ZYDIS_MNEMONIC_POP:
        if (o[0].type != ZYDIS_OPERAND_TYPE_MEMORY) return 0;
        /* pop [mem]: the address is computed after rsp is incremented */
        fprintf(out, "    { uint64_t v = *(volatile uint64_t *)(uintptr_t)c->rsp; c->rsp += 8;\n"); addr_expr(x, &o[0], ad, sizeof(ad));
        fprintf(out, "      *(volatile uint64_t *)(uintptr_t)%s = v; }\n", ad);
        return 1;
    case ZYDIS_MNEMONIC_ADDSS: case ZYDIS_MNEMONIC_ADDSD: case ZYDIS_MNEMONIC_SUBSS: case ZYDIS_MNEMONIC_SUBSD:
    case ZYDIS_MNEMONIC_MULSS: case ZYDIS_MNEMONIC_MULSD: case ZYDIS_MNEMONIC_DIVSS: case ZYDIS_MNEMONIC_DIVSD:
    case ZYDIS_MNEMONIC_ANDPS: case ZYDIS_MNEMONIC_ANDPD: case ZYDIS_MNEMONIC_ORPS: case ZYDIS_MNEMONIC_ORPD:
    case ZYDIS_MNEMONIC_XORPS: case ZYDIS_MNEMONIC_XORPD: {
        if (in->encoding != ZYDIS_INSTRUCTION_ENCODING_LEGACY) return 0;
        const int d = vreg(o[0].reg.value);
        const ZydisMnemonic m = in->mnemonic;
        const int sd = m == ZYDIS_MNEMONIC_ADDSD || m == ZYDIS_MNEMONIC_SUBSD || m == ZYDIS_MNEMONIC_MULSD || m == ZYDIS_MNEMONIC_DIVSD;
        const int ss = m == ZYDIS_MNEMONIC_ADDSS || m == ZYDIS_MNEMONIC_SUBSS || m == ZYDIS_MNEMONIC_MULSS || m == ZYDIS_MNEMONIC_DIVSS;
        const int bytes = sd ? 8 : ss ? 4 : 16;
        if (o[1].type == ZYDIS_OPERAND_TYPE_MEMORY) { addr_expr(x, &o[1], ad, sizeof(ad)); fprintf(out, "    { uint32_t B[4] = {0}; memcpy(B, (const void *)(uintptr_t)%s, %d);\n", ad, bytes); }
        else fprintf(out, "    { uint32_t B[4]; memcpy(B, c->v[%d], 16);\n", vreg(o[1].reg.value));
        const char op = (m == ZYDIS_MNEMONIC_ADDSS || m == ZYDIS_MNEMONIC_ADDSD) ? '+' : (m == ZYDIS_MNEMONIC_SUBSS || m == ZYDIS_MNEMONIC_SUBSD) ? '-' :
                        (m == ZYDIS_MNEMONIC_MULSS || m == ZYDIS_MNEMONIC_MULSD) ? '*' : '/';
        if (sd) fprintf(out, "      uint64_t a2, b2; memcpy(&a2, c->v[%d], 8); memcpy(&b2, B, 8); a2 = XOPD(a2, b2, %c); memcpy(c->v[%d], &a2, 8); }\n", d, op, d);
        else if (ss) fprintf(out, "      c->v[%d][0] = XOP(c->v[%d][0], B[0], %c); }\n", d, d, op);
        else { const char *bo = (m == ZYDIS_MNEMONIC_ANDPS || m == ZYDIS_MNEMONIC_ANDPD) ? "&" : (m == ZYDIS_MNEMONIC_ORPS || m == ZYDIS_MNEMONIC_ORPD) ? "|" : "^";
               fprintf(out, "      for (int i = 0; i < 4; ++i) c->v[%d][i] %s= B[i]; }\n", d, bo); }
        return 1; }
    case ZYDIS_MNEMONIC_POPFQ: fprintf(out, "    { uint64_t f = *(volatile uint64_t *)(uintptr_t)c->rsp; c->rsp += 8; cf = f & 1; pf = (f >> 2) & 1; zf = (f >> 6) & 1; sf = (f >> 7) & 1; of = (f >> 11) & 1; }\n"); return 1;
    case ZYDIS_MNEMONIC_FXSAVE: case ZYDIS_MNEMONIC_FXSAVE64: addr_expr(x, &o[0], ad, sizeof(ad));
        fprintf(out, "    { uint8_t *p = (uint8_t *)(uintptr_t)%s; memset(p, 0, 160); uint16_t cw = 0x037f, sw = (uint16_t)(g_x87.top << 11); uint32_t mx = 0x1f80, mm = 0xffff;\n"
                     "      memcpy(p, &cw, 2); memcpy(p + 2, &sw, 2); memcpy(p + 24, &mx, 4); memcpy(p + 28, &mm, 4);\n"
                     "      for (int i = 0; i < 8; ++i) DTOX80(p + 32 + 16 * i, X87ST(i)); for (int i = 0; i < 16; ++i) memcpy(p + 160 + 16 * i, c->v[i], 16); }\n", ad);
        return 1;
    case ZYDIS_MNEMONIC_FXRSTOR: case ZYDIS_MNEMONIC_FXRSTOR64: addr_expr(x, &o[0], ad, sizeof(ad));
        fprintf(out, "    { const uint8_t *p = (const uint8_t *)(uintptr_t)%s; uint16_t sw; memcpy(&sw, p + 2, 2); g_x87.top = (sw >> 11) & 7;\n"
                     "      for (int i = 0; i < 8; ++i) X87ST(i) = X80TOD(p + 32 + 16 * i); for (int i = 0; i < 16; ++i) memcpy(c->v[i], p + 160 + 16 * i, 16); }\n", ad);
        return 1;
    case ZYDIS_MNEMONIC_CMPSB: case ZYDIS_MNEMONIC_CMPSW: case ZYDIS_MNEMONIC_CMPSD: case ZYDIS_MNEMONIC_CMPSQ:
    case ZYDIS_MNEMONIC_SCASB: case ZYDIS_MNEMONIC_SCASW: case ZYDIS_MNEMONIC_SCASD: case ZYDIS_MNEMONIC_SCASQ: {
        if (in->mnemonic == ZYDIS_MNEMONIC_CMPSD && in->operand_count_visible) return 0;
        const int sc = in->mnemonic == ZYDIS_MNEMONIC_SCASB || in->mnemonic == ZYDIS_MNEMONIC_SCASW || in->mnemonic == ZYDIS_MNEMONIC_SCASD || in->mnemonic == ZYDIS_MNEMONIC_SCASQ;
        const int w = (in->mnemonic == ZYDIS_MNEMONIC_CMPSB || in->mnemonic == ZYDIS_MNEMONIC_SCASB) ? 1 :
                      (in->mnemonic == ZYDIS_MNEMONIC_CMPSW || in->mnemonic == ZYDIS_MNEMONIC_SCASW) ? 2 :
                      (in->mnemonic == ZYDIS_MNEMONIC_CMPSD || in->mnemonic == ZYDIS_MNEMONIC_SCASD) ? 4 : 8;
        const int rep = (in->attributes & ZYDIS_ATTRIB_HAS_REPE) ? 1 : (in->attributes & ZYDIS_ATTRIB_HAS_REPNE) ? 2 : 0;
        const char *msk = w == 8 ? "~0ull" : w == 4 ? "0xffffffffull" : w == 2 ? "0xffffull" : "0xffull";
        const char *sgn = w == 8 ? "0x8000000000000000ull" : w == 4 ? "0x80000000ull" : w == 2 ? "0x8000ull" : "0x80ull";
        fprintf(out, "    for (;;) {\n");
        if (rep) fprintf(out, "      if (!c->rcx) break;\n");
        if (sc) fprintf(out, "      uint64_t x = c->rax & %s, y = *(volatile uint%d_t *)(uintptr_t)c->rdi; c->rdi += %d;\n", msk, w * 8, w);
        else fprintf(out, "      uint64_t x = *(volatile uint%d_t *)(uintptr_t)c->rsi, y = *(volatile uint%d_t *)(uintptr_t)c->rdi; c->rsi += %d; c->rdi += %d;\n", w * 8, w * 8, w, w);
        fprintf(out, "      uint64_t r = (x - y) & %s; cf = x < y; of = (((x ^ y) & (x ^ r)) & %s) != 0; zf = r == 0; sf = (r & %s) != 0; pf = !__builtin_parity((unsigned)(r & 0xff));\n", msk, sgn, sgn);
        if (rep) fprintf(out, "      --c->rcx; if (%szf) break;\n    }\n", rep == 1 ? "!" : "");
        else fprintf(out, "      break;\n    }\n");
        return 1; }
    case ZYDIS_MNEMONIC_MOVD: case ZYDIS_MNEMONIC_MOVQ:
        if (in->encoding != ZYDIS_INSTRUCTION_ENCODING_LEGACY) return 0;
        {   const int w = in->mnemonic == ZYDIS_MNEMONIC_MOVD ? 4 : 8;
            const ZydisDecodedOperand *d = &o[0], *sr = &o[1];
            if (d->type == ZYDIS_OPERAND_TYPE_REGISTER && vreg(d->reg.value) >= 0) {
                if (sr->type == ZYDIS_OPERAND_TYPE_MEMORY) { addr_expr(x, sr, ad, sizeof(ad)); snprintf(a, sizeof(a), "*(volatile uint%d_t *)(uintptr_t)%s", w * 8, ad); }
                else if (vreg(sr->reg.value) >= 0) snprintf(a, sizeof(a), "({ uint64_t q; memcpy(&q, c->v[%d], 8); q; })", vreg(sr->reg.value));
                else snprintf(a, sizeof(a), "%s", cname(gpr_index(sr->reg.value)));
                fprintf(out, "    { uint64_t q = (uint64_t)(uint%d_t)(%s); memset(c->v[%d], 0, 16); memcpy(c->v[%d], &q, %d); }\n", w * 8, a, vreg(d->reg.value), vreg(d->reg.value), w);
            } else {
                fprintf(out, "    { uint64_t q = 0; memcpy(&q, c->v[%d], %d);\n", vreg(sr->reg.value), w);
                if (d->type == ZYDIS_OPERAND_TYPE_MEMORY) { addr_expr(x, d, ad, sizeof(ad)); fprintf(out, "      *(volatile uint%d_t *)(uintptr_t)%s = (uint%d_t)q; }\n", w * 8, ad, w * 8); }
                else fprintf(out, "      %s = q; }\n", cname(gpr_index(d->reg.value)));
            }
        }
        return 1;
    case ZYDIS_MNEMONIC_CVTSI2SS: case ZYDIS_MNEMONIC_CVTSI2SD: {
        const int dbl = in->mnemonic == ZYDIS_MNEMONIC_CVTSI2SD;
        if (o[1].type == ZYDIS_OPERAND_TYPE_MEMORY) { addr_expr(x, &o[1], ad, sizeof(ad)); snprintf(a, sizeof(a), "*(volatile int%u_t *)(uintptr_t)%s", o[1].size, ad); }
        else snprintf(a, sizeof(a), "(int%u_t)%s", o[1].size, cname(gpr_index(o[1].reg.value)));
        fprintf(out, "    { %s r = (%s)(%s); memcpy(c->v[%d], &r, sizeof(r)); }\n", dbl ? "double" : "float", dbl ? "double" : "float", a, vreg(o[0].reg.value));
        return 1; }
    case ZYDIS_MNEMONIC_PUSHFQ: fprintf(out, "    c->rsp -= 8; *(volatile uint64_t *)(uintptr_t)c->rsp = (uint64_t)(0x202 | cf | (pf << 2) | (zf << 6) | (sf << 7) | (of << 11));\n"); return 1;
    case ZYDIS_MNEMONIC_SQRTSD: case ZYDIS_MNEMONIC_SQRTSS: { const int d = in->mnemonic == ZYDIS_MNEMONIC_SQRTSD;
        if (o[1].type == ZYDIS_OPERAND_TYPE_MEMORY) { addr_expr(x, &o[1], ad, sizeof(ad)); snprintf(a, sizeof(a), "*(volatile %s *)(uintptr_t)%s", d ? "double" : "float", ad); }
        else snprintf(a, sizeof(a), "({ %s v; memcpy(&v, c->v[%d], sizeof(v)); v; })", d ? "double" : "float", vreg(o[1].reg.value));
        fprintf(out, "    { %s r = %s(%s); memcpy(c->v[%d], &r, sizeof(r)); }\n", d ? "double" : "float", d ? "sqrt" : "sqrtf", a, vreg(o[0].reg.value));
        return 1; }
    case ZYDIS_MNEMONIC_CLD: return 1;
    case ZYDIS_MNEMONIC_XLAT: fprintf(out, "    c->rax = (c->rax & ~0xffull) | *(volatile uint8_t *)(uintptr_t)(c->rbx + (c->rax & 0xff));\n"); return 1;
    case ZYDIS_MNEMONIC_SAHF: fprintf(out, "    { unsigned h = (unsigned)(c->rax >> 8); sf = (h >> 7) & 1; zf = (h >> 6) & 1; pf = (h >> 2) & 1; cf = h & 1; }\n"); return 1;
    case ZYDIS_MNEMONIC_CMC: fprintf(out, "    cf = !cf;\n"); return 1;
    case ZYDIS_MNEMONIC_LAHF: fprintf(out, "    c->rax = (c->rax & ~0xff00ull) | ((uint64_t)((sf << 7) | (zf << 6) | (pf << 2) | 2 | cf) << 8);\n"); return 1;
    case ZYDIS_MNEMONIC_LDMXCSR: addr_expr(x, &o[0], ad, sizeof(ad)); fprintf(out, "    rt_ldmxcsr(*(volatile uint32_t *)(uintptr_t)%s);\n", ad); return 1;
    case ZYDIS_MNEMONIC_CVTSD2SI: case ZYDIS_MNEMONIC_CVTTSD2SI: case ZYDIS_MNEMONIC_CVTSS2SI: case ZYDIS_MNEMONIC_CVTTSS2SI: {
        const int dbl = in->mnemonic == ZYDIS_MNEMONIC_CVTSD2SI || in->mnemonic == ZYDIS_MNEMONIC_CVTTSD2SI;
        const int tr = in->mnemonic == ZYDIS_MNEMONIC_CVTTSD2SI || in->mnemonic == ZYDIS_MNEMONIC_CVTTSS2SI;
        if (o[1].type == ZYDIS_OPERAND_TYPE_MEMORY) { addr_expr(x, &o[1], ad, sizeof(ad)); snprintf(a, sizeof(a), "*(volatile %s *)(uintptr_t)%s", dbl ? "double" : "float", ad); }
        else snprintf(a, sizeof(a), "({ %s v; memcpy(&v, c->v[%d], sizeof(v)); v; })", dbl ? "double" : "float", vreg(o[1].reg.value));
        const char *lim = bits == 64 ? "9223372036854775808.0" : "2147483648.0";
        fprintf(out, "    { double d = (double)(%s); d = %s; %s = (d != d || d >= %s || d < -%s) ? %s : (uint64_t)(int64_t)d%s; }\n",
                a, tr ? "d" : "rint(d)", cname(gpr_index(o[0].reg.value)), lim, lim, bits == 64 ? "0x8000000000000000ull" : "0x80000000ull",
                bits == 64 ? "" : " & 0xffffffffull");
        return 1; }
    case ZYDIS_MNEMONIC_MOVSS: sse_movs_emit:
        if (in->encoding != ZYDIS_INSTRUCTION_ENCODING_LEGACY || in->operand_count_visible != 2) return 0;
        {   const int w = in->mnemonic == ZYDIS_MNEMONIC_MOVSS ? 4 : 8;
            if (o[0].type == ZYDIS_OPERAND_TYPE_MEMORY) { addr_expr(x, &o[0], ad, sizeof(ad)); fprintf(out, "    memcpy((void *)(uintptr_t)%s, c->v[%d], %d);\n", ad, vreg(o[1].reg.value), w); }
            else if (o[1].type == ZYDIS_OPERAND_TYPE_MEMORY) { addr_expr(x, &o[1], ad, sizeof(ad));
                fprintf(out, "    memset(c->v[%d], 0, 16); memcpy(c->v[%d], (const void *)(uintptr_t)%s, %d);\n", vreg(o[0].reg.value), vreg(o[0].reg.value), ad, w); }
            else fprintf(out, "    memcpy(c->v[%d], c->v[%d], %d);\n", vreg(o[0].reg.value), vreg(o[1].reg.value), w); /* legacy SSE: the rest stays */
        }
        return 1;
    case ZYDIS_MNEMONIC_STMXCSR: addr_expr(x, &o[0], ad, sizeof(ad)); fprintf(out, "    *(volatile uint32_t *)(uintptr_t)%s = rt_stmxcsr();\n", ad); return 1;
    case ZYDIS_MNEMONIC_FNSTCW: addr_expr(x, &o[0], ad, sizeof(ad)); fprintf(out, "    *(volatile uint16_t *)(uintptr_t)%s = 0x037f;\n", ad); return 1;
    case ZYDIS_MNEMONIC_CMPXCHG16B: addr_expr(x, &o[0], ad, sizeof(ad));
        fprintf(out, "    { unsigned __int128 e = ((unsigned __int128)c->rdx << 64) | c->rax, d = ((unsigned __int128)c->rcx << 64) | c->rbx;\n"
                     "      zf = __atomic_compare_exchange_n((unsigned __int128 *)(uintptr_t)%s, &e, d, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);\n"
                     "      if (!zf) { c->rax = (uint64_t)e; c->rdx = (uint64_t)(e >> 64); } }\n", ad);
        return 1;
    case ZYDIS_MNEMONIC_MUL: case ZYDIS_MNEMONIC_DIV: case ZYDIS_MNEMONIC_IDIV:
        if (bits >= 32 || in->operand_count_visible != 1) return 0;
        /* fall through to the narrow forms below */
    case ZYDIS_MNEMONIC_IMUL:
        if (in->operand_count_visible != 1) return 0;
        read_op(x, 0, a, sizeof(a));
        if (bits == 8 || bits == 16) {
            const int sg = in->mnemonic == ZYDIS_MNEMONIC_IMUL || in->mnemonic == ZYDIS_MNEMONIC_IDIV;
            const char *T = bits == 8 ? (sg ? "int8_t" : "uint8_t") : (sg ? "int16_t" : "uint16_t");
            const char *W = bits == 8 ? (sg ? "int16_t" : "uint16_t") : (sg ? "int32_t" : "uint32_t");
            if (in->mnemonic == ZYDIS_MNEMONIC_MUL || in->mnemonic == ZYDIS_MNEMONIC_IMUL) {
                if (bits == 8) fprintf(out, "    { %s p = (%s)(%s)c->rax * (%s)(%s)(%s); c->rax = (c->rax & ~0xffffull) | (uint16_t)p; cf = of = %s; }\n",
                                       W, W, T, W, T, a, sg ? "p != (int8_t)p" : "(p >> 8) != 0");
                else fprintf(out, "    { %s p = (%s)(%s)c->rax * (%s)(%s)(%s); c->rax = (c->rax & ~0xffffull) | (uint16_t)p; c->rdx = (c->rdx & ~0xffffull) | (uint16_t)((uint32_t)p >> 16); cf = of = %s; }\n",
                             W, W, T, W, T, a, sg ? "p != (int16_t)p" : "(p >> 16) != 0");
            } else {
                if (bits == 8) fprintf(out, "    { %s n = (%s)(uint16_t)c->rax; %s d = (%s)(%s); if (!d) __builtin_trap(); %s q = n / d, r = n %% d;\n"
                                            "      c->rax = (c->rax & ~0xffffull) | (uint8_t)q | ((uint64_t)(uint8_t)r << 8); }\n", W, W, T, T, a, W);
                else fprintf(out, "    { %s n = (%s)(((uint32_t)(uint16_t)c->rdx << 16) | (uint16_t)c->rax); %s d = (%s)(%s); if (!d) __builtin_trap(); %s q = n / d, r = n %% d;\n"
                                  "      c->rax = (c->rax & ~0xffffull) | (uint16_t)q; c->rdx = (c->rdx & ~0xffffull) | (uint16_t)r; }\n", W, W, T, T, a, W);
            }
            return 1;
        }
        if (bits == 64) fprintf(out, "    { __int128 p = (__int128)(int64_t)c->rax * (__int128)(int64_t)(%s); c->rax = (uint64_t)p; c->rdx = (uint64_t)((unsigned __int128)p >> 64); cf = of = p != (__int128)(int64_t)c->rax; }\n", a);
        else fprintf(out, "    { int64_t p = (int64_t)(int32_t)c->rax * (int64_t)(int32_t)(%s); c->rax = (uint32_t)p; c->rdx = (uint32_t)((uint64_t)p >> 32); cf = of = p != (int64_t)(int32_t)p; }\n", a);
        return 1;
    case ZYDIS_MNEMONIC_SHLD: case ZYDIS_MNEMONIC_SHRD: {
        read_op(x, 0, a, sizeof(a)); read_op(x, 1, b, sizeof(b));
        char cnt[64]; if (o[2].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) snprintf(cnt, sizeof(cnt), "%llu", (unsigned long long)o[2].imm.value.u); else snprintf(cnt, sizeof(cnt), "(c->rcx & 0xff)");
        const int left = in->mnemonic == ZYDIS_MNEMONIC_SHLD;
        fprintf(out, "    { uint64_t d = %s & %s, s2 = %s & %s; unsigned n = (unsigned)(%s) & %u;\n      if (n) { uint64_t r;\n", a, mask_of(bits), b, mask_of(bits), cnt, bits == 64 ? 63 : 31);
        if (bits == 64) fprintf(out, "        r = %s; cf = %s;\n", left ? "(d << n) | (s2 >> (64 - n))" : "(d >> n) | (s2 << (64 - n))", left ? "(d >> (64 - n)) & 1" : "(d >> (n - 1)) & 1");
        else fprintf(out, "        unsigned __int128 w = %s; r = %s; cf = %s;\n", left ? "((unsigned __int128)d << 32) | s2" : "((unsigned __int128)s2 << 32) | d",
                     left ? "(uint64_t)(w << n >> 32) & 0xffffffffull" : "(uint64_t)(w >> n) & 0xffffffffull", left ? "(d >> (32 - n)) & 1" : "(d >> (n - 1)) & 1");
        fprintf(out, "        of = 0;\n");
        zps("r", bits);
        write_op(x, 0, bits, "r");
        fprintf(out, "      }\n    }\n");
        return 1;
    }
    case ZYDIS_MNEMONIC_MOVBE:
        read_op(x, 1, a, sizeof(a));
        snprintf(b, sizeof(b), "__builtin_bswap%u((uint%u_t)(%s))", bits, bits, a);
        write_op(x, 0, bits, b);
        return 1;
    case ZYDIS_MNEMONIC_RDTSC: fprintf(out, "    { uint64_t t = rt_rdtsc(); c->rax = t & 0xffffffffull; c->rdx = t >> 32; }\n"); return 1;
    case ZYDIS_MNEMONIC_INT3: case ZYDIS_MNEMONIC_UD2: case ZYDIS_MNEMONIC_HLT: case ZYDIS_MNEMONIC_INT: case ZYDIS_MNEMONIC_INT1:
        fprintf(out, "    rt_trap(c, %s0x%llxull);\n", IBP, IBV(x->addr)); return 1;
    case ZYDIS_MNEMONIC_MFENCE: case ZYDIS_MNEMONIC_LFENCE: case ZYDIS_MNEMONIC_SFENCE:
        fprintf(out, "    __atomic_thread_fence(__ATOMIC_SEQ_CST);\n"); return 1;
    case ZYDIS_MNEMONIC_PREFETCHNTA: case ZYDIS_MNEMONIC_PREFETCHT0: case ZYDIS_MNEMONIC_PREFETCHT1:
    case ZYDIS_MNEMONIC_PREFETCHT2: case ZYDIS_MNEMONIC_PREFETCHW: return 1;
    case ZYDIS_MNEMONIC_CPUID: fprintf(out, "    rt_cpuid(c);\n"); return 1;
    case ZYDIS_MNEMONIC_MOVSB: case ZYDIS_MNEMONIC_MOVSD: case ZYDIS_MNEMONIC_MOVSQ: {
        if (in->encoding == ZYDIS_INSTRUCTION_ENCODING_VEX) return 0;
        if (in->mnemonic == ZYDIS_MNEMONIC_MOVSD && in->operand_count_visible == 2) goto sse_movs_emit;
        const int w = in->mnemonic == ZYDIS_MNEMONIC_MOVSB ? 1 : in->mnemonic == ZYDIS_MNEMONIC_MOVSD ? 4 : 8;
        fprintf(out, "    for (; c->rcx; --c->rcx, c->rsi += %d, c->rdi += %d) *(volatile uint%d_t *)(uintptr_t)c->rdi = *(volatile uint%d_t *)(uintptr_t)c->rsi;\n",
                w, w, w * 8, w * 8);
        return 1;
    }
    case ZYDIS_MNEMONIC_STOSB: case ZYDIS_MNEMONIC_STOSD: case ZYDIS_MNEMONIC_STOSQ: {
        const int w = in->mnemonic == ZYDIS_MNEMONIC_STOSB ? 1 : in->mnemonic == ZYDIS_MNEMONIC_STOSD ? 4 : 8;
        fprintf(out, "    for (; c->rcx; --c->rcx, c->rdi += %d) *(volatile uint%d_t *)(uintptr_t)c->rdi = (uint%d_t)c->rax;\n", w, w * 8, w * 8);
        return 1;
    }
    case ZYDIS_MNEMONIC_XADD: {
        addr_expr(x, &o[0], ad, sizeof(ad)); read_op(x, 1, b, sizeof(b));
        fprintf(out, "    { uint64_t y = %s & %s, x = __atomic_fetch_add((uint%u_t *)(uintptr_t)%s, (uint%u_t)y, __ATOMIC_SEQ_CST), r = (x + y) & %s;\n",
                b, mask_of(bits), bits, ad, bits, mask_of(bits));
        fprintf(out, "      cf = r < x; of = ((~(x ^ y) & (x ^ r)) & %s) != 0;\n", sign_of(bits));
        zps("r", bits);
        write_op(x, 1, bits, "x");
        fprintf(out, "    }\n");
        return 1;
    }
    case ZYDIS_MNEMONIC_CMPXCHG: {
        addr_expr(x, &o[0], ad, sizeof(ad)); read_op(x, 1, b, sizeof(b));
        fprintf(out, "    { uint%u_t e = (uint%u_t)c->rax; const uint64_t x = e; int okx = __atomic_compare_exchange_n((uint%u_t *)(uintptr_t)%s, &e, (uint%u_t)(%s), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);\n",
                bits, bits, bits, ad, bits, b);
        fprintf(out, "      uint64_t y = e, r = (x - y) & %s; cf = x < y; of = (((x ^ y) & (x ^ r)) & %s) != 0;\n", mask_of(bits), sign_of(bits));
        zps("r", bits);
        fprintf(out, "      if (!okx) {\n");
        if (bits == 64) fprintf(out, "        c->rax = y;\n");
        else if (bits == 32) fprintf(out, "        c->rax = y;\n");
        else fprintf(out, "        c->rax = (c->rax & ~%s) | y;\n", mask_of(bits));
        fprintf(out, "      } }\n");
        return 1;
    }
    case ZYDIS_MNEMONIC_XCHG:
        if (o[0].type != ZYDIS_OPERAND_TYPE_MEMORY && o[1].type != ZYDIS_OPERAND_TYPE_MEMORY) return 0;
        {
            const int m = o[0].type == ZYDIS_OPERAND_TYPE_MEMORY ? 0 : 1;
            addr_expr(x, &o[m], ad, sizeof(ad)); read_op(x, 1 - m, b, sizeof(b));
            fprintf(out, "    { uint64_t old = __atomic_exchange_n((uint%u_t *)(uintptr_t)%s, (uint%u_t)(%s), __ATOMIC_SEQ_CST);\n", bits, ad, bits, b);
            write_op(x, 1 - m, bits, "old");
            fprintf(out, "    }\n");
        }
        return 1;
    default: break;
    }
    if (in->attributes & ZYDIS_ATTRIB_HAS_LOCK) {
        addr_expr(x, &o[0], ad, sizeof(ad));
        const int inc = in->mnemonic == ZYDIS_MNEMONIC_INC, dec_ = in->mnemonic == ZYDIS_MNEMONIC_DEC;
        if (inc || dec_) snprintf(b, sizeof(b), "1"); else read_op(x, 1, b, sizeof(b));
        const char *fn = in->mnemonic == ZYDIS_MNEMONIC_ADD || inc ? "add" : in->mnemonic == ZYDIS_MNEMONIC_SUB || dec_ ? "sub" :
                         in->mnemonic == ZYDIS_MNEMONIC_AND ? "and" : in->mnemonic == ZYDIS_MNEMONIC_OR ? "or" : "xor";
        const char *op = !strcmp(fn, "add") ? "+" : !strcmp(fn, "sub") ? "-" : !strcmp(fn, "and") ? "&" : !strcmp(fn, "or") ? "|" : "^";
        fprintf(out, "    { uint64_t y = (%s) & %s, x = __atomic_fetch_%s((uint%u_t *)(uintptr_t)%s, (uint%u_t)y, __ATOMIC_SEQ_CST), r = (x %s y) & %s;\n",
                b, mask_of(bits), fn, bits, ad, bits, op, mask_of(bits));
        if (!strcmp(fn, "add")) fprintf(out, "      %s of = ((~(x ^ y) & (x ^ r)) & %s) != 0;\n", inc ? "" : "cf = r < x;", sign_of(bits));
        else if (!strcmp(fn, "sub")) fprintf(out, "      %s of = (((x ^ y) & (x ^ r)) & %s) != 0;\n", dec_ ? "" : "cf = x < y;", sign_of(bits));
        else fprintf(out, "      cf = 0; of = 0;\n");
        zps("r", bits);
        fprintf(out, "    }\n");
        return 1;
    }
    if ((in->meta.category == ZYDIS_CATEGORY_CALL || in->meta.category == ZYDIS_CATEGORY_UNCOND_BR) &&
        o[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE &&
        !(in->meta.category == ZYDIS_CATEGORY_UNCOND_BR && o[0].type == ZYDIS_OPERAND_TYPE_REGISTER && switch_at(x->addr))) {
        o[0].type == ZYDIS_OPERAND_TYPE_MEMORY ? (void)0 : (void)0;
        { const ZydisDecodedOperand *t = &o[0];
          if (t->type == ZYDIS_OPERAND_TYPE_MEMORY) { addr_expr(x, t, ad, sizeof(ad)); snprintf(a, sizeof(a), "*(volatile uint64_t *)(uintptr_t)%s", ad); }
          else snprintf(a, sizeof(a), "%s", cname(gpr_index(t->reg.value))); }
        if (in->meta.category == ZYDIS_CATEGORY_CALL)
            fprintf(out, "    { uint64_t t = %s; c->rsp -= 8; *(volatile uint64_t *)(uintptr_t)c->rsp = %s0x%llxull; rt_dispatch(c, t); }\n",
                    a, IBP, IBV(x->addr + in->length));
        else {
            /* an unrecognized switch lands inside this function: goto its instruction; else a tail call */
            const uint64_t fs = xs[0].addr, fe = xs[n - 1].addr + xs[n - 1].in.length;
            /* one shared label switch per function (emitted at its end): goto it with the target */
            fprintf(out, "    { uint64_t t = %s, o = t - g_ib;\n      if (o >= 0x%llxull && o < 0x%llxull) { jt_target = o; goto Ljt; }\n      rt_dispatch(c, t); return; }\n", a,
                    (unsigned long long)fs, (unsigned long long)fe);
            g_need_jt = 1;
        }
        return 1;
    }
    return 0;
}

static int emit_function_raw(uint64_t start, const Insn *xs, int n) {
    find_poll_loops(xs, n);
    collect_locked(xs, n);
    for (int i = 0; i < n; ++i) {
        const ZydisDecodedInstruction *in = &xs[i].in;
        if ((in->meta.category == ZYDIS_CATEGORY_COND_BR || in->meta.category == ZYDIS_CATEGORY_CMOV ||
             in->meta.category == ZYDIS_CATEGORY_SETCC) && !cond_expr(in->mnemonic) &&
            !(lift_all && (in->mnemonic == ZYDIS_MNEMONIC_LOOPE || in->mnemonic == ZYDIS_MNEMONIC_LOOPNE || in->mnemonic == ZYDIS_MNEMONIC_LOOP)))
            return 0;
    }
    if (lift_all && n > 1500) { /* huge functions with a label switch: the optimizer's CFG explodes, compile them plainly */
        int ind = 0;
        for (int i = 0; i < n && !ind; ++i)
            if (xs[i].in.meta.category == ZYDIS_CATEGORY_UNCOND_BR && xs[i].ops[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE && !switch_at(xs[i].addr)) ind = 1;
        if (ind && getenv("LIFT_OPTNONE")) fprintf(out, "__attribute__((optnone, noinline)) ");
    }
    fprintf(out, "void L_%llx%s(Ctx *c) {\n", (unsigned long long)start, g_name_suffix);
    g_need_jt = 0;
    if (lift_all) fprintf(out, "    uint64_t jt_target = 0; (void)jt_target;\n");
    fprintf(out, "    int cf = 0, zf = 0, sf = 0, of = 0, pf = 0;\n"
                 "    (void)cf; (void)zf; (void)sf; (void)of; (void)pf;\n");
    char a[256], b[256], expr[768];
    for (int i = 0; i < n; ++i) {
        const Insn *x = &xs[i];
        const ZydisDecodedInstruction *in = &x->in;
        const ZydisDecodedOperand *o = x->ops;
        unsigned bits = o[0].size;
        fprintf(out, "L%llx:;\n", (unsigned long long)x->addr);
        { const int hi = hook_index(x->addr);
          if (hi >= 0 && hook_target[hi]) fprintf(out, "    if (HOOK_BRANCH(%s)) goto L%llx;\n", hook_name[hi], (unsigned long long)hook_target[hi]);
          else if (hi >= 0) fprintf(out, "    HOOK_CALL(%s);\n", hook_name[hi]); }
        if (in->encoding == ZYDIS_INSTRUCTION_ENCODING_VEX) {
            if (!emit_simd(x)) return -1;
            continue;
        }
        if (lift_all && emit_runtime_insn(x, xs, n)) continue;
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_NOP: break;
        case ZYDIS_MNEMONIC_MOV: case ZYDIS_MNEMONIC_MOVZX:
            read_op(x, 1, a, sizeof(a)); write_op(x, 0, bits, a); break;
        case ZYDIS_MNEMONIC_MOVSX: case ZYDIS_MNEMONIC_MOVSXD:
            read_op(x, 1, a, sizeof(a));
            snprintf(expr, sizeof(expr), "(uint64_t)(int64_t)(int%u_t)%s", o[1].size, a);
            write_op(x, 0, bits, expr);
            break;
        case ZYDIS_MNEMONIC_CDQE: fprintf(out, "    c->rax = (uint64_t)(int64_t)(int32_t)c->rax;\n"); break;
        case ZYDIS_MNEMONIC_CDQ: fprintf(out, "    c->rdx = ((int32_t)c->rax < 0) ? 0xffffffffull : 0;\n"); break;
        case ZYDIS_MNEMONIC_CQO: fprintf(out, "    c->rdx = ((int64_t)c->rax < 0) ? ~0ull : 0;\n"); break;
        case ZYDIS_MNEMONIC_LEA:
            addr_expr(x, &o[1], expr, sizeof(expr)); write_op(x, 0, bits, expr); break;
        case ZYDIS_MNEMONIC_PUSH:
            fprintf(out, "    { uint64_t v = %s; c->rsp -= 8; *(volatile uint64_t *)(uintptr_t)c->rsp = v; }\n", cname(gpr_index(o[0].reg.value))); break;
        case ZYDIS_MNEMONIC_POP:
            fprintf(out, "    { uint64_t v = *(volatile uint64_t *)(uintptr_t)c->rsp; c->rsp += 8; %s = v; }\n", cname(gpr_index(o[0].reg.value))); break;
        case ZYDIS_MNEMONIC_LEAVE:
            fprintf(out, "    c->rsp = c->rbp; c->rbp = *(volatile uint64_t *)(uintptr_t)c->rsp; c->rsp += 8;\n"); break;
        case ZYDIS_MNEMONIC_RET:
            fprintf(out, "    c->rsp += 8; return;\n"); break;
        case ZYDIS_MNEMONIC_ADD: case ZYDIS_MNEMONIC_SUB: case ZYDIS_MNEMONIC_CMP: {
            read_op(x, 0, a, sizeof(a)); read_op(x, 1, b, sizeof(b));
            const int sub = in->mnemonic != ZYDIS_MNEMONIC_ADD;
            fprintf(out, "    { uint64_t x = %s & %s, y = %s & %s, r = (x %c y) & %s;\n", a, mask_of(bits), b, mask_of(bits),
                    sub ? '-' : '+', mask_of(bits));
            /* OF = SF xor (x <s y) for a subtraction: written so, clang folds jl/jge/jle/jg (sf != of) to one signed
             * compare instead of the overflow formula. */
            if (sub) fprintf(out, "      cf = x < y; of = (((r) & %s) != 0) != ((int64_t)(x << %u) < (int64_t)(y << %u));\n",
                             sign_of(bits), 64 - bits, 64 - bits);
            else fprintf(out, "      cf = r < x; of = ((~(x ^ y) & (x ^ r)) & %s) != 0;\n", sign_of(bits));
            zps("r", bits);
            if (in->mnemonic != ZYDIS_MNEMONIC_CMP) write_op(x, 0, bits, "r");
            fprintf(out, "    }\n");
            break;
        }
        case ZYDIS_MNEMONIC_AND: case ZYDIS_MNEMONIC_OR: case ZYDIS_MNEMONIC_XOR: case ZYDIS_MNEMONIC_TEST: {
            read_op(x, 0, a, sizeof(a)); read_op(x, 1, b, sizeof(b));
            char opc = in->mnemonic == ZYDIS_MNEMONIC_OR ? '|' : in->mnemonic == ZYDIS_MNEMONIC_XOR ? '^' : '&';
            fprintf(out, "    { uint64_t r = (%s %c %s) & %s; cf = 0; of = 0;\n", a, opc, b, mask_of(bits));
            zps("r", bits);
            if (in->mnemonic != ZYDIS_MNEMONIC_TEST) write_op(x, 0, bits, "r");
            fprintf(out, "    }\n");
            break;
        }
        case ZYDIS_MNEMONIC_NOT:
            read_op(x, 0, a, sizeof(a)); snprintf(expr, sizeof(expr), "~%s", a); write_op(x, 0, bits, expr); break;
        case ZYDIS_MNEMONIC_NEG:
            read_op(x, 0, a, sizeof(a));
            fprintf(out, "    { uint64_t x = %s & %s, r = (0 - x) & %s; cf = x != 0; of = x == %s;\n", a, mask_of(bits),
                    mask_of(bits), sign_of(bits));
            zps("r", bits);
            write_op(x, 0, bits, "r");
            fprintf(out, "    }\n");
            break;
        case ZYDIS_MNEMONIC_INC: case ZYDIS_MNEMONIC_DEC: {
            read_op(x, 0, a, sizeof(a));
            const int dec_ = in->mnemonic == ZYDIS_MNEMONIC_DEC;
            fprintf(out, "    { uint64_t x = %s & %s, r = (x %c 1) & %s; of = %s == %s;\n", a, mask_of(bits), dec_ ? '-' : '+',
                    mask_of(bits), dec_ ? "x" : "r", sign_of(bits));
            zps("r", bits);
            write_op(x, 0, bits, "r");
            fprintf(out, "    }\n");
            break;
        }
        case ZYDIS_MNEMONIC_SHL: case ZYDIS_MNEMONIC_SHR: case ZYDIS_MNEMONIC_SAR: {
            read_op(x, 0, a, sizeof(a));
            if (in->operand_count_visible > 1) read_op(x, 1, b, sizeof(b)); else snprintf(b, sizeof(b), "1");
            fprintf(out, "    { uint64_t x = %s & %s; unsigned n = (unsigned)(%s) & %s;\n", a, mask_of(bits), b, bits == 64 ? "63" : "31");
            fprintf(out, "      if (n) { uint64_t r;\n");
            if (in->mnemonic == ZYDIS_MNEMONIC_SHL)
                fprintf(out, "        r = (n >= %u ? 0 : (x << n)) & %s; cf = n <= %u ? ((x >> (%u - n)) & 1) : 0; of = (((r & %s) != 0) != cf);\n",
                        bits, mask_of(bits), bits, bits, sign_of(bits));
            else if (in->mnemonic == ZYDIS_MNEMONIC_SHR)
                fprintf(out, "        r = n >= %u ? 0 : (x >> n); cf = n <= %u ? ((x >> (n - 1)) & 1) : 0; of = (x & %s) != 0;\n",
                        bits, bits, sign_of(bits));
            else
                fprintf(out, "        int64_t sx = (int64_t)(x << (64 - %u)) >> (64 - %u); r = (uint64_t)(sx >> (n >= %u ? %u : n)) & %s; "
                             "cf = (uint64_t)(sx >> (n >= %u ? %u : n - 1)) & 1; of = 0;\n",
                        bits, bits, bits, bits - 1, mask_of(bits), bits, bits - 1);
            zps("r", bits);
            write_op(x, 0, bits, "r");
            fprintf(out, "      }\n    }\n");
            break;
        }
        case ZYDIS_MNEMONIC_ADC: case ZYDIS_MNEMONIC_SBB: {
            read_op(x, 0, a, sizeof(a)); read_op(x, 1, b, sizeof(b));
            const int sub = in->mnemonic == ZYDIS_MNEMONIC_SBB;
            fprintf(out, "    { uint64_t x = %s & %s, y = %s & %s, ci = cf; unsigned __int128 w = (unsigned __int128)x %c y %c ci; uint64_t r = (uint64_t)w & %s;\n",
                    a, mask_of(bits), b, mask_of(bits), sub ? '-' : '+', sub ? '-' : '+', mask_of(bits));
            if (sub) fprintf(out, "      cf = (unsigned __int128)x < (unsigned __int128)y + ci; of = (((x ^ y) & (x ^ r)) & %s) != 0;\n", sign_of(bits));
            else fprintf(out, "      cf = (w >> %u) != 0; of = ((~(x ^ y) & (x ^ r)) & %s) != 0;\n", bits, sign_of(bits));
            zps("r", bits);
            write_op(x, 0, bits, "r");
            fprintf(out, "    }\n");
            break;
        }
        case ZYDIS_MNEMONIC_ROL: case ZYDIS_MNEMONIC_ROR: {
            read_op(x, 0, a, sizeof(a));
            if (in->operand_count_visible > 1) read_op(x, 1, b, sizeof(b)); else snprintf(b, sizeof(b), "1");
            const int left = in->mnemonic == ZYDIS_MNEMONIC_ROL;
            fprintf(out, "    { uint64_t x = %s & %s; unsigned n = ((unsigned)(%s) & %s) %% %u;\n", a, mask_of(bits), b, bits == 64 ? "63" : "31", bits);
            fprintf(out, "      if (((unsigned)(%s) & %s) != 0) { uint64_t r = n ? ((x %s n) | (x %s (%u - n))) & %s : x;\n", b, bits == 64 ? "63" : "31",
                    left ? "<<" : ">>", left ? ">>" : "<<", bits, mask_of(bits));
            if (left) fprintf(out, "        cf = r & 1; of = ((r & %s) != 0) != cf;\n", sign_of(bits));
            else fprintf(out, "        cf = (r & %s) != 0; of = ((r & %s) != 0) != ((r & (%s >> 1)) != 0);\n", sign_of(bits), sign_of(bits), sign_of(bits));
            write_op(x, 0, bits, "r");
            fprintf(out, "      }\n    }\n");
            break;
        }
        case ZYDIS_MNEMONIC_CWDE: fprintf(out, "    c->rax = (uint64_t)(uint32_t)(int32_t)(int16_t)c->rax;\n"); break;
        case ZYDIS_MNEMONIC_LZCNT: case ZYDIS_MNEMONIC_TZCNT: case ZYDIS_MNEMONIC_POPCNT: {
            read_op(x, 1, a, sizeof(a));
            fprintf(out, "    { uint64_t x = %s & %s, r;\n", a, mask_of(bits));
            if (in->mnemonic == ZYDIS_MNEMONIC_POPCNT) fprintf(out, "      r = __builtin_popcountll(x); cf = of = sf = pf = 0; zf = x == 0;\n");
            else if (in->mnemonic == ZYDIS_MNEMONIC_LZCNT) fprintf(out, "      r = x ? (uint64_t)(__builtin_clzll(x) - (64 - %u)) : %u; cf = x == 0; zf = r == 0;\n", bits, bits);
            else fprintf(out, "      r = x ? (uint64_t)__builtin_ctzll(x) : %u; cf = x == 0; zf = r == 0;\n", bits);
            write_op(x, 0, bits, "r");
            fprintf(out, "    }\n");
            break;
        }
        case ZYDIS_MNEMONIC_MUL: {
            read_op(x, 0, a, sizeof(a));
            if (bits == 64) fprintf(out, "    { unsigned __int128 p = (unsigned __int128)c->rax * (%s); c->rax = (uint64_t)p; c->rdx = (uint64_t)(p >> 64); cf = of = c->rdx != 0; }\n", a);
            else fprintf(out, "    { uint64_t p = (c->rax & 0xffffffffull) * ((%s) & 0xffffffffull); c->rax = p & 0xffffffffull; c->rdx = p >> 32; cf = of = c->rdx != 0; }\n", a);
            break;
        }
        case ZYDIS_MNEMONIC_DIV: case ZYDIS_MNEMONIC_IDIV: {
            read_op(x, 0, a, sizeof(a));
            const int sgn = in->mnemonic == ZYDIS_MNEMONIC_IDIV;
            if (bits == 64) {
                if (sgn) fprintf(out, "    { __int128 n = (__int128)(((unsigned __int128)c->rdx << 64) | c->rax); int64_t d = (int64_t)(%s); if (!d) __builtin_trap();\n"
                                      "      __int128 q = n / d; if (q > INT64_MAX || q < INT64_MIN) __builtin_trap(); c->rax = (uint64_t)q; c->rdx = (uint64_t)(n %% d); }\n", a);
                else fprintf(out, "    { unsigned __int128 n = ((unsigned __int128)c->rdx << 64) | c->rax; uint64_t d = (%s); if (!d) __builtin_trap();\n"
                                  "      unsigned __int128 q = n / d; if (q >> 64) __builtin_trap(); c->rax = (uint64_t)q; c->rdx = (uint64_t)(n %% d); }\n", a);
            } else {
                if (sgn) fprintf(out, "    { int64_t n = (int64_t)(((c->rdx & 0xffffffffull) << 32) | (c->rax & 0xffffffffull)); int32_t d = (int32_t)(%s); if (!d) __builtin_trap();\n"
                                      "      int64_t q = n / d; if (q > INT32_MAX || q < INT32_MIN) __builtin_trap(); c->rax = (uint32_t)q; c->rdx = (uint32_t)(n %% d); }\n", a);
                else fprintf(out, "    { uint64_t n = ((c->rdx & 0xffffffffull) << 32) | (c->rax & 0xffffffffull); uint32_t d = (uint32_t)(%s); if (!d) __builtin_trap();\n"
                                  "      uint64_t q = n / d; if (q >> 32) __builtin_trap(); c->rax = (uint32_t)q; c->rdx = (uint32_t)(n %% d); }\n", a);
            }
            break;
        }
        case ZYDIS_MNEMONIC_BT: {
            read_op(x, 0, a, sizeof(a)); read_op(x, 1, b, sizeof(b));
            fprintf(out, "    cf = ((%s) >> ((unsigned)(%s) & %u)) & 1;\n", a, b, bits - 1);
            break;
        }
        case ZYDIS_MNEMONIC_XCHG: {
            read_op(x, 0, a, sizeof(a)); read_op(x, 1, b, sizeof(b));
            fprintf(out, "    { uint64_t t0 = %s, t1 = %s;\n", a, b);
            write_op(x, 0, bits, "t1"); write_op(x, 1, bits, "t0");
            fprintf(out, "    }\n");
            break;
        }
        case ZYDIS_MNEMONIC_IMUL: {
            if (in->operand_count_visible == 3) { read_op(x, 1, a, sizeof(a)); read_op(x, 2, b, sizeof(b)); }
            else { read_op(x, 0, a, sizeof(a)); read_op(x, 1, b, sizeof(b)); }
            fprintf(out, "    { __int128 p = (__int128)(int%u_t)(%s) * (__int128)(int%u_t)(%s); uint64_t r = (uint64_t)p & %s;\n",
                    bits, a, bits, b, mask_of(bits));
            fprintf(out, "      cf = of = (p != (__int128)(int%u_t)r);\n", bits);
            zps("r", bits);
            write_op(x, 0, bits, "r");
            fprintf(out, "    }\n");
            break;
        }
        default:
            if (in->meta.category == ZYDIS_CATEGORY_COND_BR && (in->mnemonic == ZYDIS_MNEMONIC_LOOPE || in->mnemonic == ZYDIS_MNEMONIC_LOOPNE || in->mnemonic == ZYDIS_MNEMONIC_LOOP)) {
                const uint64_t t = x->addr + in->length + (uint64_t)o[0].imm.value.s;
                fprintf(out, "    if (--c->rcx != 0%s) goto L%llx;\n", in->mnemonic == ZYDIS_MNEMONIC_LOOPE ? " && zf" : in->mnemonic == ZYDIS_MNEMONIC_LOOPNE ? " && !zf" : "",
                        (unsigned long long)t);
            } else if (in->meta.category == ZYDIS_CATEGORY_COND_BR) {
                const uint64_t t = x->addr + in->length + (uint64_t)o[0].imm.value.s;
                int inside = 0;
                for (int j = 0; j < n; ++j) if (xs[j].addr == t) { inside = 1; break; }
                if (inside || !lift_all) fprintf(out, "    if (%s) goto L%llx;\n", cond_expr(in->mnemonic), (unsigned long long)t);
                else fprintf(out, "    if (%s) { rt_dispatch(c, g_ib + 0x%llxull); return; }\n", cond_expr(in->mnemonic), (unsigned long long)t);
            } else if (in->meta.category == ZYDIS_CATEGORY_UNCOND_BR && o[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                const Switch *w = switch_at(x->addr);
                /* movsxd rJ, dword [rB + rI*4]; add rJ, rB; jmp rJ with rB = the table: a dense switch on rI (a jump
                 * table) instead of one on the sparse target addresses (a compare tree). Only when nothing jumps
                 * to the add or the jmp; rB is checked at run time; any other case falls through to the
                 * address switch. LIFT_INDEX_SWITCH=0: off. */
                {
                    static int on = -1; if (on < 0) { const char *e = getenv("LIFT_INDEX_SWITCH"); on = !e || *e != '0'; }
                    const long k = x - xs;
                    const int J = gpr_index(o[0].reg.value);
                    if (on && lift_all && k >= 2 && J >= 0 && o[0].size == 64) {
                        const Insn *ad = &xs[k - 1], *mv = &xs[k - 2];
                        const ZydisDecodedOperand *ao = ad->ops, *mo = mv->ops;
                        int ok = ad->in.mnemonic == ZYDIS_MNEMONIC_ADD && ao[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                                 ao[1].type == ZYDIS_OPERAND_TYPE_REGISTER && ao[0].size == 64 && ao[1].size == 64 &&
                                 gpr_index(ao[0].reg.value) == J &&
                                 mv->in.mnemonic == ZYDIS_MNEMONIC_MOVSXD && mo[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                                 gpr_index(mo[0].reg.value) == J && mo[1].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                                 mo[1].mem.scale == 4 && mo[1].mem.disp.value == 0 && mo[1].size == 32 &&
                                 mo[1].mem.segment != ZYDIS_REGISTER_FS && mo[1].mem.segment != ZYDIS_REGISTER_GS;
                        const int B = ok ? gpr_index(ao[1].reg.value) : -1, I = ok ? gpr_index(mo[1].mem.index) : -1;
                        ok = ok && B >= 0 && I >= 0 && gpr_index(mo[1].mem.base) == B && B != J && I != J && I != B;
                        for (int j = 0; ok && j < n; ++j) {   /* nothing may jump between the load and the jmp */
                            const ZydisDecodedInstruction *bi = &xs[j].in;
                            if ((bi->meta.category == ZYDIS_CATEGORY_COND_BR || bi->meta.category == ZYDIS_CATEGORY_UNCOND_BR) &&
                                xs[j].ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                                const uint64_t bt = xs[j].addr + bi->length + (uint64_t)xs[j].ops[0].imm.value.s;
                                if (bt == ad->addr || bt == x->addr) ok = 0;
                            }
                        }
                        if (ok) {
                            fprintf(out, "    if (%s == g_ib + 0x%llxull && %s < %dull) switch (%s) {\n", cname(B),
                                    (unsigned long long)w->table, cname(I), w->entries, cname(I));
                            for (int e = 0; e < w->entries; ++e) {
                                const uint64_t t = switch_target(w, e);
                                int inf = 0;
                                for (int j = 0; j < n; ++j) if (xs[j].addr == t) { inf = 1; break; }
                                if (inf) fprintf(out, "    case %d: goto L%llx;\n", e, (unsigned long long)t);
                            }
                            fprintf(out, "    default: break;\n    }\n");
                        }
                    }
                }
                fprintf(out, "    switch (%s - %s0x%llxull) {\n", cname(gpr_index(o[0].reg.value)), IBP, IBV(0));
                for (int e = 0; e < w->entries; ++e) {
                    const uint64_t t = switch_target(w, e);
                    int dup = 0;
                    for (int f = 0; f < e; ++f) if (switch_target(w, f) == t) { dup = 1; break; }
                    int inf = 0;
                    for (int j = 0; j < n; ++j) if (xs[j].addr == t) { inf = 1; break; }
                    if (!dup && inf) fprintf(out, "    case 0x%llxull: goto L%llx;\n", (unsigned long long)t, (unsigned long long)t);
                    else if (!dup && lift_all) fprintf(out, "    case 0x%llxull: rt_dispatch(c, g_ib + 0x%llxull); return;\n", (unsigned long long)t, (unsigned long long)t);
                }
                fprintf(out, "    default: __builtin_trap();\n    }\n");
            } else if (in->meta.category == ZYDIS_CATEGORY_UNCOND_BR) {
                uint64_t t = x->addr + in->length + (uint64_t)o[0].imm.value.s;
                int inside = 0;
                for (int j = 0; j < n; ++j) if (xs[j].addr == t) { inside = 1; break; }
                if (inside) fprintf(out, "    goto L%llx;\n", (unsigned long long)t);
                else if (lift_all && !is_lifted(t)) fprintf(out, "    rt_dispatch(c, %s0x%llxull); return;\n", IBP, IBV(t));
                else if (lift_all) fprintf(out, "    RT_CALL(%ld, L_%llx, g_ib + 0x%llxull); return;\n", lifted_index(t), (unsigned long long)t, (unsigned long long)t);
                else fprintf(out, "    L_%llx(c); return;\n", (unsigned long long)t); /* tail call */
            } else if (in->meta.category == ZYDIS_CATEGORY_CALL) {
                uint64_t t = x->addr + in->length + (uint64_t)o[0].imm.value.s;
                if (lift_all && !is_lifted(t))
                    fprintf(out, "    c->rsp -= 8; *(volatile uint64_t *)(uintptr_t)c->rsp = %s0x%llxull; rt_dispatch(c, %s0x%llxull);\n",
                            IBP, IBV(x->addr + in->length), IBP, IBV(t));
                else if (lift_all)
                    fprintf(out, "    c->rsp -= 8; *(volatile uint64_t *)(uintptr_t)c->rsp = g_ib + 0x%llxull; RT_CALL(%ld, L_%llx, g_ib + 0x%llxull);\n",
                            (unsigned long long)(x->addr + in->length), lifted_index(t), (unsigned long long)t, (unsigned long long)t);
                else
                fprintf(out, "    c->rsp -= 8; *(volatile uint64_t *)(uintptr_t)c->rsp = %s0x%llxull; L_%llx(c);\n",
                        IBP, IBV(x->addr + in->length), (unsigned long long)t);
            } else if (in->meta.category == ZYDIS_CATEGORY_CMOV) {
                read_op(x, 1, a, sizeof(a)); /* the source is read (and may fault) either way */
                fprintf(out, "    { uint64_t v = %s;\n", a);
                fprintf(out, "    if (%s) {\n", cond_expr(in->mnemonic));
                write_op(x, 0, bits, "v");
                fprintf(out, "    } else {\n");
                if (bits == 32) write_op(x, 0, 32, cname(gpr_index(o[0].reg.value)));
                fprintf(out, "    } }\n");
            } else if (in->meta.category == ZYDIS_CATEGORY_SETCC) {
                snprintf(expr, sizeof(expr), "(uint64_t)(%s)", cond_expr(in->mnemonic));
                write_op(x, 0, 8, expr);
            } else {
                return -1;
            }
        }
    }
    if (lift_all) { /* falls off the end: continue at the next address (a noreturn call's tail, or code the FDE split) */
        const Insn *z = &xs[n - 1];
        if (z->in.mnemonic != ZYDIS_MNEMONIC_RET && z->in.meta.category != ZYDIS_CATEGORY_UNCOND_BR)
            fprintf(out, "    rt_dispatch(c, g_ib + 0x%llxull); return;\n", (unsigned long long)(z->addr + z->in.length));
    }
    fprintf(out, "    return;\n");
    if (g_need_jt) {
        /* cases: block leaders only (direct branch targets, switch-table targets, instructions after a
         * jmp/ret/int3/ud2): an unrecognized switch lands on one; anything else traps visibly. */
        fprintf(out, "Ljt:\n    switch (jt_target) {\n");
        for (int q = 0; q < n; ++q) {
            int leader = q == 0 || n <= 1500; /* only the huge functions get the leaders-only switch */
            if (!leader) { const ZydisDecodedInstruction *pi = &xs[q - 1].in;
                leader = pi->meta.category == ZYDIS_CATEGORY_UNCOND_BR || pi->meta.category == ZYDIS_CATEGORY_RET ||
                         pi->mnemonic == ZYDIS_MNEMONIC_INT3 || pi->mnemonic == ZYDIS_MNEMONIC_UD2 || pi->meta.category == ZYDIS_CATEGORY_CALL; }
            for (int k = 0; k < n && !leader; ++k) {
                const ZydisDecodedInstruction *bi = &xs[k].in;
                if ((bi->meta.category == ZYDIS_CATEGORY_COND_BR || bi->meta.category == ZYDIS_CATEGORY_UNCOND_BR) && xs[k].ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
                    xs[k].addr + bi->length + (uint64_t)xs[k].ops[0].imm.value.s == xs[q].addr) leader = 1;
            }
            if (!leader) continue;
            fprintf(out, "    case 0x%llxull: goto L%llx;\n", (unsigned long long)xs[q].addr, (unsigned long long)xs[q].addr);
        }
        fprintf(out, "    default: rt_trap(c, g_ib + jt_target); return;\n    }\n");
    }
    fprintf(out, "}\n\n");
    return 1;
}


/* Registers in locals (LIFT_REGLOCALS, default on): the guest GPRs live in C locals R_<reg> inside a
 * lifted function and are written back to the context (SYNC_OUT) only around calls, dispatches and
 * returns, re-read after (SYNC_IN). The raw emitter's text is rewritten: c-><gpr> -> R_<gpr>,
 * L_x(c) / rt_dispatch / rt_trap / rt_cpuid / return wrapped. */
static const char *const gpr_names[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
static int reglocals_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("LIFT_REGLOCALS"); v = !e || *e != '0'; } return v; }
static void sb_put(char **o, size_t *on, size_t *cap, const char *s, size_t n) {
    if (*on + n + 1 > *cap) { *cap = (*on + n + 1) * 2; *o = realloc(*o, *cap); }
    memcpy(*o + *on, s, n); *on += n; (*o)[*on] = 0;
}
static int emit_function(uint64_t start, const Insn *xs, int n) {
    if (!reglocals_on()) return emit_function_raw(start, xs, n);
    FILE *real = out; char *buf = NULL; size_t len = 0;
    out = open_memstream(&buf, &len);
    const int r = emit_function_raw(start, xs, n);
    fclose(out); out = real;
    if (r <= 0) { free(buf); return r; }
    {   /* the push/pop/call slots: plain (see stack_mem) */
        static int off = -1; if (off < 0) { const char *e = getenv("LIFT_STACK_VOLATILE"); off = e && *e == '1'; }
        if (!off) { const char *pat = "*(volatile uint64_t *)(uintptr_t)c->rsp"; const size_t pl = strlen(pat);
            for (char *q = strstr(buf, pat); q; q = strstr(q, pat)) { memcpy(q, "*(u64u    *               )", 0); /* placeholder, replaced below */
                /* same length replacement: "*(u64u *)(uintptr_t)c->rsp" + padding spaces keeps the buffer size */
                const char *rep = "*(u64u *)(uintptr_t)c->rsp"; size_t rl = strlen(rep);
                memcpy(q, rep, rl); memset(q + rl, ' ', pl - rl); q += pl; } }
    }
    const int vec_local = strstr(buf, "c->v[i]") == NULL; /* fxsave/fxrstor index vectors by a variable */
    /* A function without any 256-bit operand never reads the upper halves of the ymm registers: they are synced
     * as 16 bytes (the context keeps what the caller had there), and the VEX.128 zeroing of them is dead code.
     * LIFT_VSYNC32=1: always 32 bytes. */
    int vw = 16;
    { static int all32 = -1; if (all32 < 0) { const char *e = getenv("LIFT_VSYNC32"); all32 = e && *e == '1'; }
      if (all32 || !vec_local) vw = 32;
      for (int k = 0; k < n && vw == 16; ++k)
          for (int j = 0; j < xs[k].in.operand_count; ++j) {
              const ZydisDecodedOperand *op = &xs[k].ops[j];
              if ((op->type == ZYDIS_OPERAND_TYPE_REGISTER && op->reg.value >= ZYDIS_REGISTER_YMM0 && op->reg.value <= ZYDIS_REGISTER_YMM31) ||
                  (op->type == ZYDIS_OPERAND_TYPE_MEMORY && op->size >= 256) || op->size >= 256) { vw = 32; break; }
          }
    }
    char *o = NULL; size_t on = 0, cap = 0;
    const char *p = buf;
    const char *body = strstr(buf, "{\n") + 2;
    char head[256]; snprintf(head, sizeof(head), "%.*s", (int)(body - buf), buf);
    p = body;
    int used_g[16] = {0}, used_v[16] = {0};
    while (*p) {
        if (!strncmp(p, "c->", 3)) {
            int hit = -1; size_t hl = 0;
            for (int i = 0; i < 16; ++i) {
                size_t l = strlen(gpr_names[i]);
                if (!strncmp(p + 3, gpr_names[i], l) && !isalnum((unsigned char)p[3 + l]) && p[3 + l] != '_' && l > hl) { hit = i; hl = l; }
            }
            if (hit >= 0) { char t[16]; int k = snprintf(t, sizeof(t), "R_%s", gpr_names[hit]); sb_put(&o, &on, &cap, t, (size_t)k); p += 3 + hl; used_g[hit] = 1; continue; }
            if (vec_local && p[3] == 'v' && p[4] == '[' && isdigit((unsigned char)p[5])) {
                int vi = atoi(p + 5); const char *q = p + 5; while (isdigit((unsigned char)*q)) ++q;
                if (*q == ']' && vi >= 0 && vi < 16) { char t[16]; int k = snprintf(t, sizeof(t), "V_%d", vi); sb_put(&o, &on, &cap, t, (size_t)k); p = q + 1; used_v[vi] = 1; continue; }
            }
        }
        if (!strncmp(p, "rt_dispatch(c, ", 15)) { sb_put(&o, &on, &cap, "RT_DISPATCH(", 12); p += 15; continue; }
        if (!strncmp(p, "rt_trap(c, ", 11)) { sb_put(&o, &on, &cap, "RT_TRAP(", 8); p += 11; continue; }
        if (!strncmp(p, "rt_cpuid(c)", 11)) { sb_put(&o, &on, &cap, "RT_CPUID()", 10); p += 11; continue; }
        if (!strncmp(p, "return;", 7)) { sb_put(&o, &on, &cap, "{ SYNC_OUT; return; }", 21); p += 7; continue; }
        if (p[0] == 'L' && p[1] == '_' && (p == buf || !isalnum((unsigned char)p[-1]))) { /* L_<hex>(c) */
            const char *q = p + 2; while (isxdigit((unsigned char)*q)) ++q;
            if (q > p + 2 && !strncmp(q, "(c)", 3)) {
                sb_put(&o, &on, &cap, "(SYNC_OUT, ", 11); sb_put(&o, &on, &cap, p, (size_t)(q - p)); sb_put(&o, &on, &cap, "(c), SYNC_IN_CALL)", 18);
                p = q + 3; continue;
            }
        }
        sb_put(&o, &on, &cap, p, 1); ++p;
    }
    /* per-function sync of the registers this function uses */
    fprintf(out, "#define SYNC_OUT ((void)0");
    for (int i = 0; i < 16; ++i) if (used_g[i]) fprintf(out, ", c->%s = R_%s", gpr_names[i], gpr_names[i]);
    /* SysV: every xmm/ymm is caller-saved and xmm0-7 carry arguments: a callee reads no other vector register
     * before writing it, and the caller reads none after the call but xmm0/xmm1 (results). LIFT_VSYNC_ALL=1: all. */
    static int vall = -1; if (vall < 0) { const char *e = getenv("LIFT_VSYNC_ALL"); vall = e && *e == '1'; }
    for (int i = 0; i < 16; ++i) if (used_v[i] && (vall || i < 8)) fprintf(out, ", memcpy(c->v[%d], V_%d, %d)", i, i, vw);
    fprintf(out, ")\n#define SYNC_OUT_FULL ((void)0"); /* hooks, cpuid, traps: SYNC_IN follows mid-function */
    for (int i = 0; i < 16; ++i) if (used_g[i]) fprintf(out, ", c->%s = R_%s", gpr_names[i], gpr_names[i]);
    for (int i = 0; i < 16; ++i) if (used_v[i]) fprintf(out, ", memcpy(c->v[%d], V_%d, %d)", i, i, vw);
    fprintf(out, ")\n#define SYNC_IN ((void)0");
    for (int i = 0; i < 16; ++i) if (used_g[i]) fprintf(out, ", R_%s = c->%s", gpr_names[i], gpr_names[i]);
    for (int i = 0; i < 16; ++i) if (used_v[i]) fprintf(out, ", memcpy(V_%d, c->v[%d], %d)", i, i, vw);
    fprintf(out, ")\n#define SYNC_IN_CALL ((void)0");
    { static const int caller_saved[16] = {1,1,1,0,1,0,1,1,1,1,1,1,0,0,0,0}; /* rax rcx rdx rbx rsp rbp rsi rdi r8-r15: SysV */
      for (int i = 0; i < 16; ++i) if (used_g[i] && caller_saved[i]) fprintf(out, ", R_%s = c->%s", gpr_names[i], gpr_names[i]); }
    for (int i = 0; i < 16; ++i) if (used_v[i] && (vall || i < 2)) fprintf(out, ", memcpy(V_%d, c->v[%d], %d)", i, i, vw);
    fprintf(out, ")\n%s", head);
    for (int i = 0; i < 16; ++i) if (used_g[i]) fprintf(out, "    uint64_t R_%s = c->%s;\n", gpr_names[i], gpr_names[i]);
    for (int i = 0; i < 16; ++i) if (used_v[i]) fprintf(out, "    uint32_t V_%d[8]; memcpy(V_%d, c->v[%d], %d);\n", i, i, i, vw);
    fputs(o ? o : "", out);
    fprintf(out, "#undef SYNC_OUT\n#undef SYNC_OUT_FULL\n#undef SYNC_IN\n#undef SYNC_IN_CALL\n");
    free(buf); free(o);
    return r;
}

/* ---- reference runs ---- */
static sigjmp_buf jump;
static void on_fault(int sig) { siglongjmp(jump, sig); }
static uint64_t rng = 0x243f6a8885a308d3ull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
static uint64_t arg(void) {
    switch (rnd() % 6) {
    case 0: return rnd() % 16;
    case 1: return (uint64_t)(int64_t)(int32_t)rnd();
    default: return DATA_BASE + 4096 + ((rnd() % (DATA_SIZE - 8192)) & ~7ull); /* a pointer into the buffer */
    }
}
static uint32_t flt(void) {
    static const uint32_t sp[] = {0, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0x00000001u};
    if (rnd() % 10 == 0) return sp[rnd() % 8];
    float f = (float)((int64_t)(rnd() % 20001) - 10000) / 64.0f;
    uint32_t u; memcpy(&u, &f, 4); return u;
}
static uint64_t hash(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i += 8) { uint64_t v; memcpy(&v, p + i, 8); h = (h ^ v) * 1099511628211ull; }
    return h;
}
/* Calls fn with six register and four stack arguments, xmm0-7 from a[12..27], every other
 * register zero (as the lifted code starts), and stores xmm0 after the call to xout. */
uint64_t bb_call6(uint64_t fn, const uint64_t *a, uint64_t *xout);
#if defined(__x86_64__)
__asm__(".text\n.p2align 4\n_bb_call6:\n"
        "    pushq %rbx\n    pushq %rbp\n    pushq %r12\n    pushq %r13\n    pushq %r14\n    pushq %r15\n"
        "    subq $56, %rsp\n"
        "    movq %rdx, 32(%rsp)\n"
        "    movq %rdi, %r11\n    movq %rsi, %rax\n"
        "    movq 48(%rax), %rdi\n    movq %rdi, 0(%rsp)\n    movq 56(%rax), %rdi\n    movq %rdi, 8(%rsp)\n"
        "    movq 64(%rax), %rdi\n    movq %rdi, 16(%rsp)\n    movq 72(%rax), %rdi\n    movq %rdi, 24(%rsp)\n"
        "    vmovdqu 96(%rax), %xmm0\n    vmovdqu 112(%rax), %xmm1\n    vmovdqu 128(%rax), %xmm2\n    vmovdqu 144(%rax), %xmm3\n"
        "    vmovdqu 160(%rax), %xmm4\n    vmovdqu 176(%rax), %xmm5\n    vmovdqu 192(%rax), %xmm6\n    vmovdqu 208(%rax), %xmm7\n"
        "    vpxor %xmm8, %xmm8, %xmm8\n    vpxor %xmm9, %xmm9, %xmm9\n    vpxor %xmm10, %xmm10, %xmm10\n    vpxor %xmm11, %xmm11, %xmm11\n"
        "    vpxor %xmm12, %xmm12, %xmm12\n    vpxor %xmm13, %xmm13, %xmm13\n    vpxor %xmm14, %xmm14, %xmm14\n    vpxor %xmm15, %xmm15, %xmm15\n"
        "    movq 0(%rax), %rdi\n    movq 8(%rax), %rsi\n    movq 16(%rax), %rdx\n"
        "    movq 24(%rax), %rcx\n    movq 32(%rax), %r8\n    movq 40(%rax), %r9\n"
        "    xorl %eax, %eax\n    xorl %ebx, %ebx\n    xorl %ebp, %ebp\n    xorl %r10d, %r10d\n"
        "    xorl %r12d, %r12d\n    xorl %r13d, %r13d\n    xorl %r14d, %r14d\n    xorl %r15d, %r15d\n"
        "    callq *%r11\n"
        "    movq 32(%rsp), %rdx\n    vmovdqu %xmm0, (%rdx)\n    vzeroupper\n"
        "    addq $56, %rsp\n"
        "    popq %r15\n    popq %r14\n    popq %r13\n    popq %r12\n    popq %rbp\n    popq %rbx\n"
        "    retq\n");
#else
/* arm64 lifter build (native release): the x86 call trampoline only serves the in-process validation */
uint64_t bb_call6(uint64_t fn, const uint64_t *a, uint64_t *xout) { (void)fn; (void)a; (void)xout; fprintf(stderr, "bb_call6: x86 only\n"); abort(); }
#endif

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: %s image.bin funcs.txt outdir [max]\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END); size = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    img = malloc(size);
    if (fread(img, 1, size, f) != size) return 1;
    fclose(f);
    /* the image in place (code runs there) and the data buffer, at fixed addresses */
    uint8_t *mapped = mmap((void *)IMAGE_BASE, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    uint8_t *data = mmap((void *)DATA_BASE, DATA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (mapped != (uint8_t *)IMAGE_BASE || data != (uint8_t *)DATA_BASE) { fprintf(stderr, "fixed mappings failed\n"); return 1; }
    memcpy(mapped, img, size);
    /* code executable; everything else read-only: a function that writes the game's globals
     * faults and is left out (the arm64 side could not be kept in step with it) */
    mprotect(mapped, CODE_END, PROT_READ | PROT_EXEC);
    mprotect(mapped + CODE_END, ((size - CODE_END) + 4095) & ~4095ull, PROT_READ);
    uint8_t *pristine = malloc(DATA_SIZE);
    for (size_t i = 0; i < DATA_SIZE; i += 8) {
        uint64_t v = (rnd() % 3) ? (rnd() & 0xffff) : rnd();
        memcpy(pristine + i, &v, 8);
    }
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    {
        const char *sp = getenv("LIFT_SWITCHES");
        FILE *sw = sp ? fopen(sp, "r") : NULL;
        unsigned long long j, t, lo_, hi_; int e;
        switches = malloc(100000 * sizeof(Switch));
        while (sw && fscanf(sw, "%llx %llx %d %llx %llx", &j, &t, &e, &lo_, &hi_) == 5 && nswitches < 100000)
            switches[nswitches++] = (Switch){j, t, e};
        if (sw) fclose(sw);
        qsort(switches, nswitches, sizeof(Switch), cmp_switch);
        fprintf(stderr, "%zu switch tables\n", nswitches);
    }
    char path[1024];
    snprintf(path, sizeof(path), "%s/lifted5.c", argv[3]);
    FILE *file_out = fopen(path, "w");
    fprintf(file_out, "/* Generated by tools/bbrecomp/proto/lift5.c from the game image: never commit. */\n"
                      "#include <stdint.h>\n\n");
    snprintf(path, sizeof(path), "%s/reference5.bin", argv[3]);
    FILE *ref = fopen(path, "wb");
    fwrite(pristine, 1, DATA_SIZE, ref);
    {
        static uint8_t alt[1 << 20];
        stack_t ss = {.ss_sp = alt, .ss_size = sizeof(alt), .ss_flags = 0};
        sigaltstack(&ss, NULL);
        struct sigaction sa; memset(&sa, 0, sizeof(sa)); sa.sa_handler = on_fault; sa.sa_flags = SA_ONSTACK | SA_NODEFER;
        sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGFPE, &sa, NULL);
        sigaction(SIGTRAP, &sa, NULL);
    }
    signal(SIGALRM, on_fault); /* a case running over 50 ms (a loop on a random count) is left out */

    /* Pass 1: every function that fits the subset, with its call / tail-jump targets. */
    typedef struct { uint64_t start, len; uint32_t first_target, ntargets; int alive; } Fun;
    Fun *fun = calloc(200000, sizeof(Fun));
    uint64_t *targets = malloc(4000000 * sizeof(uint64_t));
    size_t nfun = 0, ntargets = 0;
    FILE *fl = fopen(argv[2], "r");
    unsigned long long s, l;
    static Insn xs[MAX_INSNS];
    while (fscanf(fl, "%llx %llx", &s, &l) == 2) {
        if (l > 8192 || s >= CODE_END) continue;
        { const char *sk = getenv("LIFT5_SKIP"); char k[24]; snprintf(k, sizeof(k), "%llx", s); if (sk && strstr(sk, k)) continue; } /* Rosetta crashes running some originals */
        int n = 0, ok = 1, has_end = 0;
        size_t t0 = ntargets;
        for (uint64_t a = s; a < s + l;) {
            if (n == MAX_INSNS) { ok = 0; break; }
            Insn *x = &xs[n];
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, img + a, s + l - a, &x->in, x->ops))) break;
            x->addr = a;
            if (x->in.mnemonic == ZYDIS_MNEMONIC_INT3 && has_end) break;
            if (!supported(x)) { ok = 0; break; }
            if (x->in.mnemonic == ZYDIS_MNEMONIC_RET || x->in.meta.category == ZYDIS_CATEGORY_UNCOND_BR) has_end = 1;
            a += x->in.length;
            ++n;
        }
        if (!ok || !has_end || n < 2) { ntargets = t0; continue; }
        for (int i = 0; i < n && ok; ++i) {
            const Insn *x = &xs[i];
            const int cat = x->in.meta.category;
            if (cat != ZYDIS_CATEGORY_COND_BR && cat != ZYDIS_CATEGORY_UNCOND_BR && cat != ZYDIS_CATEGORY_CALL) continue;
            if (cat == ZYDIS_CATEGORY_UNCOND_BR && x->ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                const Switch *w = switch_at(x->addr);
                for (int e = 0; ok && e < w->entries; ++e) {
                    const uint64_t t = switch_target(w, e);
                    int in_fn = 0;
                    for (int j = 0; j < n; ++j) if (xs[j].addr == t) { in_fn = 1; break; }
                    ok = in_fn;
                }
                continue;
            }
            uint64_t t = x->addr + x->in.length + (uint64_t)x->ops[0].imm.value.s;
            int inside = 0;
            for (int j = 0; j < n; ++j) if (xs[j].addr == t) { inside = 1; break; }
            if (cat == ZYDIS_CATEGORY_COND_BR) { ok = inside; continue; }
            if (cat == ZYDIS_CATEGORY_UNCOND_BR && inside) continue;
            targets[ntargets++] = t; /* call or tail jump: must be a lifted function's start */
        }
        if (!ok) { ntargets = t0; continue; }
        fun[nfun++] = (Fun){s, l, (uint32_t)t0, (uint32_t)(ntargets - t0), 1};
    }
    fclose(fl);
    /* Pass 2: drop functions whose targets are not (still) accepted, until nothing changes. */
    int changed = 1, rounds = 0;
    while (changed) {
        changed = 0;
        ++rounds;
        for (size_t i = 0; i < nfun; ++i) {
            if (!fun[i].alive) continue;
            for (uint32_t k = 0; k < fun[i].ntargets; ++k) {
                uint64_t t = targets[fun[i].first_target + k];
                size_t lo = 0, hi = nfun; /* fun[] is sorted by start (funcs.txt is) */
                while (lo < hi) { size_t mid = (lo + hi) / 2; if (fun[mid].start < t) lo = mid + 1; else hi = mid; }
                if (lo == nfun || fun[lo].start != t || !fun[lo].alive) { fun[i].alive = 0; changed = 1; break; }
            }
        }
    }
    size_t alive = 0, callers = 0;
    for (size_t i = 0; i < nfun; ++i) if (fun[i].alive) { ++alive; callers += fun[i].ntargets > 0; }
    fprintf(stderr, "%zu functions fit the subset, %zu after removing those that call others (%d rounds), %zu of them call\n",
            nfun, alive, rounds, callers);
    /* Pass 3: emit every accepted function (callers need their callees), test each. */
    fputs(simd_prelude, file_out);
    fprintf(file_out, "typedef struct { uint64_t rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15; uint32_t v[16][8]; } Ctx;\n");
    for (size_t i = 0; i < nfun; ++i)
        if (fun[i].alive) fprintf(file_out, "void L_%llx(Ctx *c);\n", (unsigned long long)fun[i].start);
    fprintf(file_out, "\n");
    size_t emitted = 0, tested = 0, faulted = 0, tested_callers = 0;
    uint64_t *addrs = malloc(200000 * sizeof(uint64_t));
    for (size_t i = 0; i < nfun; ++i) {
        if (!fun[i].alive) continue;
        s = fun[i].start;
        l = fun[i].len;
        int n = 0, has_end = 0;
        for (uint64_t a = s; a < s + l && n < MAX_INSNS;) {
            Insn *x = &xs[n];
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, img + a, s + l - a, &x->in, x->ops))) break;
            x->addr = a;
            if (x->in.mnemonic == ZYDIS_MNEMONIC_INT3 && has_end) break;
            if (x->in.mnemonic == ZYDIS_MNEMONIC_RET || x->in.meta.category == ZYDIS_CATEGORY_UNCOND_BR) has_end = 1;
            a += x->in.length;
            ++n;
        }
        out = file_out;
        if (emit_function(s, xs, n) <= 0) { fprintf(stderr, "emit failed for %llx\n", s); return 1; }
        addrs[emitted++] = s;
        const uint64_t fn = IMAGE_BASE + s;
        uint64_t results[CASES][30]; /* args 0-9, rax, hash, xmm0-7 in (12-27), xmm0 out (28-29) */
        int bad = 0;
        for (int k = 0; k < CASES && !bad; ++k) {
            for (int j = 0; j < 10; ++j) results[k][j] = arg();
            for (int j = 12; j < 28; ++j) results[k][j] = (uint64_t)flt() | ((uint64_t)flt() << 32);
            memcpy(data, pristine, DATA_SIZE);
            struct itimerval limit = {{0, 0}, {0, 50000}}, off = {{0, 0}, {0, 0}};
            if (sigsetjmp(jump, 1)) { setitimer(ITIMER_REAL, &off, NULL); bad = 1; break; }
            setitimer(ITIMER_REAL, &limit, NULL);
            results[k][10] = bb_call6(fn, results[k], &results[k][28]);
            setitimer(ITIMER_REAL, &off, NULL);
            results[k][11] = hash(data, DATA_SIZE);
        }
        if (bad) { ++faulted; continue; }
        uint64_t addr = s;
        fwrite(&addr, 8, 1, ref);
        fwrite(results, sizeof(results), 1, ref);
        ++tested;
        tested_callers += fun[i].ntargets > 0;
    }
    fprintf(file_out, "typedef void (*LiftedFn)(Ctx *);\n");
    fprintf(file_out, "const struct { uint64_t addr; LiftedFn fn; } lifted[] = {\n");
    for (size_t i = 0; i < emitted; ++i) fprintf(file_out, "    {0x%llx, L_%llx},\n", (unsigned long long)addrs[i], (unsigned long long)addrs[i]);
    fprintf(file_out, "};\nconst unsigned lifted_count = %zu;\n", emitted);
    fclose(file_out);
    fclose(ref);
    fprintf(stderr, "%zu functions lifted, %zu tested against the original (%zu of them call others), %zu faulted on random inputs\n",
            emitted, tested, tested_callers, faulted);
    return 0;
}
