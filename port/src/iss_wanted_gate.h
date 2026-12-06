/* SPDX-License-Identifier: GPL-2.0-or-later
 * The black city fix, narrow mode (after HayatoG/iss_pc 98f295b, iss_tod_watch.h; layout from
 * Liondarkz/issn_pc): instead of patching the game so that NO world section waits for its Blu-ray
 * install package (the old global patch, which left the intro's roof hatch closed: Delsin's way into
 * the building where he meets Betty), a thread clears the wait of the WANTED time of day's section
 * only, once a second, as a PS4 has it once the install finished.
 *
 * Layout (CUSA00223/CUSA00004 1.07, checked by the caller through the code bytes at 0x3c3bf0):
 * time-of-day state image+0x7f8e800 {current, fallback, wanted id; table count +0x30, buckets +0x38;
 * node {+8 id, +0x10 object, +0x18 next}; name object+0x28 -> +0x58}; world name
 * *(image+0x7f111e0+0x1c0a0)+2; section table image+0x7d37610 (997 buckets at +0x198, node {next,
 * hash, +0x10 index<<8}; objects +0xc8, count +0xd0; flags object+0x44, wait +0x3c and +0x46).
 * Reads go through mach_vm_read_overwrite, so a stale pointer cannot fault. */
#ifndef ISS_WANTED_GATE_H
#define ISS_WANTED_GATE_H
#include <ctype.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

static uintptr_t wg_image;
static int wg_read(uint64_t address, void *out, size_t size) {
    if (address < 0x10000 || address >= (1ull << 47)) return 0;
    mach_vm_size_t got = 0;
    return mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)address, size, (mach_vm_address_t)(uintptr_t)out, &got) ==
               KERN_SUCCESS && got == size;
}
static uint64_t wg_u64(uint64_t a) { uint64_t v = 0; return wg_read(a, &v, 8) ? v : 0; }
static uint32_t wg_u32(uint64_t a) { uint32_t v = 0; return wg_read(a, &v, 4) ? v : 0; }
static void wg_text(uint64_t p, char *out, size_t size) {
    size_t i = 0;
    for (; p && i + 1 < size; ++i) {
        char c;
        if (!wg_read(p + i, &c, 1) || !c) break;
        out[i] = (c >= 0x20 && c < 0x7f) ? c : '?';
    }
    out[i] = 0;
}
static void wg_name(uint64_t obj, char *out, size_t size) {
    out[0] = 0;
    const uint64_t data = obj ? wg_u64(obj + 0x28) : 0;
    if (data) wg_text(wg_u64(data + 0x58), out, size);
}
/* The wanted time of day's section: object and flags; 0 when not in the table. */
static int wg_section(const char *tod, char *section, size_t size, uint64_t *object, uint8_t flags[4]) {
    char world[64];
    wg_text(wg_u64(wg_image + 0x7f111e0 + 0x1c0a0) + 2, world, sizeof(world));
    snprintf(section, size, "%s_x_%s", world, tod);
    uint64_t h = 0;
    for (const char *c = section; *c; ++c) h = h * 101 + (uint64_t)tolower((unsigned char)*c);
    const uint64_t table = wg_image + 0x7d37610;
    uint64_t node = wg_u64(table + 0x198 + 8ull * ((uint32_t)(h ^ (h >> 32)) % 997u));
    for (int g = 0; node && g < 256 && wg_u64(node + 8) != h; ++g) node = wg_u64(node);
    if (!node || wg_u64(node + 8) != h) return 0;
    int16_t raw = 0;
    wg_read(node + 0x10, &raw, 2);
    const int index = raw >> 8;
    const uint32_t count = wg_u32(table + 0xd0);
    const uint64_t array = wg_u64(table + 0xc8);
    *object = (array && index >= 0 && (uint32_t)index < count) ? wg_u64(array + 8ull * (uint32_t)index) : 0;
    memset(flags, 0, 4);
    if (*object) wg_read(*object + 0x44, flags, 4);
    return 1;
}
static void *wg_thread(void *unused) {
    (void)unused;
    for (int seconds = 0;; sleep(1), ++seconds) {
        const uint64_t s = wg_image + 0x7f8e800;
        const uint64_t wanted = wg_u64(s + 0x10);
        if (!wanted) continue;
        char wanted_name[64] = "";
        const uint32_t count = wg_u32(s + 0x30);
        const uint64_t buckets = wg_u64(s + 0x38);
        for (uint32_t b = 0; buckets && count <= 65536 && b < count && !wanted_name[0]; ++b)
            for (uint64_t node = wg_u64(buckets + 8ull * b), g = 0; node && g < 64; node = wg_u64(node + 0x18), ++g)
                if (wg_u64(node + 8) == wanted) { wg_name(wg_u64(node + 0x10), wanted_name, sizeof(wanted_name)); break; }
        if (!wanted_name[0]) continue;
        char section[160];
        uint64_t object = 0;
        uint8_t flags[4];
        if (!wg_section(wanted_name, section, sizeof(section), &object, flags) || !object) continue;
        /* installed (PlayGo locus 3 at +0x44) but still waiting for its install package (+0x46, from +0x3c) */
        if (flags[0] == 3 && flags[2] == 1 && flags[3] == 0) {
            const int32_t zero = 0;
            const uint8_t no = 0;
            memcpy((void *)(uintptr_t)(object + 0x3c), &zero, 4);
            memcpy((void *)(uintptr_t)(object + 0x46), &no, 1);
            printf("Black city fix: section '%s' waited for its install package: wait cleared (%d s)\n", section, seconds);
            fflush(stdout);
        }
    }
    return NULL;
}
static void iss_wanted_gate_start(void *image_base) {
    wg_image = (uintptr_t)image_base;
    pthread_t t;
    if (!pthread_create(&t, NULL, wg_thread, NULL)) pthread_detach(t);
}
/* ISS_INSTALL_GATE_FIX: unset or "wanted" = this narrow mode (2), "all" or "1" = the old global patch
 * (1), "0" = off. */
static int iss_install_gate_mode(void) {
    const char *v = getenv("ISS_INSTALL_GATE_FIX");
    if (!v || !*v || !strcmp(v, "wanted")) return 2;
    return strcmp(v, "0") ? 1 : 0;
}
#endif
