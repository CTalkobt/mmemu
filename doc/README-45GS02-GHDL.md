# Timing the 45GS02 in GHDL

This document describes how mmsim measures the MEGA65 CPU's instruction timing: what was simulated, how to repeat it, and how each instruction's figures are worked out. The results are in [README-45GS02-TIMING.md](README-45GS02-TIMING.md). The scripts are in `tests/45gs02/ghdl/`.

The MEGA65's CPU is described in VHDL (`gs4510.vhdl` in mega65-core), and the FPGA is built from that file. GHDL is an open-source VHDL simulator. It runs the same file clock by clock, so the simulation shows what the hardware does on every 40.5 MHz clock: which state the CPU is in, what it reads or writes, and when it waits. There's no estimating involved. The only parts that are not the core's own are the test bench around the CPU and the memory model.

## 1. Reproducing the results

You need:

- **GHDL 4.x.** The results were made with GHDL 4.1.0, mcode backend, from Ubuntu's `ghdl` package.
- **Python 3.**
- **A checkout of mega65-core.** The results come from commit `3c0c27feb` (2026-10-31).

Run:

```bash
tests/45gs02/ghdl/run.sh ~/m65/mega65-core [workdir]
```

The work directory defaults to `$TMPDIR/gs4510-timing`. The traces take about 170 MB. The seven simulations run in parallel and take about 13 minutes on a machine with seven or more cores. The two 1 MHz runs take the longest.

`run.sh` writes:

| File | Contents |
|---|---|
| `tests/45gs02/ghdl/timings.csv` | One row per instruction form: 40.5 MHz clocks, 3.5 and 1 MHz cycles measured and charged, and the 40.5 MHz bus pattern |
| `tests/45gs02/ghdl/program.hex` | The test program, for the mmsim unit test |
| `tests/45gs02/ghdl/interrupts.csv` | One row per IRQ/NMI case: where it was taken, its 40.5 MHz clocks, and its 1 and 3.5 MHz cycles charged and measured |
| `tests/45gs02/ghdl/irqprogram.hex` | The interrupt test program, for the mmsim unit test |
| `src/plugins/45gs02/main/bus_45gs02.h` | The bus patterns as bit masks, which mmsim's audio DMA uses |
| `doc/README-45GS02-TIMING.md` | The timing tables |

It also prints the audio DMA check (section 6), which should read `548 clocks, 56 fetches` for every pass.

To check a rerun, compare the files with git: `git diff --stat` should show no change. The rerun of December 2026 gave byte-identical files. To confirm that mmsim still agrees, run `bin/mmemu-test "gs02_timing_every_form_ghdl"`. It runs `program.hex` at each speed and compares every instruction's cycles, and at 40.5 MHz its idle clocks, against `timings.csv`. `bin/mmemu-test "gs02_interrupt*"` does the same for the interrupt cases (section 7).

**2 MHz.** `run.sh` doesn't simulate 2 MHz. A one-off run gave exactly the 1 MHz figures, because both speeds use the same timing table. To repeat it, make a work directory with `setup.py` and `gen.py` as `run.sh` does, then run the simulation with `-gSPEED=2 --stop-time=2200us`, and `effective.py . 2`.

## 2. The simulated machine

`setup.py` builds the simulation from the core's own sources in the work directory:

- **The CPU:** `gs4510.vhdl` unchanged, except for one added process at the end. On every rising clock edge, that process writes a line to `cputrace.txt` with these signals:
  - the CPU state and PC;
  - the speed and the phi signals;
  - the memory access set up for the next clock: read, write and address;
  - `is_pending_dma_access_lower_latched`, which is set when the next clock has no CPU access to chip RAM, so a waiting DMA access can take it;
  - the phi backlog the instruction adds (`phi_add_backlog`, `phi_new_backlog`);
  - the audio DMA's target and fetch count.

  The process only reads signals, so it doesn't change what the CPU does.
- **The test bench:** the core's `cpu_only.vhdl`, changed as follows:
  - **Speed:** a `SPEED` generic (1, 2, 3 for 3.5 MHz, or 40) sets the speed inputs the way the VIC-IV would. At 40 it sets `speed_gate = 0`. At the others it sets `speed_gate = 1`, `fast_key = 1` and `vicii_2mhz`/`viciii_fast`/`viciv_fast`.
  - **Hypervisor entry:** `no_hyppo` is `'0'`, so the CPU resets through the real hypervisor trap to `$8100`.
  - **HYPPO RAM:** loaded from `hyppo.bin`.
  - **Phi pulses:** one every 41, 20 or 12 clocks, about 0.99, 2.03 and 3.4 MHz. A real MEGA65 takes them from the video clock (984,375 Hz in PAL for 1 MHz). Cycle counts are measured in phi cycles, so the rate doesn't change them.
  - **Trace:** each clock, the bench writes the CPU's instruction strobe, PC and opcode to `tbtrace.txt`.
  - **IRQ and NMI** (only with `setup.py ... irq`, for section 7): the bench reads `irq.txt`, lines of `arm kind release`. When the instruction strobe shows PC `arm`, kind 0 pulls IRQ low until the strobe shows PC `release` (the handler's first instruction), and kind 1 pulls NMI low for 8 clocks.
- **Chip RAM:** `shadowram-sim.vhdl`, 384 KB loaded from `chipram.bin`, with the same ports as the core's generated `shadowram`. It has no wait states, which is what chip RAM has on the hardware.
- **The rest:** the core's dividers, multiplier, shifter, TRNG and register files. There is no VIC-IV, so there are no badlines.

## 3. The test program

`gen.py` writes `hyppo.bin`, `chipram.bin` and `manifest.json`.

**The HYPPO stub at `$8100`** does what the real hypervisor does when it starts a program. It writes the saved user registers at `$D640-$D651`:

- PC `$1000`, SP `$01F0` (16-bit stack, E = 0), P = `$04`, and A = X = Y = Z = B = 0;
- no MAP;
- `$01` = `$35`, giving RAM with I/O;
- `$D67D` = `$20`, which selects the 4502 personality instead of the 6502 one.

Then `STA $D67F` exits to user mode. From then on everything runs as a user program.

**The program at `$1000`** times one instruction at a time. Each test is laid out as:

```
setup  SEI SEI  N0:SEI  X  N1:SEI SEI SEI  post
```

- **The fillers:** `X` is the instruction measured, and `N0` and `N1` mark its start and end. The filler is `SEI`, not `NOP`, because `$EA` is the far-addressing prefix: a `NOP` in front of a `(bp),Z` instruction would turn it into `[bp],Z`. `SEI` costs 1 clock at 40.5 MHz, 1 cycle at 3.5 MHz and 2 at 1 and 2 MHz.
- **Setup and post:** these give `X` what it needs and undo what it does, so every test starts with A = X = Y = Z = 0 and the same stack. Some examples:
  - a pull gets a push before it, and a push a pull after it;
  - `PLP` gets `PHP` first;
  - `TXS` and `TYS` get `TSX` and `TSY` first;
  - `SED` is followed by `CLD`, `SEE` by `CLE`, and `CLI` by `SEI`.
- **Data:** base page `$80-$83` holds the pointer `$00003000`, used by the `(bp,X)`, `(bp),Y`, `(bp),Z` and `[bp],Z` forms. `$90` and `$A0-$A3` are scratch, `$92` holds `$00` and `$93` holds `$FF` for BBR/BBS, and `$3000` is the absolute scratch address.

The program has:

- **All 256 opcodes** in the 4502 personality.
- **Branches** once taken and once not taken. The flags are set in the setup: for example `LDA #$00` before `BPL` to take it, and `LDA #$80` to fall through. 8-bit branches also run once taken across a page boundary. The code before them is padded so that the next instruction ends a page and the target is on the next one. `BRA` is only taken. BBR/BBS test bit values from `$92` or `$93`.
- **Control transfers** with their targets placed at `$5000`:
  - `JSR`, `JSR (abs)`, `JSR (abs,X)` and `BSR` call a subroutine of three `SEI`s and an `RTS`;
  - `JMP`, `JMP (abs)` and `JMP (abs,X)` jump to three `SEI`s and a `JMP` back;
  - `RTS` and `RTI` get a return address pushed by the setup;
  - `BRK` goes through the `$FFFE` vector straight to `N1`, and its post pulls the three bytes it pushed.

  For these tests, `N1` is the first instruction at the target.
- **The 32-bit forms:** the 59 quad (`NEG NEG`) forms the MEGA65 Book documents, the eight far `[bp],Z` forms (`NOP` prefix) and the eight quad far forms (`NEG NEG NOP`).
- **Calibration tests:** `NOP`, `LDA abs`, `INC abs` and `LDA #`, twice at the start and twice at the end. Their costs are known, so they check the method (section 5). They are left out of the results.

`manifest.json` records each test's name and opcode and the addresses of `N0`, `X` and `N1`.

## 4. 40.5 MHz: clocks and bus use

`analyse.py` reads both traces. The instruction strobe in `tbtrace.txt` gives the clock at which each instruction is decoded.

**Clocks.** For each test, the clocks run from `N0`'s decode to `N1`'s decode, less 1 for `N0`. That is the time from `X`'s decode to the next instruction's decode.

After a write, the CPU needs one more clock to fetch the next opcode. That clock falls inside this window, so it's counted with the writing instruction: `STA bp` is 3 clocks, `CCW`. This follows the decode-to-decode convention MEGAcyc used for its hardware measurements, so the results can be compared with it.

**Bus pattern.** For each clock in the window, `cputrace.txt` gives one character:

- `.` when `is_pending_dma_access_lower_latched` is set: the CPU doesn't use chip RAM, and a waiting DMA access can take the clock;
- `W` for a write;
- `C` for a read within 4 bytes of the PC, which is the instruction stream;
- `D` for any other read, such as an operand, a pointer or the stack.

The trace logs the access set up for the following clock, so the pattern is read from the row of `N0`'s decode onwards. The last row belongs to the next instruction and is dropped. That leaves one character per clock of `X`: `LDA bp` is `C.DC`.

The `C`/`D` split by distance from the PC is a heuristic. It decides only the letter, not whether the clock is idle.

## 5. 1, 2 and 3.5 MHz: cycles

Below 40.5 MHz the CPU doesn't slow its clock. It runs each instruction at 40.5 MHz and keeps a backlog of phi cycles. On its first clock, each instruction adds its entry from the core's `cycle_count_lut`: the 6502 column at 1 and 2 MHz, and the 4502 column at 3.5 MHz. A prefix byte is decoded as an instruction of its own, so it adds its own entry. Each phi pulse takes one cycle off the backlog. The CPU stops and waits while more than one cycle is owed, so it can run ahead of the phi clock by about one instruction.

Because the CPU runs ahead, the clocks between two decode strobes don't belong to the instruction between them. `effective.py` measures in two ways.

**Charged cycles.** The trace records each backlog addition (`phi_add_backlog`, `phi_new_backlog`). The sum of the additions from `N0`'s decode up to `N1` is what the table charges `X`. For `BRK`, the interrupt's own addition lands just after `N1`'s strobe, so the script adds it back.

**Measured (effective) cycles.** These are what the instruction really costs, including any cycle lost while the CPU catches up:

1. **The reference point:** for each test, find the last decode strobe at or before `N0` that came after a wait, meaning more than 2 clocks after the strobe before it. At such a point the CPU has just caught up with the phi clock, so the backlog is the same each time.
2. **The window:** take the time from this test's reference point to the next test's, in phi cycles: clocks divided by 41, 20 or 12.
3. **Subtract everything else:** from that, subtract the backlog charges of everything else in the window: the fillers, the next test's setup, and this test's post. What's left is `X`'s effective cost.

For most instructions the measured and charged cycles are equal. The calibration tests come out at their known costs at the start and end of the run: at 1 MHz, `NOP` 2, `LDA abs` 4, `INC abs` 6 and `LDA #` 2.

They differ for instructions whose table entry is 0. The 6502 column gives 0 to opcodes that hang a real 6502, such as `$02`, `$12`, `$22` and `$42`. Such an instruction adds nothing to the backlog, so the CPU can't use it to run ahead, and it often loses a cycle waiting. The tables list the measured figure, with the charge in brackets. Because the loss depends on where the phi clock is, it can be a cycle more or less in other code. Here it was measured with the `SEI` fillers around it.

**Exception:** `SEE`'s window also held the `CLE` that follows it. That spoiled the measurement, so its measured figure is set to its charge.

**Branches below 40.5 MHz:** the extra cycle for a taken branch (`$D710` bit 3, set at reset) and the page-crossing cycle show up in the charges. The test for crossing a page puts the next instruction at the end of one page and the target on the next.

## 6. Audio DMA

`dma_rate.py gen` builds a second program in a work directory set up with MEGA65 I/O (`setup.py ... 11`). It turns on audio channel 0 with 16-bit samples and the fastest time base, so a fetch is always waiting. Then it loops over:

- 12 each of `NOP`, `LDA abs`, `INC abs`, `STA abs`, `LDA (bp),Y` and `LDA bp`;
- 8 `LDQ bp`;
- 12 `JSR`/`RTS` pairs.

`dma_rate.py count` reads the trace and prints, for each pass of the loop, the clocks it took and how many audio fetches completed in it (the core's `audio_dma_tick_counter`). The core gives 548 clocks and 56 fetches a pass.

Lining the fetches up with the bus patterns gave the rule mmsim uses:

- A fetch completes on the first idle clock, `.` in the pattern, at which a fetch is waiting.
- The byte arrives on the next clock.
- The next fetch is posted three clocks after the idle one.

The mmsim test `audio_dma_fetches_between_cpu_accesses_ghdl` runs the same loop and expects the same 548 and 56.

## 7. Interrupts

`irqgen.py` builds a third program, run at 40.5, 1 and 3.5 MHz in work directories set up with `setup.py ... 11 irq` (MEGA65 I/O, so the program can clear `$D710` bit 1).

**The program.** The IRQ vector points at `$6000` and the NMI vector at `$6100`. Each handler is `LDA #$00`, `LDA #$00`, `RTI`. Each case is:

```
SEI SEI  [CLI]  F F X  F F F F F F  SEI
```

`F` is the filler `LDA #$00`. Unlike `SEI` it isn't a single-cycle instruction, so an interrupt can follow it. The test bench asserts the line at one instruction of the case, the armed one:

- **"after X" cases** arm `X` itself;
- **"during X" cases** arm the filler before `X`, so the line is low while `X` runs;
- **"during CLC, then ..." cases** put `CLC` and two other instructions after the armed filler, to show how long a single-cycle instruction blocks the check;
- **"pending, then CLI" cases** assert the IRQ with `I` set, then run `CLI` (and `CLI SEI`).

The NMI cases run with `I` set and clear. A control case with no interrupt starts each pass, and an `end` case closes it. The whole list runs twice: with `$D710` bit 1 (SLIEN) as at reset, then with it clear (`LDA $D710`, `AND #$FD`, `STA $D710`).

**A strobe marks the end of an instruction.** The bench's instruction strobe for PC `p` comes on the clock after `p` finishes. That is the next instruction's decode, or `InstructionFetch` for instructions that end there. A line asserted on a decode clock is latched too late for that decode, so the CPU takes the interrupt one instruction later. A line asserted on an `InstructionFetch` clock is latched in time for the decode that follows.

**40.5 MHz** (`irqan.py 40`). For each case the script finds the handler's first strobe and the strobe before it, which belongs to the last instruction that ran. It reads the states between them in `cputrace.txt`. The entry is the clocks from that instruction's end to the handler's first decode:

- the thrown-away decode of the next opcode (`InstructionDecode`, then `Interrupt`), if there is one;
- `Interrupt`, `InterruptPushPCL`, `InterruptPushP`;
- three `VectorRead` states;
- the handler's `InstructionFetch`.

That is 8 clocks, or 7 when the interrupt is taken in `InstructionFetch` with no decode to throw away. The bus pattern shows three writes and no idle clock.

Which instructions end in `InstructionFetch` comes from the main 40.5 MHz run: `ends.py`, run in its work directory, prints those whose last strobe falls on an `InstructionFetch` clock. They are the ones listed in [README-45GS02-TIMING.md](README-45GS02-TIMING.md) section 3. Every other instruction ends in `InstructionDecode`.

**1 and 3.5 MHz** (`irqan.py 1`, `irqan.py 3`). As in section 5, each case's window runs from the waited strobe before its start to the waited strobe before the next case's start. The script subtracts every backlog addition in the window except the interrupt's own, and divides the rest of the time by the phi period. What is left is the interrupt's measured cost. The interrupt's own additions show one row after the state that makes them:

- in the row with state `interruptpushp`: the 7 cycles that `InterruptPushPCL` adds with SLIEN;
- in the row with state `interrupt`: the thrown-away decode's charge, the `cycle_count_lut` entry of the opcode it was decoding.

The measured cost equals those two charges in every case, except where the instruction around it is a form that measures a cycle more anyway (the Q and `($nn),Z` forms at 1 MHz), and where the pre-empted opcode's entry is 0, which still costs 1. At the slow speeds the CPU spends most of its time waiting on the backlog, so a line that goes low during an instruction is usually latched before that instruction's decode: the "during" cases pre-empt `X` itself.

**Results.** `irqexport.py` writes `interrupts.csv` and `irqprogram.hex`. The unit test `gs02_interrupts_ghdl` runs `irqprogram.hex` at 40.5 MHz, asserts the line where the test bench did, and checks that each interrupt is taken after the same instruction in the same clocks. `gs02_interrupt_slow_charges` checks the slow-speed charges.

mmsim decides per instruction, so it can't tell when within an instruction a line went low. It treats any line seen by the end of an instruction that ends in `InstructionFetch` as latched in time, and gives 7 clocks. In the "after X" cases where `X` ends there, the test bench pulled the line low on that `InstructionFetch` clock itself, and the core took 8. The unit test expects mmsim's 7 for those cases. After an instruction that clears `I` (`CLI`, `PLP`), the IRQ latch fills a clock late, and mmsim gives the 8 the core takes.

## 8. What these figures don't cover

- **Badlines.** There is no VIC-IV in the simulation. Below 40.5 MHz, a badline adds 40 to 43 cycles to the CPU's phi backlog (`$D710` bit 0 and the BADEXTRA bits). At 40.5 MHz the backlog isn't used, so badlines don't affect it.
- **Memory other than chip RAM.** There are no wait states for attic RAM, I/O or the ROM areas. No instruction had an I/O operand, so the `$D019` extra write of read-modify-write instructions wasn't measured.
- **The 6502 personality.** Everything ran in the 4502 personality, with `$D67D` bit 5 set. The 6502 personality's opcode table, and the illegal opcodes it runs, weren't timed.
- **Other settings.**
  - Undocumented quad forms (other opcodes after `$42 $42`) weren't run.
  - Index registers were 0, so no indexed access crossed a page. The core has no page-crossing cost for indexed accesses in any case.
  - `$D710` had its reset value: BRCOST and the slow-interrupt cost on.
- **Interrupts.** The IRQ and NMI cases assert the line at instruction boundaries chosen by PC. A real interrupt can arrive on any clock, so which instruction it follows can differ by one from the cases here. The internal IRQs (audio DMA, `$D67D` traps) and interrupts in the 6502 personality weren't run.

## 9. Files

| File | Purpose |
|---|---|
| `run.sh` | Everything below, in order |
| `setup.py` | The work directory: the traced `gs4510.vhdl`, the test bench and the source list |
| `shadowram-sim.vhdl` | Chip RAM for simulation |
| `gen.py` | The test program and its manifest |
| `analyse.py` | 40.5 MHz clocks and bus patterns (`r40.json`) |
| `effective.py` | Charged and measured cycles at 1, 2 or 3.5 MHz (`e1.json`, `e3.json`) |
| `export.py` | `timings.csv` and `program.hex` |
| `mkbus.py` | `bus_45gs02.h` |
| `mkdoc.py` | `doc/README-45GS02-TIMING.md` |
| `dma_rate.py` | The audio DMA program and its count |
| `irqgen.py` | The interrupt program, its manifest and `irq.txt` |
| `irqan.py` | Where each interrupt was taken and what it cost, at one speed |
| `irqexport.py` | `interrupts.csv` and `irqprogram.hex` |
| `ends.py` | The instructions that end in `InstructionFetch` (from the main 40.5 MHz run) |

## See also

- [README-45GS02-TIMING.md](README-45GS02-TIMING.md): the results.
- [README-45GS02.md](README-45GS02.md): the 45GS02 core in mmsim.
