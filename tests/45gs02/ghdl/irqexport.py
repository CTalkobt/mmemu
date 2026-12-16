#!/usr/bin/env python3
"""irqexport.py WORKDIR OUT: write irqprogram.hex and interrupts.csv (the
IRQ/NMI results) from the irq runs' work dirs WORKDIR/i40, i1, i3 for the
mmsim unit test and the docs."""
import json, os, subprocess, sys
w, out = sys.argv[1], sys.argv[2]
here = os.path.dirname(os.path.abspath(__file__))
def run(sp):
    r = subprocess.run([sys.executable, os.path.join(here, "irqan.py"), str(sp)], cwd=os.path.join(w, "i%d" % sp),
                       capture_output=True, text=True, check=True)
    return [json.loads(l) for l in r.stdout.splitlines()]
r40, r1, r3 = run(40), run(1), run(3)
chip = open(os.path.join(w, "i40", "chipram.bin"), "rb").read()
M = json.load(open(os.path.join(w, "i40", "irqmanifest.json")))
with open(os.path.join(out, "irqprogram.hex"), "w") as f:
    f.write("# gs4510 IRQ/NMI program (irqgen.py): address, bytes. Runs at $1000 in user mode,\n")
    f.write("# SP $01F0 (E=0), P $04, B 0, A=X=Y=Z=0, $00-$FFFF RAM; handlers $6000 (IRQ), $6100 (NMI).\n")
    end = max(c["end"] for c in M["cases"]) + 8
    for lo, hi in ((0x0000, 0x0100), (0x1000, end), (0x3000, 0x3004), (0x6000, 0x6008), (0x6100, 0x6108), (0xFFFA, 0x10000)):
        for a in range(lo, hi, 32):
            f.write("%04X %s\n" % (a, " ".join("%02X" % b for b in chip[a:min(a + 32, hi)])))
k1 = {(r["name"], r["slien"]): r for r in r1}; k3 = {(r["name"], r["slien"]): r for r in r3}
with open(os.path.join(out, "interrupts.csv"), "w") as f:
    f.write("name,kind,slien,arm,after,entry_40mhz,charged_1mhz,aborted_1mhz,cycles_1mhz,"
            "charged_3_5mhz,aborted_3_5mhz,cycles_3_5mhz\n")
    for c, r in zip(M["cases"], r40):
        if c["kind"] < 0: continue
        a, b = k1.get((c["name"], c["slien"])), k3.get((c["name"], c["slien"]))
        if a is None or b is None: continue     # the last case has no next window
        # the instruction's own address (a prefixed form's last strobe is its opcode byte's)
        after = max(p for p in [c["start"]] + c["body"] if p <= int(r["after"], 16))
        f.write('"%s",%s,%d,%04X,%04X,%d,%d,%d,%g,%d,%d,%g\n' % (
            c["name"], "IRQ" if c["kind"] == 0 else "NMI", c["slien"], c["arm"], after, r["entry"],
            a["charged"], a["aborted"], a["resid"], b["charged"], b["aborted"], b["resid"]))
print("ok")
