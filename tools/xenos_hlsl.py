"""forever360 prototype: rewrite ps3recomp's decompiled RSX HLSL into the subset the console's shader compiler (xost,
through vulkan4xenon) takes, then compile it with glslang as rsx_shader_spirv.cpp does. The C version of the rewrite
lives in deps/ps3recomp/libs/video/rsx_hlsl_xenos.c; this is where its rules were worked out.

  - Register arrays (r[], h[], o[], v[], cc[]) indexed by constants become one variable per register, initialised as
    the decompiler's clearing loops did; the loops go.
  - Vertex constants: only those the program reads, gathered into vp_k[] in first-use order. The map (vp_k[i] =
    vp_c[map[i]]) is the first line, `// f360-vpmap: n0 n1 ...`, for the renderer to gather by.

    python -I tools/xenos_hlsl.py <in dir of NNNN.{vert,frag}.hlsl> <out dir> [glslangValidator]
"""
import re
import subprocess
import sys
from pathlib import Path

ARRAY_DECL = re.compile(r"float4\s+(r|h|o|v|cc)\[(\d+)\]\s*;")
INIT_LOOP = re.compile(r"\[unroll\]\s*for\s*\(int\s+(_\w+)\s*=\s*0\s*;\s*\1\s*<\s*\d+\s*;\s*\1\+\+\)\s*"
                       r"(\{[^{}]*\}|[^;]*;)")
INIT_ASSIGN = re.compile(r"(\w+)\[(_\w+)\]\s*=\s*([^;]+);")


def call_args(s, i):
    """s[i] is just past '(': the comma-separated top-level arguments and the index past the closing ')'."""
    args, depth, start = [], 0, i
    while True:
        c = s[i]
        if c in "([":
            depth += 1
        elif c in ")]":
            if depth == 0:
                args.append(s[start:i].strip())
                return args, i + 1
            depth -= 1
        elif c == "," and depth == 0:
            args.append(s[start:i].strip())
            start = i + 1
        i += 1


TEX_DECL = re.compile(r"(Texture2D|TextureCube|Texture3D)\s+rsx_tex(\d+)\s*:\s*register\(t\d+\);")
TEX_USE = re.compile(r"rsx_tex(?:\[(\d+)\]|(\d+))\.(Sample|SampleLevel|SampleBias)\(")
SAMPLER_KIND = {"Texture2D": ("sampler2D", "tex2D", 2), "TextureCube": ("samplerCUBE", "texCUBE", 3),
                "Texture3D": ("sampler3D", "tex3D", 3)}


def combine_samplers(hlsl):
    """Separate Texture + SamplerState (unit n with sampler n) become DX9 combined samplers, which glslang turns into
    combined image samplers, the only kind xost takes."""
    kinds = {int(m.group(2)): m.group(1) for m in TEX_DECL.finditer(hlsl)}
    array = "Texture2D    rsx_tex[16] : register(t0);" in hlsl
    used = set()
    out, pos = [], 0
    for m in TEX_USE.finditer(hlsl):
        if m.start() < pos:
            continue
        unit = int(m.group(1) or m.group(2))
        args, end = call_args(hlsl, m.end())
        kind = kinds.get(unit, "Texture2D")
        stype, fn, dims = SAMPLER_KIND[kind]
        used.add(unit)
        coord = args[1]
        if m.group(3) == "Sample":
            call = f"{fn}(rsx_c{unit}, {coord})"
        else:
            suffix = "lod" if m.group(3) == "SampleLevel" else "bias"
            pad = "float4((" + coord + ")" + (", 0.0, " if dims == 2 else ", ") + args[2] + ")"
            call = f"{fn}{suffix}(rsx_c{unit}, {pad})"
        out.append(hlsl[pos:m.start()])
        out.append(call)
        pos = end
    out.append(hlsl[pos:])
    hlsl = "".join(out)
    if "rsx_tex" in hlsl.replace("rsx_tex_", "") and re.search(r"rsx_tex(\[\d+\]|\d+)\.", hlsl):
        raise ValueError("a texture call the rewrite doesn't know")
    decls = "".join(f"{SAMPLER_KIND[kinds.get(u, 'Texture2D')][0]} rsx_c{u} : register(s{u});\n" for u in sorted(used))
    hlsl = TEX_DECL.sub("", hlsl)
    if array:
        hlsl = hlsl.replace("Texture2D    rsx_tex[16] : register(t0);\n", "")
    hlsl = re.sub(r"SamplerState rsx_samp\[16\] : register\(s0\);\n?", decls, hlsl)
    return hlsl


def xenos(hlsl, stage):
    inits = {}
    if stage == "frag":
        hlsl = combine_samplers(hlsl)
    def drop_loop(m):
        for name, _, value in INIT_ASSIGN.findall(m.group(2)):
            inits[name] = value.strip()
        return ""
    hlsl = INIT_LOOP.sub(drop_loop, hlsl)
    arrays = {m.group(1) for m in ARRAY_DECL.finditer(hlsl)}
    used = {a: set() for a in arrays}
    if arrays:
        hlsl = ARRAY_DECL.sub(lambda m: f"@DECL_{m.group(1)}@", hlsl)   # declarations out of the way first
        pat = re.compile(r"\b(" + "|".join(sorted(arrays)) + r")\[(\d+)\]")
        for m in pat.finditer(hlsl):
            used[m.group(1)].add(int(m.group(2)))
        hlsl = pat.sub(lambda m: f"{m.group(1)}_{m.group(2)}", hlsl)
        if re.search(r"\b(" + "|".join(sorted(arrays)) + r")\[", hlsl):
            raise ValueError("a register array indexed by a variable")
        def decl(m):
            name = m.group(1)
            value = inits.get(name, "(float4)0")
            return " ".join(f"float4 {name}_{i} = {value};" for i in sorted(used[name]))
        hlsl = re.sub(r"@DECL_(\w+)@", decl, hlsl)
    vpmap = []
    if stage == "vert" and "vp_c[" in hlsl:
        hlsl = hlsl.replace("float4 vp_c[512];", "@VPDECL@")
        idx = {}
        def k(m):
            n = int(m.group(1))
            if n not in idx:
                idx[n] = len(vpmap)
                vpmap.append(n)
            return f"vp_k[{idx[n]}]"
        hlsl = re.sub(r"\bvp_c\[(\d+)\]", k, hlsl)
        if "vp_c[" in hlsl:
            raise ValueError("relative constant addressing")
        hlsl = hlsl.replace("@VPDECL@", f"float4 vp_k[{max(1, len(vpmap))}];")
        hlsl = "// f360-vpmap: " + " ".join(map(str, vpmap)) + "\n" + hlsl
    return hlsl


def main():
    src, out = Path(sys.argv[1]), Path(sys.argv[2])
    glslang = sys.argv[3] if len(sys.argv) > 3 else str(Path(__file__).parent.parent / "deps/glslang-install/bin/glslangValidator.exe")
    out.mkdir(parents=True, exist_ok=True)
    for f in sorted(src.glob("*.hlsl")):
        stage = f.name.split(".")[1]
        try:
            h = xenos(f.read_text(), stage)
        except ValueError as e:
            print(f"{f.name}: {e}")
            continue
        o = out / f.name
        o.write_text(h)
        cmd = [glslang, "-D", "--hlsl-dx9-compatible", "-V", "-e", "main", "-S", stage, "--target-env", "vulkan1.0", "--amb", "--aml",
               "--stb", "16", "--ssb", "16", "-P#define RSX_FRAGCOORD_W_IS_RCP 1", "-o", str(out / (f.stem + ".spv"))]
        if stage == "vert":
            cmd.insert(1, "--iy")
        cmd.append(str(o))
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print(f"{f.name}: glslang failed: {(r.stdout + r.stderr).strip()[:400]}")


main()
