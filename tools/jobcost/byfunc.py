"""journey360: a replay.sh .cost file by function: byfunc.py <cost file> <addr2line output of its addresses> [top]
The second file: addr2line -a -f -i -e <binary> of every address (replay.sh writes <name>/<thread>.lines)."""
import collections, re, sys
cost, lines, top = sys.argv[1], sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 45
fn = {}; a = None; buf = []
def flush():
    if a is not None:
        names = [buf[i] for i in range(0, len(buf) - 1, 2)]
        fn[a] = (names[-1] if names else '?', names[0] if names else '?', buf[1].split('/')[-1] if len(buf) > 1 else '')
for l in open(lines):
    l = l.strip()
    if re.match(r'^0x[0-9a-f]{16}$', l): flush(); a = int(l, 16); buf = []
    else: buf.append(l)
flush()
head = open(cost).readline(); ms = float(re.search(r'ms ([\d.]+)', head)[1])
tot = collections.Counter(); why = collections.defaultdict(collections.Counter); inn = collections.defaultdict(collections.Counter); s = 0
for l in open(cost):
    m = re.match(r'^\s+([\d.]+)% ([0-9a-f]{8}) \S+\s+x(\d+) :(.*)', l)
    if not m: continue
    p = float(m[1]); o, i, w = fn.get(int(m[2], 16), ('?', '?', '')); s += p
    tot[o] += p; inn[o][i if i != o else w.split(' ')[0]] += p
    for k, v in re.findall(r'(\w+) (\d+)%', m[4]): why[o][k] += p * int(v) / 100
print(head.strip()); print('listed %.0f%% of %.2f ms' % (s, ms))
for k, v in tot.most_common(top):
    print('%6.2f ms %-34s %-52s | %s' % (v * ms / 100, k[:34], ' '.join('%s %.0f%%' % (a, b * 100 / v) for a, b in why[k].most_common(4)),
          ' '.join('%s %.2f' % (a, b * ms / 100) for a, b in inn[k].most_common(4))))
