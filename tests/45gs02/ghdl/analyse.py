#!/usr/bin/env python3
"""analyse.py SPEED tbtrace cputrace -> per-test cycles (and bus pattern at 40 MHz) as JSON"""
import json, sys
speed = int(sys.argv[1]); tb = open(sys.argv[2]).read().split("\n"); cpu = open(sys.argv[3]).read().split("\n")
tests = json.load(open("manifest.json"))
period = {1: 41, 2: 20, 3: 12, 40: 1}[speed]
fill = {1: 2, 2: 2, 3: 1, 40: 1}[speed]          # SEI: 6502 table 2, 4502 table 1
strobes = []                                      # (clock, pc)
for i, l in enumerate(tb):
    f = l.split()
    if len(f) >= 2 and f[0] == "'1'": strobes.append((i, int(f[1])))
idx = {}
for k, (c, pc) in enumerate(strobes): idx.setdefault(pc, k)
out = []
for t in tests:
    r = dict(t)
    k0 = idx.get(t["n0"]); k1 = idx.get(t["n1"])
    if k0 is None or k1 is None or k1 <= k0:
        r["error"] = "not reached"; out.append(r); continue
    c0 = strobes[k0][0]; c1 = strobes[k1][0]; cx = strobes[k1 - 1][0]
    if speed == 40:
        r["clocks"] = c1 - c0 - fill
        pat = ""
        for c in range(c0, c1):
            f = cpu[c].split()
            free, rd, wr = f[6] == "'1'", f[7] == "'1'", f[8] == "'1'"
            pc, ad = int(f[1]), int(f[9])
            code = pc - 4 <= ad <= pc + 4
            pat += "." if free else ("W" if wr else ("C" if code else "D"))
        r["tail"] = pat[-1]; r["bus"] = pat[:-1]
    else:
        w = (c1 - c0) / period
        r["cycles"] = round(w) - fill; r["raw"] = round(w, 2)
    out.append(r)
json.dump(out, sys.stdout, indent=0)
