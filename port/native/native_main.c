/* Native arm64 loader for the lifted game (static recompilation; LOCAL ONLY).
 * usage: iss-native boot-linked.bin --app0 dir [--user dir] [--content-profile file]
 * CPU-only for now: no GPU library; stops at the first unresolved import (as tlg-probe --cpu-only). */
#include "lifted.h"
#include "runtime.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <CoreFoundation/CoreFoundation.h>
#include "tlggpu.h"
#include "iss_native_resolution.h"
#include "iss_perf_patches.h"
#include "iss_wanted_gate.h"
unsigned char g_variant_native; /* lifted variants of the native-resolution functions */

extern uint64_t g_ib, g_isize, g_unres_base, g_unres_count;
extern char (*g_import_names)[128];
Ctx *native_ctx(void);
uint64_t native_guest_call(uint64_t target, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5);
void native_install_fault_handler(void);
void native_stats(void);

static void fail(const char *m) { fprintf(stderr, "STOP: %s\n", m); exit(1); }
static uint64_t read64(FILE *f) { uint64_t v; if (fread(&v, 8, 1, f) != 1) fail("truncated boot file"); return v; }
typedef struct { uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module; } Module;
typedef struct { uint64_t address, size, flags; } Segment;
typedef struct { uint64_t target, kind, value, addend; } Reloc;
static int sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    static unsigned char data[65536];
    size_t n=fread(data,1,sizeof(data),f); fclose(f);
    if (n<20 || memcmp(data,"\0PSF",4)) return 0;
    uint32_t keys, values, count;
    memcpy(&keys,data+8,4); memcpy(&values,data+12,4); memcpy(&count,data+16,4);
    for (uint32_t i=0;i<count && 20+i*16+16<=n;++i) {
        const unsigned char *e=data+20+i*16;
        uint16_t key_offset, format; uint32_t length, offset;
        memcpy(&key_offset,e,2); memcpy(&format,e+2,2); memcpy(&length,e+4,4); memcpy(&offset,e+12,4);
        if (keys+key_offset>=n || values+offset+length>n || strcmp((const char *)data+keys+key_offset,key)) continue;
        if (format==0x0404 && number && length>=4) { memcpy(number,data+values+offset,4); return 1; }
        if (text && text_size) { size_t copy=length<text_size-1 ? length : text_size-1; memcpy(text,data+values+offset,copy); text[copy]=0; }
        return 1;
    }
    return 0;
}
int native_gpu_enabled;
static void guest_exit(void) { puts("Native: process finalizer callback reached"); }

/* --timeout <s> (run_macos.sh passes TLG_TIMEOUT; unattended runs): end the process after s seconds, as probe.c's
 * watchdog does (exit status 142), from a thread of its own (no signals to guest threads). */
static void *timeout_thread(void *arg) {
    sleep((unsigned)(uintptr_t)arg);
    puts("STOP: timeout (--timeout)"); fflush(stdout);
    tlggpu_quiesce(2000); /* an _exit with GPU work in flight wedged the GPU once (2026-12-06) */
    _exit(142);
}

/* SIGTERM (the launcher's Stop, a test harness): blocked in every thread from the start of main and
 * taken here (not by SDL's handler), so the GPU can finish before the process ends. A second SIGTERM while waiting changes
 * nothing; SIGKILL still ends it at once. */
static void *sigterm_thread(void *arg) {
    sigset_t *set = arg; int sig = 0;
    if (sigwait(set, &sig)) return NULL;
    puts("STOP: terminated (SIGTERM)"); fflush(stdout);
    tlggpu_quiesce(2000);
    _exit(0); /* as before, when SDL turned SIGTERM into a window close */
}

static int main_argc; static char **main_argv;
static int game_main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s boot-linked.bin --app0 dir [--user dir] [--content-profile f]\n", argv[0]); return 2; }
    const char *app0 = NULL, *user = NULL, *content = NULL; int cpu_only = 0;
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "--cpu-only")) cpu_only = 1;
        if (!strcmp(argv[i], "--app0") && i + 1 < argc) app0 = argv[++i];
        else if (!strcmp(argv[i], "--user") && i + 1 < argc) user = argv[++i];
        else if (!strcmp(argv[i], "--content-profile") && i + 1 < argc) content = argv[++i];
        else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) {
            const unsigned long seconds = strtoul(argv[++i], NULL, 10);
            pthread_t t;
            if (seconds && !pthread_create(&t, NULL, timeout_thread, (void *)(uintptr_t)seconds)) pthread_detach(t);
        }
    }
    native_install_fault_handler();
    tlggpu_register_kernel();
    FILE *f = fopen(argv[1], "rb");
    if (!f) fail("cannot open boot file");
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "G3PROBE5", 8)) fail("boot file must be G3PROBE5");
    const uint64_t size = read64(f), entry = read64(f), ns = read64(f), nr = read64(f), import_count = read64(f);
    const uint64_t capabilities = read64(f);
    runtime_start(capabilities);
    const uint64_t procparam = read64(f);
    uint64_t main_tls[4]; for (int i = 0; i < 4; ++i) main_tls[i] = read64(f);
    const uint64_t module_count = read64(f);
    Module modules[8]; if (module_count > 8) fail("modules");
    for (uint64_t m = 0; m < module_count; ++m) {
        Module *x = &modules[m];
        x->base = read64(f); x->size = read64(f); x->init = read64(f); x->tls_address = read64(f);
        x->tls_memsz = read64(f); x->tls_filesz = read64(f); x->tls_module = read64(f);
    }
    const uint64_t nb = read64(f);
    uint64_t *bindings = calloc(import_count + 1, 8), *binding_kinds = calloc(import_count + 1, 8);
    for (uint64_t i = 0; i < nb; ++i) { uint64_t idx = read64(f), addr = read64(f), kind = read64(f); bindings[idx] = addr; binding_kinds[idx] = kind; }
    Segment *seg = calloc(ns, sizeof(*seg));
    for (uint64_t i = 0; i < ns; ++i) { seg[i].address = read64(f); seg[i].size = read64(f); seg[i].flags = read64(f); }
    char (*names)[128] = calloc(import_count + 1, 128);
    if (fread(names, 128, import_count, f) != import_count) fail("names");
    Reloc *rel = calloc(nr + 1, sizeof(*rel));
    for (uint64_t i = 0; i < nr; ++i) { rel[i].target = read64(f); rel[i].kind = read64(f); rel[i].value = read64(f); rel[i].addend = read64(f); }
    const size_t page = (size_t)getpagesize(), rsize = (size + page - 1) & ~(page - 1);
    unsigned char *image = runtime_low_map(rsize, PROT_READ | PROT_WRITE);
    if (!image) fail("cannot map image");
    if (fread(image, 1, size, f) != size) fail("image");
    fclose(f);
    /* The lifted shards are built with the image base as a constant (LIFT_FIXED_IB in native/build.sh). */
    if ((uint64_t)image != UINT64_C(0x8000000000)) fail("image not at 0x8000000000, the base the lifted code was built for");
    g_ib = (uint64_t)image; g_isize = rsize; g_import_names = names;
    if (!cpu_only) {
        char title[128]="ISS", serial[16]="CUSA00004", sfo[4096]; uint32_t attributes=0;
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
        sfo_value(sfo,"TITLE",title,sizeof(title),NULL); sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        sfo_value(sfo,"ATTRIBUTE",NULL,0,&attributes);
        uint64_t sdk=0; memcpy(&sdk,image+procparam+16,8);
        TlgGpuConfig gpu={title,serial,user ? user : "user",(uint32_t)sdk,attributes,1920,1080};
        native_gpu_enabled = 1;
        if (tlggpu_init(&gpu)) fail("GPU initialization failed");
        printf("Native: GPU ready (window + Vulkan), SDK 0x%08x, %u HLE symbols\n",(unsigned)sdk,tlggpu_symbol_count());
        { void tlg_gpu_keepalive_start(void); tlg_gpu_keepalive_start(); } /* host/gpu_keepalive.m: GPU stays clocked up */
    }
    printf("Native: image at %p, %" PRIu64 " bytes, entry +%#" PRIx64 ", %" PRIu64 " imports, %" PRIu64 " relocations\n",
           image, size, entry, import_count, nr);
    /* Unresolved imports: a PROT_NONE range rt_dispatch recognizes (16 bytes per import). */
    unsigned char *unres = mmap(NULL, (import_count + 1) * 16 + page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    g_unres_base = (uint64_t)unres; g_unres_count = import_count;
    unsigned char *data_traps = runtime_low_map((import_count + 1) * page, PROT_NONE);
    uint64_t unresolved = 0, hle = 0, native_bound = 0;
    for (uint64_t i = 0; i < nr; ++i) {
        uintptr_t value = (uintptr_t)image + rel[i].value;
        if (rel[i].kind) {
            const uintptr_t r = runtime_resolve(names[rel[i].value], rel[i].kind == 2);
            if (r) { value = r + rel[i].addend; ++hle; }
            else if (bindings[rel[i].value]) { value = (uintptr_t)image + bindings[rel[i].value] + rel[i].addend; ++native_bound; }
            else if (rel[i].kind == 1) { value = (uintptr_t)(unres + 16 * rel[i].value); ++unresolved; }
            else value = (uintptr_t)(data_traps + page * rel[i].value + rel[i].addend);
        }
        memcpy(image + rel[i].target, &value, 8);
    }
    /* The launcher's quality preset and shadow detail (TLG_PERF_MODE, TLG_SHADOW_CASCADES) are partly data (the game's
     * quality ladder row) the lifted code reads at run time: write that here. Their code parts are already in the
     * lifted build (build_from_game.sh runs prepatch; run_macos.sh keys the cache on the settings that change code). */
    if (native_gpu_enabled) iss_perf_data_patches(image, size);
    {   /* Native resolution (probe.c install_iss_native_resolution): ini iss_native_output/percent,
         * TLG_NATIVE_OUTPUT, TLG_RENDER_SCALE; the lifted variant functions read the patched sites live. */
        const char *cp = getenv("TLG_CONFIG"); FILE *cf = fopen(cp && *cp ? cp : "tlg.ini", "r");
        IssNativeConfig nc; int valid = iss_native_config(cf, &nc); if (cf) fclose(cf);
        const char *no = getenv("TLG_NATIVE_OUTPUT");
        if (no && *no) { char *e = NULL; long v = strtol(no, &e, 10); if (e && !*e && v >= 1 && v < ISS_NATIVE_PRESETS) nc.output = (int)v; }
        const char *sc = getenv("TLG_RENDER_SCALE");
        if (sc && *sc) { char *e = NULL; long v = strtol(sc, &e, 10);
            if (e && !*e && v >= 25 && v < 100) { if (!nc.output) { nc.output = 1; nc.percent = (int)v; } else if (nc.percent == 100) nc.percent = (int)v; } }
        /* TLG_BENCH_HALF_SCALE=1 (the launcher's Detailed benchmark, second run): half the render size, as probe.c */
        const char *half = getenv("TLG_BENCH_HALF_SCALE");
        if (half && half[0] == '1') {
            if (nc.output) nc.percent = nc.percent / 2 < 25 ? 25 : nc.percent / 2;
            else { nc.output = 1; nc.percent = 50; }
        }
        if (valid && nc.output) {
            IssNativePlan plan; char sfo[4096], id[32] = "", ver[32] = "";
            snprintf(sfo, sizeof(sfo), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
            sfo_value(sfo, "TITLE_ID", id, sizeof(id), NULL); sfo_value(sfo, "APP_VER", ver, sizeof(ver), NULL);
            if (iss_native_plan(nc, &plan) && iss_native_apply(image, size, id, ver, nc)) {
                g_variant_native = 1;
                runtime_native_publish(1, "Experimental native startup rendering active", &plan);
                printf("Native rendering: output %ux%u, scale %d%%, surface %ux%u (lifted variants on)\n",
                       plan.output_width, plan.output_height, plan.percent, plan.width, plan.height);
            } else printf("Native rendering: refused (title %s version %s)\n", id, ver);
        }
    }
    {   /* Black city fix, narrow mode (iss_wanted_gate.h; the code patch is prepatch's, only with ISS_INSTALL_GATE_FIX=all) */
        static const unsigned char gate_code[] = {0x66,0x41,0x8b,0x46,0x24, 0x66,0xc1,0xf8,0x08, 0x98};
        char sfo[4096], id[32] = "";
        snprintf(sfo, sizeof(sfo), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
        sfo_value(sfo, "TITLE_ID", id, sizeof(id), NULL);
        if (native_gpu_enabled && iss_install_gate_mode() == 2 && (!strcmp(id, "CUSA00223") || !strcmp(id, "CUSA00004")) &&
            size > 0x3c3bf0 + sizeof(gate_code) && !memcmp(image + 0x3c3bf0, gate_code, sizeof(gate_code))) {
            iss_wanted_gate_start(image);
            puts("Black city fix: the wanted time of day's section only");
        }
    }
    {   /* Temporal upscaling hooks (probe.c install_iss_temporal): TLG_ISS_TEMPORAL=1 or iss_temporal=1 in the ini */
        int want = 0; const char *te = getenv("TLG_ISS_TEMPORAL");
        if (te && *te) want = te[0] == '1' && !te[1];
        else { const char *cp = getenv("TLG_CONFIG"); FILE *cf = fopen(cp && *cp ? cp : "tlg.ini", "r"); char line[1024];
            while (cf && fgets(line, sizeof(line), cf)) if (!strncmp(line, "iss_temporal=", 13)) want = line[13] == '1';
            if (cf) fclose(cf); }
        if (want) {
            int native_temporal_init(unsigned char *image, uint64_t size); void iss_temporal_set_renderer_ready(int ready);
            if (native_temporal_init(image, size)) {
                puts("Temporal upscaling: game hooks ready (lifted hook table)");
                const char *rd = getenv("TLG_ISS_TEMPORAL_READY");
                if (rd && *rd == '1') { iss_temporal_set_renderer_ready(1); puts("Temporal upscaling: renderer ready: jitter and markers on"); }
            } else puts("Temporal upscaling: unavailable (code differs)");
        }
    }
    printf("Native: relocations applied: %" PRIu64 " to the runtime, %" PRIu64 " to linked modules, %" PRIu64 " unresolved\n", hle, native_bound, unresolved);
    if (content) {
        FILE *p = fopen(content, "rb"); unsigned char d[8 + 20];
        if (p && fread(d, 1, sizeof(d), p) == sizeof(d) && !memcmp(d, "G3CONT01", 8)) { uint32_t v[5]; memcpy(v, d + 8, 20); runtime_content_configure(v); }
        if (p) fclose(p);
    }
    if (app0) {
        runtime_file_configure(app0, user ? user : "user");
        char sfo[4096], id[32] = "";
        snprintf(sfo, sizeof(sfo), "%s/sce_sys/param.sfo", app0);
        if (sfo_value(sfo, "TITLE_ID", id, sizeof(id), NULL)) runtime_savedata_configure(id);
    }
    for (uint64_t m = 0; m < module_count; ++m)
        if (modules[m].tls_module) runtime_set_module_tls(modules[m].tls_module, image + modules[m].tls_address, modules[m].tls_filesz, modules[m].tls_memsz);
    runtime_set_main_tls(image + main_tls[0], main_tls[1], main_tls[2], main_tls[3]);
    runtime_thread_attach_main();
    runtime_set_procparam(image + procparam);
    if (native_gpu_enabled) tlggpu_set_guest_image((uintptr_t)image, rsize);
    {   /* TLG_FREEZE_REPORT_SECONDS (default 10, 0 = off), as probe.c: no new frame for that long
         * writes every thread's wait and frames to the log; TLG_THREAD_PROFILE_MS samples threads
         * in-process (sample/xctrace could not read thread state here, 2026-12-08). */
        const char *freeze = getenv("TLG_FREEZE_REPORT_SECONDS");
        unsigned seconds = freeze && *freeze ? (unsigned)strtoul(freeze, NULL, 10) : 10;
        runtime_freeze_start((uintptr_t)image, rsize, native_gpu_enabled ? seconds : 0);
    }
    runtime_cutscene_attach((unsigned char *)image);
    if (native_gpu_enabled) {   /* draw distance menu (probe.c install_view_tuning): data via tlg_view_attach, code via hooks */
        int native_view_signature(const unsigned char *image, uint64_t size); void tlg_view_attach(unsigned char *guest_image);
        if (native_view_signature(image, size)) { tlg_view_attach(image); puts("Draw distance: ready (lifted hooks)"); }
        else puts("Draw distance: unavailable (code or data differ)");
    }
    if (native_gpu_enabled && app0) {   /* camera speed + pitch safeguard (probe.c install_iss_camera_speed / _pitch_safeguard) */
        void native_camera_init(const unsigned char *image, uint64_t size, const char *serial, const char *version);
        char sfo[4096], id[32] = "", ver[32] = "";
        snprintf(sfo, sizeof(sfo), "%s/sce_sys/param.sfo", app0);
        sfo_value(sfo, "TITLE_ID", id, sizeof(id), NULL); sfo_value(sfo, "APP_VER", ver, sizeof(ver), NULL);
        native_camera_init(image, size, id, ver);
    }
    if (native_gpu_enabled) { int native_frames_init(const unsigned char *image, uint64_t size); native_frames_init(image, size); }
    Ctx *c = native_ctx(); (void)c;
    for (uint64_t m = 0; m < module_count; ++m) {
        printf("Native: starting module %" PRIu64 " (init +%#" PRIx64 ")\n", m, modules[m].init);
        const uint64_t r = native_guest_call((uint64_t)image + modules[m].init, 0, 0, 0, 0, 0, 0);
        printf("Native: module %" PRIu64 " initializer returned %d\n", m, (int)r);
    }
    struct { uint64_t argc; const char *argv[2]; } params = {1, {"/app0/eboot.bin", NULL}};
    printf("Native: entering the lifted game at +%#" PRIx64 "\n", entry);
    native_guest_call((uint64_t)image + entry, (uint64_t)(uintptr_t)&params, (uint64_t)(uintptr_t)guest_exit, 0, 0, 0, 0);
    native_stats();
    fail("entry returned");
}

/* Named so the Perf line counts the game's main thread apart from the unnamed system threads. */
static void *game_thread(void *p) { (void)p; pthread_setname_np("tlg:GameMain"); exit(game_main(main_argc, main_argv)); return NULL; }
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    main_argc = argc; main_argv = argv;
    runtime_memory_reserve(); /* before SDL/MoltenVK map anything */
    static sigset_t term_set;
    sigemptyset(&term_set); sigaddset(&term_set, SIGTERM);
    pthread_t term_thread;
    if (!pthread_sigmask(SIG_BLOCK, &term_set, NULL) && !pthread_create(&term_thread, NULL, sigterm_thread, &term_set))
        pthread_detach(term_thread);
    pthread_attr_t attr; pthread_t thread;
    pthread_attr_init(&attr); pthread_attr_setstacksize(&attr, 64u << 20);
    if (pthread_create(&thread, &attr, game_thread, NULL)) return 1;
    for (;;) if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0e10, false) == kCFRunLoopRunFinished) usleep(1000);
}
