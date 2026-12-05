/* Port hooks for the native build (copied from port/src/probe.c; LOCAL ONLY). */
#include "lifted.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int exposure_cmp(const void *a, const void *b) {
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}
/* Auto exposure fix (default on; TLG_EXPOSURE_ROBUST=<d> sets the margin, 0 or "off" turns it off): no tile
 * may be brighter than the frame's median tile by more than d (0.05; the values are the game's per-tile
 * luminance terms, higher = brighter, max ~0). Bright particles near the camera (sun-lit smoke on Delsin's
 * hands, HDR up to ~450) lifted a few tiles and the game darkened the whole picture for 2-3 s (owner's
 * captures 2026-11-18); a uniformly bright scene keeps a high median and is not touched. */
static float exposure_margin(void) {
    const char *e = getenv("TLG_EXPOSURE_ROBUST");
    if (!e || !*e) return 0.05f;
    if (!strcmp(e, "off")) return 0;
    return (float)atof(e);
}
/* A tile's luminance term as the GPU may have written it: finite, not exactly 0 (unwritten). */
static int exposure_candidate(float v) {
    return isfinite(v) && v != 0.0f;
}
static void exposure_robust(float *values, uint64_t count, uint64_t *clamped) {
    static float d = -1;
    static int read;
    if (!read) { read = 1; d = exposure_margin(); }
    if (d <= 0 || count > 4096) return;
    /* Tiles the GPU did not measure stand for the median of those it did. At a 4K output the game sums
     * 900 tiles where 1080p has 225, and every other call 50-275 come back exactly 0 (unwritten) and
     * ~180 far below the rest (-43, -1.3e5, -1.7e38) or NaN: the sum swung by up to 1e39 and the coals
     * scene went dark at random (2026-11-23). Real tiles stay within ~1 of the median (-0.7..0 at
     * 1080p), so anything more than 4 below it is not a measurement. No 1080p value is affected. */
    float sorted[4096];
    uint64_t n = 0;
    for (uint64_t i = 0; i < count; ++i)
        if (exposure_candidate(values[i])) sorted[n++] = values[i];
    if (n == 0) return;
    qsort(sorted, n, sizeof(float), exposure_cmp);
    const float median = sorted[n / 2];
    const float floor = median - 4.0f, limit = median + d;
    for (uint64_t i = 0; i < count; ++i) {
        if (!exposure_candidate(values[i]) || values[i] < floor) { values[i] = median; ++*clamped; }
        else if (values[i] > limit) { values[i] = limit; ++*clamped; }
    }
}
/* The sum's caller (eboot 0x192f9e) keeps the eye adaptation: a ring of the last measurements
 * ([rbx+0x1eb48] values, +0x1eb50 capacity, +0x1eb54 count, +0x1eb60 their average) and the adapted value
 * [rbx+0x17264], which moves toward its target by dt * speed * count / capacity; a camera cut or load resets
 * the ring (count 0), so the old exposure stays on screen until the ring refills. Its rbx is the one the
 * sum saved at [rbp-0x28]. */
struct exposure_state { uint32_t capacity, count; float average, adapted, scale, timer; uint32_t flag; };
static int exposure_caller_state(uint64_t frame, struct exposure_state *st, uint64_t *base) {
    if (frame < 0x100000) return 0;
    const uint64_t rbx = *(const uint64_t *)(uintptr_t)(frame - 0x28);
    if (rbx < 0x100000) return 0;
    st->capacity = *(const uint32_t *)(uintptr_t)(rbx + 0x1eb50);
    st->count = *(const uint32_t *)(uintptr_t)(rbx + 0x1eb54);
    st->average = *(const float *)(uintptr_t)(rbx + 0x1eb60);
    st->adapted = *(const float *)(uintptr_t)(rbx + 0x17264);
    st->scale = *(const float *)(uintptr_t)(rbx + 0x17260);
    st->timer = *(const float *)(uintptr_t)(rbx + 0x1eb70);
    st->flag = *(const uint8_t *)(uintptr_t)(rbx + 0x1eb6a) | (uint32_t)*(const uint8_t *)(uintptr_t)(rbx + 0x1eb69) << 8;
    *base = rbx;
    return 1;
}
/* The caller keeps the ring's sum as a running float ([rbx+0x1eb5c]: minus the value it replaces, plus
 * the new one; the average [rbx+0x1eb60] = sum / count). Its values are tiny (exp of the tile sum, ~1e-20
 * at a 4K output against ~1e-18 at 1080p), so rounding left in the running sum drifted it below zero
 * after a few hundred frames and the eye adaptation collapsed (4K coals, 2026-11-23). Before the caller
 * updates it, the sum is recomputed from the ring itself (part of the exposure fix). */
static void exposure_ring_exact(uint64_t frame) {
    if (exposure_margin() <= 0 || frame < 0x100000) return;
    const uint64_t rbx = *(const uint64_t *)(uintptr_t)(frame - 0x28);
    if (rbx < 0x100000) return;
    const float *ring = *(const float *const *)(uintptr_t)(rbx + 0x1eb48);
    const uint32_t capacity = *(const uint32_t *)(uintptr_t)(rbx + 0x1eb50);
    const uint32_t count = *(const uint32_t *)(uintptr_t)(rbx + 0x1eb54);
    if (!ring || (uintptr_t)ring < 0x100000 || capacity == 0 || capacity > 256 || count > capacity) return;
    double sum = 0;
    for (uint32_t i = 0; i < count; ++i) sum += ring[i];
    *(float *)(uintptr_t)(rbx + 0x1eb5c) = (float)sum;
}
static void exposure_sum_log(float *values, uint64_t count, uint64_t frame) {
    static uint64_t calls;
    ++calls;
    if (!values || count == 0 || count > (1u << 20)) {
        printf("Exposure sum %llu: count %llu (skipped)\n", (unsigned long long)calls, (unsigned long long)count);
        return;
    }
    uint64_t clamped = 0;
    exposure_robust(values, count, &clamped);
    exposure_ring_exact(frame);
    static int log = -1;
    if (log < 0) { const char *e = getenv("TLG_EXPOSURE_LOG"); log = e && *e == '1'; }
    if (!log) return;
    double sum = 0;
    float top = -INFINITY, low = INFINITY;
    uint64_t at = 0, bad = 0, zero = 0;
    for (uint64_t i = 0; i < count; ++i) {
        const float v = values[i];
        if (!isfinite(v)) { ++bad; continue; }
        if (v == 0) ++zero;
        sum += v;
        if (v > top) { top = v; at = i; }
        if (v < low) low = v;
    }
    struct exposure_state st = {0};
    uint64_t base = 0;
    const int have = exposure_caller_state(frame, &st, &base);
    printf("Exposure sum %llu: n=%llu sum=%.5g mean=%.5g min=%.5g max=%.5g@%llu bad=%llu zero=%llu clamped=%llu"
           " | ring %u/%u avg=%.5g adapted=%.5g scale=%.5g timer=%.4g flags=%x\n",
           (unsigned long long)calls, (unsigned long long)count, sum, sum / (double)count, low, top,
           (unsigned long long)at, (unsigned long long)bad, (unsigned long long)zero, (unsigned long long)clamped,
           have ? st.count : 0, have ? st.capacity : 0, have ? st.average : 0.0f, have ? st.adapted : 0.0f,
           have ? st.scale : 0.0f, have ? st.timer : 0.0f, have ? st.flag : 0);
}
/* eboot+0x171783 (FUN_00171610, before its AVX sum loop): rdi = the tile array, r13 = its count,
 * rbp = the sum's frame (probe.c install_exposure_log). */
void hook_exposure(Ctx *c) { exposure_sum_log((float *)(uintptr_t)c->rdi, c->r13, c->rbp); }

/* ---- Temporal upscaling, game side (port/src/iss_temporal_hook.h; probe.c install_iss_temporal) ---- */
#define ISS_TEMPORAL_ABI
#include "iss_temporal_hook.h"
extern uint64_t g_ib;
uint64_t native_guest_call(uint64_t target, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5);
int iss_temporal_installed(void) { return iss_temporal_state.installed; }
void iss_temporal_set_renderer_ready(int ready) { iss_temporal_state.ready = ready ? 1 : 0; iss_temporal_update_active(); }
void iss_temporal_set_phases(uint32_t phases) {
    iss_temporal_state.phases = phases < 1 ? 1 : phases > ISS_TEMPORAL_MAX_PHASES ? ISS_TEMPORAL_MAX_PHASES : phases;
}
uint32_t iss_temporal_latest_seq(void) { return iss_temporal_state.seq; }
int iss_temporal_get_frame(uint32_t seq, IssTemporalFrame *out) { return iss_temporal_copy_frame(seq, out); }
/* native_main: TLG_ISS_TEMPORAL / iss_temporal=1 asked for it and the signatures match */
int native_temporal_init(unsigned char *image, uint64_t size) {
    if (!iss_temporal_signature_match(image, size)) return 0;
    iss_temporal_state.image = image; iss_temporal_state.installed = 1; iss_temporal_update_active();
    return 1;
}
/* JITTER 0x472944 (cmp byte [rcx],0 ; jz 0x4729e0): active -> window, the game's FUN_00581a50(camera,
 * window), snapshot, AA mode 0, then 0x4729e0 (return 1). Not active: the pair runs (return 0). */
int hook_temporal_jitter(Ctx *c) {
    if (!iss_temporal_state.active) return 0;
    unsigned char *image = iss_temporal_state.image;
    float *window = (float *)(uintptr_t)(c->rbp - 0x40);
    iss_temporal_begin_frame(window);
    const uint64_t camera = *(const uint64_t *)(image + ISS_TEMPORAL_CAMERA_POINTER);
    native_guest_call(g_ib + ISS_TEMPORAL_SET_WINDOW, camera, (uint64_t)(uintptr_t)window, 0, 0, 0, 0);
    iss_temporal_end_frame((const unsigned char *)(uintptr_t)*(const uint64_t *)(image + ISS_TEMPORAL_CAMERA_POINTER));
    image[ISS_TEMPORAL_AA_MODE] = 0;
    return 1;
}
/* AA 0x192c4c: r13 draw command buffer, r12 AA input, r15 output, r14 post object; the game's AA runs. */
void hook_temporal_aa(Ctx *c) {
    if (!iss_temporal_state.active) return;
    unsigned char *image = iss_temporal_state.image;
    if (image[ISS_TEMPORAL_FRAME_OBJECT + ISS_TEMPORAL_NO_AA_FLAG] || *(const uint8_t *)(uintptr_t)(c->r14 + 0x1eb8d)) return;
    iss_temporal_aa_begin((unsigned char *)(uintptr_t)c->r13, (const unsigned char *)(uintptr_t)c->r12, (const unsigned char *)(uintptr_t)c->r15);
}
/* DONE 0x192cff: r13 = the draw command buffer. */
void hook_temporal_done(Ctx *c) {
    if (!iss_temporal_state.active) return;
    iss_temporal_aa_done((unsigned char *)(uintptr_t)c->r13);
}

/* ---- Draw distance (port/src/view_hook.h; probe.c install_view_tuning) ----
 * The five stubs as branch hooks: each does the instructions it replaced plus the scaling, then the lifted
 * code goes on after them. VEX.128 scalar ops zero the destination's upper 128 bits. */
#include "view_hook.h"
uintptr_t tlg_view_region_params(void); uintptr_t tlg_view_fade_inverse(void); uintptr_t tlg_view_floor_address(void);
static inline float v0_get(Ctx *c) { float f; memcpy(&f, c->v[0], 4); return f; }
static inline void v0_set(Ctx *c, float f) { memcpy(c->v[0], &f, 4); memset(&c->v[0][4], 0, 16); }
/* 0x581088 / 0x5811ff: vmulss 0x9c(%rax),%xmm0,%xmm0 -> xmm0 *= 1 + (adjust - 1) * weight */
int hook_view_region(Ctx *c) {
    const float *p = (const float *)tlg_view_region_params();
    float adj; memcpy(&adj, (const void *)(uintptr_t)(c->rax + 0x9c), 4);
    const float m = ((adj - p[1]) * p[0]) + p[1];
    v0_set(c, v0_get(c) * m);
    return 1;
}
/* 0x1bae75 / 0x1bb1e9: vdivss 0x2f0(%rbx),%xmm0,%xmm0, then xmm0 *= *inverse_scale */
int hook_view_fade(Ctx *c) {
    float d; memcpy(&d, (const void *)(uintptr_t)(c->rbx + 0x2f0), 4);
    const float inv = *(const float *)tlg_view_fade_inverse();
    v0_set(c, (v0_get(c) / d) * inv);
    return 1;
}
/* 0x1f1b68: lea -0x1(%r8),%edx ; mov %edx,0x1dca8(%r13) -> edx = max(r8d - 1, floor) */
int hook_view_lower(Ctx *c) {
    const int32_t floor_level = *(const int32_t *)tlg_view_floor_address();
    int32_t edx = (int32_t)((uint32_t)c->r8 - 1u);
    if (edx < floor_level) edx = floor_level;
    c->rdx = (uint32_t)edx;
    *(int32_t *)(uintptr_t)(c->r13 + 0x1dca8) = edx;
    return 1;
}
int native_view_signature(const unsigned char *image, uint64_t size) {
    return tlg_view_signature_match(image, size) && tlg_view_lower_signature(image, size);
}
/* Camera speed (probe.c install_iss_camera_speed; ISS_CAMERA_PAN_SCALE / ISS_CAMERA_TILT_SCALE, 0.25..4):
 * 0x14d943 stores the horizontal angular limit from xmm0, 0x14d95c the vertical one; the Rosetta stub
 * multiplies xmm0 by the scale (VEX vmulss: lanes 1-3 kept, upper 128 bits zeroed) before each store. */
float native_camera_pan = 1.0f, native_camera_tilt = 1.0f;
static inline void v0_scale(Ctx *c, float s) { { float f; memcpy(&f, c->v[0], 4); f *= s; memcpy(c->v[0], &f, 4); memset(&c->v[0][4], 0, 16); } }
void hook_camera_pan(Ctx *c) { if (native_camera_pan != 1.0f) v0_scale(c, native_camera_pan); }
void hook_camera_tilt(Ctx *c) { if (native_camera_tilt != 1.0f) v0_scale(c, native_camera_tilt); }
/* Camera pitch safeguard (ISS_CAMERA_PREVENT_PITCH_SLOWDOWN=1; logic of iss_camera_pitch_hook.h
 * iss_pitch_cap): at 0x14ae69 xmm0 lane 0 = cap(xmm0, state r13, config rbx, frame rbp); other lanes kept. */
int native_pitch_enabled;
static uint64_t pitch_calls, pitch_changed;
static inline float pf(uint64_t p, intptr_t o) { float f; memcpy(&f, (const void *)(uintptr_t)(p + o), 4); return f; }
static inline int pfin(float x) { uint32_t u; memcpy(&u, &x, 4); return (u & 0x7f800000u) != 0x7f800000u; }
void hook_camera_pitch(Ctx *c) {
    if (!native_pitch_enabled) return;
    const uint64_t state = c->r13, config = c->rbx, frame = c->rbp;
    float cap; memcpy(&cap, c->v[0], 4);
    const float x = pf(frame, -0x1b0), y = pf(frame, -0x190), pitch = pf(state, 0x334), zoom = pf(state, 0x360);
    const float panv = pf(frame, -0x210), tiltv = pf(frame, -0x260), previous = pf(state, 0x4d4);
    const float lower = pf(config, 0x1c0), upper = pf(config, 0x1c4), boost_max = pf(config, 0x334);
    ++pitch_calls;
    if (pfin(cap) && pfin(previous) && pfin(x) && pfin(y) && pfin(pitch) && pfin(zoom) && pfin(panv) && pfin(tiltv) &&
        pfin(lower) && pfin(upper) && pfin(boost_max) && zoom >= 0.0f && zoom <= 0.001f &&
        *(const uint32_t *)(uintptr_t)(state + 0x470) == 2 && fabsf(x) >= 0.65f && fabsf(y) >= 0.30f &&
        x * panv < -0.05f && fabsf(tiltv) <= 0.02f && lower >= -1.7f && upper <= 1.7f && lower < upper &&
        boost_max > 0.0f && boost_max <= 4.0f && cap >= 0.0f && previous > cap && previous <= boost_max &&
        ((pitch <= lower + 0.004f && y > 0.0f) || (pitch >= upper - 0.004f && y < 0.0f))) {
        memcpy(c->v[0], &previous, 4); ++pitch_changed;
    }
}
void native_pitch_report(void) { printf("Camera pitch safeguard: calls=%llu changes=%llu\n", (unsigned long long)pitch_calls, (unsigned long long)pitch_changed); }
#include "iss_camera_hook.h"
static const unsigned char pitch_original[16] = {0xc5,0xfa,0x11,0x85,0xf0,0xfe,0xff,0xff,0x41,0x83,0xbd,0x70,0x04,0x00,0x00,0x02};
void native_camera_init(const unsigned char *image, uint64_t size, const char *serial, const char *version) {
    float pan, tilt;
    if (!iss_camera_scale(getenv("ISS_CAMERA_PAN_SCALE"), &pan) || !iss_camera_scale(getenv("ISS_CAMERA_TILT_SCALE"), &tilt))
        puts("Camera speed: disabled (scale must be a finite number from 0.25 to 4)");
    else if (pan != 1.0f || tilt != 1.0f) {
        if (!iss_camera_title_supported(serial, version) || !iss_camera_signature_match(image, size))
            puts("Camera speed: disabled (title/version or original-code signature mismatch)");
        else { native_camera_pan = pan; native_camera_tilt = tilt;
            printf("Camera speed: horizontal %.3gx, vertical %.3gx (lifted hooks)\n", pan, tilt); }
    }
    const char *pe = getenv("ISS_CAMERA_PREVENT_PITCH_SLOWDOWN");
    if (pe && !strcmp(pe, "1")) {
        static const unsigned char projection[] = {0xe8,0x45,0xe5,0x4c,0x00};
        static const unsigned char product[] = {0xc5,0xfa,0x59,0x9d,0xf0,0xfe,0xff,0xff};
        if (iss_camera_title_supported(serial, version) && size > 0x14b000 && !memcmp(image + 0x14ae69, pitch_original, 16) &&
            !memcmp(image + 0x14aff1, product, sizeof(product)) && !memcmp(image + 0x14ae46, projection, sizeof(projection))) {
            native_pitch_enabled = 1; atexit(native_pitch_report);
            puts("Camera pitch safeguard: enabled (lifted hook)");
        } else puts("Camera pitch safeguard: disabled (title/version or signature mismatch)");
    }
}

/* ---- Two frames in flight (TLG_FRAMES_AHEAD=1; port/src/probe.c install_frames_ahead, #183) ----
 * gfx_frame_submit 0x1f1e30 (context r12) waits at 0x1f26e7 for the previous frame's label; the five per-frame
 * ring allocators (ctx +0x28 +0x58 +0x88 +0xb8 +0xe8: base[2], cur, end, size, idx) get a third slot and the wait
 * targets N-2; deferred frees (0x196c30, list r13) move one frame later. */
static int frames_on = 0, frames_ready = -1;
static uint64_t frames_third[5];
static uint64_t phys[5][3];   /* the three physical buffers of each ring (hook_frames_rotate) */
static unsigned char frames_held[24];
int native_frames_init(const unsigned char *image, uint64_t size) {
    const char *env = getenv("TLG_FRAMES_AHEAD");   /* on by default in the native build; TLG_FRAMES_AHEAD=0: off */
    if (env && *env == '0') return 0;
    static const unsigned char wait_orig[10] = {0x49,0x8b,0x9c,0x24,0x30,0x01,0x00,0x00,0xeb,0x19};
    static const unsigned char rot_orig[16] = {0x49,0x8b,0x44,0x24,0x38,0x49,0x8b,0x44,0x24,0x68,0x41,0x8b,0x44,0x24,0x50,0x89};
    static const unsigned char free_orig[14] = {0x49,0x63,0x4d,0x08,0xb8,0x01,0x00,0x00,0x00,0xbb,0x08,0x00,0x00,0x00};
    if (size < 0x1f2949 || memcmp(image + 0x1f26e7, wait_orig, 10) || memcmp(image + 0x1f2808, rot_orig, 16) ||
        memcmp(image + 0x196cb1, free_orig, 14)) { puts("Frames ahead: code check failed, not installed"); return 0; }
    frames_on = 1;
    puts("Frames ahead: two frames in flight (lifted hooks: third allocator slots, wait for N-2)");
    return 1;
}
/* 0x1f26e7: rbx = [r12+0x130] - 1, continue at 0x1f270a (the label wait). */
static uint64_t frames_ctx, frames_labels;   /* r12 (graphics context) and r13 (label array holder) at the wait */
/* TLG_DCB_DIFF=1 (diagnostic): at each submit, compare the previous frame's submitted DCB chunks
 * ([rbp-0x1838] pointers, [rbp-0x838] dword counts, [rbp-0x38] entries in gfx_frame_submit) with a snapshot taken
 * when they were submitted: CPU writes after the submit (what the DCB copy mode would miss). */
static void dcb_diff(Ctx *c) {
    static int on = -1, lag = 2;
    if (on < 0) { const char *e = getenv("TLG_DCB_DIFF"); on = e && *e >= '1'; lag = e && *e >= '1' ? *e - '0' : 2; if (lag < 1 || lag > 3) lag = 2; }
    if (!on) return;
    enum { MAXC = 64, G = 4 };
    static uint64_t addr[G][MAXC]; static uint32_t words[G][MAXC]; static uint32_t *snap[G][MAXC]; static uint32_t cap[G][MAXC];
    static int n[G]; static uint64_t frames, changed_frames, changed_words;
    const int cur = (int)(frames % G), old = (int)((frames + G - lag) % G);
    if (frames >= (uint64_t)lag) {
        static uint64_t by_op[256];
        for (int i = 0; i < n[old]; ++i) {
            const uint32_t *now = (const uint32_t *)(uintptr_t)addr[old][i];
            const uint32_t *sn = snap[old][i];
            /* parse PM4 type-3 packets in the snapshot; skip the flip NOP (payload 0x68750777) */
            for (uint32_t pw = 0; pw < words[old][i];) {
                const uint32_t hdr = sn[pw];
                uint32_t len = 1;
                if ((hdr >> 30) == 3) len = ((hdr >> 16) & 0x3fff) + 2;
                else if ((hdr >> 30) == 2) len = 1;
                if (pw + len > words[old][i]) len = words[old][i] - pw;
                const int flip = (hdr >> 30) == 3 && pw + 1 < words[old][i] && sn[pw + 1] == 0x68750777u;
                for (uint32_t w = pw; w < pw + len; ++w) {
                    if (now[w] == sn[w] || flip) continue;
                    ++changed_words; ++by_op[(hdr >> 8) & 0xff];
                    static unsigned logged;
                    if (logged < 60) {
                        ++logged;
                        printf("DCB diff+%d: frame %llu chunk %d word %u (packet %08x op %02x at %u, +%u) old %08x new %08x\n", lag,
                               (unsigned long long)frames, i, w, hdr, (hdr >> 8) & 0xff, pw, w - pw, sn[w], now[w]);
                    }
                }
                pw += len;
            }
        }
        if ((frames + 1) % 600 == 0) {
            printf("DCB diff+%d by packet op:", lag);
            for (int k = 0; k < 256; ++k) if (by_op[k]) printf(" %02x=%llu", k, (unsigned long long)by_op[k]);
            printf("\n");
        }
        for (int i = 0; i < 0; ++i) {
            const uint32_t *now = 0; (void)now;
            for (uint32_t w = 0; w < 0; ++w) {
                const uint32_t was = 0;
                if (1) continue;
                ++changed_words;
                static unsigned logged;
                if (logged < 300) {
                    ++logged;
                    uint32_t h = 0, hw = w;
                    for (uint32_t k = 0; k <= w && k < 256; ++k) { uint32_t v = snap[old][i][w - k]; if ((v >> 30) == 3) { h = v; hw = w - k; break; } }
                    printf("DCB diff+%d: frame %llu chunk %d word %u/%u old %08x new %08x (packet %08x op %02x at word %u)\n", lag,
                           (unsigned long long)frames, i, w, words[old][i], was, now[w], h, (h >> 8) & 0xff, hw);
                }
            }
        }
    }
    if (changed_words) ++changed_frames;
    if (++frames % 600 == 0) { printf("DCB diff+%d: %llu of 600 frames changed, last frame %llu words\n", lag,
                                       (unsigned long long)changed_frames, (unsigned long long)changed_words);
                               changed_frames = 0; }
    changed_words = 0;
    const int32_t count = *(int32_t *)(uintptr_t)(c->rbp - 0x38);
    n[cur] = count < 0 ? 0 : count > MAXC ? MAXC : count;
    for (int i = 0; i < n[cur]; ++i) {
        addr[cur][i] = *(uint64_t *)(uintptr_t)(c->rbp - 0x1838 + (uint64_t)i * 8);
        uint32_t wcount = *(uint32_t *)(uintptr_t)(c->rbp - 0x838 + (uint64_t)i * 4);
        if (wcount > (1u << 22)) wcount = 0;
        words[cur][i] = wcount;
        if (wcount > cap[cur][i]) { free(snap[cur][i]); snap[cur][i] = malloc((size_t)wcount * 4); cap[cur][i] = wcount; }
        if (wcount) memcpy(snap[cur][i], (const void *)(uintptr_t)addr[cur][i], (size_t)wcount * 4);
    }
}
/* TLG_DCB_WHERE=1 (diagnostic): which allocator ring / slot the submitted DCB chunks live in (frames-ahead rings at
 * ctx +0x28 .. +0xe8, two original slots + the third), every 600 submits. */
static void dcb_where(Ctx *c) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("TLG_DCB_WHERE"); on = e && *e == '1'; }
    if (!on) return;
    static uint64_t hits[6][3], outside, submits, chunks;
    static const unsigned offs[5] = {0x28, 0x58, 0x88, 0xb8, 0xe8};
    const unsigned char *ctx = (const unsigned char *)(uintptr_t)c->r12;
    const int32_t count = *(int32_t *)(uintptr_t)(c->rbp - 0x38);
    for (int i = 0; i < count && i < 512; ++i) {
        const uint64_t a = *(uint64_t *)(uintptr_t)(c->rbp - 0x1838 + (uint64_t)i * 8);
        int found = 0;
        for (unsigned r = 0; r < 5 && !found; ++r) {
            const uint64_t *base = (const uint64_t *)(ctx + offs[r]);
            const uint64_t sz = *(const uint32_t *)(ctx + offs[r] + 0x20);
            const uint64_t b[3] = {phys[r][0] ? phys[r][0] : base[0], phys[r][1] ? phys[r][1] : base[1], phys[r][2]};
            (void)base;
            for (unsigned k = 0; k < 3; ++k) if (b[k] && a >= b[k] && a < b[k] + sz) { ++hits[r][k]; found = 1; break; }
        }
        if (!found) ++outside;
        ++chunks;
    }
    if (++submits % 600 == 0) {
        printf("DCB where: %llu chunks;", (unsigned long long)chunks);
        for (unsigned r = 0; r < 5; ++r) printf(" ring+%#x %llu/%llu/%llu", offs[r], (unsigned long long)hits[r][0], (unsigned long long)hits[r][1], (unsigned long long)hits[r][2]);
        printf(" outside %llu\n", (unsigned long long)outside);
        memset(hits, 0, sizeof(hits)); outside = chunks = 0;
    }
}
int hook_frames_wait(Ctx *c) {
    if (!frames_on) return 0;
    dcb_diff(c);
    dcb_where(c);
    frames_ctx = c->r12; frames_labels = c->r13;
    c->rbx = *(uint64_t *)(uintptr_t)(c->r12 + 0x130) - 1;
    return 1;
}
/* 0x1f2808 .. 0x1f2941: the allocator slot switch, over three physical buffers. */
int hook_frames_rotate(Ctx *c) {
    if (!frames_on) return 0;
    static const unsigned offs[5] = {0x28, 0x58, 0x88, 0xb8, 0xe8};
    unsigned char *image = (unsigned char *)(uintptr_t)g_ib;
    unsigned char *ctx = (unsigned char *)(uintptr_t)c->r12;
    if (frames_ready < 0) {
        static const uint32_t pools[5] = {0xE0CA70, 0xE0CB30, 0xE0CA70, 0xE0CA70, 0xE0CB30};
        frames_ready = 1;
        uint64_t sum = 0;
        for (unsigned i = 0; i < 5; ++i) {
            const uint64_t sz = *(uint32_t *)(ctx + offs[i] + 0x20);
            const uint64_t addr = native_guest_call(g_ib + 0x59d50, g_ib + pools[i], sz, 0x400, 0x2e, 0, 0);
            if (!addr) { printf("Frames ahead: slot %u (%llu bytes) not allocated\n", i, (unsigned long long)sz); frames_ready = 0; break; }
            frames_third[i] = addr; sum += sz;
        }
        const char *copy = getenv("TLG_FRAMES_COPY");
        const unsigned before = image[0xF1BCC0];
        if (frames_ready && !(copy && *copy == '0')) image[0xF1BCC0] = 1;
        printf("Frames ahead: third slots %s (%.1f MB), DCB copy mode %u -> %u\n", frames_ready ? "ready" : "FAILED",
               sum / 1048576.0, before, (unsigned)image[0xF1BCC0]);
        /* The pool's own deferred frees (0x5ac50 into 0xE0CA70's ring; 0x196c30 pushes a mark at 0x196d4e and frees up
         * to the oldest one at 0x196d56): one mark outstanding = memory freed in frame N-1 goes back at the end of N,
         * while with two frames in flight the GPU may still read it (particle systems dropped on LOD changes: fire
         * vanished for a frame). One extra mark = one frame later (TLG_FRAMES_FREE_RING=1; did not fix the fire flicker). */
        const char *ring = getenv("TLG_FRAMES_FREE_RING");
        if (frames_ready && ring && *ring == '1') {
            native_guest_call(g_ib + 0x5ad00, g_ib + 0xE0CA70, 0, 0, 0, 0, 0);
            puts("Frames ahead: pool free ring one frame later");
        }
    }
    static int32_t active[5] = {-1, -1, -1, -1, -1};
    for (unsigned i = 0; i < 5; ++i) {
        unsigned char *a = ctx + offs[i];
        uint32_t *idx = (uint32_t *)(a + 0x28);
        uint64_t *base = (uint64_t *)a;
        const uint32_t next_idx = *idx ^ 1;
        if (frames_ready > 0 && active[i] < 0) { phys[i][0] = base[0]; phys[i][1] = base[1]; phys[i][2] = frames_third[i]; active[i] = (int32_t)(*idx & 1); }
        if (frames_ready > 0) { active[i] = (active[i] + 1) % 3; base[next_idx] = phys[i][active[i]]; }
        *idx = next_idx;
        *(uint64_t *)(a + 0x10) = base[next_idx];
        *(uint64_t *)(a + 0x18) = base[next_idx] + *(uint32_t *)(a + 0x20);
    }
    c->rcx = *(uint64_t *)(ctx + 0xe8 + 0x18);
    c->rax = *(uint64_t *)(image + 0xD9E058);
    return 1;
}
static void frames_free_held(void) {
    unsigned char *array = *(unsigned char **)frames_held;
    const int32_t count = *(int32_t *)(frames_held + 8);
    for (int32_t i = 0; i < count; ++i) {
        const int64_t index = *(int32_t *)(array + i * 16);
        native_guest_call(g_ib + 0x5a5e0, g_ib + 0xE0CA70 + index * 0xC0, *(uint64_t *)(array + i * 16 + 8), 0, 0, 0, 0);
    }
    if (array) native_guest_call(g_ib + 0x5b92c0, (uint64_t)(uintptr_t)array, 0, 0, 0, 0, 0);
    memset(frames_held, 0, sizeof(frames_held));
}
/* 0x196cb1 (before the game frees the new slot's items): swap that record with the one held back a frame. */
void hook_frames_free(Ctx *c) {
    if (!frames_on || frames_ready <= 0) return;
    unsigned char *list = (unsigned char *)(uintptr_t)c->r13;
    if (*(uint32_t *)(list + 4) == 0x10) { frames_free_held(); return; }
    const int32_t slot = *(int32_t *)(list + 8);
    unsigned char *record = list + 0x10 + (size_t)(1 - slot) * 24;
    unsigned char tmp[24];
    memcpy(tmp, record, 24); memcpy(record, frames_held, 24); memcpy(frames_held, tmp, 24);
}

/* 0x3ee160 (the late particle read, start of frame N): the control blocks were written by frame N-1's particle
 * chain; with two frames in flight that GPU work may not be done yet (particles flicker). TLG_FRAMES_PARTICLE_WAIT
 * =1 (default with frames ahead): wait here until the GPU finished frame N-1 ([ctx+0x130], the last submitted). */
#include <time.h>
#include <unistd.h>
static volatile uint32_t particle_chain_target; /* hook_particle_join: the latest frame's particle chain target */
static volatile int particle_chain_slot = -1;
void hook_frames_particles(Ctx *c) {
    (void)c;
    static int mode = -1;
    if (mode < 0) { const char *e = getenv("TLG_FRAMES_PARTICLE_WAIT"); mode = e ? atoi(e) : 2; }
    if (!frames_on || !mode || !frames_ctx || !frames_labels) return;
    if (mode == 4) {   /* mode 2's waits, then frame N-1's particle chain: its GPU label reaches the target its join recorded */
        void tlg_gpu_wait_processed(void); int tlg_acb_wait_submitted(int timeout_ms);
        tlg_gpu_wait_processed();
        (void)tlg_acb_wait_submitted(30);
        if (particle_chain_slot < 0) return;
        const uint64_t labels = *(volatile uint64_t *)(uintptr_t)(g_ib + 0xe17e80);
        volatile uint32_t *label = (volatile uint32_t *)(uintptr_t)(labels + (uint64_t)(int64_t)particle_chain_slot * 8);
        const uint32_t target = particle_chain_target;
        static uint64_t calls, waited, wait_ns;
        ++calls;
        if (*label < target) {
            struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
            for (int spin = 0; *label < target && spin < 5000; ++spin) usleep(20); /* bounded: ~100+ ms */
            clock_gettime(CLOCK_MONOTONIC, &b);
            ++waited; wait_ns += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec));
        }
        if (calls % 1200 == 0) {
            printf("Frames ahead: particle chain waits %llu of %llu, %.2f ms avg when waiting\n", (unsigned long long)waited,
                   (unsigned long long)calls, waited ? wait_ns / 1e6 / waited : 0.0);
            waited = calls = wait_ns = 0;
        }
        return;
    }
    if (mode == 6) {   /* diagnostic: are the late-read count targets [[p+0xe8]+8] inside a ring slot (DCB memory)? */
        static uint64_t frames6, in_ring, outside, systems;
        unsigned char *ctx = (unsigned char *)(uintptr_t)frames_ctx;
        static const unsigned offs[5] = {0x28, 0x58, 0x88, 0xb8, 0xe8};
        for (unsigned t = 0; t < 2; ++t) {
            struct { int32_t a, b; uint64_t table; } it = {0, 0, g_ib + 0x7d3eb10 + (t ? 0x290 : 0x260)};
            for (;;) {
                const uint64_t bucket = native_guest_call(g_ib + 0x2929f0, (uint64_t)(uintptr_t)&it, 0, 0, 0, 0, 0);
                if (!bucket || bucket == 0x28) break;
                for (uint64_t p = *(uint64_t *)(uintptr_t)(bucket + 0x30); p; p = *(uint64_t *)(uintptr_t)(p + 0xb0)) {
                    const uint64_t dst = *(uint64_t *)(uintptr_t)(p + 0xe8);
                    if (!dst) continue;
                    ++systems;
                    int hit = 0;
                    for (unsigned i = 0; i < 5 && !hit; ++i) {
                        const uint64_t *base = (const uint64_t *)(ctx + offs[i]);
                        const uint64_t sz = *(const uint32_t *)(ctx + offs[i] + 0x20);
                        const uint64_t b3 = frames_ready > 0 ? frames_third[i] : 0;
                        for (unsigned k = 0; k < 3; ++k) {
                            const uint64_t b = k < 2 ? base[k] : b3;
                            if (b && dst >= b && dst < b + sz) { hit = (int)(i + 1); break; }
                        }
                    }
                    if (hit) ++in_ring; else ++outside;
                    static uint64_t per_ring[6];
                    ++per_ring[hit];
                    if (++frames6 % 20000 == 0)
                        printf("Particle count targets: %llu systems, in ring %llu (0x28 %llu 0x58 %llu 0x88 %llu 0xb8 %llu 0xe8 %llu), outside %llu\n",
                               (unsigned long long)systems, (unsigned long long)in_ring, (unsigned long long)per_ring[1],
                               (unsigned long long)per_ring[2], (unsigned long long)per_ring[3], (unsigned long long)per_ring[4],
                               (unsigned long long)per_ring[5], (unsigned long long)outside);
                }
            }
        }
        mode = 2;   /* then behave as the default from here on? no: keep diagnosing every frame */
        mode = 6;
    }
    if (mode == 5) {   /* mode 2's waits; then mode 1's wait for frame N-1 only when this read lowers a particle system's
                        * draw count ([[p+0xe8]+8] <- [[p+0xf0]+4], 0x3f3ed0): frame N-1's draws may still read it */
        void tlg_gpu_wait_processed(void); int tlg_acb_wait_submitted(int timeout_ms);
        tlg_gpu_wait_processed();
        (void)tlg_acb_wait_submitted(30);
        static uint64_t calls5, hazards;
        static int zero_only = -1;
        if (zero_only < 0) { const char *z = getenv("TLG_PARTICLE_WAIT_ZERO"); zero_only = z && *z == '1'; }
        int hazard = 0;
        /* the patched 0x3ee160 calls 0x3edef0(0x7d3eb10): two tables (+0x260, +0x290) walked with the iterator
         * 0x2929f0 ({int, int, table}); each bucket's systems at +0x30, chained by +0xb0 */
        for (unsigned t = 0; t < 2 && !hazard; ++t) {
            struct { int32_t a, b; uint64_t table; } it = {0, 0, g_ib + 0x7d3eb10 + (t ? 0x290 : 0x260)};
            for (;;) {
                const uint64_t bucket = native_guest_call(g_ib + 0x2929f0, (uint64_t)(uintptr_t)&it, 0, 0, 0, 0, 0);
                if (!bucket || bucket == 0x28) break;
                for (uint64_t p = *(uint64_t *)(uintptr_t)(bucket + 0x30); p; p = *(uint64_t *)(uintptr_t)(p + 0xb0)) {
                    const uint64_t dst = *(uint64_t *)(uintptr_t)(p + 0xe8), src = *(uint64_t *)(uintptr_t)(p + 0xf0);
                    if (!dst) continue;
                    const int32_t now = *(volatile int32_t *)(uintptr_t)(dst + 8);
                    const int32_t next = src ? *(volatile int32_t *)(uintptr_t)(src + 4) : 0;
                    if (zero_only ? (next == 0 && now > 0) : next < now) { hazard = 1; break; }
                }
                if (hazard) break;
            }
        }
        ++calls5; hazards += hazard;
        if (calls5 % 1200 == 0) { printf("Frames ahead: particle count drops %llu of 1200 frames\n", (unsigned long long)hazards); hazards = 0; }
        if (!hazard) return;
    }
    if (mode == 2 || mode == 3) {   /* only the compute queue: everything handed to the GPU thread (3: only its
                                     * compute submissions), then its compute work done */
        void tlg_gpu_wait_processed(void); void tlg_gpu_wait_compute_processed(void); int tlg_acb_wait_submitted(int timeout_ms);
        static uint64_t n2, slow, ns2;
        struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
        if (mode == 3) tlg_gpu_wait_compute_processed(); else tlg_gpu_wait_processed();
        if (!tlg_acb_wait_submitted(30)) ++slow;
        clock_gettime(CLOCK_MONOTONIC, &b);
        ns2 += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec));
        if (++n2 % 1200 == 0) { printf("Frames ahead: compute wait %.2f ms avg, %llu timeouts\n", ns2 / 1e6 / 1200, (unsigned long long)slow); ns2 = 0; slow = 0; }
        return;
    }
    const int64_t target = *(int64_t *)(uintptr_t)(frames_ctx + 0x130);
    const int32_t idx = *(int32_t *)(uintptr_t)(frames_ctx + 0x124);
    volatile int64_t *label = (volatile int64_t *)(uintptr_t)(*(uint64_t *)(uintptr_t)frames_labels + (uint64_t)(int64_t)idx * 8);
    static uint64_t calls, waited, wait_ns;
    ++calls;
    if (*label < target) {
        struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
        while (*label < target) usleep(50);
        clock_gettime(CLOCK_MONOTONIC, &b);
        ++waited; wait_ns += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec));
    }
    if (calls % 1200 == 0) {
        printf("Frames ahead: particle read waits %llu of %llu, %.2f ms avg when waiting\n", (unsigned long long)waited,
               (unsigned long long)calls, waited ? wait_ns / 1e6 / waited : 0.0);
        waited = calls = wait_ns = 0; calls = 0;
    }
}

/* 0x1695f4 (L_1695e0 after its prologue, rbx = the object): the GPU label wait. For the particle manager at
 * 0x7d3cf10, called each frame from 0x3edef0 (measured 2026-12-01: every call returns to 0x3edf1f, none to the
 * other caller 0x3ee470; 0x3edef0 then walks the particle systems with 0x3f3ed0), it waits for the
 * particle chain kicked in this very frame: with two frames in flight a CPU-GPU sync every frame.
 * TLG_PARTICLE_JOIN (run_native.sh default 1 since 2026-11-30, owner play test OK): 0 = as the game, 1 = wait for the previous frame's target (a frame later), 2 = no wait
 * (diagnostic upper bound). Other objects: unchanged. Branch target 0x16962a = the epilogue. */
int hook_particle_join(Ctx *c) {
    static int mode = -1;
    if (mode < 0) { const char *e = getenv("TLG_PARTICLE_JOIN"); mode = e ? atoi(e) : 0; }
    if (c->rbx != g_ib + 0x7d3cf10) return 0;
    particle_chain_slot = *(volatile int32_t *)(uintptr_t)(c->rbx + 0x1b8c);
    particle_chain_target = *(volatile uint32_t *)(uintptr_t)(c->rbx + 0x1b88);
    if (!mode) return 0;
    if (mode == 2) return 1;
    if (mode == 3) { /* log: slot, target, label now (every 60 calls), behave as the game */
        static unsigned n;
        if (n++ % 60 == 0) {
            const uint64_t lb = *(volatile uint64_t *)(uintptr_t)(g_ib + 0xe17e80);
            const int32_t ix = *(volatile int32_t *)(uintptr_t)(c->rbx + 0x1b8c);
            printf("Particle join: slot %d target %u label %u\n", ix, *(volatile uint32_t *)(uintptr_t)(c->rbx + 0x1b88),
                   *(volatile uint32_t *)(uintptr_t)(lb + (uint64_t)(int64_t)ix * 8));
        }
        return 0;
    }
    const uint64_t labels = *(volatile uint64_t *)(uintptr_t)(g_ib + 0xe17e80);
    const int64_t idx = *(volatile int32_t *)(uintptr_t)(c->rbx + 0x1b8c);
    const uint32_t target = *(volatile uint32_t *)(uintptr_t)(c->rbx + 0x1b88);
    volatile uint32_t *label = (volatile uint32_t *)(uintptr_t)(labels + (uint64_t)idx * 8);
    static uint32_t previous; /* the target of the previous frame's join: one frame later */
    const uint32_t wait_for = previous;
    previous = target;
    while (*label < wait_for) usleep(20);
    return 1;
}
