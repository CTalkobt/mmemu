# 45GS02 instruction timing (MEGA65)

Cycle counts and bus use of every 45GS02 opcode, and of its 32-bit (`NEG NEG`) and far (`NOP`) forms, from a simulation of the MEGA65's CPU in GHDL. mmsim uses these numbers (`timings_45gs02.h`, `bus_45gs02.h`), and its unit tests check them.

## 1. How they were measured

- **Source:** `gs4510.vhdl` of mega65-core (commit `3c0c27feb`, 2026-10-31), run in GHDL 4.1 with the core's `cpu_only` test bench, a simulated chip RAM and the real reset into HYPPO. A HYPPO stub exits to user mode with the 4502 personality and no MAP.
- **Program:** each instruction runs once, between `SEI` fillers, with code and data in chip RAM (`tests/45gs02/ghdl/gen.py`). Branches run once taken and once not taken; 8-bit branches also once taken across a page.
- **40.5 MHz:** 40.5 MHz clocks from the instruction's decode to the next one's. After a write the next opcode needs its own fetch clock, so that clock is counted with the writing instruction.
- **1, 2 and 3.5 MHz:** below 40.5 MHz the CPU still runs at 40.5 MHz, but each instruction adds its `cycle_count_lut` entry to a backlog of phi cycles. The CPU waits while more than one cycle is owed. 1 and 2 MHz charge from the 6502 column, 3.5 MHz from the 4502 one. The tables give the measured cycles, with the backlog charge in brackets when they differ. 1 and 2 MHz give the same numbers.
- **Re-run:** `tests/45gs02/ghdl/run.sh <mega65-core>` (about 13 minutes) regenerates the numbers, `timings.csv`, `interrupts.csv` and `bus_45gs02.h`. [README-45GS02-GHDL.md](README-45GS02-GHDL.md) describes the method in detail.

## 2. Rules

| | 40.5 MHz | 3.5 MHz | 1 and 2 MHz |
|---|---|---|---|
| 8-bit branch taken | +2 (BRA: in its count) | +0 | +1, and +1 if the target's page differs from the next instruction's |
| 16-bit branch taken | +1 (BRA: in its count) | +0 | +1 (BRA included; BSR not) |
| BBR/BBS taken | +1 | +0 | +0 |
| Indexed page crossing | none | none | none |
| Prefix bytes (`NEG`, `NOP`) | in the form's count | each its own column entry | each its own column entry |
| BRK | in its count | +7 with `$D710` bit 1 (on at reset) | +7 with `$D710` bit 1 |
| IRQ, NMI | 8, or 7 from `InstructionFetch` (section 3) | 7 with `$D710` bit 1, plus the pre-empted opcode | the same |

- Taken-branch charges below 40.5 MHz need `$D710` bit 3 (BRCOST), which is on at reset.
- **Zero entries:** in the 6502 column the 4502-only opcodes (`CLE`, `($nn),Z`, `JSR ($nnnn)`, `NEG` and others) are 0. They take only their 40.5 MHz clocks, but no instruction can run ahead on the backlog, so a phi cycle is often lost. The tables give what the simulation measured with `SEI` around them. In other code the loss can differ by a cycle.
- No badlines and no wait states: the CPU ran from chip RAM with no VIC-IV attached. A badline stops the CPU at 1 and 2 MHz (`$D710` bit 0).
- **Differences from MEGAcyc** (LGB's measurements, used by xemu): `ADC [$nn],Z` and `LDA [$nn],Z` take 10 clocks here, the same as the other far `($nn),Z` reads, where MEGAcyc gives 14 and 13. xemu also charges a page crossing for taken 8-bit branches at 40.5 MHz, which the VHDL does not.

## 3. Interrupts

A second program (`irqgen.py`) asserts IRQ or NMI in the test bench at chosen instructions and records where and how the CPU takes it.

- **Where.** The CPU checks for an interrupt when it decodes an opcode, and in the `InstructionFetch` state, which some instructions end in.
  - **Not after a single-cycle instruction.** The decode just after one (the one-byte register and flag instructions such as `CLC`, `SEI`, `TAX`, `INX`, and the `NEG` and `NOP` prefixes) doesn't check. The block lasts until an implied, accumulator or immediate instruction that isn't single-cycle has been decoded. After `CLC`, `LDA abs`, `LDA abs`, an IRQ waits until after the next `LDA #`, `PHA` or similar.
  - **Q and far forms.** Their prefixes are single-cycle instructions, so an interrupt never follows a Q or `[$nn],Z` instruction directly, except a Q read-modify-write in memory.
  - **`InstructionFetch`** takes a pending interrupt whatever the block says. Read-modify-writes in memory, `TSB`/`TRB`, `RMB`/`SMB`, `BBR`/`BBS`, taken 8-bit branches, all 16-bit branches except `BSR`, `CLE`, `CLI`, `JMP`, `MAP`, and the pushes and pulls end there.
  - **`CLI`.** An IRQ that is already waiting is taken straight after `CLI`, even before a `SEI` that follows it. The IRQ latch fills only on a clock with `I` clear, so at 40.5 MHz it misses CLI's `InstructionFetch` and the next decode takes it, in 8 clocks.
- **40.5 MHz.** 8 clocks from the end of the last instruction to the handler's first decode: the next opcode's decode, which is thrown away, `Interrupt`, the two pushes after it, three vector states and the handler's opcode fetch. Taken in `InstructionFetch` it is 7: there is no decode to throw away. That needs the interrupt latched a clock before; a line that goes low on the `InstructionFetch` clock itself is taken at the next decode, in 8. Three clocks write and the rest read, so the audio DMA gets no idle clock.
- **1, 2 and 3.5 MHz.** With `$D710` bit 1 (SLIEN, on at reset) the interrupt adds 7 to the phi backlog. Taken at a decode, that decode has already charged its opcode's cycles, and the opcode is charged again when it runs after `RTI`. The interrupt therefore costs 7 plus the pre-empted opcode's entry, at least 1. Without SLIEN only the pre-empted opcode's charge is left. When an IRQ arrives during a slow instruction, the CPU usually takes it before the next instruction rather than after it, because it is waiting on the backlog when the line goes low.

The cases, with SLIEN on. The 3.5 and 1 MHz columns give the cycles measured, with the backlog charge in brackets where it differs, then the pre-empted opcode's part of the charge. Where they differ, the pre-empted opcode's entry is 0, which still costs a cycle, or the instruction around the interrupt is a Q or `($nn),Z` form, which measures a cycle more at 1 MHz anyway.

| Case | Taken after | 40.5 MHz | 3.5 MHz | pre-empted | 1 MHz | pre-empted |
|---|---|---:|---:|---:|---:|---:|
| IRQ entry | `$1026` | 8 | 9 | 2 | 9 | 2 |
| NMI entry | `$103D` | 8 | 9 | 2 | 9 | 2 |
| NMI entry, I clear | `$1055` | 8 | 9 | 2 | 9 | 2 |
| IRQ after CLC | `$106C` | 8 | 9 | 2 | 9 | 2 |
| IRQ after LDA zp | `$1084` | 8 | 9 | 2 | 9 | 2 |
| IRQ after LDA abs | `$109D` | 8 | 9 | 2 | 9 | 2 |
| IRQ after STA abs | `$10B6` | 8 | 9 | 2 | 9 | 2 |
| IRQ after INC abs | `$10CC` | 8 | 9 | 2 | 9 | 2 |
| IRQ after BEQ taken | `$10E5` | 8 | 9 | 2 | 9 | 2 |
| IRQ after BNE not taken | `$10FF` | 8 | 9 | 2 | 9 | 2 |
| IRQ after JMP abs | `$1115` | 8 | 9 | 2 | 9 | 2 |
| IRQ after CLI | `$112E` | 8 | 7 | 0 | 7 | 0 |
| IRQ after PHA | `$1145` | 8 | 7 | 0 | 7 | 0 |
| IRQ after LDA (zp),Z | `$115F` | 8 | 9 | 2 | 10 (9) | 2 |
| IRQ after LDQ abs | `$117A` | 8 | 9 | 2 | 10 (9) | 2 |
| IRQ after CLC CLC CLC | `$1193` | 8 | 9 | 2 | 9 | 2 |
| NMI after CLC CLC CLC | `$11AB` | 8 | 9 | 2 | 9 | 2 |
| IRQ during CLC, then LDA abs | `$11C8` | 8 | 8 | 1 | 9 | 2 |
| IRQ during CLC, then LDA zp | `$11E3` | 8 | 8 | 1 | 9 | 2 |
| IRQ during CLC, then INC abs | `$11FA` | 7 | 8 | 1 | 9 | 2 |
| IRQ during CLC, then JMP abs | `$1217` | 7 | 8 | 1 | 9 | 2 |
| IRQ during CLC, then PHA PLA | `$1234` | 7 | 8 | 1 | 9 | 2 |
| IRQ during CLC, then LDA # | `$124D` | 8 | 8 | 1 | 9 | 2 |
| IRQ during LDA abs | `$1267` | 8 | 11 | 4 | 11 | 4 |
| IRQ during INC abs | `$1280` | 7 | 12 | 5 | 13 | 6 |
| IRQ during LDQ abs | `$129E` | 8 | 9 | 2 | 9 (7) | 0 |
| IRQ during ASLQ zp | `$12B4` | 7 | 10 (9) | 2 | 9 (7) | 0 |
| IRQ during LDA [zp],Z | `$12D1` | 8 | 8 | 1 | 9 | 2 |
| IRQ during LDA (zp),Z | `$12E7` | 8 | 12 | 5 | 9 (7) | 0 |
| IRQ during BEQ taken | `$12FF` | 7 | 9 | 2 | 9 | 2 |
| IRQ during PLA | `$1318` | 7 | 10 | 3 | 11 | 4 |
| IRQ pending, then CLI | `$132E` | 8 | 7 | 0 | 7 | 0 |
| IRQ pending, CLI SEI | `$1344` | 8 | 7 | 0 | 7 | 0 |

"Taken after" is the address of the last instruction that ran before the interrupt at 40.5 MHz (see `irqprogram.hex`). The line went low as the named instruction finished in the "after" cases, and as the filler before it finished in the "during" cases. A line that goes low on the clock an instruction ends is seen one instruction later unless that instruction ended in `InstructionFetch`.

## 4. Bus use at 40.5 MHz

One character per clock: `C` reads the instruction stream, `D` reads data (operands, pointers, the stack), `W` writes, and `.` leaves chip RAM idle.

The audio DMA can fetch a sample byte only on an idle clock, or on one where the CPU reads something other than chip RAM (I/O, HYPPO RAM). An audio fetch takes the first such clock after it is posted, and the next fetch is posted 3 clocks later. A loop of stores, immediates and branches therefore starves the audio DMA. The F018 DMA pauses a copy or fill while an audio fetch is waiting.

## 5. Opcodes

| Opcode | Instruction | 40.5 MHz | 3.5 MHz | 1/2 MHz | Bus (40.5 MHz) |
|---|---|---:|---:|---:|---|
| `00` | `BRK` | 9 | 14 | 14 | `CCWWWDDDC` |
| `01` | `ORA ($nn,X)` | 7 | 5 | 6 | `CCDD.DC` |
| `02` | `CLE` | 3 | 2 | 1 (0) | `CCC` |
| `03` | `SEE` | 1 | 2 | 8 | `C` |
| `04` | `TSB $nn` | 6 | 4 | 3 | `C.DCWC` |
| `05` | `ORA $nn` | 4 | 3 | 3 | `C.DC` |
| `06` | `ASL $nn` | 6 | 4 | 5 | `C.DCWC` |
| `07` | `RMB0 $nn` | 6 | 4 | 5 | `C.DCWC` |
| `08` | `PHP` | 3 | 3 | 3 | `CWC` |
| `09` | `ORA #$nn` | 2 | 2 | 2 | `CC` |
| `0A` | `ASL A` | 1 | 1 | 2 | `C` |
| `0B` | `TSY` | 1 | 1 | 2 | `C` |
| `0C` | `TSB $nnnn` | 7 | 5 | 4 | `CC.DCWC` |
| `0D` | `ORA $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `0E` | `ASL $nnnn` | 7 | 5 | 6 | `CC.DCWC` |
| `0F` | `BBR0 $nn,rr (taken)` | 6 | 4 | 6 | `CCDCCC` |
| `0F` | `BBR0 $nn,rr (not taken)` | 5 | 4 | 6 | `CCDCC` |
| `10` | `BPL rr (taken)` | 4 | 2 | 3 | `CCCC` |
| `10` | `BPL rr (not taken)` | 2 | 2 | 2 | `CC` |
| `10` | `BPL rr (taken, page cross)` | 4 | 2 | 4 | `CCCC` |
| `11` | `ORA ($nn),Y` | 7 | 5 | 5 | `CCDD.DC` |
| `12` | `ORA ($nn),Z` | 7 | 5 | 1 (0) | `CCDD.DC` |
| `13` | `BPL rrrr (taken)` | 5 | 3 | 9 | `CCCCC` |
| `13` | `BPL rrrr (not taken)` | 4 | 3 | 8 | `CCCC` |
| `14` | `TRB $nn` | 6 | 4 | 4 | `C.DCWC` |
| `15` | `ORA $nn,X` | 4 | 3 | 4 | `C.DC` |
| `16` | `ASL $nn,X` | 6 | 4 | 6 | `C.DCWC` |
| `17` | `RMB1 $nn` | 6 | 4 | 6 | `C.DCWC` |
| `18` | `CLC` | 1 | 1 | 2 | `C` |
| `19` | `ORA $nnnn,Y` | 5 | 4 | 4 | `CC.DC` |
| `1A` | `INC A` | 1 | 1 | 2 | `C` |
| `1B` | `INZ` | 1 | 1 | 7 | `C` |
| `1C` | `TRB $nnnn` | 7 | 5 | 4 | `CC.DCWC` |
| `1D` | `ORA $nnnn,X` | 5 | 4 | 4 | `CC.DC` |
| `1E` | `ASL $nnnn,X` | 7 | 5 | 7 | `CC.DCWC` |
| `1F` | `BBR1 $nn,rr (taken)` | 6 | 4 | 7 | `CCDCCC` |
| `1F` | `BBR1 $nn,rr (not taken)` | 5 | 4 | 7 | `CCDCC` |
| `20` | `JSR $nnnn` | 5 | 5 | 6 | `CCWWD` |
| `21` | `AND ($nn,X)` | 7 | 5 | 6 | `CCDD.DC` |
| `22` | `JSR ($nnnn)` | 8 | 7 | 1 (0) | `CCCDDWWC` |
| `23` | `JSR ($nnnn,X)` | 8 | 7 | 8 | `CCCDDWWC` |
| `24` | `BIT $nn` | 4 | 3 | 3 | `C.DC` |
| `25` | `AND $nn` | 4 | 3 | 3 | `C.DC` |
| `26` | `ROL $nn` | 6 | 4 | 5 | `C.DCWC` |
| `27` | `RMB2 $nn` | 6 | 4 | 5 | `C.DCWC` |
| `28` | `PLP` | 4 | 3 | 4 | `CDCC` |
| `29` | `AND #$nn` | 2 | 2 | 2 | `CC` |
| `2A` | `ROL A` | 1 | 1 | 2 | `C` |
| `2B` | `TYS` | 1 | 1 | 2 | `C` |
| `2C` | `BIT $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `2D` | `AND $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `2E` | `ROL $nnnn` | 7 | 5 | 6 | `CC.DCWC` |
| `2F` | `BBR2 $nn,rr (taken)` | 6 | 4 | 6 | `CCDCCC` |
| `2F` | `BBR2 $nn,rr (not taken)` | 5 | 4 | 6 | `CCDCC` |
| `30` | `BMI rr (taken)` | 4 | 2 | 3 | `CCCC` |
| `30` | `BMI rr (not taken)` | 2 | 2 | 2 | `CC` |
| `30` | `BMI rr (taken, page cross)` | 4 | 2 | 4 | `CCCC` |
| `31` | `AND ($nn),Y` | 7 | 5 | 5 | `CCDD.DC` |
| `32` | `AND ($nn),Z` | 7 | 5 | 1 (0) | `CCDD.DC` |
| `33` | `BMI rrrr (taken)` | 5 | 3 | 9 | `CCCCC` |
| `33` | `BMI rrrr (not taken)` | 4 | 3 | 8 | `CCCC` |
| `34` | `BIT $nn,X` | 4 | 3 | 4 | `C.DC` |
| `35` | `AND $nn,X` | 4 | 3 | 4 | `C.DC` |
| `36` | `ROL $nn,X` | 6 | 4 | 6 | `C.DCWC` |
| `37` | `RMB3 $nn` | 6 | 4 | 6 | `C.DCWC` |
| `38` | `SEC` | 1 | 1 | 2 | `C` |
| `39` | `AND $nnnn,Y` | 5 | 4 | 4 | `CC.DC` |
| `3A` | `DEC A` | 1 | 1 | 2 | `C` |
| `3B` | `DEZ` | 1 | 1 | 7 | `C` |
| `3C` | `BIT $nnnn,X` | 5 | 4 | 4 | `CC.DC` |
| `3D` | `AND $nnnn,X` | 5 | 4 | 4 | `CC.DC` |
| `3E` | `ROL $nnnn,X` | 7 | 5 | 7 | `CC.DCWC` |
| `3F` | `BBR3 $nn,rr (taken)` | 6 | 4 | 7 | `CCDCCC` |
| `3F` | `BBR3 $nn,rr (not taken)` | 5 | 4 | 7 | `CCDCC` |
| `40` | `RTI` | 6 | 5 | 6 | `CDDDCC` |
| `41` | `EOR ($nn,X)` | 7 | 5 | 6 | `CCDD.DC` |
| `42` | `NEG` | 1 | 2 | 0 | `C` |
| `43` | `ASR A` | 1 | 2 | 8 | `C` |
| `44` | `ASR $nn` | 6 | 4 | 3 | `C.DCWC` |
| `45` | `EOR $nn` | 4 | 3 | 3 | `C.DC` |
| `46` | `LSR $nn` | 6 | 4 | 5 | `C.DCWC` |
| `47` | `RMB4 $nn` | 6 | 4 | 5 | `C.DCWC` |
| `48` | `PHA` | 3 | 3 | 3 | `CWC` |
| `49` | `EOR #$nn` | 2 | 2 | 2 | `CC` |
| `4A` | `LSR A` | 1 | 1 | 2 | `C` |
| `4B` | `TAZ` | 1 | 1 | 2 | `C` |
| `4C` | `JMP $nnnn` | 5 | 3 | 3 | `CCCCC` |
| `4D` | `EOR $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `4E` | `LSR $nnnn` | 7 | 5 | 6 | `CC.DCWC` |
| `4F` | `BBR4 $nn,rr (taken)` | 6 | 4 | 6 | `CCDCCC` |
| `4F` | `BBR4 $nn,rr (not taken)` | 5 | 4 | 6 | `CCDCC` |
| `50` | `BVC rr (taken)` | 4 | 2 | 3 | `CCCC` |
| `50` | `BVC rr (not taken)` | 2 | 2 | 2 | `CC` |
| `50` | `BVC rr (taken, page cross)` | 4 | 2 | 4 | `CCCC` |
| `51` | `EOR ($nn),Y` | 7 | 5 | 5 | `CCDD.DC` |
| `52` | `EOR ($nn),Z` | 7 | 5 | 1 (0) | `CCDD.DC` |
| `53` | `BVC rrrr (taken)` | 5 | 3 | 9 | `CCCCC` |
| `53` | `BVC rrrr (not taken)` | 4 | 3 | 8 | `CCCC` |
| `54` | `ASR $nn,X` | 6 | 4 | 4 | `C.DCWC` |
| `55` | `EOR $nn,X` | 4 | 3 | 4 | `C.DC` |
| `56` | `LSR $nn,X` | 6 | 4 | 6 | `C.DCWC` |
| `57` | `RMB5 $nn` | 6 | 4 | 6 | `C.DCWC` |
| `58` | `CLI` | 3 | 1 | 2 | `CCC` |
| `59` | `EOR $nnnn,Y` | 5 | 4 | 4 | `CC.DC` |
| `5A` | `PHY` | 3 | 3 | 2 | `CWC` |
| `5B` | `TAB` | 1 | 3 | 7 | `C` |
| `5C` | `MAP` | 3 | 4 | 4 | `CCC` |
| `5D` | `EOR $nnnn,X` | 5 | 4 | 4 | `CC.DC` |
| `5E` | `LSR $nnnn,X` | 7 | 5 | 7 | `CC.DCWC` |
| `5F` | `BBR5 $nn,rr (taken)` | 6 | 4 | 7 | `CCDCCC` |
| `5F` | `BBR5 $nn,rr (not taken)` | 5 | 4 | 7 | `CCDCC` |
| `60` | `RTS` | 5 | 4 | 6 | `CDDCC` |
| `61` | `ADC ($nn,X)` | 7 | 5 | 6 | `CCDD.DC` |
| `62` | `RTS #$nn` | 5 | 7 | 0 | `CDDCC` |
| `63` | `BSR rrrr` | 5 | 5 | 8 | `CCWWD` |
| `64` | `STZ $nn` | 3 | 3 | 3 | `CCW` |
| `65` | `ADC $nn` | 4 | 3 | 3 | `C.DC` |
| `66` | `ROR $nn` | 6 | 4 | 5 | `C.DCWC` |
| `67` | `RMB6 $nn` | 6 | 4 | 5 | `C.DCWC` |
| `68` | `PLA` | 4 | 3 | 4 | `CDCC` |
| `69` | `ADC #$nn` | 2 | 2 | 2 | `CC` |
| `6A` | `ROR A` | 1 | 1 | 2 | `C` |
| `6B` | `TZA` | 1 | 1 | 2 | `C` |
| `6C` | `JMP ($nnnn)` | 7 | 5 | 5 | `CCCDDCC` |
| `6D` | `ADC $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `6E` | `ROR $nnnn` | 7 | 5 | 6 | `CC.DCWC` |
| `6F` | `BBR6 $nn,rr (taken)` | 6 | 4 | 6 | `CCDCCC` |
| `6F` | `BBR6 $nn,rr (not taken)` | 5 | 4 | 6 | `CCDCC` |
| `70` | `BVS rr (taken)` | 4 | 2 | 3 | `CCCC` |
| `70` | `BVS rr (not taken)` | 2 | 2 | 2 | `CC` |
| `70` | `BVS rr (taken, page cross)` | 4 | 2 | 4 | `CCCC` |
| `71` | `ADC ($nn),Y` | 7 | 5 | 5 | `CCDD.DC` |
| `72` | `ADC ($nn),Z` | 7 | 5 | 1 (0) | `CCDD.DC` |
| `73` | `BVS rrrr (taken)` | 5 | 3 | 9 | `CCCCC` |
| `73` | `BVS rrrr (not taken)` | 4 | 3 | 8 | `CCCC` |
| `74` | `STZ $nn,X` | 3 | 3 | 4 | `CCW` |
| `75` | `ADC $nn,X` | 4 | 3 | 4 | `C.DC` |
| `76` | `ROR $nn,X` | 6 | 4 | 6 | `C.DCWC` |
| `77` | `RMB7 $nn` | 6 | 4 | 6 | `C.DCWC` |
| `78` | `SEI` | 1 | 2 | 2 | `C` |
| `79` | `ADC $nnnn,Y` | 5 | 4 | 4 | `CC.DC` |
| `7A` | `PLY` | 4 | 3 | 2 | `CDCC` |
| `7B` | `TBA` | 1 | 1 | 7 | `C` |
| `7C` | `JMP ($nnnn,X)` | 7 | 5 | 4 | `CCCDDCC` |
| `7D` | `ADC $nnnn,X` | 5 | 4 | 4 | `CC.DC` |
| `7E` | `ROR $nnnn,X` | 7 | 5 | 7 | `CC.DCWC` |
| `7F` | `BBR7 $nn,rr (taken)` | 6 | 4 | 7 | `CCDCCC` |
| `7F` | `BBR7 $nn,rr (not taken)` | 5 | 4 | 7 | `CCDCC` |
| `80` | `BRA rr (taken)` | 4 | 2 | 3 | `CCCC` |
| `80` | `BRA rr (taken, page cross)` | 4 | 2 | 4 | `CCCC` |
| `81` | `STA ($nn,X)` | 6 | 5 | 6 | `CCDDCW` |
| `82` | `STA ($nn,SP),Y` | 7 | 6 | 2 | `CCDDDCW` |
| `83` | `BRA rrrr (taken)` | 5 | 3 | 7 | `CCCCC` |
| `84` | `STY $nn` | 3 | 3 | 3 | `CCW` |
| `85` | `STA $nn` | 3 | 3 | 3 | `CCW` |
| `86` | `STX $nn` | 3 | 3 | 3 | `CCW` |
| `87` | `SMB0 $nn` | 6 | 4 | 3 | `C.DCWC` |
| `88` | `DEY` | 1 | 1 | 2 | `C` |
| `89` | `BIT #$nn` | 2 | 2 | 2 | `CC` |
| `8A` | `TXA` | 1 | 1 | 2 | `C` |
| `8B` | `STY $nnnn,X` | 4 | 4 | 2 | `CCCW` |
| `8C` | `STY $nnnn` | 4 | 4 | 4 | `CCCW` |
| `8D` | `STA $nnnn` | 4 | 4 | 4 | `CCCW` |
| `8E` | `STX $nnnn` | 4 | 4 | 4 | `CCCW` |
| `8F` | `BBS0 $nn,rr (taken)` | 6 | 4 | 4 | `CCDCCC` |
| `8F` | `BBS0 $nn,rr (not taken)` | 5 | 4 | 4 | `CCDCC` |
| `90` | `BCC rr (taken)` | 4 | 2 | 3 | `CCCC` |
| `90` | `BCC rr (not taken)` | 2 | 2 | 2 | `CC` |
| `90` | `BCC rr (taken, page cross)` | 4 | 2 | 4 | `CCCC` |
| `91` | `STA ($nn),Y` | 6 | 5 | 6 | `CCDDCW` |
| `92` | `STA ($nn),Z` | 6 | 5 | 1 (0) | `CCDDCW` |
| `93` | `BCC rrrr (taken)` | 5 | 3 | 7 | `CCCCC` |
| `93` | `BCC rrrr (not taken)` | 4 | 3 | 6 | `CCCC` |
| `94` | `STY $nn,X` | 3 | 3 | 4 | `CCW` |
| `95` | `STA $nn,X` | 3 | 3 | 4 | `CCW` |
| `96` | `STX $nn,Y` | 3 | 3 | 4 | `CCW` |
| `97` | `SMB1 $nn` | 6 | 4 | 4 | `C.DCWC` |
| `98` | `TYA` | 1 | 1 | 2 | `C` |
| `99` | `STA $nnnn,Y` | 4 | 4 | 5 | `CCCW` |
| `9A` | `TXS` | 1 | 1 | 2 | `C` |
| `9B` | `STX $nnnn,Y` | 4 | 4 | 5 | `CCCW` |
| `9C` | `STZ $nnnn` | 4 | 4 | 5 | `CCCW` |
| `9D` | `STA $nnnn,X` | 4 | 4 | 5 | `CCCW` |
| `9E` | `STZ $nnnn,X` | 4 | 4 | 5 | `CCCW` |
| `9F` | `BBS1 $nn,rr (taken)` | 6 | 4 | 5 | `CCDCCC` |
| `9F` | `BBS1 $nn,rr (not taken)` | 5 | 4 | 5 | `CCDCC` |
| `A0` | `LDY #$nn` | 2 | 2 | 2 | `CC` |
| `A1` | `LDA ($nn,X)` | 7 | 5 | 6 | `CCDD.DC` |
| `A2` | `LDX #$nn` | 2 | 2 | 2 | `CC` |
| `A3` | `LDZ #$nn` | 2 | 2 | 6 | `CC` |
| `A4` | `LDY $nn` | 4 | 3 | 3 | `C.DC` |
| `A5` | `LDA $nn` | 4 | 3 | 3 | `C.DC` |
| `A6` | `LDX $nn` | 4 | 3 | 3 | `C.DC` |
| `A7` | `SMB2 $nn` | 6 | 4 | 3 | `C.DCWC` |
| `A8` | `TAY` | 1 | 1 | 2 | `C` |
| `A9` | `LDA #$nn` | 2 | 2 | 2 | `CC` |
| `AA` | `TAX` | 1 | 1 | 2 | `C` |
| `AB` | `LDZ $nnnn` | 5 | 4 | 2 | `CC.DC` |
| `AC` | `LDY $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `AD` | `LDA $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `AE` | `LDX $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `AF` | `BBS2 $nn,rr (taken)` | 6 | 4 | 4 | `CCDCCC` |
| `AF` | `BBS2 $nn,rr (not taken)` | 5 | 4 | 4 | `CCDCC` |
| `B0` | `BCS rr (taken)` | 4 | 2 | 3 | `CCCC` |
| `B0` | `BCS rr (not taken)` | 2 | 2 | 2 | `CC` |
| `B0` | `BCS rr (taken, page cross)` | 4 | 2 | 4 | `CCCC` |
| `B1` | `LDA ($nn),Y` | 7 | 5 | 5 | `CCDD.DC` |
| `B2` | `LDA ($nn),Z` | 7 | 5 | 1 (0) | `CCDD.DC` |
| `B3` | `BCS rrrr (taken)` | 5 | 3 | 6 | `CCCCC` |
| `B3` | `BCS rrrr (not taken)` | 4 | 3 | 5 | `CCCC` |
| `B4` | `LDY $nn,X` | 4 | 3 | 4 | `C.DC` |
| `B5` | `LDA $nn,X` | 4 | 3 | 4 | `C.DC` |
| `B6` | `LDX $nn,Y` | 4 | 3 | 4 | `C.DC` |
| `B7` | `SMB3 $nn` | 6 | 4 | 4 | `C.DCWC` |
| `B8` | `CLV` | 1 | 1 | 2 | `C` |
| `B9` | `LDA $nnnn,Y` | 5 | 4 | 4 | `CC.DC` |
| `BA` | `TSX` | 1 | 1 | 2 | `C` |
| `BB` | `LDZ $nnnn,X` | 5 | 4 | 4 | `CC.DC` |
| `BC` | `LDY $nnnn,X` | 5 | 4 | 4 | `CC.DC` |
| `BD` | `LDA $nnnn,X` | 5 | 4 | 4 | `CC.DC` |
| `BE` | `LDX $nnnn,Y` | 5 | 4 | 4 | `CC.DC` |
| `BF` | `BBS3 $nn,rr (taken)` | 6 | 4 | 4 | `CCDCCC` |
| `BF` | `BBS3 $nn,rr (not taken)` | 5 | 4 | 4 | `CCDCC` |
| `C0` | `CPY #$nn` | 2 | 2 | 2 | `CC` |
| `C1` | `CMP ($nn,X)` | 7 | 5 | 6 | `CCDD.DC` |
| `C2` | `CPZ #$nn` | 2 | 2 | 2 | `CC` |
| `C3` | `DEW $nn` | 8 | 6 | 8 | `C.DDCWWC` |
| `C4` | `CPY $nn` | 4 | 3 | 3 | `C.DC` |
| `C5` | `CMP $nn` | 4 | 3 | 3 | `C.DC` |
| `C6` | `DEC $nn` | 6 | 4 | 5 | `C.DCWC` |
| `C7` | `SMB4 $nn` | 6 | 4 | 5 | `C.DCWC` |
| `C8` | `INY` | 1 | 1 | 2 | `C` |
| `C9` | `CMP #$nn` | 2 | 2 | 2 | `CC` |
| `CA` | `DEX` | 1 | 1 | 2 | `C` |
| `CB` | `ASW $nnnn` | 9 | 7 | 2 | `CC.DDCWWC` |
| `CC` | `CPY $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `CD` | `CMP $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `CE` | `DEC $nnnn` | 7 | 5 | 6 | `CC.DCWC` |
| `CF` | `BBS4 $nn,rr (taken)` | 6 | 4 | 6 | `CCDCCC` |
| `CF` | `BBS4 $nn,rr (not taken)` | 5 | 4 | 6 | `CCDCC` |
| `D0` | `BNE rr (taken)` | 4 | 2 | 3 | `CCCC` |
| `D0` | `BNE rr (not taken)` | 2 | 2 | 2 | `CC` |
| `D0` | `BNE rr (taken, page cross)` | 4 | 2 | 4 | `CCCC` |
| `D1` | `CMP ($nn),Y` | 7 | 5 | 5 | `CCDD.DC` |
| `D2` | `CMP ($nn),Z` | 7 | 5 | 1 (0) | `CCDD.DC` |
| `D3` | `BNE rrrr (taken)` | 5 | 3 | 9 | `CCCCC` |
| `D3` | `BNE rrrr (not taken)` | 4 | 3 | 8 | `CCCC` |
| `D4` | `CPZ $nn` | 4 | 3 | 4 | `C.DC` |
| `D5` | `CMP $nn,X` | 4 | 3 | 4 | `C.DC` |
| `D6` | `DEC $nn,X` | 6 | 4 | 6 | `C.DCWC` |
| `D7` | `SMB5 $nn` | 6 | 4 | 6 | `C.DCWC` |
| `D8` | `CLD` | 1 | 1 | 2 | `C` |
| `D9` | `CMP $nnnn,Y` | 5 | 4 | 4 | `CC.DC` |
| `DA` | `PHX` | 3 | 3 | 2 | `CWC` |
| `DB` | `PHZ` | 3 | 3 | 7 | `CWC` |
| `DC` | `CPZ $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `DD` | `CMP $nnnn,X` | 5 | 4 | 4 | `CC.DC` |
| `DE` | `DEC $nnnn,X` | 7 | 5 | 7 | `CC.DCWC` |
| `DF` | `BBS5 $nn,rr (taken)` | 6 | 4 | 7 | `CCDCCC` |
| `DF` | `BBS5 $nn,rr (not taken)` | 5 | 4 | 7 | `CCDCC` |
| `E0` | `CPX #$nn` | 2 | 2 | 2 | `CC` |
| `E1` | `SBC ($nn,X)` | 7 | 5 | 6 | `CCDD.DC` |
| `E2` | `LDA ($nn,SP),Y` | 8 | 6 | 2 | `CCDDD.DC` |
| `E3` | `INW $nn` | 8 | 6 | 8 | `C.DDCWWC` |
| `E4` | `CPX $nn` | 4 | 3 | 3 | `C.DC` |
| `E5` | `SBC $nn` | 4 | 3 | 3 | `C.DC` |
| `E6` | `INC $nn` | 6 | 4 | 5 | `C.DCWC` |
| `E7` | `SMB6 $nn` | 6 | 4 | 5 | `C.DCWC` |
| `E8` | `INX` | 1 | 1 | 2 | `C` |
| `E9` | `SBC #$nn` | 2 | 2 | 2 | `CC` |
| `EA` | `NOP / EOM` | 1 | 1 | 2 | `C` |
| `EB` | `ROW $nnnn` | 9 | 6 | 2 | `CC.DDCWWC` |
| `EC` | `CPX $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `ED` | `SBC $nnnn` | 5 | 4 | 4 | `CC.DC` |
| `EE` | `INC $nnnn` | 7 | 5 | 6 | `CC.DCWC` |
| `EF` | `BBS6 $nn,rr (taken)` | 6 | 4 | 6 | `CCDCCC` |
| `EF` | `BBS6 $nn,rr (not taken)` | 5 | 4 | 6 | `CCDCC` |
| `F0` | `BEQ rr (taken)` | 4 | 2 | 3 | `CCCC` |
| `F0` | `BEQ rr (not taken)` | 2 | 2 | 2 | `CC` |
| `F0` | `BEQ rr (taken, page cross)` | 4 | 2 | 4 | `CCCC` |
| `F1` | `SBC ($nn),Y` | 7 | 5 | 5 | `CCDD.DC` |
| `F2` | `SBC ($nn),Z` | 7 | 5 | 1 (0) | `CCDD.DC` |
| `F3` | `BEQ rrrr (taken)` | 5 | 3 | 9 | `CCCCC` |
| `F3` | `BEQ rrrr (not taken)` | 4 | 3 | 8 | `CCCC` |
| `F4` | `PHW #$nnnn` | 6 | 5 | 4 | `CCCWWC` |
| `F5` | `SBC $nn,X` | 4 | 3 | 4 | `C.DC` |
| `F6` | `INC $nn,X` | 6 | 4 | 6 | `C.DCWC` |
| `F7` | `SMB7 $nn` | 6 | 4 | 6 | `C.DCWC` |
| `F8` | `SED` | 1 | 1 | 2 | `C` |
| `F9` | `SBC $nnnn,Y` | 5 | 4 | 4 | `CC.DC` |
| `FA` | `PLX` | 4 | 3 | 2 | `CDCC` |
| `FB` | `PLZ` | 4 | 3 | 7 | `CDCC` |
| `FC` | `PHW $nnnn` | 9 | 7 | 4 | `CC.DDCWWC` |
| `FD` | `SBC $nnnn,X` | 5 | 4 | 4 | `CC.DC` |
| `FE` | `INC $nnnn,X` | 7 | 5 | 7 | `CC.DCWC` |
| `FF` | `BBS7 $nn,rr (taken)` | 6 | 4 | 7 | `CCDCCC` |
| `FF` | `BBS7 $nn,rr (not taken)` | 5 | 4 | 7 | `CCDCC` |
| `42 42 05` | `ORQ $nn` | 11 | 7 | 4 (3) | `CCC.DDDDCCC` |
| `42 42 0D` | `ORQ $nnnn` | 12 | 8 | 5 (4) | `CCCC.DDDDCCC` |
| `42 42 12` | `ORQ ($nn)` | 14 | 10 (9) | 2 (0) | `CCCCDD.DDDDCCC` |
| `42 42 25` | `ANDQ $nn` | 11 | 7 | 4 (3) | `CCC.DDDDCCC` |
| `42 42 2D` | `ANDQ $nnnn` | 12 | 8 | 5 (4) | `CCCC.DDDDCCC` |
| `42 42 32` | `ANDQ ($nn)` | 14 | 10 (9) | 2 (0) | `CCCCDD.DDDDCCC` |
| `42 42 45` | `EORQ $nn` | 11 | 7 | 4 (3) | `CCC.DDDDCCC` |
| `42 42 4D` | `EORQ $nnnn` | 12 | 8 | 5 (4) | `CCCC.DDDDCCC` |
| `42 42 52` | `EORQ ($nn)` | 14 | 10 (9) | 2 (0) | `CCCCDD.DDDDCCC` |
| `42 42 65` | `ADCQ $nn` | 11 | 7 | 4 (3) | `CCC.DDDDCCC` |
| `42 42 6D` | `ADCQ $nnnn` | 12 | 8 | 5 (4) | `CCCC.DDDDCCC` |
| `42 42 72` | `ADCQ ($nn)` | 14 | 10 (9) | 2 (0) | `CCCCDD.DDDDCCC` |
| `42 42 85` | `STQ $nn` | 9 | 7 | 4 (3) | `CCCCWWWWC` |
| `42 42 8D` | `STQ $nnnn` | 10 | 8 | 5 (4) | `CCCCCWWWWC` |
| `42 42 92` | `STQ ($nn)` | 12 | 9 | 2 (0) | `CCCCDDCWWWWC` |
| `42 42 A5` | `LDQ $nn` | 10 | 7 | 4 (3) | `CCC.DDDDCC` |
| `42 42 AD` | `LDQ $nnnn` | 11 | 8 | 5 (4) | `CCCC.DDDDCC` |
| `42 42 B2` | `LDQ ($nn)` | 13 | 10 (9) | 2 (0) | `CCCCDD.DDDDCC` |
| `42 42 C5` | `CPQ $nn` | 11 | 7 | 4 (3) | `CCC.DDDDCCC` |
| `42 42 CD` | `CPQ $nnnn` | 12 | 8 | 5 (4) | `CCCC.DDDDCCC` |
| `42 42 D2` | `CPQ ($nn)` | 14 | 10 (9) | 2 (0) | `CCCCDD.DDDDCCC` |
| `42 42 E5` | `SBCQ $nn` | 11 | 7 | 4 (3) | `CCC.DDDDCCC` |
| `42 42 ED` | `SBCQ $nnnn` | 12 | 8 | 5 (4) | `CCCC.DDDDCCC` |
| `42 42 F2` | `SBCQ ($nn)` | 14 | 10 (9) | 2 (0) | `CCCCDD.DDDDCCC` |
| `42 42 24` | `BITQ $nn` | 11 | 7 | 4 (3) | `CCC.DDDDCCC` |
| `42 42 2C` | `BITQ $nnnn` | 12 | 8 | 5 (4) | `CCCC.DDDDCCC` |
| `42 42 0A` | `ASLQ Q` | 4 | 5 | 3 (2) | `CCCC` |
| `42 42 06` | `ASLQ $nn` | 17 | 9 (8) | 6 (5) | `CCC.DDDDCCCWWWWCC` |
| `42 42 0E` | `ASLQ $nnnn` | 18 | 10 (9) | 7 (6) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 16` | `ASLQ $nn,X` | 17 | 9 (8) | 7 (6) | `CCC.DDDDCCCWWWWCC` |
| `42 42 1E` | `ASLQ $nnnn,X` | 18 | 10 (9) | 8 (7) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 4A` | `LSRQ Q` | 4 | 5 | 3 (2) | `CCCC` |
| `42 42 46` | `LSRQ $nn` | 17 | 9 (8) | 6 (5) | `CCC.DDDDCCCWWWWCC` |
| `42 42 4E` | `LSRQ $nnnn` | 18 | 10 (9) | 7 (6) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 56` | `LSRQ $nn,X` | 17 | 9 (8) | 7 (6) | `CCC.DDDDCCCWWWWCC` |
| `42 42 5E` | `LSRQ $nnnn,X` | 18 | 10 (9) | 8 (7) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 2A` | `ROLQ Q` | 4 | 5 | 3 (2) | `CCCC` |
| `42 42 26` | `ROLQ $nn` | 17 | 9 (8) | 6 (5) | `CCC.DDDDCCCWWWWCC` |
| `42 42 2E` | `ROLQ $nnnn` | 18 | 10 (9) | 7 (6) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 36` | `ROLQ $nn,X` | 17 | 9 (8) | 7 (6) | `CCC.DDDDCCCWWWWCC` |
| `42 42 3E` | `ROLQ $nnnn,X` | 18 | 10 (9) | 8 (7) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 6A` | `RORQ Q` | 4 | 5 | 3 (2) | `CCCC` |
| `42 42 66` | `RORQ $nn` | 17 | 9 (8) | 6 (5) | `CCC.DDDDCCCWWWWCC` |
| `42 42 6E` | `RORQ $nnnn` | 18 | 10 (9) | 7 (6) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 76` | `RORQ $nn,X` | 17 | 9 (8) | 7 (6) | `CCC.DDDDCCCWWWWCC` |
| `42 42 7E` | `RORQ $nnnn,X` | 18 | 10 (9) | 8 (7) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 43` | `ASRQ Q` | 4 | 6 | 9 (8) | `CCCC` |
| `42 42 44` | `ASRQ $nn` | 17 | 9 (8) | 4 (3) | `CCC.DDDDCCCWWWWCC` |
| `42 42 54` | `ASRQ $nn,X` | 17 | 9 (8) | 5 (4) | `CCC.DDDDCCCWWWWCC` |
| `42 42 1A` | `INQ Q` | 4 | 5 | 3 (2) | `CCCC` |
| `42 42 E6` | `INQ $nn` | 17 | 9 (8) | 6 (5) | `CCC.DDDDCCCWWWWCC` |
| `42 42 EE` | `INQ $nnnn` | 18 | 10 (9) | 7 (6) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 F6` | `INQ $nn,X` | 17 | 9 (8) | 7 (6) | `CCC.DDDDCCCWWWWCC` |
| `42 42 FE` | `INQ $nnnn,X` | 18 | 10 (9) | 8 (7) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 3A` | `DEQ Q` | 4 | 5 | 3 (2) | `CCCC` |
| `42 42 C6` | `DEQ $nn` | 17 | 9 (8) | 6 (5) | `CCC.DDDDCCCWWWWCC` |
| `42 42 CE` | `DEQ $nnnn` | 18 | 10 (9) | 7 (6) | `CCCC.DDDDCCCWWWWCC` |
| `42 42 D6` | `DEQ $nn,X` | 17 | 9 (8) | 7 (6) | `CCC.DDDDCCCWWWWCC` |
| `42 42 DE` | `DEQ $nnnn,X` | 18 | 10 (9) | 8 (7) | `CCCC.DDDDCCCWWWWCC` |
| `EA 12` | `ORA [$nn],Z` | 10 | 6 | 2 | `CCCDDDD.DC` |
| `EA 32` | `AND [$nn],Z` | 10 | 6 | 2 | `CCCDDDD.DC` |
| `EA 52` | `EOR [$nn],Z` | 10 | 6 | 2 | `CCCDDDD.DC` |
| `EA 72` | `ADC [$nn],Z` | 10 | 6 | 2 | `CCCDDDD.DC` |
| `EA 92` | `STA [$nn],Z` | 9 | 6 | 2 | `CCCDDDDCW` |
| `EA B2` | `LDA [$nn],Z` | 10 | 6 | 2 | `CCCDDDD.DC` |
| `EA D2` | `CMP [$nn],Z` | 10 | 6 | 2 | `CCCDDDD.DC` |
| `EA F2` | `SBC [$nn],Z` | 10 | 6 | 2 | `CCCDDDD.DC` |
| `42 42 EA 12` | `ORQ [$nn]` | 17 | 11 (10) | 3 (2) | `CCCCCDDDD.DDDDCCC` |
| `42 42 EA 32` | `ANDQ [$nn]` | 17 | 11 (10) | 3 (2) | `CCCCCDDDD.DDDDCCC` |
| `42 42 EA 52` | `EORQ [$nn]` | 17 | 11 (10) | 3 (2) | `CCCCCDDDD.DDDDCCC` |
| `42 42 EA 72` | `ADCQ [$nn]` | 17 | 11 (10) | 3 (2) | `CCCCCDDDD.DDDDCCC` |
| `42 42 EA 92` | `STQ [$nn]` | 15 | 11 (10) | 3 (2) | `CCCCCDDDDCWWWWC` |
| `42 42 EA B2` | `LDQ [$nn]` | 16 | 11 (10) | 3 (2) | `CCCCCDDDD.DDDDCC` |
| `42 42 EA D2` | `CPQ [$nn]` | 17 | 11 (10) | 3 (2) | `CCCCCDDDD.DDDDCCC` |
| `42 42 EA F2` | `SBCQ [$nn]` | 17 | 11 (10) | 3 (2) | `CCCCCDDDD.DDDDCCC` |

## See also

- [README-45GS02-GHDL.md](README-45GS02-GHDL.md): how these figures were measured.
- [README-45GS02.md](README-45GS02.md): the 45GS02 core.
- [README-MEGA65.md](README-MEGA65.md): the machine, including the audio DMA.
