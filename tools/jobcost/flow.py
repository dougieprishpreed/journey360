#!/usr/bin/env python3
"""What the recorded jobs of whole frames read and write (J360_JOB_REC_FLIPS): which image feeds which, what no job reads
(the PPU's or the RSX's), and whether a frame's jobs write where the frame before wrote.
Usage: flow.py <frames.rec> [flip] [flip]     flow.py <frames.rec> jobs <flip> [image]"""
import struct
import sys
from collections import Counter, defaultdict

import numpy as np

NAMES = dict(zip(range(1, 50), """BlendLodNorms ClothCompact ClothOcclusionCube ClothPrep ClothRelax ClothRender DuneAddFluid
DuneAddFluidLoose AddPattern AddPosDiffs BlendBorderAo BlendBorderNorms BlendBorderPos BlendLodAo BlendLodPos BlurAo GenAo
GenHmTex GenIdxs GenLinBuff GenNorms GenOffsets GenTex GenVerts LoadCell SampleEnvColor DuneSim StampCell FluidBspline
FluidSim Part31 Part32 Part33 Part34 Part35 Part36 Part37 SandTextureBlit CubeMap Mip Relax Sort SrcGen Update I45 I46 I47
VoxelUpdate Done""".split()))


def load(path):
    d = np.memmap(path, dtype=np.uint8, mode='r')
    o, jobs = 0, []
    while o + 48 <= len(d):
        h = struct.unpack('>12I', d[o:o + 48].tobytes())
        if h[0] != 0x4A524543 or o + 48 + h[7] * 300 > len(d):
            break
        ln = np.frombuffer(d, dtype=np.uint8, count=h[7] * 300, offset=o + 48).reshape(h[7], 300)
        jobs.append(dict(img=h[1], ea=h[2], desc=h[3], bin=h[4], bsz=h[5], spu=h[6], flip=h[8], ln=ln))
        o += 48 + h[7] * 300
    return jobs


def rng(j, which):
    """Merged [start, end) byte ranges; which 0 reads, 1 writes"""
    ln = j['ln']
    ea = ln[:, 0:4].copy().view('>u4')[:, 0].astype(np.int64)
    m = np.unpackbits(ln[:, 12 + 16 * which:28 + 16 * which], axis=1).astype(bool)
    if not m.any():
        return []
    a = np.sort((ea[:, None] + np.arange(128)[None, :])[m])
    cut = np.flatnonzero(np.diff(a) != 1)
    s = a[np.concatenate(([0], cut + 1))]
    e = a[np.concatenate((cut, [len(a) - 1]))] + 1
    return list(zip(s.tolist(), e.tolist()))


def text(r, n=6):
    return ' '.join('%08X+%X' % (s, e - s) for s, e in r[:n]) + (' (+%d)' % (len(r) - n) if len(r) > n else '')


def skip_code(j, r):
    lo, hi = j['bin'], j['bin'] + j['bsz']
    return [(s, e) for s, e in r if not (s >= (lo & ~127) and e <= hi + 128)]


def main():
    jobs = load(sys.argv[1])
    flips = sorted({j['flip'] for j in jobs})
    print('%d jobs, flips %s' % (len(jobs), ', '.join('%d (%d)' % (f, sum(j['flip'] == f for j in jobs)) for f in flips)))
    if len(sys.argv) > 2 and sys.argv[2] == 'jobs':
        want = int(sys.argv[4]) if len(sys.argv) > 4 else None
        for k, j in enumerate(x for x in jobs if x['flip'] == int(sys.argv[3])):
            if want is None or j['img'] == want:
                print('%4d %2d %-18s %08X d%X\n     in  %s\n     out %s' % (k, j['img'], NAMES.get(j['img'], '?'), j['ea'], j['desc'],
                      text(skip_code(j, rng(j, 0)), 14), text(rng(j, 1), 14)))
        return
    sel = [int(x) for x in sys.argv[2:4]] or flips[:2]
    first = {}
    for f in sel:
        js = [j for j in jobs if j['flip'] == f]
        writer = {}                      # 16-byte granule -> job number
        feeds, reads_ext, outb, readby = defaultdict(Counter), defaultdict(int), defaultdict(int), defaultdict(int)
        consumed = [0] * len(js)
        w = [rng(j, 1) for j in js]
        for k, j in enumerate(js):
            got = Counter()
            for s, e in skip_code(j, rng(j, 0)):
                for g in range(s >> 4, (e + 15) >> 4):
                    p = writer.get(g)
                    if p is None:
                        reads_ext[j['img']] += 16
                    else:
                        got[js[p]['img']] += 16
                        consumed[p] += 16
            for i, b in got.items():
                feeds[(i, j['img'])]['b'] += b
                feeds[(i, j['img'])]['n'] += 1
            for s, e in w[k]:
                outb[j['img']] += e - s
                for g in range(s >> 4, (e + 15) >> 4):
                    writer[g] = k
        print('\nflip %d' % f)
        cnt = Counter(j['img'] for j in js)
        fin = Counter()
        for k, j in enumerate(js):
            fin[j['img']] += not consumed[k]
        where = defaultdict(set)
        for k, j in enumerate(js):
            for s, e in w[k]:
                where[j['img']].update(range(s >> 7, (e + 127) >> 7))
        for i in sorted(cnt):
            same = ''
            if first:
                p = first.get(i, set())
                same = ', %3d%% of its lines written by the frame before too' % (100 * len(where[i] & p) // max(1, len(where[i])))
            print('%2d %-18s %3d jobs, writes %7d, reads from outside %7d; feeds %s; %d jobs feed none%s' % (
                i, NAMES.get(i, '?'), cnt[i], outb[i], reads_ext[i],
                ' '.join('%d(%dK/%d)' % (b, v['b'] >> 10, v['n']) for (a, b), v in sorted(feeds.items()) if a == i) or '-', fin[i], same))
        first = where


main()
