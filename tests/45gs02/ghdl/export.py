#!/usr/bin/env python3
"""Write program.hex and timings.csv (the results) for the mmsim unit test and the docs."""
import json, sys
out = sys.argv[1]
chip = open("chipram.bin", "rb").read()
with open(out + "/program.hex", "w") as f:
    f.write("# gs4510 timing program (gen.py): address, bytes. Runs at $1000 in user mode,\n")
    f.write("# SP $01F0 (E=0), P $04, B 0, A=X=Y=Z=0, $00-$FFFF RAM.\n")
    for lo, hi in ((0x0000, 0x0100), (0x1000, 0x2C00), (0x5000, 0x5200), (0xFFFE, 0x10000)):
        last = hi
        while last > lo and chip[last - 1] == 0: last -= 1
        for a in range(lo, max(last, lo + 1) if lo != 0xFFFE else hi, 32):
            row = chip[a:min(a + 32, hi)]
            f.write("%04X %s\n" % (a, " ".join("%02X" % b for b in row)))
r40 = json.load(open("r40.json")); e1 = json.load(open("e1.json")); e3 = json.load(open("e3.json"))
c1 = {t["x"]: t for t in e1}; c3 = {t["x"]: t for t in e3}
with open(out + "/timings.csv", "w") as f:
    f.write("name,opcode,pc,clocks_40mhz,cycles_1mhz,charged_1mhz,cycles_3_5mhz,charged_3_5mhz,bus_40mhz\n")
    for t in r40:
        if t["name"].startswith("cal"): continue
        a, b = c1[t["x"]], c3[t["x"]]
        op = t["op"]
        if t["name"] == "SEE imp": a = dict(a, effective=a["charged"])   # its window held the CLE after it
        ops = {0: "%02X", 1: "EA %02X", 2: "42 42 %02X", 3: "42 42 EA %02X"}[
            3 if op > 0xFFFFFF else 2 if op > 0xFFFF else 1 if op > 0xFF else 0] % (op & 0xFF)
        f.write('"%s",%s,%04X,%d,%d,%d,%d,%d,%s\n' % (t["name"], ops, t["x"], t["clocks"],
                int(a["effective"]), a["charged"], int(b["effective"]), b["charged"], t["bus"]))
print("ok")
