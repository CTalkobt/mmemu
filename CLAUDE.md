# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Overview

**mmsim** (Multi-Machine Simulator; binaries `mmemu-*`) is an 8/16-bit emulation platform with a plugin architecture. Version **0.4.0** (unreleased; `VERSION`). Core libraries, CPU/device/machine plugins and three frontends (CLI, GUI, MCP).

**99 machines** in 19 families (`echo list | bin/mmemu-cli` lists them):

| Family | Machines (examples) |
|--------|---------------------|
| Commodore | PET, VIC-20, C64, C64 Ultimate (`c64u`), C128, C16/Plus/4, MEGA65 (`mega65`, `rawMega65`) |
| Commander X16 | X16 (VERA, YM2151) |
| Atari | 400/800/XL/XE, 2600 |
| Apple | Apple II family, IIgs |
| Acorn | BBC Micro, Electron |
| Sinclair | ZX Spectrum (AY, DivMMC/esxDOS) |
| Tandy/Radio Shack | TRS-80 Model I/III/4/4P, CoCo 1/2/3, MC-10 |
| Model 100 family | Tandy 100/102/200, Kyocera KC-85, NEC PC-8201, Olivetti M10 |
| Dragon / Matra | Dragon 32/64/200-E/Pro, Tano, Alice 32/90 |
| Nintendo | NES/Famicom, SNES (Super Game Boy), Game Boy, Game Boy Color |
| Raw CPUs | `raw6502`, `raw6809`, `rawz80`, `rawMega65`, ... for bare CPU work |

CPU cores: 6502/6510/65C02, 45GS02, 65816, 6801/6803, 6809/HD6309, Z80, 8085, SM83 (Game Boy), ARM.

---

## Build System & Common Commands

- **`make -j 12 all`** — CLI, GUI, MCP and all plugins (~70 `.so` in `lib/`).
- **`make cli` / `gui` / `mcp`** — `bin/mmemu-cli`, `bin/mmemu-gui` (wxWidgets, SDL2, ALSA), `bin/mmemu-mcp`.
- **`make -j 12 test`** — unit tests (**2256**, `bin/mmemu-test`) plus `test-mega65`, `test-mcp`, `test-gdb`, `test-monitor`. The full run takes **over 10 minutes**: run it in the background, not as a foreground command with the default timeout.
- **`make test-mega65`** — 45GS02 cross-validation (needs `ca45`). **`make test-mcp`**, **`make test-gdb`**, **`make test-monitor`** (serial and VICE monitor servers).
- **`make man`** — man pages from the Markdown docs (`pandoc`; docs are read as GitHub Markdown).
- **`make clean`**, **`make serve`**.

Always build with `make -j 12`. A clean build takes about a minute; it currently prints ~90 compiler warnings (no errors).

Run a subset of the unit tests with a glob:

```bash
bin/mmemu-test "*vic20*"
bin/mmemu-test "*mega65*"
./tests/45gs02/validate.py tests/45gs02/arithmetic.s
python3 tests/45gs02/opcode_compare.py      # every 45GS02 opcode, mmsim vs xemu
```

Tests run at max speed (`--speed max`); the GUI and CLI default to real time.

MEGA65 speed benchmark (#490): `MMSIM_BENCH=3 bin/mmemu-test "*bench_real_time*"` prints the share of real time at the READY prompt at 40.5 MHz with the screen watched; `MMSIM_BENCH_DEBUG=1` attaches a debugger as the IDE does, `MMSIM_BENCH_RECORDER=1` a do-nothing write-only observer as its history recorder is attached, `MMSIM_BENCH_HISTORY=1` the debugger's execution history (read every frame) and `MMSIM_BENCH_NOTRACE=1` the debugger's trace off. For comparisons count `perf stat -e instructions:u,cycles:u` with `MMSIM_VIC4_RENDER_THREAD=0` (wall time on a shared host is noisy).

---

## Architecture Overview

### Core Libraries (static archives in `lib/internal/`)

| Library | Purpose |
|---------|---------|
| **libmem** | Address bus (`IBus`), `FlatMemoryBus`, `SparseMemoryBus` (28-bit, MEGA65) |
| **libcore** | CPU interface (`ICore`), machine descriptors, `MachineRegistry`, `SimConfig` |
| **libdevices** | `IOHandler`, `IORegistry`, `IPortDevice`, `ISignalLine`, `IOHandler::deviceCommand` |
| **libtoolchain** | Symbols, disassemblers, assemblers, expression evaluator |
| **libdebug** | Breakpoints, watchpoints, trace buffer, reverse step, stack tracing |
| **libplugins** | Plugin loader (`dlopen`/`dlsym`), logging |

### Plugin System

CPU cores, devices and machine presets are `.so` plugins loaded from `./lib/` at startup (`mmemuPluginInit()`), with `RTLD_GLOBAL`. Each plugin's soname is its file name and it finds the plugins it links to in its own directory (`$ORIGIN`).

**One device, one plugin (#395).** Each CPU or device source is compiled into exactly one plugin. A plugin that uses another plugin's CPU or device lists `$(LIBDIR)/mmemu-plugin-<name>.so` as a prerequisite of its `.so` rule and links to it; never add the other plugin's sources to its `_SRCS`. An extension links to its base (VIC4 → VIC3 → VIC2, SID pair → SID, SNES → Game Boy). A chip shared by several machines gets its own plugin (`spectrum_ay`, `sn76489`, `coco_tape`, `mc6847`, `serial_endpoint`).

### Frontends

- **CLI** (`src/cli/main/`): interpreter, Lua scripting, GDB RSP server (`--gdb-port`), VICE binary monitor protocol (`--vice-monitor-port`), MEGA65 serial monitor (`--serial-monitor-port`), BASIC tokeniser (`--tokenize`), hardware/xemu cross-validation bridges.
- **GUI** (`src/gui/main/`): wxWidgets dockable panes (screen, registers, memory, disassembly, breakpoints, symbols, trace, tape, drive status, SID scope, MEGA65 status, ...). The machine list is a tree of vendors. Viewers/editors are GUI panes, not separate programs.
- **MCP** (`src/mcp/main/main.cpp`): **97 tools** (machine control, memory, assembler, snapshots, diff, routine analysis, test generation, audio recording, SID, reverse step, graphics rendering).

### Key Patterns

- **Data-driven machines**: JSON presets (e.g. `c64.json`) plus C++ factories, assembled by `JsonMachineLoader`/`MachineRegistry`.
- **Expression evaluator** (libdebug) everywhere: CLI, GUI dialogs, breakpoint conditions, MCP.
- **Breakpoints**: `EXEC`, `READ_WATCH`, `WRITE_WATCH`; conditions are evaluated after the CPU event.
- **Lazy device ticks** (#490): a device with nothing to do calls `setTickNeeded(false)` or `parkTicksFor(n)`; `IORegistry` catches it up before any dispatched read/write, on wake, or when due. Its ticks must add up (tick(a)+tick(b) = tick(a+b)); a direct call that changes time-counted state calls `catchUpTicks()` first.
- **Audio**: devices hand samples to the audio thread through `SampleQueue` (locked). Never share an unlocked container with the audio thread.
- **Machine teardown**: stop the audio stream first; delete the old machine only once no pane points at it.
- **VIC-IV render thread**: the live frame's pixels are drawn on a thread of the VIC-IV's own from per-line jobs; memory is read on the emulation thread as each line starts. Anything that touches the live frame or its pixel sources calls `drainRenderThread()` first. `MMSIM_VIC4_RENDER_THREAD=0` turns it off.
- **Assemblers**: `ToolchainRegistry` with `resolveAssembler()` precedence runtime override → machine-preferred (`"assembler"` in the machine JSON) → ISA default. Tool paths come from `config.json` (`./`, `~/.local/share/mmsim/`, `/usr/local/share/mmsim/`). `CA45Assembler` for the 45GS02.

---

## Directory Structure

```
src/libmem|libcore|libdevices|libtoolchain|libdebug/main/   core libraries
src/plugin_loader/main/                                     plugin loader
src/cli|gui|mcp/main/                                       frontends
src/plugins/<cpu>/                                          6502 45gs02 65816 6801 6809 8085 z80 arm
src/plugins/devices/<chip>/                                 ~75 devices (vic2..vic4, sid6581, f018b_dma, map_mmu, gime, wd17xx, ...)
src/plugins/machines/<family>/                              apple2 atari atari2600 bbc c128 c64 coco gameboy m100 mc10 mega65 nes pet plus4 snes spectrum trs80 vic20 x16
src/plugins/cbm-loader, cbm-hle, viceImporter, mega65Importer
src/include/                                                mmemu_plugin_api.h etc.
tests/                                                      harness, integration tests, tests/45gs02/
doc/README-*.md                                             per-chip / per-machine docs (also built into man pages)
roms/<machine>/                                             ROMs; many are local only (gitignored)
```

Unit tests live beside their module (`src/<module>/test/test_*.cpp`) and are listed in `TEST_SRCS` in the Makefile. To add one: include `tests/src/test_harness.h`, write `TEST_CASE("name") { ... }`, add the file to `TEST_SRCS`.

---

## Conventions

- **Style** (STYLEGUIDE.md): classes `PascalCase`, functions/variables `camelCase`, members `m_name`, constants `UPPER_SNAKE_CASE`, files `snake_case`.
- C++17, `#pragma once`, fixed-width integer types, `/** */` on public interfaces.
- Plugin entry points: `extern "C" SimPluginManifest* mmemuPluginInit(const SimPluginHostAPI* host)`. Plugins use the host's callbacks; they do not link `spdlog`/`fmt` directly.
- Commit subjects name the area and the issue: `CoCo: DriveWire over the bit banger (#356) (#392)`. Keep `CHANGELOG.md` up to date under `[0.4.0] - Unreleased`.
- Every GitHub release gets a screenshot of the GUI running a machine.

---

## Reference Accuracy

mmsim is presumed wrong when it disagrees with a reference. Fix mmsim to match; don't preserve existing behaviour.

- **45GS02 / MEGA65**: `../../mega65-core/src/vhdl/` (`gs4510.vhdl`, `viciv.vhdl`, ...) is the tiebreaker (for CPU timing, a GHDL run of it: `tests/45gs02/ghdl/run.sh`), then xemu (`~/src/xemu-cc45-dev/targets/mega65/`), then the MEGA65 Book (`../refs/mega65-book.txt`, wrong in places). BASIC 65 behaviour: the ROM source `~/m65/mega65-rom/b65.src`.
- **cc45** (`../m65compiler`, its `CLAUDE.md` and its Claude memories) is tested against xemu and real MEGA65 hardware. Its hardware notes are more accurate than older mmsim notes; see below.
- Other machines: reference emulators and test ROMs under `../refs/` (Mesen2, MAME, fuse, b-em, SameBoy, gambatte, nes-test-roms, ...).

### MEGA65 facts (from cc45, verified on xemu and/or hardware)

- **Boot**: through HYPPO (`roms/mega65/HICKUP.M65` + SD image), as xemu does: reset = trap $40, flash-utility stub at $50000, exit only via `STA $D67F`. No PC-address hacks for hypervisor entry/exit. Hypervisor entry: E=1, SP=$BEFF, B=$BF.
- **User-mode writes to $D640-$D67F** trap into the hypervisor (trap = offset); user-mode reads give $00 (decoded only in the hypervisor). cc45's `rom_ram.h` uses HYPPO's traps to lift ROM write protection.
- **$D67D** (hypervisor feature enables, gs4510.vhdl): bit 1 JMP32EN (32-bit JMP/JSR after a CLD CLD prefix), bit 2 ROMPROT (write-protect $20000-$3FFFF outside the hypervisor, CPU and DMA). HYPPO writes $6B at reset and sets bit 2 before it starts the ROM. Reads $00 from a program on a real MEGA65.
- **C65 bank 0 $C000-$CFFF** reads as ROM when $D030 bit 5 (ROMC) is set; writes go to the RAM underneath. cc45's crt0 maps it out (stack top $CFFF).
- **Keyboard scanner** (c65uart.vhdl, matrix_to_ascii.vhdl, iomapper.vhdl): typed keys wait at **$D610** (ASCII, $00 empty; write = next), $D619 PETSCII ($FF empty), $D60A bit 7 waiting + its modifiers (writing bit 7 = 0 holds the queue empty until bit 7 = 1), $D611 modifiers now (bit 7 r/w disables them). Five events deep. Codes from the VHDL tables: **F1-F14 = $F1-$FE**, RUN/STOP = 3, letters ASCII, no-ASCII events = $FF. The C65 KERNAL does not copy keys into its buffer ($02B0/$00D0); GETIN reads $D610.
- **Virtual keys $D615/$D616/$D617**: write a key number (CIA line*8+bit, 0-71; the C65 row is 64-71) to hold a key; $7F releases; $52/$72 are RESTORE. cc45's headless key tests use this. Held keys repeat (~0.31 s, then ~44 ms) and a press within ~0.49 ms of the last is a glitch (matrix_to_ascii.vhdl; cc45 #956). $D613 reads segment $D614 of the matrix.
- **VIC-IV hot registers** ($D05D.7): a write to $D011/$D016/$D018/$D031 re-derives line step, char count, screen pointer ($D060-$D063, back to $0800) and colour pointer. Programs must set $D060 after such writes.
- **KERNAL IRQ** is the raster IRQ at line 255 only; a $D011 write with bit 7 set (compare ≥ 256) stops it.
- **Buffered UARTs** at **$D0E0-$D0EF** (buffereduart.vhdl, C65/MEGA65 I/O only): 8 UARTs, 256-byte rings, no IRQ (the VHDL never raises it). cc45's `serial.h` uses them.
- **Raster** (viciv.vhdl, cc45 #955): PAL reads 0-312 (313 lines), NTSC 6-261 (counts from 7, held at 262, read a line behind; `$D05D` bit 6). The CIA TOD clock is the VIC-IV's frame. The SD card's config (`$DE02`) can choose NTSC.
- **Hardware divider** (fast_divide.vhdl): `$D770 / $D774` → `$D768-$D76F` as 32.32 fixed point, Goldschmidt with its own rounding; a zero divisor keeps the last result. Busy (`$D70F` bit 7) for up to 8 clocks, and the old quotient shows till then.
- **Phi clock** (pixel_driver.vhdl): 984375 Hz in PAL, 1022727 Hz in NTSC; the 1 MHz CPU speed, CIAs and SIDs run on it. mmsim's machine also counts the 40.5 MHz clock (divider, audio DMA, `$D67D` deferral).
- **6502 personality** (gs4510.vhdl emu6502): C64 I/O with `$D67D` bit 5 clear, outside the hypervisor, with no MAP and not at PC $3800-$3FFF with HIRAM (the VHDL's KERNAL test compares numerically), runs the VHDL's 6502 opcode table: 106 opcodes differ from the 4502. Its illegal opcodes are the VHDL's own (SAX stores X; SLO/RLA/SRE/RRA/DCP/ISC only shift/count; ARR writes its ROR to `reg_addr`, the address register an earlier instruction left, kept per the VHDL's states by every instruction); XAA/AHX/SHX/SHY/TAS trap $46, KIL $47.
- **Instruction timing** (GHDL run of gs4510.vhdl, `tests/45gs02/ghdl`, `doc/README-45GS02-TIMING.md`): 40 MHz = MEGAcyc's table except no page cost for taken branches and `ADC`/`LDA [$nn],Z` = 10. Below 40 MHz the phi backlog charges `cycle_count_lut` per byte (6502 column at 1/2 MHz, 4502 at 3.5), prefixes included; zero entries lose a cycle as measured. The simulation beats mmsim's tables and xemu.
- **IRQ/NMI entry** (same GHDL harness, `interrupts.csv`): no interrupt at the decode just after a single-cycle instruction (prefixes too) until an implied/acc/immediate one runs (`no_interrupt`), except after instructions ending in `InstructionFetch` (`noteInterruptWindow`). 8 clocks at 40 MHz, 7 from `InstructionFetch`; below 40 MHz 7 with SLIEN plus the pre-empted opcode's charge (min 1).
- **Audio DMA** (gs4510.vhdl, `$D711-$D75F`): 4 channels, fetched only with the CPU at 40 MHz, each on the first clock after it is posted that the CPU leaves chip RAM idle (`busFree()`, `bus_45gs02.h`), the next posted 3 clocks later; control bit 2 `sample_valid` is 1 once a sample was fetched, until power-off (cc45 #971; xemu 0). Its mix plays through the SIDs' output.
- **OPL2 FM** (src/verilog/opl2.v, slow_devices.vhdl): `$FE000xx` direct (address = register); `$DF40`/`$DF50` address/data and `$DF60` key-on only with SFX emulation (`$7FEFFFF` bit 0). 49754 Hz (814 clocks of 40.5 MHz); channel_b is mixer source 15.
- **VDC simulation** (gs4510.vhdl, `$D710` bit 2): `$D600`/`$D601` as the C128 VDC's port onto a 640x200 bitmap at `$40000`, only outside the hypervisor in MEGA65/Ethernet I/O. `$D600` reads `$80`; reg `$1F` writes and reads at the update address (+1 each); reg `$1E` copies N bytes (0 = 256).
- **GeoRAM** (gs4510.vhdl): registers only. `$D670`/`$D671` (hypervisor) base/mask; `$DFFF`/`$DFFE` latch only while they resolve to `$FFDxFFx` (sector buffer, CRAM2K, Ethernet I/O); any 28-bit write to `$FFDxFFF`/`$FFDxFFE` latches. The `$DExx` window's remap is overwritten in the VHDL, so it never reaches memory; xemu has no GeoRAM.
- **`$D02F`** (viciv.vhdl): every write returns to C64 I/O unless it completes a knock with the previous write.
- **Paddles / mouse** (iomapper.vhdl, multisid.vhdl): `$D620-$D623` read port 1 X/Y, port 2 X/Y; CIA1 PA7..6 = `01` gives `$D400`/`$D420` port 1 and `$D440`/`$D460` port 2, else swapped. Both pass through mouse_input.vhdl (`Mega65MouseInput`): pots sampled every 514 NTSC phi and de-jittered; `$D61B` enables (bits 0/1) or assumes (2/3) Amiga mouse translation, quadrature to 1351-style pots. mmsim's `mouse` slot fits a `1351`, an `amiga` mouse or `paddles` (port 1 or 2).
- **Ethernet** (ethernet.vhdl): `$D6E0-$D6EF` (MEGA65/Ethernet I/O) and buffers at `$FFDE800` (`$D800-$DFFF` in Ethernet I/O, in place of colour RAM and the CIAs). Raw frames only: IP is the program's. The video/CPU debug streams never send (`elsif false and`); the bus monitor's ring arrests the CPU while a frame goes out. 4 RX buffers (length/flags at +0/+1, FCS kept), TX padded to 60. DIP 2 + SHIFT+£ (`$E0`) enable etherload: a `65GSKEYCODE` frame with `$8000` traps `$48`; other keycodes are PS/2 scan codes into the keyboard (ps2_to_matrix.vhdl, `$D612` bit 1). Host side: CLI `ethernet nat` (user-mode NAT: DHCP 10.0.2.15, host 10.0.2.2, `ethernet forward`), `tap|capture|inject`.
- **F011 format** (sdcardio.vhdl): `$A0`-`$AF` format only on a drive `$D6A1` puts on the real drive (bit 0 drive 0, bit 2 drive 1, set from power-on; user mode can set, not clear): one turn of MFM from the index (`$A4` automatic, `$A1` CPU-fed through `$D087`). On a D81 image BUSY stays set until the next command (unless `disk instant-format on`, an xemu-like option). `$D1` (loopback) decodes as `$D0`. DSKCHG clears on a `$D080` write with the motor off. 1581 sides: head 1 holds side 0's sectors.
- **Model ID** $D629; FPGA date/ID $D630-$D635.
- **Real hardware vs xemu**: RAM survives a reset (a program sees what an earlier one left; xemu clears it); PHP pushes bit 5 as 1 (E=1 per the VHDL; xemu pushes the real E); `$D67D` reads $00; the raster's frame, the hardware divider's rounding and the audio DMA's `sample_valid` bit differ.
- **SD card**: the hypervisor reads its configuration from card sector 1; the MEGA65 mounts only unfragmented D81s.

### Known MEGA65 gaps in mmsim

- The flat 32-bit JMP/JSR/RTS follow a real MEGA65 (issue #9 runs, core $D630-$D635 = `2C 08 6B 4C B2 03`): code runs from the address + `$4000`; the indirect far JSRs push nothing; the dereferences latch each byte a read late, so `($nnnn)`/`($nnnn,X)` take the low byte from the byte after the instruction and far RTS from the second byte after its `$60` (bytes 1-3: `$nnnn`+1..3, the scaled address +0..2, SP+2..4); far JSR pushes next instruction + 1 and never writes its first push (SP drops by 4; the top byte is whatever the stack held). A far JSR + far RTS doesn't come back on hardware. The far RTS reads past the stack page.
- The audio mixer has no modems or microphones: those sources are silent.
- VIC-IV raster buffer (#467): the halves start each frame with the screen colour (the hardware has what the lines above the text painted); raster time is counted from the VHDL's states, not measured, and a glyph cut off mid-paint, the sprite fetch a long line delays and HyperRAM glyphs aren't modelled. Following the VHDL, FCM 0 pixels and multicolour `01` pixels count as foreground for sprite priority (xemu: background).
- VIC-IV 16-colour bitplanes (`$D071`): bitplane.vhdl gives each byte's low nibble, then 0 until the next byte arrives, which depends on fetch timing. mmsim assumes one byte every two pixels; xemu has no such mode and no hardware measurement exists.
- Ethernet: the raw RX capture (`$DE`) records an ideal line (each byte one dibit four times). PS/2 keys share the keyboard matrix (the VHDL ANDs a matrix of their own). NAT: no IP fragments, TCP options past MSS, UDP forwarding or IPv6.
- Floppy flux comes from the mounted disk spinning in the drive (the real hardware sees flux only from a physical drive). Written flux (`$0D` through `$D6A0`'s write gate, or a format) goes back to the image only as whole sectors with good CRCs. Sector reads and writes on the "real" drive use the image directly; `$D6A2` (data rate) isn't modelled.
- The CPU's idle clocks come from per-opcode patterns (`bus_45gs02.h`): whether a read reached chip RAM is decided per instruction, not per clock, and 6502-personality instructions count as busy. The F018 DMA waits for an audio fetch only at 40 MHz. The divider's busy time takes a load or store's access as the instruction's last cycle.

---

## Hardware Validation

`HardwareTestBridge` (`src/cli/main/hardware_test_bridge.*`) and `CrossValidationRunner` (`cross_validation_runner.*`) compare mmsim, xemu-xmega65 and a real MEGA65 (serial or TCP; text protocol M/S/R/D/G/T). Factories `withXemu()`, `withHardware()`, `withBoth()`, `withAll()`. See HARDWARE_VALIDATION.md and XEMU_VALIDATION.md. The "Failed to connect" errors in `make test` output are expected: the tests check behaviour with no target attached.

---

## Running

```bash
./bin/mmemu-cli -m c64
./bin/mmemu-cli -m mega65 --speed max
./bin/mmemu-cli -m c64 --gdb-port 1234
./bin/mmemu-gui -m coco3
```

Run from the repository directory: copies under `~/.local/share/mmsim/machines/` may be stale. Plugins come from the binary's own `../lib` first, wherever it runs from, then `./lib` and `~/.local/lib/mmsim/plugins`. The CLI `m` command reads 16-bit CPU addresses; read MEGA65 physical memory from a unit test (`buses[0]`).

---

## Current State (2027-01-01)

- Build clean; 2256/2256 unit tests (in a worktree, `validate_all_plugins` needs the local-only ROMs under `roms/`, such as the Apple IIc's), MCP, GDB (6502, 45GS02, SM83, 8085) and serial/VICE monitor suites pass.
- Recent work: the C64 Ultimate (`c64u`: turbo, SIDs, REU/GeoRAM, drives A/B, command interface with network, HTTP(S) and Software IEC targets; #425); true 1541, 1541-II, 1571 and 1581 drives with the 6522 shift register, speed-zone read/write clocks, MFM images and the parallel cable (#552); the Commodore gap list (#542-#555: C128 light pen and C64 cartridges, Plus/4 cartridges and RAM size, PET drives 9-15, paddles, datasette timing, multi-SID player, REU plus I/O2 cartridge); MEGA65 speed for real time, lazy device ticks and the debugger's execution history (#490); CLI `run ready`, `--run`, `--steps`/`--screenshot`/`--dumpmem` (#522, #523); the serial monitor runs the machine and takes 28-bit addresses (#570, #571); MEGA65 bank 5 restored at reset (#574) and downwards DMA jobs (#576).
- Open: leftovers #355 (CoCo 1/2, Dragon), #356 (CoCo 3/6309), #358 (Model 100), #372 (TRS-80); new machines #397-#410 (8-bit consoles), #413 (LOBO Max-80); #556 (transistor-level 6581, deferred).
- No GitHub release has been published yet.
