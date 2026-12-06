/* Applies the port's default performance patches (src/iss_perf_patches.h) to the image the lifter reads.
 * usage: prepatch [--boot] <image.bin | boot-linked.bin> <image_patched.bin> [image.bin out]
 * --boot: the input is out/boot-linked.bin; the image is its last u64@8 bytes (written to argv[4] if given).
 * Env as run_macos.sh sets it for players (TLG_PARTICLE_LATE_READ=1, TLG_PARTICLE_LIGHT_ONE_SUBMIT=1). */
#include "iss_perf_patches.h"
int main(int argc, char **argv) {
    int boot = argc > 1 && !strcmp(argv[1], "--boot");
    if (boot) { ++argv; --argc; }
    if (argc < 3) return 2;
    FILE *f = fopen(argv[1], "rb"); if (!f) return 1; fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    unsigned char *img = malloc((size_t)n); if (fread(img, 1, (size_t)n, f) != (size_t)n) return 1; fclose(f);
    if (boot) {
        uint64_t size; memcpy(&size, img + 8, 8);
        if (n < 16 || size > (uint64_t)n - 16) { fprintf(stderr, "prepatch: not a boot-linked image\n"); return 1; }
        memmove(img, img + n - (long)size, (size_t)size); n = (long)size;
        if (argc > 3) { FILE *o = fopen(argv[3], "wb"); if (!o) return 1; fwrite(img, 1, (size_t)n, o); fclose(o); }
    }
    iss_perf_patches(img, (uint64_t)n);
    {   /* probe.c install_iss_install_gate (Black city fix, default on): xor eax,eax at 0x3c3bf5 */
        static const unsigned char before[] = {0x66,0x41,0x8b,0x46,0x24, 0x66,0xc1,0xf8,0x08, 0x98};
        static const unsigned char after[] = {0x31, 0xc0, 0x0f, 0x1f, 0x00};
        const char *gate = getenv("ISS_INSTALL_GATE_FIX"); /* iss_wanted_gate.h: only "all"/"1" patches the code */
        if (!gate || !*gate || !strcmp(gate, "wanted") || !strcmp(gate, "0")) puts("Black city fix: narrow mode (no code patch)");
        else if (!memcmp(img + 0x3c3bf0, before, sizeof(before))) { memcpy(img + 0x3c3bf0 + 5, after, sizeof(after)); puts("Black city fix applied"); }
        else puts("Black city fix: code differs");
    }
    f = fopen(argv[2], "wb"); fwrite(img, 1, (size_t)n, f); fclose(f);
    return 0;
}
