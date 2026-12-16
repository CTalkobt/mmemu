#!/usr/bin/env python3
"""Memory images for the IRQ/NMI timing simulation (setup.py ... 11 irq).

hyppo.bin, chipram.bin : as gen.py's, with IRQ/NMI vectors and handlers
irq.txt                : the test bench's IRQ/NMI driver (arm kind release)
irqmanifest.json       : the cases {name, kind, slien, start, end, arm, body}

Each case runs CLI (or not), fillers F (LDA #$00: not single-cycle, so an
interrupt can follow it), then X with the IRQ (kind 0) or NMI (kind 1)
asserted at X's instruction strobe, then more fillers and SEI. The IRQ
handler ($6000) and NMI handler ($6100) are F F RTI; the IRQ is released at
the handler's first strobe. Every case runs twice: with $D710 bit 1 (SLIEN,
slow interrupts) set, as at reset, then clear. Kind -1 is a control case
with no interrupt (for the slow speeds' baseline).
"""
import json
import gen
from gen import Asm, chip, hyppo

F = (0xA9, 0x00)            # LDA #$00
SEI, CLI, CLC = 0x78, 0x58, 0x18
IRQH, NMIH = 0x6000, 0x6100

# (name, kind, cli first, body: list of byte tuples, the arm one marked by "A")
def cases():
    c = []
    after = [F] * 6
    c.append(("control", -1, True, [F, F, F] + after))
    c.append(("IRQ entry", 0, True, [F, F, ("A",) + F] + after))
    c.append(("NMI entry", 1, False, [F, F, ("A",) + F] + after))
    c.append(("NMI entry, I clear", 1, True, [F, F, ("A",) + F] + after))
    for nm, x in (("CLC", (CLC,)), ("LDA zp", (0xA5, 0x90)), ("LDA abs", (0xAD, 0x00, 0x30)),
                  ("STA abs", (0x8D, 0x00, 0x30)), ("INC abs", (0xEE, 0x00, 0x30)),
                  ("BEQ taken", (0xF0, 0x00)), ("BNE not taken", (0xD0, 0x00)),
                  ("JMP abs", "jmp"), ("CLI", (CLI,)), ("PHA", (0x48,)), ("LDA (zp),Z", (0xB2, 0x80)),
                  ("LDQ abs", (0x42, 0x42, 0xAD, 0x00, 0x30))):
        body = [F, F, ("A",) + x if x != "jmp" else ("A", "jmp")] + after
        if nm == "PHA": body.append((0x68,))
        c.append(("IRQ after " + nm, 0, True, body))
    c.append(("IRQ after CLC CLC CLC", 0, True, [F, F, ("A", CLC), (CLC,), (CLC,)] + after))
    c.append(("NMI after CLC CLC CLC", 1, False, [F, F, ("A", CLC), (CLC,), (CLC,)] + after))
    # a single-cycle instruction blocks the next check (no_interrupt): only
    # implied/immediate/accumulator instructions clear it
    LDAABS, INCABS, LDAZP = (0xAD, 0x00, 0x30), (0xEE, 0x00, 0x30), (0xA5, 0x90)
    for nm, xs in (("LDA abs", [LDAABS, LDAABS]), ("LDA zp", [LDAZP, LDAZP]),
                   ("INC abs", [INCABS, INCABS]), ("JMP abs", ["jmp", "jmp"]),
                   ("PHA PLA", [(0x48,), (0x68,)]), ("LDA #", [F, F])):
        c.append(("IRQ during CLC, then " + nm, 0, True, [F, ("A",) + F, (CLC,)] + xs + after))
    # the IRQ asserted during X (armed at the filler before it): is it taken
    # straight after X? (prefixes are single-cycle instructions)
    for nm, x in (("LDA abs", LDAABS), ("INC abs", INCABS), ("LDQ abs", (0x42, 0x42) + LDAABS),
                  ("ASLQ zp", (0x42, 0x42, 0x06, 0xA0)), ("LDA [zp],Z", (0xEA, 0xB2, 0x80)),
                  ("LDA (zp),Z", (0xB2, 0x80)), ("BEQ taken", (0xF0, 0x00)), ("PLA", (0x68,))):
        body = [F, ("A",) + F, x] + after
        if nm == "PLA": body = [(0x48,), F, ("A",) + F, x] + after
        c.append(("IRQ during " + nm, 0, True, body))
    c.append(("IRQ pending, then CLI", 0, False, [("A",) + F, F, (CLI,)] + after))
    c.append(("IRQ pending, CLI SEI", 0, False, [("A",) + F, F, (CLI,), (SEI,), F, F, (CLI,)] + after))
    c.append(("end", -1, True, [F, F, F] + after))     # (the slow speeds' window after the last)
    return c

def main():
    gen.stub(f4502=True)
    chip[0x80:0x84] = bytes([0x00, 0x30, 0x00, 0x00])
    for at in (IRQH, NMIH):
        chip[at:at + 5] = bytes(F + F + (0x40,))
    chip[0xFFFE], chip[0xFFFF] = IRQH & 0xFF, IRQH >> 8
    chip[0xFFFA], chip[0xFFFB] = NMIH & 0xFF, NMIH >> 8
    a = Asm(0x1000)
    a.b(*gen.RESET)
    man, drv = [], []
    for slien in (1, 0):
        if not slien:
            a.b(0xAD, 0x10, 0xD7, 0x29, 0xFD, 0x8D, 0x10, 0xD7)   # $D710 &= ~2
        for name, kind, cli, body in cases():
            a.b(SEI, SEI)
            start = a.pc
            if cli: a.b(CLI)
            arm = None; pcs = []
            for ins in body:
                if ins[0] == "A":
                    arm = a.pc; ins = ins[1:]
                pcs.append(a.pc)
                if ins in (("jmp",), "jmp"):
                    t = a.pc + 3; a.b(0x4C, t & 0xFF, t >> 8)
                else:
                    a.b(*ins)
            a.b(SEI)
            end = a.pc
            a.b(SEI, SEI)
            man.append(dict(name=name, kind=kind, slien=slien, start=start, end=end, arm=arm, body=pcs))
            if kind >= 0:
                drv.append("%d %d %d" % (arm, kind, IRQH if kind == 0 else -1))
    a.b(0x4C, a.pc & 0xFF, a.pc >> 8)
    a.resolve()
    open("hyppo.bin", "wb").write(hyppo)
    open("chipram.bin", "wb").write(chip)
    open("irq.txt", "w").write("\n".join(drv) + "\n")
    json.dump(dict(irqh=IRQH, nmih=NMIH, cases=man), open("irqmanifest.json", "w"), indent=0)

if __name__ == "__main__":
    main()
