/* forever360 console: rsx_hlsl_to_spirv (deps/ps3recomp/libs/video/rsx_shader_spirv.h) from the shader pack the PC
 * build converted (tools/make_shader_pack.py: FNV-1a 64 of the key -- the stage, 'x' vertex or 'y' fragment, then the
 * Xenos-mode HLSL -- to SPIR-V). The console runs no glslang; vulkan4xenon finds each module's Xenos container in
 * the bundle compiled with it (work/shaders/console/f360_bundle.c), so it runs no xost for them either.
 *
 * A program the pack lacks draws nothing. Its HLSL goes into shader_misses.txt beside the XEX, once a program, so a
 * later pack can hold it: run the PC build over the same scene and remake the pack, or add the file's keys. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ps3emu/ps3types.h"

typedef struct { uint64_t key; uint32_t words; const uint32_t* spirv; } F360ShaderPackEntry;
extern const uint32_t f360_shader_pack_count;
extern const F360ShaderPackEntry f360_shader_pack[];

/* vulkan4xenon refers to its bundle weakly (src/shader.c), and f360_bundle.c sits in the f360_rt archive, so with no
 * strong reference the linker left it out: through hw04 v4x_shader_bundle was NULL and the console ran xost on every
 * module ("vulkan4xenon: compiled SPIR-V ..."). This file is always linked (the backend calls rsx_hlsl_to_spirv), so
 * referring to the bundle here pulls it in. */
#include "vulkan4xenon.h"
extern const V4xShaderBundle v4x_shader_bundle;
const V4xShaderBundle* volatile f360_shader_bundle_ref = &v4x_shader_bundle;

int rsx_hlsl_to_spirv_available(void)
{
    static int logged;
    if (!logged) {
        logged = 1;
        fprintf(stderr, "[shader pack] %u programs; vulkan4xenon bundle %u containers\n",
                (unsigned)f360_shader_pack_count, (unsigned)f360_shader_bundle_ref->count);
    }
    return 1;
}
void rsx_hlsl_to_spirv_set_xenos(int on) { (void)on; }   /* the pack is Xenos mode's */

static uint64_t fnv1a(uint64_t h, const unsigned char* p, size_t n)
{
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001B3ull; }
    return h;
}

static void note_miss(uint64_t key, const char* hlsl, int stage)
{
    static uint64_t seen[64];
    static unsigned nseen;
    for (unsigned i = 0; i < nseen; i++) if (seen[i] == key) return;
    if (nseen < 64) seen[nseen++] = key;
    fprintf(stderr, "[shader pack] miss: %s program %016llX (not in the pack; it draws nothing)\n",
            stage ? "fragment" : "vertex", (unsigned long long)key);
    FILE* f = fopen("shader_misses.txt", "a");
    if (!f) return;
    fprintf(f, "==== %016llX %c\n%s\n", (unsigned long long)key, stage ? 'y' : 'x', hlsl);
    fclose(f);
}

int rsx_hlsl_to_spirv(const char* hlsl, int stage, u32* words, u32 max_words, u32* out_words, char* log,
                      u32 log_size)
{
    if (out_words) *out_words = 0;
    if (!hlsl || !words || !out_words) return -1;
    const unsigned char tag = (unsigned char)('x' + stage);
    const uint64_t key = fnv1a(fnv1a(0xCBF29CE484222325ull, &tag, 1), (const unsigned char*)hlsl, strlen(hlsl));
    uint32_t lo = 0, hi = f360_shader_pack_count;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        if (f360_shader_pack[mid].key < key) lo = mid + 1; else hi = mid;
    }
    if (lo < f360_shader_pack_count && f360_shader_pack[lo].key == key && f360_shader_pack[lo].spirv) {
        const F360ShaderPackEntry* e = &f360_shader_pack[lo];
        if (e->words > max_words) { if (log && log_size) snprintf(log, log_size, "pack entry too big"); return -1; }
        memcpy(words, e->spirv, (size_t)e->words * 4u);
        *out_words = e->words;
        return 0;
    }
    note_miss(key, hlsl, stage);
    if (log && log_size) snprintf(log, log_size, "program %016llX not in the shader pack", (unsigned long long)key);
    return -1;
}

void rsx_hlsl_to_spirv_cache_stats(void* out) { if (out) memset(out, 0, 12); }
void rsx_hlsl_to_spirv_cache_reset(void) {}
