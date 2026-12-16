// forever360: programs a console run found missing from its shader pack (tools/misses_split.py's <hash>.<x|y>.hlsl),
// translated to SPIR-V through the PC renderer's own rsx_hlsl_to_spirv in Xenos mode and written to a
// PS3RECOMP_SPIRV_CACHE folder, the form tools/make_shader_pack.py packs: the same glslang, options and key as a PC
// run over that scene would have produced.
//   hlsl_cache.exe <cache dir> <file.hlsl>...
#include "rsx_shader_spirv.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
    if (argc < 3) { std::fprintf(stderr, "usage: hlsl_cache <cache dir> <file.hlsl>...\n"); return 2; }
#ifdef _WIN32
    _putenv_s("PS3RECOMP_SPIRV_CACHE", argv[1]);
#else
    setenv("PS3RECOMP_SPIRV_CACHE", argv[1], 1);
#endif
    rsx_hlsl_to_spirv_set_xenos(1);
    static u32 words[1u << 20];
    int fails = 0;
    for (int i = 2; i < argc; i++) {
        FILE* f = std::fopen(argv[i], "rb");
        if (!f) { std::fprintf(stderr, "%s: can't open\n", argv[i]); fails++; continue; }
        std::string text;
        char buf[65536];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        std::fclose(f);
        const char* name = std::strrchr(argv[i], '\\');
        const char* name2 = std::strrchr(argv[i], '/');
        if (!name || (name2 && name2 > name)) name = name2;
        name = name ? name + 1 : argv[i];
        const int stage = std::strstr(name, ".x.hlsl") ? RSX_SHADER_STAGE_VERTEX : RSX_SHADER_STAGE_FRAGMENT;
        u32 nwords = 0;
        char log[4096] = { 0 };
        if (rsx_hlsl_to_spirv(text.c_str(), stage, words, sizeof words / sizeof words[0], &nwords, log, sizeof log)) {
            std::printf("%s: FAILED %s\n", name, log);
            fails++;
        } else {
            std::printf("%s: %u words\n", name, nwords);
        }
    }
    return fails ? 1 : 0;
}
