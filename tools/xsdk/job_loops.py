#!/usr/bin/env python3
"""journey360 (round 12): calls to loops written for the Xenon (console/native/j360_native_loops.c) put into the lifted
jobs, after spu_scalar.py and spu_lane_rewrite.py; console/CMakeLists.txt runs it on every job image, and it leaves those
without such a loop alone.

usage: python -I tools/xsdk/job_loops.py <spu_recomp.c>      in place

A loop's variables are found by what its block does with them, since the lift numbers them anew when it changes. A block
that no longer reads as expected stops the build."""
import os
import re
import sys

path = sys.argv[1]
src = open(path, encoding='utf-8', errors='replace', newline='').read()
HEADER = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../console/native/j360_native_loops.h')).replace('\\', '/')
NL = '\r\n' if '\r\n' in src else '\n'
src = src.replace('\r\n', '\n')


def block(label, start=0):
    """of the job's main function (the first with the label): (where the code after the label begins, where the next label is)"""
    m = re.compile(r'^loc_0000%s: ;\n' % label, re.M).search(src, start)
    if not m:
        sys.exit('job_loops: %s: no loc_0000%s' % (path, label))
    e = re.compile(r'^loc_[0-9A-F]{8}: ;\n', re.M).search(src, m.end())
    return m.end(), e.start() if e else len(src)


def find(what, pat, text, n=0):
    m = list(re.finditer(pat, text))
    if len(m) <= n:
        sys.exit('job_loops: %s: %s not found' % (path, what))
    return m[n].groups() if len(m[n].groups()) != 1 else m[n].group(1)


def phi(text, target):
    """the assignments made on the last way to a label (on the goto's line or the one before), {to: from}"""
    ls = re.findall(r'^((?:.*;)?(?:\n)? *(?:.*; )?goto loc_0000%s;)' % target, text, re.M)
    if not ls:
        sys.exit('job_loops: %s: no way to %s' % (path, target))
    return dict(re.findall(r'(\w+) = (\w+);', ls[-1]))


def cloth_relax():
    global src
    # the points against a sphere, 1E50 (and what a touch does, 3908)
    a, e = block('1E50')
    b = src[a:e]
    h0, h1 = block('3908')
    h = src[h0:h1]
    i, p = find('the points', r'v\d+ = F360_V\(spu_ls_read128\(ctx, (i\d+) \+ (q\d+)\)\);', b)
    i2, q = find('the normals', r'v\d+ = F360_V\(spu_ls_read128\(ctx, (i\d+) \+ (q\d+)\)\);', b, 1)
    rad = find('the radii', r'f360_lf\(ls, (q\d+) \+ 0x0\)', b)
    c0, c1 = block('1E9C')
    t = src[c0:c1]
    k, n = find('the count', r'q\d+ = \((i\d+) \+ \(uint32_t\)\(int32_t\)\(1\)\);\n\s*if \((i\d+x) > q\d+\)', t)
    sph = find('the sphere', r'f360_lfk\(ls, (q\d+) \+ 0x0, 0\)', src[block('1D70')[0]:a])
    base = find('the job\'s frame', r'q\d+ = \((q\d+) \+ \(uint32_t\)\(int32_t\)\(32\)\);', h)
    nsum = find('the normals\' sum', r'v\d+ = F360_V\(spu_ls_read128\(ctx, q\d+ \+ (q\d+)\)\);', h)
    byte = find('the sphere\'s flags (byte 28)', r'f360_lbr\(ls, (q\d+) \+ q\d+, \(q\d+ \+ q\d+\) \+ 13u\)', h)
    flag = find('the cloth\'s flag', r'q\d+ = \((i\d+) & i\d+\);', h)
    ident = find('the sphere\'s number', r'f360_sh\(ls, q\d+ \+ q\d+, (i\d+)\);', h)
    lst, lbase, k2 = find('the list', r'f360_sh\(ls, (q\d+) \+ (q\d+), (i\d+)\);', h, 1)
    if (k2, i2) != (k, i):
        sys.exit('job_loops: %s: 3908 is not of 1E50\'s loop' % path)
    out = phi(h, '1E9C')   # what a touch leaves, by its names after it: {name at 1E9C: name in the block}
    was = dict(re.findall(r'(\w+) = (\w+);', b[b.rindex('goto loc_00003908'):]))
    inv = {v: u for u, v in was.items()}   # {name before: name at 1E9C}
    cnt = find('the touches', r'(i\d+) \+ \(uint32_t\)\(int32_t\)\(1\)\);\n\s*v\d+ = F360_V\(spu_fa', h)
    pos, rs = re.findall(r'v\d+ = F360_V\(spu_fa\(F360_U\((v\d+)\), F360_U\(v\d+\)\)\);', h)[0:2]
    marks = [x for x in re.findall(r'q\d+ = \((i\d+) \+ \(uint32_t\)\(int32_t\)\(1\)\);', h) if x != cnt][0]
    vcnt, vmarks = 'v' + cnt[1:], 'v' + marks[1:]
    one = [u for u, v in out.items() if u.startswith('v') and u not in (inv[pos], inv[rs], inv[vcnt], inv[vmarks])]
    if len(one) != 1:
        sys.exit('job_loops: %s: a touch leaves %s besides' % (path, one))
    one = one[0]
    onewas = was[one]
    qlist = inv[lst]
    g = '''#if PS3_U128_VMX   /* job_loops.py: the whole loop */
        if (j360_loops_on(0)) {
            uint8_t* const l_ = (uint8_t*)ls;
            j360_touch t_;
            t_.pos = (vf)%(pos)s; t_.rsum = (vf)%(rs)s;
            t_.mark = %(flag)s & l_[%(byte)s + 28u];
            j360_cloth_touch(&t_, l_ + %(p)s, l_ + %(q)s, l_ + %(rad)s, %(n)s, l_ + %(sph)s,
                             (vf*)(void*)(l_ + ((%(base)s + 32u + %(nsum)s) & 0x3FFF0u)), l_ + ((%(lst)s + %(lbase)s) & 0x3FFFFu), %(ident)s);
            %(pos1)s = (f360_gt)t_.pos; %(rs1)s = (f360_gt)t_.rsum;
            %(cnt1)s = %(cnt)s + t_.hits; %(vcnt1)s = F360_K(%(cnt1)s, %(cnt1)s, %(cnt1)s, %(cnt1)s);
            %(marks1)s = %(marks)s + t_.marks; %(vmarks1)s = %(vmarks)s;
            if (t_.marks) {
                uint32_t* const c_ = (uint32_t*)(void*)(l_ + 0x29D50u + %(base)s);
                %(vmarks1)s = F360_K(%(marks1)s, %(marks1)s, %(marks1)s, %(marks1)s);
                c_[0] += 4u * t_.marks;
            }
            %(one)s = %(onewas)s;
            if (t_.hits) %(one)s = F360_K(1u, 1u, 1u, 1u);
            %(qlist)s = %(lst)s + 4u * t_.marks;
            %(k)s = %(n)s - 1u;
            goto loc_00001E9C;
        }
#endif
''' % dict(pos=pos, rs=rs, flag=flag, byte=byte, p=p, q=q, rad=rad, n=n, sph=sph, base=base, nsum=nsum, lst=lst, lbase=lbase,
           ident=ident, pos1=inv[pos], rs1=inv[rs], cnt=cnt, cnt1=inv[cnt], vcnt1=inv[vcnt], marks=marks, marks1=inv[marks],
           vmarks=vmarks, vmarks1=inv[vmarks], one=one, onewas=onewas, qlist=qlist, k=k)
    src = src[:a] + g + src[a:]

    # the edges, 2390: every four of a pass, or as far as one with a point twice
    a, e = block('2390')
    b = src[a:e]
    i, row = find('the fours', r'q\d+ = \((q\d+) \+ (q\d+)\);', b)
    edges = find('the edges', r'v\d+ = F360_V\(spu_ls_read128\(ctx, q\d+ \+ (q\d+)\)\);', b)
    c0 = block('2380')[0]
    top = src[c0:a]
    # the call of 0458, its arguments by the registers they went to
    m = re.search(r'jjob_0058D280_spu_func_00000458\(ctx\)', src[block('222C')[0]:])
    call = src[block('222C')[0]:][:m.start()]

    def arg(r):
        v = find('argument %d' % r, r'F360_ST\(%d, (v\d+)\);' % r, call)
        return find('argument %d' % r, r'%s = F360_V\(spu_shlqbyi\(F360_U\((v\d+)\), 0\)\);' % v, call)
    pos, nrm, vi = arg(7), arg(8), arg(5)
    stiff = find('the stiffness', r'v\d+ = F360_V\(spu_ls_read128\(ctx, (q\d+) \+ q\d+\)\);', call[call.index('(604)'):])
    if not re.search(r'q\d+ = \(uint32_t\)\(int32_t\)\(604\);', call) or 'F360_K(0x183A0u' not in call or 'F360_K(0x3F000000u' not in call:
        sys.exit('job_loops: %s: 0458 is called otherwise' % path)
    into = dict(re.findall(r'(\w+) = (\w+);', top[top.rindex('goto loc_00002668'):]))
    vnext = into.pop(vi)
    vprev = find('the four before', r'%s = F360_V\(spu_ai\(F360_U\((v\d+)\), 1\)\);' % vnext, top)
    for x in (i, row):
        into.pop(x)
    back = {}
    for u, v in into.items():
        back.setdefault(v, u)
    g = '''#if PS3_U128_VMX   /* job_loops.py */
        if (j360_loops_on(1)) {
            uint8_t* const l_ = (uint8_t*)ls;
            const uint32_t i_ = j360_cloth_edges(%(i)s, %(row)s, l_ + %(edges)s, l_ + spu_pref_ld_v(%(pos)s), l_ + spu_pref_ld_v(%(nrm)s),
                                                 *(const float*)(const void*)(l_ + %(stiff)s + 604u), (vf*)(void*)(l_ + 0x183C0u + %(base)s));
            if (i_ == %(row)s) {
                %(i)s = i_ - 1u;
                %(vprev)s = F360_K(%(i)s, %(i)s, %(i)s, %(i)s);
                %(back)s
                goto loc_00002380;
            }
            if (i_ != %(i)s) { %(i)s = i_; %(vi)s = F360_K(i_, i_, i_, i_); }
        }
#endif
''' % dict(i=i, row=row, edges=edges, pos=pos, nrm=nrm, stiff=stiff, base=base, vprev=vprev, vi=vi,
           back=' '.join('%s = %s;' % (v, u) for v, u in back.items()))
    g = g.replace('spu_pref_ld_v(', 'j360_word0(')
    src = src[:a] + g + src[a:]


def cloth_render():
    global src
    # every vertex, ECC; it leaves as the job does that has none
    a, e = block('0ECC')
    before = src[:src.rindex('\nloc_00000ECC: ;')]
    line = before.rindex('\n') + 1          # what the loop starts from, set just before it
    n, out_ = find('no vertices', r'if \((i\d+x) == 0\) \{ (v\d+ = v\d+;) goto loc_00001770; \}', before[-9000:])

    def of(label, what, pat, k=0):
        x, y = block(label)
        return find(what, pat, src[x:y], k)
    pset = of('0ECC', 'the settings', r'f360_lw\(ls, (q\d+) \+ q\d+\)')
    darks = of('0ECC', 'what darkens', r'if \((q\d+) == 0\)')
    _, pos = of('0ECC', 'the points', r'v\d+ = F360_V\(spu_ls_read128\(ctx, (q\d+) \+ (q\d+)\)\);')
    dark = of('0ECC', 'what darkens', r'q\d+ = \((q\d+) \+ \(uint32_t\)\(int32_t\)\(16\)\);')
    darkk = of('0FDC', 'the darkening', r'F360_FMA\((f\d+), f\d+, f\d+\)')
    light = of('0FF0', 'the light', r'f360_lfk\(ls, (q\d+) \+ 0x130, 0\)')
    uv = of('1078', 'the texture places', r'q\d+ = \((q\d+) \+ i\d+\);')
    base = of('1078', 'the glow', r'F360_V\(spu_fa\(F360_U\((v\d+)\), F360_U\(v\d+\)\)\);')
    balls = of('1078', 'the spheres', r'if \(!?\(?(\w+)(?: == 0)?\)?\) \{[^\n]*goto loc_00001EFC;')
    ball = of('1118', 'the spheres', r'v\d+ = F360_V\(spu_ls_read128\(ctx, \w+ \+ (q\d+)\)\);')
    state = of('1C78', 'the state', r'f360_lf\(ls, i\d+ \+ (q\d+)\)')
    still = of('1C78', 'the cloth', r'f360_lf\(ls, (q\d+) \+ q\d+\)')
    ramp = of('1BA4', 'the ramp', r'if \(!F360_VNZ\((v\d+), 0\)\)')
    nrm = of('1358', 'the normals', r'f360_lw\(ls, (q\d+) \+ 0x0\)')
    x = block('1358')[0]
    body = src[x:src.index('goto loc_00000ECC;', x)]
    dst, b40 = find('byte 40', r'f360_sb\(ls, (q\d+) \+ q\d+, (\w+)\);', body)
    b51 = re.findall(r'f360_sb\(ls, q\d+ \+ q\d+, (\w+)\);', body)[-1]
    if len(re.findall(r'f360_sb\(ls, ', body)) != 12:
        sys.exit('job_loops: %s: a vertex has other bytes' % path)
    g = '''#if PS3_U128_VMX   /* job_loops.py: the whole loop */
        if (j360_loops_on(2)) {
            uint8_t* const l_ = (uint8_t*)ls;
            j360_verts p_;
            f360_gt b_ = %(base)s;
            p_.set = l_ + %(pset)s; p_.pos = l_ + %(pos)s; p_.uv = l_ + %(uv)s; p_.nrm = l_ + %(nrm)s;
            p_.dark = l_ + %(dark)s; p_.ball = l_ + %(ball)s;
            p_.light = (const float*)(const void*)(l_ + %(light)s + 0x130u); p_.still = (const float*)(const void*)(l_ + %(still)s + 120u);
            p_.state = l_ + %(state)s; p_.out = l_ + %(dst)s;
            p_.n = %(n)s; p_.darks = %(darks)s; p_.balls = %(balls)s; p_.ramp = j360_word0(%(ramp)s); p_.b40 = %(b40)s; p_.b51 = %(b51)s;
            p_.dark_k = (float)%(darkk)s; p_.base = *(const float*)(const void*)&b_;
            if (j360_cloth_verts(&p_)) { %(out)s goto loc_00001770; }
        }
#endif
''' % dict(base=base, pset=pset, pos=pos, uv=uv, nrm=nrm, dark=dark, ball=ball, light=light, still=still, state=state, dst=dst, n=n,
           darks=darks, balls=balls, ramp=ramp, b40=b40, b51=b51, darkk=darkk, out=out_)
    src = src[:a - len('loc_00000ECC: ;\n')] + g + src[a - len('loc_00000ECC: ;\n'):]

    # the pass before, 9A8, with the averages after it
    a, e = block('09A8')
    first = src[a:e] + src[block('09F8')[0]:block('0A28')[1]]
    state = find('the state', r'f360_lw\(ls, i\d+ \+ (q\d+)\)', first)
    pset = of('0964', 'the settings', r'f360_lf\(ls, (q\d+) \+ 0x2A0\)')
    uv = of('0964', 'the texture places', r'f360_lf\(ls, (q\d+) \+ q\d+\)')
    pos = of('09F8', 'the points', r'v\d+ = F360_V\(spu_ls_read128\(ctx, i\d+ \+ (q\d+)\)\);')
    sums = of('09F8', 'the sums', r'spu_ls_read128\(ctx, (q\d+) \+ 0x60\)')
    n, cur = of('09F8', 'the count', r'if \((i\d+x) > q\d+\) \{[^\n]*?; (?:\w+ = \w+; )*?(i\d+) = q\d+; i\d+ = q\d+; v\d+ = v\d+;')
    keep = of('0988', 'r83', r'(F360_ST\(83, v\d+\);)')
    base = find('the glow', r'(v\d+)', keep)
    on = of('1E38', 'the way on', r'(i\d+ = i\d+;)\n\s*goto loc_00000A58;')
    g = '''#if PS3_U128_VMX   /* job_loops.py: the whole loop, and the averages after it */
        if (%(cur)s == 0u && j360_loops_on(3)) {
            uint8_t* const l_ = (uint8_t*)ls;
            f360_gt b_ = %(base)s;
            j360_cloth_sums(l_ + %(pset)s, l_ + %(pos)s, l_ + %(uv)s, l_ + %(state)s, l_ + %(sums)s, *(const float*)(const void*)&b_, %(n)s);
            %(keep)s %(on)s
            goto loc_00000A58;
        }
#endif
''' % dict(cur=cur, base=base, pset=pset, pos=pos, uv=uv, state=state, sums=sums, n=n, keep=keep, on=on)
    src = src[:a] + g + src[a:]
    # the indices, 1798: all but the last
    a, e = block('1798')
    b = src[a:e]
    at, idx = find('the indices', r'f360_lhr\(ls, (q\d+) \+ (q\d+), ', b)
    k = find('the count', r'q\d+ = \((q\d+) \+ \(uint32_t\)\(int32_t\)\(1\)\);', b)
    add = find('the base', r'& 0xFFFF0000u\) \+ \((i\d+\w?) & 0xFFFF0000u\)', b)
    n, at2 = find('the end', r'if \((i\d+\w?) > q\d+\) \{ (i\d+) = q\d+;', b)
    g = '''#if PS3_U128_VMX   /* job_loops.py: all but the last */
        if (%(k)s == 0u && %(n)s > 1u && !(%(idx)s & 15u) && j360_loops_on(3)) {
            j360_cloth_base((uint8_t*)ls + %(idx)s, %(add)s, %(n)s - 1u);
            %(k)s = %(n)s - 1u; %(at)s = 2u * %(k)s; %(at2)s = %(at)s;
        }
#endif
''' % dict(k=k, n=n, idx=idx, add=add, at=at, at2=at2)
    src = src[:a] + g + src[a:]


JOBS = {'0058D280': cloth_relax, '00594280': cloth_render}
m = re.search(r'\bjjob_([0-9A-F]{8})_spu_func_', src)
job = m.group(1) if m else ''
if job in JOBS and 'j360_native_loops.h' not in src:
    JOBS[job]()
    at = src.index('/* spu_scalar.py */')
    src = src[:at] + '''#if PS3_U128_VMX   /* job_loops.py */
#include "%s"
static inline uint32_t j360_word0(f360_gt v) { u128 u = f360_u(v); return spu_pref_ld(&u); }
#endif
''' % HEADER + src[at:]
    open(path, 'w', encoding='utf-8', newline='').write(src.replace('\n', NL))
