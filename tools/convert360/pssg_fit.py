"""pssg_fit: Journey's textures sized for the Xbox 360's memory (360convert's step 2).

Journey loads every wad at boot (Data/Wads, 101 PSSG files: ~120 MB of textures) and keeps them in RSX local memory.
The 360 has 512 MB in all, and the re-host holds each texture twice: the game's copy in guest memory and
vulkan4xenon's image of it. Measured on the test host (2026-12-17, F360_MEMMAP): 146 MB of main memory and 196 MB of
RSX local memory with data at the title, against the ~330 MB forever360's console had for the game and its textures.

So every large block-compressed texture loses its top mip level: the next level becomes its top, with width, height,
the mip count and the data block's size following, and every enclosing node's size shrinking with it. A texture
qualifies when it is DXT1/3/5, its larger side is at least 1024, it has a level below the top, and its data is
exactly the mip chain those properties describe. Menu, title and HUD art and the story murals keep their full size.

A PSSG file: "PSSG", the size of the rest, the schema (node and property names with their indices), then nodes:
index, size of the rest (props and children), size of the props, props (index, length, value), children or raw data.
Big-endian throughout. The .gz files keep their original gzip header (name and time); only the deflate data and the
trailer change.
"""
import gzip
import os
import struct
import zlib

KEEP_IDS = ("Menu", "Font", "Title", "EULA", "Hud", "Loading", "Subtitle", "Crosshair", "Nametag", "Ancestor",
            "Symbol", "Logo")
KEEP_FILES = ("Hud_", "EULA_", "Menu_", "Font", "Title", "JourneyTitle", "Subtitle", "Crosshair", "Paintings")
MIN_LARGER_SIDE = 1024
BLOCK_BYTES = {"dxt1": 8, "dxt3": 16, "dxt5": 16}


def _u32(b, o):
    return struct.unpack_from(">I", b, o)[0]


def _schema(b):
    if b[:4] != b"PSSG":
        return None
    nobj = _u32(b, 12)
    o = 16
    names, props = {}, {}
    for _ in range(nobj):
        idx, ln = struct.unpack_from(">II", b, o)
        o += 8
        names[idx] = b[o:o + ln].decode("latin1")
        o += ln
        pc = _u32(b, o)
        o += 4
        for _ in range(pc):
            pi, pl = struct.unpack_from(">II", b, o)
            o += 8
            props[pi] = b[o:o + pl].decode("latin1")
            o += pl
    return names, props, o


def _node_list(b, o, end, names):
    """True when [o, end) is a run of well-formed nodes (else it is a node's raw data)."""
    while o < end:
        if o + 12 > end:
            return False
        nid, nsz, psz = struct.unpack_from(">III", b, o)
        if nid not in names or o + 8 + nsz > end or psz + 4 > nsz:
            return False
        o += 8 + nsz
    return o == end


def _props(b, o, end, props):
    """{name: (value offset, length)} of the props in [o, end)."""
    out = {}
    while o < end:
        pi, pl = struct.unpack_from(">II", b, o)
        out[props.get(pi, "?")] = (o + 8, pl)
        o += 8 + pl
    return out


def _chain_bytes(w, h, levels, block):
    total = 0
    for _ in range(levels):
        total += ((w + 3) // 4) * ((h + 3) // 4) * block
        w, h = max(1, w >> 1), max(1, h >> 1)
    return total


def fit(b, file_name=""):
    """b (a PSSG file's bytes) with the qualifying textures' top levels dropped: (new bytes, textures, bytes saved)."""
    sch = _schema(b)
    if not sch or any(file_name.startswith(k) for k in KEEP_FILES):
        return b, 0, 0
    names, props, root = sch
    cuts = []        # (offset, length)
    patches = {}     # offset -> new u32
    shrink = {4: 0}  # offset of a size field -> bytes taken off (4: the file's own size)

    def walk(o, end, size_fields):
        while o < end:
            nid, nsz, psz = struct.unpack_from(">III", b, o)
            name = names[nid]
            body, pend, nend = o + 8, o + 12 + psz, o + 8 + nsz
            if name == "TEXTURE":
                tex(o, pend, nend, size_fields + [o + 4])
            elif nend >= pend + 12 and _node_list(b, pend, nend, names):
                walk(pend, nend, size_fields + [o + 4])
            o = nend

    def tex(o, pend, nend, size_fields):
        p = _props(b, o + 12, pend, props)
        def num(k):
            return _u32(b, p[k][0]) if k in p and p[k][1] == 4 else None
        def text(k):
            if k not in p or p[k][1] < 4:
                return ""
            vo, vl = p[k]
            return b[vo + 4:vo + 4 + min(_u32(b, vo), vl - 4)].decode("latin1", "replace")
        w, h, mips, blocks = num("width"), num("height"), num("numberMipMapLevels"), num("imageBlockCount")
        fmt, tid = text("texelFormat"), text("id")
        if fmt not in BLOCK_BYTES or not w or not h or not mips or blocks != 1 or max(w, h) < MIN_LARGER_SIDE:
            return
        if any(tid.startswith(k) for k in KEEP_IDS):
            return
        # one TEXTUREIMAGEBLOCK with one TEXTUREIMAGEBLOCKDATA holding the whole chain (numberMipMapLevels + 1 levels)
        if not _node_list(b, pend, nend, names):
            return
        kid = pend
        nid, nsz, psz = struct.unpack_from(">III", b, kid)
        if names[nid] != "TEXTUREIMAGEBLOCK" or kid + 8 + nsz != nend:
            return
        kp = _props(b, kid + 12, kid + 12 + psz, props)
        if "size" not in kp or kp["size"][1] != 4:
            return
        dat = kid + 12 + psz
        did, dsz, dpsz = struct.unpack_from(">III", b, dat)
        if names[did] != "TEXTUREIMAGEBLOCKDATA" or dat + 8 + dsz != nend:
            return
        raw, raw_len = dat + 12 + dpsz, dsz - 4 - dpsz
        block = BLOCK_BYTES[fmt]
        if raw_len != _u32(b, kp["size"][0]) or raw_len != _chain_bytes(w, h, mips + 1, block):
            return
        top = ((w + 3) // 4) * ((h + 3) // 4) * block
        cuts.append((raw, top))
        patches[p["width"][0]] = max(1, w >> 1)
        patches[p["height"][0]] = max(1, h >> 1)
        patches[p["numberMipMapLevels"][0]] = mips - 1
        patches[kp["size"][0]] = raw_len - top
        for f in size_fields + [kid + 4, dat + 4]:
            shrink[f] = shrink.get(f, 0) + top
        shrink[4] += top

    walk(root, len(b), [])
    if not cuts:
        return b, 0, 0
    out = bytearray(b)
    for off, v in patches.items():
        struct.pack_into(">I", out, off, v)
    for off, d in shrink.items():
        struct.pack_into(">I", out, off, _u32(out, off) - d)
    parts, last = [], 0
    for off, ln in sorted(cuts):
        parts.append(out[last:off])
        last = off + ln
    parts.append(out[last:])
    return b"".join(parts), len(cuts), sum(ln for _, ln in cuts)


def _gzip_header_len(g):
    if g[:3] != b"\x1f\x8b\x08":
        return None
    flg, o = g[3], 10
    if flg & 4:
        o += 2 + struct.unpack_from("<H", g, o)[0]
    for bit in (8, 16):
        if flg & bit:
            o = g.index(b"\0", o) + 1
    if flg & 2:
        o += 2
    return o


def fit_file(path):
    """Rewrites path (a .PSSG or .PSSG.gz) in place when any texture qualifies: (textures, bytes saved)."""
    name = os.path.basename(path)
    g = open(path, "rb").read()
    packed = name.lower().endswith(".gz")
    b = gzip.decompress(g) if packed else g
    nb, n, saved = fit(b, name)
    if not n:
        return 0, 0
    if packed:
        hl = _gzip_header_len(g)
        c = zlib.compressobj(9, zlib.DEFLATED, -15)
        nb = g[:hl] + c.compress(nb) + c.flush() + struct.pack("<II", zlib.crc32(nb) & 0xFFFFFFFF,
                                                                    len(nb) & 0xFFFFFFFF)
    tmp = path + ".fit"
    with open(tmp, "wb") as f:
        f.write(nb)
    os.replace(tmp, path)
    return n, saved


def fit_tree(data_dir, log=None):
    """Every PSSG under data_dir (USRDIR/Data): (files changed, textures, bytes saved)."""
    files = textures = saved = 0
    for dp, dn, fn in os.walk(data_dir):
        dn.sort()
        for f in sorted(fn):
            if ".PSSG" not in f.upper() or f.endswith(".fit"):
                continue
            n, s = fit_file(os.path.join(dp, f))
            if n:
                files += 1
                textures += n
                saved += s
                if log:
                    log.write("textures: %s: %d smaller, %d bytes less\n" % (os.path.join(dp, f), n, s))
    return files, textures, saved


if __name__ == "__main__":
    import sys
    r = fit_tree(sys.argv[1], sys.stdout)
    print("%d files, %d textures, %.1f MB less" % (r[0], r[1], r[2] / 1048576.0))
