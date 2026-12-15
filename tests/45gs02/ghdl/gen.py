#!/usr/bin/env python3
"""Memory images for the gs4510 timing simulation.

hyppo.bin   : HYPPO stub at $8100 (reset trap $40) that exits to user mode at $1000
chipram.bin : every 4510 opcode (plus Q and far prefixes), each as a test:
                setup..., N0=NOP, X (measured), N1=NOP, N2=NOP
manifest.json : list of tests {name, op, n0, x, n1} (PCs)

Data: zp $80-$83 = $00003000 (16- and 32-bit pointer), $90 scratch, $92=$00, $93=$FF,
$A0-$A3 quad scratch, abs $3000.. scratch.  A=X=Y=Z=0 between tests, B=0, SP 16-bit.
"""
import json, sys

hyppo = bytearray(16384)
chip = bytearray(393216)

def stub(f4502=True):
    c = []
    def sta(v, a): c.extend([0xA9, v, 0x8D, a & 0xFF, a >> 8])
    sta(0x00, 0xD648); sta(0x10, 0xD649)          # PC $1000
    sta(0xF0, 0xD645); sta(0x01, 0xD646)          # SP $01F0
    sta(0x04, 0xD647)                             # P: I (E=0: 16-bit stack)
    for r in (0xD640, 0xD641, 0xD642, 0xD643, 0xD644): sta(0, r)
    for r in range(0xD64A, 0xD650): sta(0, r)     # no MAP
    sta(0x2F, 0xD650); sta(0x35, 0xD651)          # RAM + I/O ($A000/$E000 RAM)
    sta(0x20 if f4502 else 0x00, 0xD67D)          # F4502
    sta(0x00, 0xD67F)                             # exit
    c.extend([0x4C, len(c) + 0x8100 & 0xFF, (len(c) + 0x8100) >> 8])
    hyppo[0x100:0x100 + len(c)] = bytes(c)

class Asm:
    def __init__(self, at):
        self.pc = at; self.labels = {}; self.fix = []
    def b(self, *bs):
        for v in bs:
            if isinstance(v, str):                # label low/high placeholder "<lab" ">lab"
                self.fix.append((self.pc, v)); v = 0
            chip[self.pc] = v & 0xFF; self.pc += 1
    def w(self, lab):                            # 16-bit absolute of label
        self.b("<" + lab, ">" + lab)
    def rel8(self, lab):
        self.fix.append((self.pc, "r8:" + lab)); self.b(0)
    def rel16(self, lab, opc):                    # opc = PC of the opcode
        self.fix.append((self.pc, "r16:%d:%s" % (opc, lab))); self.b(0, 0)
    def label(self, name): self.labels[name] = self.pc
    def resolve(self):
        for at, f in self.fix:
            if f.startswith("r8:"):
                t = self.labels[f[3:]]; off = t - (at + 1)
                assert -128 <= off <= 127, f; chip[at] = off & 0xFF
            elif f.startswith("r16:"):
                _, opc, lab = f.split(":", 2); t = self.labels[lab]
                off = (t - (int(opc) + R16_BASE)) & 0xFFFF
                chip[at] = off & 0xFF; chip[at + 1] = off >> 8
            else:
                t = self.labels[f[1:]]
                chip[at] = (t & 0xFF) if f[0] == "<" else (t >> 8)

R16_BASE = 2      # 16-bit branch target = opcode PC + R16_BASE + offset (checked in the run)

NOP = 0x78   # filler: SEI (not $EA, which is the far prefix)
tests = []
uid = [0]
def U(p): uid[0] += 1; return "%s%d" % (p, uid[0])

def test(a, name, op, xbytes, setup=(), post=(), n1_label=None):
    """setup, N0, X, N1, N2, post.  xbytes may contain label refs via callables."""
    a.b(*setup)
    a.b(NOP, NOP); n0 = a.pc; a.b(NOP)
    x = a.pc
    if callable(xbytes): xbytes(a)
    else: a.b(*xbytes)
    n1 = a.pc
    if n1_label: a.label(n1_label)
    a.b(NOP, NOP, NOP)
    a.b(*post)
    tests.append(dict(name=name, op=op, n0=n0, x=x, n1=n1))
    return n1

ZP, ZPP, ABS = 0x90, 0x80, 0x3000
RESET = (0xA9, 0, 0xAA, 0xA8, 0x4B)           # LDA #0 TAX TAY TAZ

# 4510 opcode map: (mnemonic, mode)
OPS = {}
def row(base, names):
    for i, n in enumerate(names): OPS[base + i] = n
row(0x00, ["BRK imp","ORA izx","CLE imp","SEE imp","TSB zp","ORA zp","ASL zp","RMB0 zp","PHP imp","ORA imm","ASL acc","TSY imp","TSB abs","ORA abs","ASL abs","BBR0 zpr"])
row(0x10, ["BPL rel","ORA izy","ORA izz","BPL rel16","TRB zp","ORA zpx","ASL zpx","RMB1 zp","CLC imp","ORA absy","INC acc","INZ imp","TRB abs","ORA absx","ASL absx","BBR1 zpr"])
row(0x20, ["JSR abs","AND izx","JSR ind","JSR indx","BIT zp","AND zp","ROL zp","RMB2 zp","PLP imp","AND imm","ROL acc","TYS imp","BIT abs","AND abs","ROL abs","BBR2 zpr"])
row(0x30, ["BMI rel","AND izy","AND izz","BMI rel16","BIT zpx","AND zpx","ROL zpx","RMB3 zp","SEC imp","AND absy","DEC acc","DEZ imp","BIT absx","AND absx","ROL absx","BBR3 zpr"])
row(0x40, ["RTI imp","EOR izx","NEG acc","ASR acc","ASR zp","EOR zp","LSR zp","RMB4 zp","PHA imp","EOR imm","LSR acc","TAZ imp","JMP abs","EOR abs","LSR abs","BBR4 zpr"])
row(0x50, ["BVC rel","EOR izy","EOR izz","BVC rel16","ASR zpx","EOR zpx","LSR zpx","RMB5 zp","CLI imp","EOR absy","PHY imp","TAB imp","MAP imp","EOR absx","LSR absx","BBR5 zpr"])
row(0x60, ["RTS imp","ADC izx","RTS imm","BSR rel16","STZ zp","ADC zp","ROR zp","RMB6 zp","PLA imp","ADC imm","ROR acc","TZA imp","JMP ind","ADC abs","ROR abs","BBR6 zpr"])
row(0x70, ["BVS rel","ADC izy","ADC izz","BVS rel16","STZ zpx","ADC zpx","ROR zpx","RMB7 zp","SEI imp","ADC absy","PLY imp","TBA imp","JMP indx","ADC absx","ROR absx","BBR7 zpr"])
row(0x80, ["BRA rel","STA izx","STA isy","BRA rel16","STY zp","STA zp","STX zp","SMB0 zp","DEY imp","BIT imm","TXA imp","STY absx","STY abs","STA abs","STX abs","BBS0 zpr"])
row(0x90, ["BCC rel","STA izy","STA izz","BCC rel16","STY zpx","STA zpx","STX zpy","SMB1 zp","TYA imp","STA absy","TXS imp","STX absy","STZ abs","STA absx","STZ absx","BBS1 zpr"])
row(0xA0, ["LDY imm","LDA izx","LDX imm","LDZ imm","LDY zp","LDA zp","LDX zp","SMB2 zp","TAY imp","LDA imm","TAX imp","LDZ abs","LDY abs","LDA abs","LDX abs","BBS2 zpr"])
row(0xB0, ["BCS rel","LDA izy","LDA izz","BCS rel16","LDY zpx","LDA zpx","LDX zpy","SMB3 zp","CLV imp","LDA absy","TSX imp","LDZ absx","LDY absx","LDA absx","LDX absy","BBS3 zpr"])
row(0xC0, ["CPY imm","CMP izx","CPZ imm","DEW zp","CPY zp","CMP zp","DEC zp","SMB4 zp","INY imp","CMP imm","DEX imp","ASW abs","CPY abs","CMP abs","DEC abs","BBS4 zpr"])
row(0xD0, ["BNE rel","CMP izy","CMP izz","BNE rel16","CPZ zp","CMP zpx","DEC zpx","SMB5 zp","CLD imp","CMP absy","PHX imp","PHZ imp","CPZ abs","CMP absx","DEC absx","BBS5 zpr"])
row(0xE0, ["CPX imm","SBC izx","LDA isy","INW zp","CPX zp","SBC zp","INC zp","SMB6 zp","INX imp","SBC imm","NOP imp","ROW abs","CPX abs","SBC abs","INC abs","BBS6 zpr"])
row(0xF0, ["BEQ rel","SBC izy","SBC izz","BEQ rel16","PHW immw","SBC zpx","INC zpx","SMB7 zp","SED imp","SBC absy","PLX imp","PLZ imp","PHW abs","SBC absx","INC absx","BBS7 zpr"])

def operand(mode, zp=ZP, ab=ABS):
    return {"imp": [], "acc": [], "imm": [0x00], "zp": [zp], "zpx": [zp], "zpy": [zp],
            "abs": [ab & 0xFF, ab >> 8], "absx": [ab & 0xFF, ab >> 8], "absy": [ab & 0xFF, ab >> 8],
            "izx": [ZPP], "izy": [ZPP], "izz": [ZPP], "immw": [0x34, 0x12]}[mode]

# branch flag setup: (taken, not taken)
BR = {"BPL": ((0xA9, 0x00), (0xA9, 0x80)), "BMI": ((0xA9, 0x80), (0xA9, 0x00)),
      "BVC": ((0xB8,), (0x24, 0x93)), "BVS": ((0x24, 0x93), (0xB8,)),
      "BCC": ((0x18,), (0x38,)), "BCS": ((0x38,), (0x18,)),
      "BNE": ((0xA9, 0x01), (0xA9, 0x00)), "BEQ": ((0xA9, 0x00), (0xA9, 0x01)),
      "BRA": ((), None)}

def gen_main(a):
    subs = []                                   # (label, bytes builder) placed later
    for op in range(256):
        name, mode = OPS[op].split()
        nm = "%s %s" % (name, mode)
        if op == 0x00:                          # BRK (+signature) -> $FFFE vector -> in-line N1
            n1 = test(a, nm, op, [0x00, 0x00], post=(0x68, 0x68, 0x68))
            chip[0xFFFE] = n1 & 0xFF; chip[0xFFFF] = n1 >> 8
            continue
        if op == 0x40:                          # RTI: push PCH, PCL, P
            lab = U("rti")
            test(a, nm, op, [0x40], setup=(0xA9, ">" + lab, 0x48, 0xA9, "<" + lab, 0x48, 0x08), n1_label=lab)
            continue
        if op in (0x60, 0x62):                  # RTS / RTS #0: push target-1
            lab = U("rts"); m1 = U("rtsm1")
            test(a, nm, op, [op] + ([0] if op == 0x62 else []),
                 setup=(0xA9, ">" + m1, 0x48, 0xA9, "<" + m1, 0x48), n1_label=lab)
            a.labels[m1] = a.labels[lab] - 1
            continue
        if op == 0x20 or op == 0x22 or op == 0x23 or op == 0x63:
            sub = U("sub"); ptr = U("ptr")
            if op == 0x20: xb = lambda a, s=sub: (a.b(0x20), a.w(s))
            elif op == 0x22: xb = lambda a, p=ptr: (a.b(0x22), a.w(p))
            elif op == 0x23: xb = lambda a, p=ptr: (a.b(0x23), a.w(p))
            else:
                def xb(a, s=sub):
                    opc = a.pc; a.b(0x63); a.rel16(s, opc)
            test(a, nm, op, xb)
            tests[-1]["n1"] = None; tests[-1]["n1label"] = sub
            subs.append((sub, ptr))
            continue
        if op == 0x4C or op == 0x6C or op == 0x7C:
            tgt = U("jt"); ptr = U("jp")
            if op == 0x4C: xb = lambda a, t=tgt: (a.b(0x4C), a.w(t))
            else: xb = lambda a, p=ptr, o=op: (a.b(o), a.w(p))
            test(a, nm, op, xb, n1_label="ret_" + tgt)
            tests[-1]["n1"] = None; tests[-1]["n1label"] = tgt
            subs.append((tgt, ptr))
            continue
        if mode in ("rel", "rel16"):
            for taken in (True, False):
                st = BR[name][0 if taken else 1]
                if st is None: continue
                lab = U("br")
                if mode == "rel":
                    xb = lambda a, l=lab, o=op: (a.b(o), a.rel8(l))
                else:
                    def xb(a, l=lab, o=op):
                        opc = a.pc; a.b(o); a.rel16(l, opc)
                test(a, nm + (" taken" if taken else " not taken"), op, xb, setup=st, n1_label=lab)
            # taken across a page (1/2 MHz charge an extra cycle)
            if mode == "rel" and BR[name][0] is not None:
                st = BR[name][0]
                a.b(*st)
                while (a.pc + 3) & 0xFF != 0xFC: a.b(NOP)
                a.b(NOP, NOP); n0 = a.pc; a.b(NOP); x = a.pc
                lab = U("brp"); a.b(op); a.rel8(lab)
                for _ in range(8): a.b(NOP)
                a.label(lab); n1 = a.pc; a.b(NOP, NOP, NOP)
                tests.append(dict(name=nm + " taken, page cross", op=op, n0=n0, x=x, n1=n1))
            continue
        if mode == "zpr":                       # BBR/BBS: $92 = 0, $93 = $FF
            for taken in (True, False):
                isbbr = name.startswith("BBR")
                zpv = (0x92 if taken else 0x93) if isbbr else (0x93 if taken else 0x92)
                lab = U("bb")
                xb = lambda a, l=lab, o=op, z=zpv: (a.b(o, z), a.rel8(l))
                test(a, nm + (" taken" if taken else " not taken"), op, xb, n1_label=lab)
            continue
        if mode == "isy":                       # (d,SP),Y: pointer pushed first
            test(a, nm, op, [op, 0x01], setup=(0xF4, 0x00, 0x30), post=(0x68, 0x68))
            continue
        # stack pairs and register-sensitive ops
        setup, post = [], []
        if name in ("PLA", "PLX", "PLY", "PLZ", "PLP"):
            setup = [{"PLA": 0x48, "PLX": 0xDA, "PLY": 0x5A, "PLZ": 0xDB, "PLP": 0x08}[name]]
        if name in ("PHA", "PHX", "PHY", "PHZ", "PHP"): post = [0x68]
        if name == "PHW": post = [0x68, 0x68]
        if name == "TXS": setup = [0xBA]                    # TSX first
        if name == "TYS": setup = [0x0B]                    # TSY first
        if name == "TAB": setup = [0xA9, 0x00]
        if name == "MAP": setup = list(RESET)
        if name == "SEE": post = [0x02]                     # CLE after
        if name == "SED": post = [0xD8]
        if name == "CLI": post = [0x78]
        if name in ("TSX", "TSY", "LDX", "LDY", "LDZ", "INX", "INY", "INZ", "DEX", "DEY", "DEZ",
                    "TAX", "TAY", "TAZ", "TXA", "TYA", "TZA", "TBA", "PLX", "PLY", "PLZ", "PLA"):
            post = post + list(RESET)
        if name == "TXS" or name == "TYS": post = post + list(RESET)
        test(a, nm, op, [op] + operand(mode), setup=setup, post=post)
    return subs

QOPS = [  # quad ops: 42 42 op [operand]
    (0x05, "ORQ zp"), (0x0D, "ORQ abs"), (0x12, "ORQ (zp)"),
    (0x25, "ANDQ zp"), (0x2D, "ANDQ abs"), (0x32, "ANDQ (zp)"),
    (0x45, "EORQ zp"), (0x4D, "EORQ abs"), (0x52, "EORQ (zp)"),
    (0x65, "ADCQ zp"), (0x6D, "ADCQ abs"), (0x72, "ADCQ (zp)"),
    (0x85, "STQ zp"), (0x8D, "STQ abs"), (0x92, "STQ (zp)"),
    (0xA5, "LDQ zp"), (0xAD, "LDQ abs"), (0xB2, "LDQ (zp)"),
    (0xC5, "CPQ zp"), (0xCD, "CPQ abs"), (0xD2, "CPQ (zp)"),
    (0xE5, "SBCQ zp"), (0xED, "SBCQ abs"), (0xF2, "SBCQ (zp)"),
    (0x24, "BITQ zp"), (0x2C, "BITQ abs"),
    (0x0A, "ASLQ A"), (0x06, "ASLQ zp"), (0x0E, "ASLQ abs"), (0x16, "ASLQ zp,X"), (0x1E, "ASLQ abs,X"),
    (0x4A, "LSRQ A"), (0x46, "LSRQ zp"), (0x4E, "LSRQ abs"), (0x56, "LSRQ zp,X"), (0x5E, "LSRQ abs,X"),
    (0x2A, "ROLQ A"), (0x26, "ROLQ zp"), (0x2E, "ROLQ abs"), (0x36, "ROLQ zp,X"), (0x3E, "ROLQ abs,X"),
    (0x6A, "RORQ A"), (0x66, "RORQ zp"), (0x6E, "RORQ abs"), (0x76, "RORQ zp,X"), (0x7E, "RORQ abs,X"),
    (0x43, "ASRQ A"), (0x44, "ASRQ zp"), (0x54, "ASRQ zp,X"),
    (0x1A, "INQ A"), (0xE6, "INQ zp"), (0xEE, "INQ abs"), (0xF6, "INQ zp,X"), (0xFE, "INQ abs,X"),
    (0x3A, "DEQ A"), (0xC6, "DEQ zp"), (0xCE, "DEQ abs"), (0xD6, "DEQ zp,X"), (0xDE, "DEQ abs,X"),
]
FAR = [0x12, 0x32, 0x52, 0x72, 0x92, 0xB2, 0xD2, 0xF2]

def gen_prefixed(a):
    for op, nm in QOPS:
        mode = nm.split()[1]
        opnd = {"zp": [0xA0], "abs": [0x10, 0x30], "(zp)": [ZPP], "A": [], "zp,X": [0xA0], "abs,X": [0x10, 0x30]}[mode]
        test(a, nm, 0x4242 << 8 | op, [0x42, 0x42, op] + opnd, post=list(RESET))
    for op in FAR:
        base = OPS[op].split()[0]
        test(a, base + " [zp],Z", 0xEA << 8 | op, [0xEA, op, ZPP])
    for op in (0x12, 0x32, 0x52, 0x72, 0x92, 0xB2, 0xD2, 0xF2):
        q = {0x12: "ORQ", 0x32: "ANDQ", 0x52: "EORQ", 0x72: "ADCQ", 0x92: "STQ", 0xB2: "LDQ", 0xD2: "CPQ", 0xF2: "SBCQ"}[op]
        test(a, q + " [zp]", 0x4242EA << 8 | op, [0x42, 0x42, 0xEA, op, ZPP], post=list(RESET))

def calibrate(a):
    # known 6502-table costs: NOP 2, LDA# 2, LDA abs 4, INC abs 6, PHA 3, PLA 4, JSR... (1/2 MHz)
    for _ in range(2):
        test(a, "cal NOP", 0xEA, [0xEA])
        test(a, "cal LDA abs", 0xAD, [0xAD, 0x00, 0x30])
        test(a, "cal INC abs", 0xEE, [0xEE, 0x00, 0x30])
        test(a, "cal LDA #", 0xA9, [0xA9, 0x00])

def main():
    stub(f4502=True)
    chip[0x80:0x84] = bytes([0x00, 0x30, 0x00, 0x00])
    chip[0x92] = 0x00; chip[0x93] = 0xFF
    a = Asm(0x1000)
    a.b(*RESET)
    calibrate(a)
    subs = gen_main(a)
    gen_prefixed(a)
    calibrate(a)
    end = a.pc; a.b(0x4C, end & 0xFF, end >> 8)
    assert a.pc < 0x2C00, hex(a.pc)
    # subroutine / jump targets and their pointers at $5000+
    s = Asm(0x5000); s.labels = a.labels; s.fix = a.fix
    for lab, ptr in subs:
        s.label(lab); s.b(NOP, NOP, NOP)
        is_sub = lab.startswith("sub")
        if is_sub:
            # return through a measured-free RTS: back to the code after the JSR/BSR
            s.b(0x60)
        else:
            s.b(0x4C); s.w("ret_" + lab)
        s.label(ptr); s.w(lab)
    a.resolve()
    for t in tests:
        if t["n1"] is None: t["n1"] = a.labels[t.pop("n1label")]
    open("hyppo.bin", "wb").write(hyppo)
    open("chipram.bin", "wb").write(chip)
    json.dump(tests, open("manifest.json", "w"), indent=0)

if __name__ == "__main__":
    main()
