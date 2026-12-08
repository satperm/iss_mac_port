// SPDX-License-Identifier: GPL-2.0-or-later
/* Cutscene skip (owner, 2026-12-07). The story cutscenes are movies (art/movies/cutscene/NAME.bsf,
 * H.264) played by the game's movie system (movie.cpp). Their files are read ahead by up to
 * ~19 MB, so ending the file reads does not end the movie: the skip asks the game's own movie
 * Stop, the call it makes itself when a new movie replaces a playing one.
 *
 * In this eboot (offsets in the image):
 *   0x01d1faa0  movie manager; the movies of state s are a list at +0x88+s*16 (head), linked by
 *               movie+0x28; the manager's recursive mutex at 0x01d1fab0 (initialised once the
 *               flag at 0x01d1fabc is set)
 *   0x0028a5c0  Stop(movie): marks it aborted (+0x26d8 = 0x80820012) and moves it to state 5
 *               (stopping) or 8 (finished); the decoder thread then ends as at the last frame
 *   movie+0x38  state (2 playing, 3 waiting for data, 4 paused, 5/6 stopping, 8 finished)
 *   movie+0x40  name (a counted string: the characters from +2), movie+0x54 folder (3 = cutscene)
 * The title menu's background loop (v_vor_opening_no_text) and the upgrade menu's power previews
 * (v_preview_powerk_*) are in the same folder: never stopped, no notice. */
#include "runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include <stdlib.h>

enum {
    MOVIE_MANAGER = 0x01d1faa0, MOVIE_MUTEX = 0x01d1fab0, MOVIE_MUTEX_READY = 0x01d1fabc,
    MOVIE_STOP = 0x0028a5c0, STATE_LISTS = 0x88, NEXT = 0x28, STATE = 0x38, NAME = 0x40,
    FOLDER = 0x54, FOLDER_CUTSCENE = 3,
};
static _Atomic(unsigned char *) image;

void runtime_cutscene_attach(unsigned char *base) { atomic_store(&image, base); }

/* TLG_SKIP_CUTSCENE_MENU=1 (tests only): the title menu's loop counts as a cutscene, so the skip
 * can be tried without playing to a story cutscene. */
static int menu_too(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("TLG_SKIP_CUTSCENE_MENU"); v = e && e[0] == '1'; }
    return v;
}
typedef int32_t (ABI *MutexFn)(void *);
typedef void (ABI *StopFn)(void *);
static uint64_t rd64(uintptr_t p) { uint64_t v; memcpy(&v, (const void *)p, 8); return v; }
static uint32_t rd32(uintptr_t p) { uint32_t v; memcpy(&v, (const void *)p, 4); return v; }
static int plausible(uintptr_t p) { return p >= 0x1000000ull && p < 0x10000000000ull && !(p & 7); }

/* Copies the movie's name (empty when it cannot be read). */
static void movie_name(uintptr_t movie, char *out, size_t size) {
    out[0] = 0;
    const uintptr_t s = (uintptr_t)rd64(movie + NAME);
    if (!plausible(s)) return;
    size_t i = 0;
    for (const char *c = (const char *)(s + 2); i + 1 < size && c[i] >= 0x20 && c[i] < 0x7f; ++i) out[i] = c[i];
    out[i] = 0;
}

/* Finds the story cutscenes that play (or wait for data, or are paused) and, with stop, stops
 * them. Called on a guest thread (the pad read). Returns how many; first_name gets the first's. */
int runtime_cutscene_find(int stop_them, char *first_name, size_t size) {
    unsigned char *base = atomic_load(&image);
    if (first_name && size) first_name[0] = 0;
    if (!base || !base[MOVIE_MUTEX_READY]) return 0;
    const MutexFn lock = (MutexFn)runtime_mutex_resolve("9UK1vLZQft4#libkernel");
    const MutexFn unlock = (MutexFn)runtime_mutex_resolve("tn3VlD0hG60#libkernel");
    if (!lock || !unlock) return 0;
    const StopFn stop = (StopFn)(void *)(base + MOVIE_STOP);
    void *mutex = base + MOVIE_MUTEX;
    int stopped = 0;
    if (lock(mutex) != 0) return 0;
    uintptr_t found[8]; int n = 0;
    for (int state = 2; state <= 4; ++state) {
        uintptr_t m = (uintptr_t)rd64((uintptr_t)base + MOVIE_MANAGER + STATE_LISTS + (uintptr_t)state * 16);
        for (int guard = 0; plausible(m) && guard < 64 && n < 8; ++guard, m = (uintptr_t)rd64(m + NEXT)) {
            if (rd32(m + FOLDER) != FOLDER_CUTSCENE || rd32(m + STATE) != (uint32_t)state) continue;
            char name[96];
            movie_name(m, name, sizeof(name));
            if ((strstr(name, "opening_no_text") || strstr(name, "_preview_")) && !menu_too()) continue;
            if (!n && first_name && size) snprintf(first_name, size, "%s", name);
            found[n++] = m;
        }
    }
    for (int i = 0; i < n; ++i) { if (stop_them) stop((void *)found[i]); ++stopped; }
    unlock(mutex);
    return stopped;
}
