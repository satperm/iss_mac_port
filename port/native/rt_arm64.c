/* Native arm64 runtime for the lifted game (static recompilation). */
#include "lifted.h"
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <unistd.h>
#include <dlfcn.h>
#include <execinfo.h>

typedef void (*LiftedFn)(Ctx *);
#ifdef NATIVE_SPLIT
/* Release build: the lifted code is liblifted.dylib, built on the player's Mac from their own game files
 * (native/build_from_game.sh); this executable loads it at start-up and takes its tables. Its own undefined
 * symbols (rt_*, hook_*, g_*) resolve against this executable (-export_dynamic). ISS_LIFTED = its path. */
static const uint64_t *lifted_off_p; static const LiftedFn *lifted_fn_p; static unsigned long lifted_count_v;
#define lifted_off lifted_off_p
#define lifted_fn lifted_fn_p
#define lifted_count lifted_count_v
static void lifted_load(void) {
    const char *path = getenv("ISS_LIFTED");
    void *h = path ? dlopen(path, RTLD_NOW | RTLD_GLOBAL) : NULL;
    if (!h) { fprintf(stderr, "Native: cannot load the lifted game (ISS_LIFTED=%s): %s\n", path ? path : "(unset)", dlerror()); exit(3); }
    lifted_off_p = dlsym(h, "lifted_off"); lifted_fn_p = dlsym(h, "lifted_fn");
    const unsigned long *n = dlsym(h, "lifted_count");
    if (!lifted_off_p || !lifted_fn_p || !n) { fprintf(stderr, "Native: %s has no lifted tables\n", path); exit(3); }
    lifted_count_v = *n;
}
#else
extern const uint64_t lifted_off[]; extern const LiftedFn lifted_fn[]; extern const unsigned long lifted_count;
static void lifted_load(void) {}
#endif
void *runtime_low_map(size_t size, int prot);
void native_hle_invoke(void *fn, Ctx *c);
void native_host_to_guest_tramp(void);
uint64_t g_ib, g_isize;
uint64_t g_unres_base, g_unres_count;
char (*g_import_names)[128];
static __thread Ctx *t_ctx;
static __thread void *t_tls;
static __thread uint64_t t_hle_caller;
/* runtime_thread.c (weak there): the guest return address of the HLE call running on this thread, as an
 * image offset (the Rosetta build reads it from the ABI frame). */
uint64_t runtime_guest_caller(void) { return t_hle_caller && t_hle_caller - g_ib < g_isize ? t_hle_caller - g_ib : t_hle_caller; }
static __thread unsigned long long n_hle, n_guest; /* per thread: a shared atomic cost ~2% of the main thread */

void native_set_tls(void *base) { t_tls = base; if (t_ctx) t_ctx->fs_base = (uint64_t)base; }

static Ctx *ctx_new(size_t stack_bytes) {
    Ctx *c = aligned_alloc(64, (sizeof(Ctx) + 63) & ~(size_t)63);
    memset(c, 0, sizeof(*c));
    unsigned char *st = runtime_low_map(stack_bytes, PROT_READ | PROT_WRITE);
    if (!st) { fprintf(stderr, "Native: no guest stack\n"); abort(); }
    c->rsp = (uint64_t)(st + stack_bytes - 64) & ~15ull;
    c->fs_base = (uint64_t)t_tls;
    return c;
}
Ctx *native_ctx(void) { if (!t_ctx) t_ctx = ctx_new(8u << 20); return t_ctx; }
void native_set_ctx(Ctx *c) { t_ctx = c; }

/* Open-addressing hash of image offset -> lifted function (built on first use). */
#define HBITS 18
uint64_t rt_hkey[1u << HBITS]; LiftedFn rt_hfn[1u << HBITS];
#define h_key rt_hkey
#define h_fn rt_hfn
static int h_ready;
static inline uint32_t hslot(uint64_t off) { return (uint32_t)((off * 0x9E3779B97F4A7C15ull) >> (64 - HBITS)); }
static void hash_build(void) {
    for (unsigned long i = 0; i < lifted_count; ++i) {
        uint32_t s = hslot(lifted_off[i]);
        while (h_fn[s]) s = (s + 1) & ((1u << HBITS) - 1);
        h_key[s] = lifted_off[i]; h_fn[s] = lifted_fn[i];
    }
    __atomic_store_n(&h_ready, 1, __ATOMIC_RELEASE);
}
static inline LiftedFn hfind(uint64_t off) {
    uint32_t s = hslot(off);
    for (;;) { LiftedFn f = h_fn[s]; if (!f) return 0; if (h_key[s] == off) return f; s = (s + 1) & ((1u << HBITS) - 1); }
}
static long find(uint64_t off) {
    unsigned long lo = 0, hi = lifted_count;
    while (lo < hi) { unsigned long m = (lo + hi) / 2; if (lifted_off[m] < off) lo = m + 1; else hi = m; }
    return lo < lifted_count && lifted_off[lo] == off ? (long)lo : -1;
}
__attribute__((constructor)) static void hash_init(void) { lifted_load(); hash_build(); }
static uint64_t trace_target = ~0ull;
__attribute__((constructor)) static void trace_init(void) { const char *e = getenv("NATIVE_TRACE_TARGET"); if (e) trace_target = strtoull(e, NULL, 16); }
void rt_dispatch(Ctx *c, uint64_t t) {
    if (__builtin_expect(t - g_ib == trace_target, 0)) {
        Dl_info di; void *ra = __builtin_return_address(0);
        const char *nm = dladdr(ra, &di) && di.dli_sname ? di.dli_sname : "?";
        fprintf(stderr, "TRACE dispatch to +%#llx from %s (rsp %#llx, [rsp] %#llx)\n", (unsigned long long)trace_target, nm,
                (unsigned long long)c->rsp, (unsigned long long)*(uint64_t *)(uintptr_t)c->rsp);
        void *bt[8]; int nbt = backtrace(bt, 8);
        for (int k = 1; k < nbt; ++k) { Dl_info d2; fprintf(stderr, "  #%d %s\n", k, dladdr(bt[k], &d2) && d2.dli_sname ? d2.dli_sname : "?"); }
    }
    if (t - g_ib < g_isize) {
        const LiftedFn f = hfind(t - g_ib);
        if (f) { f(c); return; }
        (void)find;
        fprintf(stderr, "STOP: native: guest code at image +%#llx is not lifted (rsp %#llx)\n",
                (unsigned long long)(t - g_ib), (unsigned long long)c->rsp);
        fflush(NULL); _exit(30);
    }
    if (t - g_unres_base < g_unres_count * 16) {
        const uint64_t idx = (t - g_unres_base) / 16;
        fprintf(stderr, "STOP: native: unresolved import %s called\n", g_import_names ? g_import_names[idx] : "?");
        fflush(NULL); _exit(31);
    }
    ++n_hle;
    /* The guest caller of this HLE function (its return address on the guest stack), for the wait
     * statistics' caller column (runtime_guest_caller); restored after, as HLE can call guest code. */
    const uint64_t outer_caller = t_hle_caller;
    t_hle_caller = *(const uint64_t *)(uintptr_t)c->rsp;
    native_hle_invoke((void *)(uintptr_t)t, c);
    t_hle_caller = outer_caller;
    c->rsp += 8; /* the host function's ret */
}
static int rt_fpcr_ah(void);
/* A host (runtime) call into guest code: on this thread's context, a sentinel return address. */
uint64_t native_guest_call(uint64_t target, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    Ctx *c = native_ctx();
    Ctx saved; memcpy(&saved, c, sizeof(saved));
    c->rsp = ((c->rsp - 256) & ~15ull) - 8;
    *(uint64_t *)(uintptr_t)c->rsp = 0x00dead00beef0000ull;
    c->rdi = a0; c->rsi = a1; c->rdx = a2; c->rcx = a3; c->r8 = a4; c->r9 = a5;
    ++n_guest;
    /* FPCR.AH (rt_fpcr_ah) while guest code runs; MXCSR changes keep it. A host thread that calls into
     * the guest gets its own FPCR mode back when the outermost call returns (AH and FIZ cleared). */
    int set_ah = 0;
    if (rt_fpcr_ah()) { uint64_t f; __asm__ volatile("mrs %0, fpcr" : "=r"(f)); if (!(f & 2)) { __asm__ volatile("msr fpcr, %0" : : "r"(f | 2)); set_ah = 1; } }
    rt_dispatch(c, target);
    if (set_ah) { uint64_t f; __asm__ volatile("mrs %0, fpcr" : "=r"(f)); __asm__ volatile("msr fpcr, %0" : : "r"(f & ~3ull)); }
    const uint64_t r = c->rax;
    const uint64_t fs = c->fs_base;
    memcpy(c, &saved, sizeof(saved));
    c->fs_base = fs;
    return r;
}
/* The guest's MXCSR (per thread) and its effect on arm64's FPCR: flush-to-zero or denormals-are-zero
 * (MXCSR bits 15, 6) -> FZ (bit 24, flushes inputs and results), rounding control (bits 13-14:
 * nearest, down, up, zero) -> RMode (bits 22-23: nearest, +inf, -inf, zero). ISS turns on FTZ at
 * the start of some threads and creates its job workers from them (runtime_thread.c passes both on);
 * the lifter ignored LDMXCSR before 2026-12-06 (water ripples ran wild in the native build only).
 * TLG_NATIVE_MXCSR=0: the old behaviour (MXCSR kept, FPCR untouched). */
__thread uint32_t rt_mxcsr = 0x1f80u;
/* FPCR.AH (FEAT_AFP, every M-series chip with macOS 14+): x86 NaN rules in hardware (invalid operation
 * -> 0xffc00000, the first operand's NaN quieted), which the lifted + - * / rely on (liftall.c).
 * TLG_NATIVE_FPCR_AH=0 leaves AH off (only right with a kit lifted with LIFT_NAN_FIXUP=1). */
static int rt_fpcr_ah(void) {
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) { const char *e = getenv("TLG_NATIVE_FPCR_AH"); on = !(e && e[0] == '0'); }
    return on;
}
void rt_ldmxcsr(uint32_t v) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("TLG_NATIVE_MXCSR"); on = !(e && e[0] == '0'); }
    rt_mxcsr = v;
    if (!on) return;
    static const uint64_t rmode[4] = {0, 2, 1, 3};
    uint64_t f; __asm__ volatile("mrs %0, fpcr" : "=r"(f));
    f &= ~((1ull << 24) | (3ull << 22) | 1ull);
    /* With FPCR.AH (rt_fpcr_ah) FZ flushes results only, after rounding, as x86's FTZ, and FIZ
     * (bit 0) flushes inputs as DAZ; without it FZ does both. */
    if (rt_fpcr_ah()) { f |= 2; if (v & 0x8000u) f |= 1ull << 24; if (v & 0x40u) f |= 1; }
    else if (v & 0x8040u) f |= 1ull << 24;
    f |= rmode[(v >> 13) & 3] << 22;
    __asm__ volatile("msr fpcr, %0" : : "r"(f));
}
uint32_t rt_stmxcsr(void) { return rt_mxcsr; }
/* The guest's TSC: the generic timer scaled to 1 GHz, as Rosetta 2 presents rdtsc (and as the game's
 * hard-coded tick delays expect); runtime_kernel.c's __rdtsc uses the same scale. */
uint64_t rt_rdtsc(void) {
    uint64_t v, f; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    if (__builtin_expect(f == 1000000000u, 1)) return v;           /* M3+ / recent macOS: 1 GHz counter = TSC units */
    if (f == 24000000u) return v * 125u / 3u;                         /* M1/M2: 24 MHz, no 128-bit divide */
    return (uint64_t)((unsigned __int128)v * 1000000000u / f);
}
void rt_trap(Ctx *c, uint64_t at) {
    fprintf(stderr, "STOP: native: trap instruction at image +%#llx (rsp %#llx)\n", (unsigned long long)(at - g_ib), (unsigned long long)c->rsp);
    fflush(NULL); _exit(32);
}
void rt_cpuid(Ctx *c) {
    /* Jaguar-like answers: leaf 0 vendor AuthenticAMD, leaf 1 SSE..AVX, others zero */
    const uint32_t leaf = (uint32_t)c->rax;
    c->rax = c->rbx = c->rcx = c->rdx = 0;
    if (leaf == 0) { c->rax = 0xd; c->rbx = 0x68747541; c->rdx = 0x69746e65; c->rcx = 0x444d4163; }
    else if (leaf == 1) { c->rax = 0x700f01; c->rcx = 0x1e98220bu; c->rdx = 0x178bfbffu; }
}
static void on_fault(int sig, siginfo_t *si, void *uap) {
    ucontext_t *uc = uap;
    const uint64_t pc = uc->uc_mcontext->__ss.__pc;
    if (pc - g_ib < g_isize) { /* the runtime called a guest function pointer */
        uc->uc_mcontext->__ss.__x[16] = pc;
        uc->uc_mcontext->__ss.__pc = (uint64_t)(uintptr_t)native_host_to_guest_tramp;
        return;
    }
    {   /* Diagnostic: the same pc faulting again and again (a page the handler cannot open) */
        static __thread uint64_t last_pc, last_addr; static __thread unsigned repeats;
        if (pc == last_pc && (uint64_t)si->si_addr == last_addr) {
            if (++repeats == 2000) {
                Dl_info d; const char *nm = dladdr((void *)(uintptr_t)pc, &d) && d.dli_sname ? d.dli_sname : "?";
                fprintf(stderr, "Native: fault loop at pc %#llx (%s+%#llx) insn %08x address %p esr %#x sig %d\n", (unsigned long long)pc, nm,
                        (unsigned long long)(pc - (uint64_t)(uintptr_t)d.dli_saddr), *(const uint32_t *)(uintptr_t)pc, si->si_addr,
                        (unsigned)uc->uc_mcontext->__es.__esr, sig);
            }
        } else { last_pc = pc; last_addr = (uint64_t)si->si_addr; repeats = 0; }
    }
    {   /* An LSE atomic (cas/ldadd/swp...) or an exclusive pair on a write-protected page reports a READ
         * fault (ESR WnR clear): the GPU page tracking would unprotect for reading only and the atomic
         * would fault forever. Atomics write: mark them as writes. */
        const uint32_t insn = *(const uint32_t *)(uintptr_t)pc;
        const int lse = (insn & 0x3f200c00u) == 0x38200000u;          /* LDADD/LDCLR/LDEOR/LDSET/SWP... */
        const int cas = (insn & 0x3fa07c00u) == 0x08a07c00u;          /* CAS/CASA/CASL/CASAL */
        const int casp = (insn & 0xbfa07c00u) == 0x08207c00u;         /* CASP */
        const int excl = (insn & 0x3f000000u) == 0x08000000u;         /* LD/ST exclusive */
        if (lse || cas || casp || excl) uc->uc_mcontext->__es.__esr |= 0x40u;
    }
    {   extern int native_gpu_enabled; int tlggpu_handle_fault(void *ucontext, void *address);
        if (native_gpu_enabled && (sig == SIGSEGV || sig == SIGBUS) && tlggpu_handle_fault(uap, si->si_addr)) return; }
    fprintf(stderr, "Crash: native fault (signal %d) at pc %#llx, address %p, lr %#llx\n", sig, (unsigned long long)pc, si->si_addr,
            (unsigned long long)uc->uc_mcontext->__ss.__lr);
    {   /* where: module + symbol for pc, lr and the frame-pointer chain */
        uint64_t fr[18]; int n = 0; fr[n++] = pc; fr[n++] = uc->uc_mcontext->__ss.__lr;
        uint64_t fp = uc->uc_mcontext->__ss.__fp;
        while (n < 18 && fp && !(fp & 7) && fp > 0x100000000ull && fp < 0x800000000000ull) {
            const uint64_t *f = (const uint64_t *)(uintptr_t)fp; if (!f[1]) break;
            fr[n++] = f[1] & 0xffffffffffffull; if (f[0] <= fp) break; fp = f[0];
        }
        for (int i = 0; i < n; i++) {
            Dl_info d; memset(&d, 0, sizeof d); dladdr((void *)(uintptr_t)fr[i], &d);
            const char *m = d.dli_fname ? strrchr(d.dli_fname, '/') : NULL;
            fprintf(stderr, "  #%d %#llx %s+%#llx %s+%#llx\n", i, (unsigned long long)fr[i], m ? m + 1 : "?",
                    (unsigned long long)(fr[i] - (uint64_t)(uintptr_t)d.dli_fbase), d.dli_sname ? d.dli_sname : "?",
                    (unsigned long long)(fr[i] - (uint64_t)(uintptr_t)d.dli_saddr));
        }
    }
    Ctx *c = t_ctx;
    if (c) fprintf(stderr, "  guest rsp %#llx rax %#llx rdi %#llx rsi %#llx\n", (unsigned long long)c->rsp, (unsigned long long)c->rax,
                   (unsigned long long)c->rdi, (unsigned long long)c->rsi);
    fflush(NULL);
    _exit(33);
}
void native_install_fault_handler(void) {
    static unsigned char alt[1 << 16];
    stack_t ss = {.ss_sp = alt, .ss_size = sizeof(alt)};
    sigaltstack(&ss, NULL);
    struct sigaction sa; memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_fault; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL); sigaction(SIGILL, &sa, NULL);
}
void native_stats(void) { fprintf(stderr, "Native: %llu host calls, %llu guest calls from the host\n", n_hle, n_guest); }
__thread X87 g_x87;
