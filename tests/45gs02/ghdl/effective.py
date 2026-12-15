#!/usr/bin/env python3
"""effective.py dir speed -> per test: charged cycles of X and effective cycles
(elapsed between normalised points minus the other instructions' charges)."""
import json, sys
d, speed = sys.argv[1], int(sys.argv[2])
tb = open(d + "/tbtrace.txt").read().split("\n"); cpu = open(d + "/cputrace.txt").read().split("\n")
tests = json.load(open("manifest.json"))
period = {1: 41, 2: 20, 3: 12}[speed]
st = []
for i, l in enumerate(tb):
    f = l.split()
    if f and f[0] == "'1'": st.append((i, int(f[1])))
idx = {}
for k, (c, pc) in enumerate(st): idx.setdefault(pc, k)
ch = [0] * (len(cpu) + 1)
for i, l in enumerate(cpu):
    f = l.split()
    if len(f) >= 12 and f[10] == "'1'": ch[i] = int(f[11])
pre = [0]
for v in ch: pre.append(pre[-1] + v)
def charged(a, b): return pre[b + 1] - pre[a + 1]     # rows a+1..b
def waited(k):                                        # last waited strobe at or before index k
    while k > 0 and st[k][0] - st[k - 1][0] <= 2: k -= 1
    return st[k][0]
out = []
W = [waited(idx[t["n0"]]) for t in tests]
for i, t in enumerate(tests):
    k0 = idx[t["n0"]]; k1 = idx[t["n1"]]
    c0 = st[k0][0]; cx = st[k1 - 1][0]
    xc = charged(c0, cx)
    if t["op"] == 0x00: xc += charged(cx, st[k1][0]) - 2        # BRK's interrupt charge lands after
    r = dict(t); r["charged"] = xc
    if i + 1 < len(tests):
        a, b = W[i], W[i + 1]
        r["effective"] = round((b - a) / period - (charged(a, b) - xc), 2)
    out.append(r)
json.dump(out, sys.stdout, indent=0)
