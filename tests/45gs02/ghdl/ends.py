#!/usr/bin/env python3
"""ends.py (in the main 40.5 MHz work directory, after the run): the measured
instructions that end in InstructionFetch, where gs4510.vhdl takes a pending
interrupt whatever no_interrupt says. The others end in InstructionDecode.
A strobe for PC p comes on the clock after p finishes, so the state on that
clock is where p ended; prefixed forms are judged by their last strobe."""
import json
tb = open("tbtrace.txt").read().split("\n"); cpu = open("cputrace.txt").read().split("\n")
st = []
for i, l in enumerate(tb):
    f = l.split()
    if f and f[0] == "'1'": st.append((i, int(f[1])))
first = {}
for k, (i, pc) in enumerate(st): first.setdefault(pc, k)
fetch, other = [], set()
for t in json.load(open("manifest.json")):
    if t["name"].startswith("cal") or t["x"] not in first: continue
    k = first[t["x"]]
    while st[k + 1][1] != t["n1"]: k += 1          # the last strobe before N1
    s = cpu[st[k][0]].split()[0]
    if s == "instructionfetch": fetch.append(t["name"])
    else: other.add(s)
print("\n".join(fetch))
print("# others end in:", ", ".join(sorted(other)))
