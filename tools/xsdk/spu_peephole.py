#!/usr/bin/env python3
"""Pairs of SPU instructions in the lifted C that VMX does in one step (journey360, round 10).

fsmb(gbb(x)): the SPU gathers each byte's low bit into a word and spreads it out again as a byte mask. On VMX that is
about 14 instructions for what one compare does (spu_lsb_mask, spu_helpers_vmx.h). The gather stays where something
else reads it; the compiler drops it otherwise.

Usage: spu_peephole.py <spu_recomp.c> [...]; run after promote_jobs.sh. Changes files in place, once."""
import re
import sys

DEF = re.compile(r'^\s*(?:g(\d+)|ctx->gpr\[(\d+)\]) = ')
GBB = [re.compile(r'^(\s*)g(\d+) = F360_V\(spu_gbb\(F360_U\(g(\d+)\)\)\);\s*$'),
       re.compile(r'^(\s*)ctx->gpr\[(\d+)\] = spu_gbb\(ctx->gpr\[(\d+)\]\);\s*$')]
FSMB = [re.compile(r'^(\s*)g(\d+) = F360_V\(spu_fsmb\(F360_U\(g(\d+)\)\)\);\s*$'),
        re.compile(r'^(\s*)ctx->gpr\[(\d+)\] = spu_fsmb\(ctx->gpr\[(\d+)\]\);\s*$')]
END = re.compile(r'^(loc_|\}|void |static )|SPU_DIRECT|SPU_CALL|spu_drain|goto |return;')


def run(path):
    src = open(path, encoding='utf-8', newline='').read()
    if 'spu_lsb_mask(' in src:
        return 0
    lines = src.split('\n')
    open_gbb, out, pairs = {}, [], 0
    for line in lines:
        bare = line.rstrip('\r')
        if END.search(bare) and 'int_enable' not in bare:
            open_gbb = {}
        for form in (0, 1):
            m = FSMB[form].match(bare)
            if m and int(m[3]) in open_gbb and open_gbb[int(m[3])][1] == form:
                at = open_gbb[int(m[3])][0]
                k = 'lsb_%d' % at
                g = GBB[form].match(out[at][-1].rstrip('\r'))
                if len(out[at]) == 1:
                    s = 'F360_U(g%s)' % g[3] if form == 0 else 'ctx->gpr[%s]' % g[3]
                    out[at].insert(0, '%sconst u128 %s = spu_lsb_mask(%s);' % (g[1], k, s))
                bare = ('%sg%s = F360_V(%s);' if form == 0 else '%sctx->gpr[%s] = %s;') % (m[1], m[2], k)
                line = bare
                pairs += 1
                break
        d = DEF.match(bare)
        if d:
            open_gbb.pop(int(d[1] or d[2]), None)
        for form in (0, 1):
            m = GBB[form].match(bare)
            if m:
                open_gbb[int(m[2])] = (len(out), form)
        out.append([line])
    if pairs:
        open(path, 'w', encoding='utf-8', newline='').write('\n'.join('\n'.join(x) for x in out))
    return pairs


if __name__ == '__main__':
    for p in sys.argv[1:]:
        n = run(p)
        if n:
            print('%s: %d pairs' % (p.replace('\\', '/').split('/')[-2], n))
