#!/usr/bin/env python3
"""irqan.py speed (in the irq run's work dir) -> per case: the instruction the
interrupt followed, and the entry's cost.

40 (40.5 MHz): entry clocks = the handler's first strobe - the strobe of the
instruction it followed - that instruction's own clocks (its gap to the next
strobe in the control flow: the same instruction's gap in the pass's
"control" case, or the next case without an interrupt there), and the bus
use of the entry's clocks (W write, D read, . idle).
1/3 (1 or 3.5 MHz): effective = (time between the waited strobes before the
case and before the next case) / period - every instruction's charge, minus
the same for the control case; charged = the interrupt's own backlog charge.
"""
import json, sys
speed = int(sys.argv[1])
M = json.load(open("irqmanifest.json"))
tb = open("tbtrace.txt").read().split("\n"); cpu = open("cputrace.txt").read().split("\n")
st = []
for i, l in enumerate(tb):
    f = l.split()
    if f and f[0] == "'1'": st.append((i, int(f[1]), int(f[2])))
H = {M["irqh"], M["nmih"]}
cases = M["cases"]

def strobes(a, b):          # strobes from PC a up to (not incl.) the first at PC b, incl. handlers
    out = []; on = False
    for k, (c, pc, op) in enumerate(st):
        if pc == a and not on: on = True
        if on:
            if pc == b: return out, k
            out.append(k)
    return out, None

def row(c):
    f = cpu[c].split() if c < len(cpu) else []
    return f

def gap(k): return st[k + 1][0] - st[k][0]

if speed == 40:
    for cs in cases:
        ks, _ = strobes(cs["start"], cs["end"])
        seq = [st[k] for k in ks]
        hk = [k for k in ks if st[k][1] in H]
        desc = " ".join(("H" if st[k][1] in H else "%X" % st[k][1]) + ":%d" % gap(k) for k in ks)
        res = dict(name=cs["name"], slien=cs["slien"])
        if hk:
            h = hk[0]; p = h - 1
            res["after"] = "%04X" % st[p][1]
            res["after_index"] = cs["body"].index(st[p][1]) if st[p][1] in cs["body"] else None
            res["gap"] = st[h][0] - st[p][0]
            bus = ""
            for c in range(st[p][0], st[h][0]):
                f = row(c)
                bus += "." if f[6] == "'1'" else "W" if f[8] == "'1'" else "D" if f[7] == "'1'" else "-"
            res["bus"] = bus
            sts = [row(c)[0] for c in range(st[p][0], st[h][0] + 1)]
            res["states"] = " ".join(sts)
            # entry: the aborted decode (if any), the interrupt's states and
            # the handler's opcode fetch; a fetch before Interrupt is the
            # previous instruction's own last clock
            i0 = sts.index("interrupt")
            res["path"] = sts[i0 - 1]
            res["entry"] = (sts.index("instructionfetch", i0) - i0 + 1) + (sts[i0 - 1] == "instructiondecode")
        res["seq"] = desc
        print(json.dumps(res))
else:
    period = {1: 41, 2: 20, 3: 12}[speed]
    ch = [0] * (len(cpu) + 1); intch = [0] * (len(cpu) + 1); kinds = {}
    for i, l in enumerate(cpu):
        f = l.split()
        if len(f) >= 12 and f[10] == "'1'":
            ch[i] = int(f[11])
            # (an add shows a row after the state that made it) the aborted
            # decode's opcode charge (row "interrupt") and SLIEN's 7
            # (InterruptPushPCL's, row "interruptpushp")
            if f[0] in ("interrupt", "interruptpushp"): intch[i] = int(f[11]); kinds[i] = f[0]
    def waited(k):
        while k > 0 and st[k][0] - st[k - 1][0] <= 2: k -= 1
        return st[k][0]
    idx = {}
    for k, (c, pc, op) in enumerate(st): idx.setdefault(pc, k)
    res = []
    for i, cs in enumerate(cases[:-1]):
        a = waited(idx[cs["start"]]); b = waited(idx[cases[i + 1]["start"]])
        tot = sum(ch[a + 1:b + 1]); ic = sum(intch[a + 1:b + 1])
        ab = sum(intch[r] for r in range(a + 1, b + 1) if kinds.get(r) == "interrupt")
        res.append(dict(name=cs["name"], slien=cs["slien"], charged=ic, aborted=ab,
                        resid=round((b - a) / period - (tot - ic), 2)))
    base = {r["slien"]: r["resid"] for r in res if r["name"] == "control"}
    for r in res:
        r["effective"] = round(r["resid"] - base[r["slien"]], 2)
        print(json.dumps(r))
