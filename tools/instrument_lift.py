"""Copies one lifted chunk with an entry check at the top of every lifted function (debug builds only).

usage: python -I tools/instrument_lift.py <in.cpp> <out.cpp>

Every lifted function opens with PPU_MM_SNAP; the copy redefines it to call f360_entry_check(ctx, __func__) first
(pc/main.cpp, F360_ENTRY_CHECK builds). Bytes are copied as they are (the lift has cp1252 comments).
"""
import sys

src, dst = sys.argv[1:3]
data = open(src, "rb").read()
old = b"#define PPU_MM_SNAP const ppu_mm _mm = ppu_mm_take(); (void)_mm;"
new = (b'extern "C" void f360_entry_check(ppu_context* ctx, const char* fn);\n'
       b"#define PPU_MM_SNAP f360_entry_check(ctx, __func__); const ppu_mm _mm = ppu_mm_take(); (void)_mm;")
if data.count(old) != 1:
    sys.exit(f"{src}: expected one PPU_MM_SNAP definition, found {data.count(old)}")
open(dst, "wb").write(data.replace(old, new))
