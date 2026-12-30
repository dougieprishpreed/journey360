#!/usr/bin/env python3
"""Which loops of a lifted job its cycles go to: the plugin's instruction list (run.sh with LINES_=100000) by source block.
Usage: blocks.py <lines.txt> <img<N>.cost> [top]. lines.txt: one `addr2line -a -i -e f360` over the hot addresses of all
images (1.2 GB of memory for the 155 MB test host: never one an image)"""
import re
import sys

B, F = sys.argv[1:3]
BUILD = r'work/buildsrc/'
TOP = int(sys.argv[3]) if len(sys.argv) > 3 else 14
tot, rows = 0.0, []
for l in open(F, encoding='utf-8', errors='replace'):
    m = re.match(r'^functions \(([\d.]+) M cycles', l)
    if m:
        tot = float(m[1])
    m = re.match(r'^\s+([\d.]+)% ([0-9a-f]{8}) \S+\s+x(\d+) : (.*)$', l)
    if m:
        if float(m[1]) >= 0.04:
            rows.append((float(m[1]), int(m[2], 16), int(m[3]), m[4]))
o = open(B, encoding='utf-8', errors='replace').read()
where, cur = {}, None
for l in o.split('\n'):
    if l.startswith('0x'):
        cur = int(l, 16)
    elif 'spu_recomp.c' in l and cur is not None:
        f, n = l.split(' (')[0].rsplit(':', 1)
        if n.isdigit() and int(n) > 250:                # past the helpers at the file's top
            where.setdefault(cur, (f, int(n)))
def P(f):
    return re.sub(r'^/opt/journey360-xsdk/build-linux64/', BUILD, f)


src, blk = {}, {}
for r in rows:
    w = where.get(r[1])
    if not w:
        k = ('(helpers and runtime)', '')
    else:
        if w[0] not in src:
            t = open(P(w[0]), encoding='utf-8', errors='replace').read().split('\n')
            fn = lb = ''
            names = []
            for x in t:
                m = re.match(r'^(?:static )?void (\w+)\(spu_context\* ctx\) \{', x)
                if m:
                    fn, lb = m[1].split('_')[-1], ''
                m = re.match(r'^loc_(\w+):', x)
                if m:
                    lb = m[1]
                names.append((fn, lb))
            src[w[0]] = names
        k = src[w[0]][w[1] - 1]
    b = blk.setdefault(k, [0.0, 0, 0, {}])
    b[0] += r[0]
    b[1] = max(b[1], r[2])
    b[2] += 1
    for a, c in re.findall(r'(\w+) (\d+)%', r[3]):
        b[3][a] = b[3].get(a, 0) + r[0] * int(c) / 100
for k, b in sorted(blk.items(), key=lambda x: -x[1][0])[:TOP]:
    s = ' '.join('%s %.0f%%' % (a, 100 * c / b[0]) for a, c in sorted(b[3].items(), key=lambda x: -x[1])[:4])
    print('  %5.1f%%  func %s block %s  x%d, %d instructions: %s' % (b[0], k[0][-8:], k[1] or '-', b[1], b[2], s))
