/* out/image_patched.bin + the native resolution patch (any preset: the live sites are read at run
 * time) -> out/image_native.bin; prints the sites "offset length". LOCAL ONLY. */
#include "iss_native_resolution.h"
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    unsigned char *img = malloc((size_t)n); if (fread(img, 1, (size_t)n, f) != (size_t)n) return 1; fclose(f);
    IssNativeConfig c = {2, 100, 1, 0};
    if (!iss_native_apply(img, (uint64_t)n, "CUSA00004", "01.07", c)) { fprintf(stderr, "apply failed\n"); return 1; }
    f = fopen(argv[2], "wb"); fwrite(img, 1, (size_t)n, f); fclose(f);
    FILE *s = fopen(argv[3], "w");
    for (unsigned i = 0; i < ISS_NATIVE_SITE_COUNT; ++i) fprintf(s, "%x %x\n", iss_native_sites[i].offset, iss_native_sites[i].length);
    fclose(s);
    return 0;
}
