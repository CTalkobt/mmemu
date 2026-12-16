#!/usr/bin/env python3
"""mkdoc.py OUT.md: the 45GS02 timing document from timings.csv and
interrupts.csv (this directory)."""
import csv, os, sys

here = os.path.dirname(os.path.abspath(__file__))
rows = list(csv.DictReader(open(os.path.join(here, "timings.csv"))))
irqs = list(csv.DictReader(open(os.path.join(here, "interrupts.csv"))))

MODE = {"imp": "", "acc": "A", "imm": "#$nn", "zp": "$nn", "zpx": "$nn,X", "zpy": "$nn,Y",
        "abs": "$nnnn", "absx": "$nnnn,X", "absy": "$nnnn,Y", "izx": "($nn,X)", "izy": "($nn),Y",
        "izz": "($nn),Z", "isy": "($nn,SP),Y", "ind": "($nnnn)", "indx": "($nnnn,X)",
        "rel": "rr", "rel16": "rrrr", "zpr": "$nn,rr", "immw": "#$nnnn"}

def instr(name):
    parts = name.split(" ", 2)
    if len(parts) >= 2 and parts[1] in MODE:
        text = (parts[0] + " " + MODE[parts[1]]).strip()
        if parts[0] == "NOP": text = "NOP / EOM"
        if parts[0] == "NEG" and parts[1] == "acc": text = "NEG"
        extra = parts[2] if len(parts) > 2 else ""
        return text, extra
    # Q and far forms: "ORQ zp", "LDA [zp],Z", "STQ [zp]"
    m, rest = name.split(" ", 1)
    rest = {"zp": "$nn", "abs": "$nnnn", "(zp)": "($nn)", "A": "Q", "zp,X": "$nn,X",
            "abs,X": "$nnnn,X", "[zp],Z": "[$nn],Z", "[zp]": "[$nn]"}.get(rest, rest)
    return m + " " + rest, ""

def cell(eff, charged):
    return eff if eff == charged else "%s (%s)" % (eff, charged)

def main():
    out = []
    w = out.append
    w("# 45GS02 instruction timing (MEGA65)")
    w("")
    w("Cycle counts and bus use of every 45GS02 opcode, and of its 32-bit (`NEG NEG`) and far "
      "(`NOP`) forms, from a simulation of the MEGA65's CPU in GHDL. mmsim uses these numbers "
      "(`timings_45gs02.h`, `bus_45gs02.h`), and its unit tests check them.")
    w("")
    w("## 1. How they were measured")
    w("")
    w("- **Source:** `gs4510.vhdl` of mega65-core (commit `3c0c27feb`, 2026-10-31), run in GHDL 4.1 "
      "with the core's `cpu_only` test bench, a simulated chip RAM and the real reset into HYPPO. "
      "A HYPPO stub exits to user mode with the 4502 personality and no MAP.")
    w("- **Program:** each instruction runs once, between `SEI` fillers, with code and data in chip "
      "RAM (`tests/45gs02/ghdl/gen.py`). Branches run once taken and once not taken; 8-bit branches "
      "also once taken across a page.")
    w("- **40.5 MHz:** 40.5 MHz clocks from the instruction's decode to the next one's. After a "
      "write the next opcode needs its own fetch clock, so that clock is counted with the writing "
      "instruction.")
    w("- **1, 2 and 3.5 MHz:** below 40.5 MHz the CPU still runs at 40.5 MHz, but each instruction adds "
      "its `cycle_count_lut` entry to a backlog of phi cycles. The CPU waits while more than one "
      "cycle is owed. 1 and 2 MHz charge from the 6502 column, 3.5 MHz from the 4502 one. "
      "The tables give the measured cycles, with the backlog charge in brackets when they differ. 1 and 2 MHz "
      "give the same numbers.")
    w("- **Re-run:** `tests/45gs02/ghdl/run.sh <mega65-core>` (about 13 minutes) regenerates the "
      "numbers, `timings.csv`, `interrupts.csv` and `bus_45gs02.h`. [README-45GS02-GHDL.md](README-45GS02-GHDL.md) "
      "describes the method in detail.")
    w("")
    w("## 2. Rules")
    w("")
    w("| | 40.5 MHz | 3.5 MHz | 1 and 2 MHz |")
    w("|---|---|---|---|")
    w("| 8-bit branch taken | +2 (BRA: in its count) | +0 | +1, and +1 if the target's page differs from the next instruction's |")
    w("| 16-bit branch taken | +1 (BRA: in its count) | +0 | +1 (BRA included; BSR not) |")
    w("| BBR/BBS taken | +1 | +0 | +0 |")
    w("| Indexed page crossing | none | none | none |")
    w("| Prefix bytes (`NEG`, `NOP`) | in the form's count | each its own column entry | each its own column entry |")
    w("| BRK | in its count | +7 with `$D710` bit 1 (on at reset) | +7 with `$D710` bit 1 |")
    w("| IRQ, NMI | 8, or 7 from `InstructionFetch` (section 3) | 7 with `$D710` bit 1, plus the pre-empted opcode | the same |")
    w("")
    w("- Taken-branch charges below 40.5 MHz need `$D710` bit 3 (BRCOST), which is on at reset.")
    w("- **Zero entries:** in the 6502 column the 4502-only opcodes (`CLE`, `($nn),Z`, `JSR ($nnnn)`, "
      "`NEG` and others) are 0. They take only their 40.5 MHz clocks, but no instruction can run ahead "
      "on the backlog, so a phi cycle is often lost. The tables give what the simulation measured "
      "with `SEI` around them. In other code the loss can differ by a cycle.")
    w("- No badlines and no wait states: the CPU ran from chip RAM with no VIC-IV attached. A "
      "badline stops the CPU at 1 and 2 MHz (`$D710` bit 0).")
    w("- **Differences from MEGAcyc** (LGB's measurements, used by xemu): `ADC [$nn],Z` and `LDA "
      "[$nn],Z` take 10 clocks here, the same as the other far `($nn),Z` reads, where MEGAcyc gives 14 and 13. xemu also "
      "charges a page crossing for taken 8-bit branches at 40.5 MHz, which the VHDL does not.")
    w("")
    w("## 3. Interrupts")
    w("")
    w("A second program (`irqgen.py`) asserts IRQ or NMI in the test bench at chosen instructions "
      "and records where and how the CPU takes it.")
    w("")
    w("- **Where.** The CPU checks for an interrupt when it decodes an opcode, and in the "
      "`InstructionFetch` state, which some instructions end in.")
    w("  - **Not after a single-cycle instruction.** The decode just after one (the one-byte "
      "register and flag instructions such as `CLC`, `SEI`, `TAX`, `INX`, and the `NEG` and `NOP` "
      "prefixes) doesn't check. The block lasts until an implied, accumulator or immediate "
      "instruction that isn't single-cycle has been decoded. After `CLC`, `LDA abs`, `LDA abs`, "
      "an IRQ waits until after the next `LDA #`, `PHA` or similar.")
    w("  - **Q and far forms.** Their prefixes are single-cycle instructions, so an interrupt "
      "never follows a Q or `[$nn],Z` instruction directly, except a Q read-modify-write in memory.")
    w("  - **`InstructionFetch`** takes a pending interrupt whatever the block says. Read-modify-writes "
      "in memory, `TSB`/`TRB`, `RMB`/`SMB`, `BBR`/`BBS`, taken 8-bit branches, all 16-bit branches "
      "except `BSR`, `CLE`, `CLI`, `JMP`, `MAP`, and the pushes and pulls end there.")
    w("  - **`CLI`.** An IRQ that is already waiting is taken straight after `CLI`, even before a "
      "`SEI` that follows it. The IRQ latch fills only on a clock with `I` clear, so at 40.5 MHz it "
      "misses CLI's `InstructionFetch` and the next decode takes it, in 8 clocks.")
    w("- **40.5 MHz.** 8 clocks from the end of the last instruction to the handler's first decode: "
      "the next opcode's decode, which is thrown away, `Interrupt`, the two pushes after it, three "
      "vector states and the handler's opcode fetch. Taken in `InstructionFetch` it is 7: there is "
      "no decode to throw away. That needs the interrupt latched a clock before; a line that goes low "
      "on the `InstructionFetch` clock itself is taken at the next decode, in 8. Three clocks write "
      "and the rest read, so the audio DMA gets no idle clock.")
    w("- **1, 2 and 3.5 MHz.** With `$D710` bit 1 (SLIEN, on at reset) the interrupt adds 7 "
      "to the phi backlog. Taken at a decode, that decode has already charged its opcode's cycles, "
      "and the opcode is charged again when it runs after `RTI`. The interrupt therefore costs 7 plus the "
      "pre-empted opcode's entry, at least 1. Without SLIEN only the pre-empted opcode's charge is left. "
      "When an IRQ arrives during a slow instruction, the CPU usually takes it before the next "
      "instruction rather than after it, because it is waiting on the backlog when the line goes low.")
    w("")
    w("The cases, with SLIEN on. The 3.5 and 1 MHz columns give the cycles measured, with the "
      "backlog charge in brackets where it differs, then the pre-empted opcode's part of the charge. "
      "Where they differ, the pre-empted opcode's entry is 0, which still costs a cycle, or the "
      "instruction around the interrupt is a Q or `($nn),Z` form, which measures a cycle more at "
      "1 MHz anyway.")
    w("")
    w("| Case | Taken after | 40.5 MHz | 3.5 MHz | pre-empted | 1 MHz | pre-empted |")
    w("|---|---|---:|---:|---:|---:|---:|")
    for r in irqs:
        if r["slien"] != "1": continue
        m3, m1 = "%g" % round(float(r["cycles_3_5mhz"])), "%g" % round(float(r["cycles_1mhz"]))
        w("| %s | `$%s` | %s | %s | %s | %s | %s |" % (r["name"], r["after"], r["entry_40mhz"],
          cell(m3, r["charged_3_5mhz"]), r["aborted_3_5mhz"], cell(m1, r["charged_1mhz"]), r["aborted_1mhz"]))
    w("")
    w("\"Taken after\" is the address of the last instruction that ran before the interrupt at "
      "40.5 MHz (see `irqprogram.hex`). The line went low as the named instruction finished in the "
      "\"after\" cases, and as the filler before it finished in the \"during\" cases. A line that goes low "
      "on the clock an instruction ends is seen one instruction later unless that instruction ended "
      "in `InstructionFetch`.")
    w("")
    w("## 4. Bus use at 40.5 MHz")
    w("")
    w("One character per clock: `C` reads the instruction stream, `D` reads data (operands, "
      "pointers, the stack), `W` writes, and `.` leaves chip RAM idle.")
    w("")
    w("The audio DMA can fetch a sample byte only on an idle clock, or on one where the CPU reads "
      "something other than chip RAM (I/O, HYPPO RAM). An audio fetch takes the first such clock "
      "after it is posted, and the next fetch is posted 3 clocks later. A loop of stores, "
      "immediates and branches therefore starves the audio DMA. The F018 DMA pauses a copy or fill "
      "while an audio fetch is waiting.")
    w("")
    w("## 5. Opcodes")
    w("")
    w("| Opcode | Instruction | 40.5 MHz | 3.5 MHz | 1/2 MHz | Bus (40.5 MHz) |")
    w("|---|---|---:|---:|---:|---|")
    for r in rows:
        text, extra = instr(r["name"])
        if extra: text += " (" + extra + ")"
        w("| `%s` | `%s` | %s | %s | %s | `%s` |" % (r["opcode"], text, r["clocks_40mhz"],
          cell(r["cycles_3_5mhz"], r["charged_3_5mhz"]), cell(r["cycles_1mhz"], r["charged_1mhz"]),
          r["bus_40mhz"]))
    w("")
    w("## See also")
    w("")
    w("- [README-45GS02-GHDL.md](README-45GS02-GHDL.md): how these figures were measured.")
    w("- [README-45GS02.md](README-45GS02.md): the 45GS02 core.")
    w("- [README-MEGA65.md](README-MEGA65.md): the machine, including the audio DMA.")
    w("")
    open(sys.argv[1], "w").write("\n".join(out))


if __name__ == "__main__":
    main()
