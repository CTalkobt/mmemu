# mmemu-plugin-c64: Commodore 64 Machine Implementation

This document describes the Commodore 64 machine implementation for the mmemu platform.

---

## 1. Intent
The C64 machine plugin composes the full Commodore 64 hardware stack — 6510 CPU, VIC-II video, dual CIA timers, SID audio, PLA banking controller, color RAM, and keyboard matrix — into a bootable simulation driven by the mmemu plugin architecture.

---

## 2. Functionality

### 2.1 Hardware Composition
- **CPU**: MOS 6510 (extends 6502 with built-in 6-bit I/O port at \$00/\$01).
- **Video**: MOS 6567 VIC-II generating a 384×272 pixel RGBA frame (including border).
- **Sound**: MOS 6581 SID — three voices with envelope generators and a state-variable filter.
- **I/O**: Two MOS 6526 CIA chips for timers, TOD clock, serial bus, and keyboard scanning.
- **Banking**: C64 PLA interprets LORAM/HIRAM/CHAREN signals from the 6510 port to overlay ROM/I/O regions on top of flat RAM.
- **Color RAM**: 1 KB × 4-bit dedicated color memory at \$D800–\$DBFF; upper nibble always reads as `\$F`.
- **Keyboard**: 8×8 matrix wired to CIA1 Port A (column select, output) and Port B (row sense, input).

### 2.2 Memory Map
| Range | Size | Description |
|-------|------|-------------|
| \$0000–\$00FF | 256 B | Zero Page (CPU port at \$00/\$01; a CPU write there also stores the VIC-II's Phi1 bus value in the RAM underneath, VICE `zero_store`) |
| \$0100–\$01FF | 256 B | Stack |
| \$0200–\$9FFF | ~39 KB | Main RAM |
| \$A000–\$BFFF | 8 KB | BASIC ROM (banked out when LORAM=0) |
| \$C000–\$CFFF | 4 KB | RAM |
| \$D000–\$D3FF | 1 KB | VIC-II registers, repeating every 64 bytes (`"decode": "0x3FF"`) (CHAREN=1) / Char ROM (CHAREN=0) |
| \$D400–\$D7FF | 1 KB | SID registers (CHAREN=1) / Char ROM (CHAREN=0) |
| \$D800–\$DBFF | 1 KB | Color RAM (always I/O, 4-bit cells) |
| \$DC00–\$DCFF | 256 B | CIA1 registers (CHAREN=1) / Char ROM (CHAREN=0) |
| \$DD00–\$DDFF | 256 B | CIA2 registers (CHAREN=1) / Char ROM (CHAREN=0) |
| \$DE00–\$DFFF | 512 B | I/O 1 and 2, the expansion port; with nothing there a read returns the VIC-II's Phi1 bus value (`"openBus"`, open I/O) |
| \$E000–\$FFFF | 8 KB | KERNAL ROM (banked out when HIRAM=0) |

**Power-up RAM:** VICE's C64 pattern, not zeroes (`"ramInit": "c64"` on the bus in `machines/c64.json`; `ram_resources_init`): two `$00`, then four `$FF` and four `$00` in turn, the whole inverted every 16 KB. VICE's 0.1% random bit flips are left out, so runs repeat. Tape loaders that read uninitialised RAM depend on it (`C64/raminitpattern`). A JSON bus can give its own pattern: `{"startValue", "valueInvert", "valueOffset", "patternInvert", "patternInvertValue"}` (`ram_init_pattern.h`).

### 2.3 PLA Banking Model
The 6510 I/O port (DDR at \$00, DATA at \$01) drives three banking signals into the PLA:

| Bit | Signal | Effect when low |
|-----|--------|-----------------|
| 0 | LORAM | BASIC ROM at \$A000–\$BFFF replaced by RAM |
| 1 | HIRAM | KERNAL ROM at \$E000–\$FFFF replaced by RAM |
| 2 | CHAREN | Char ROM visible at \$D000–\$DFFF (I/O hidden) |

Power-on state: DDR=\$00 (all inputs), DATA=\$3F → effective port \$3F → LORAM=1, HIRAM=1, CHAREN=1 (BASIC + KERNAL + I/O visible).

The cartridge's EXROM and GAME lines also take part; see [README-C64PLA.md](README-C64PLA.md) for the full map.

### 2.3.1 Cartridges
`cart <file.crt>` (CLI), File > Attach Cartridge (GUI) or MCP `attach_cartridge` plugs a `.crt` with the `C64 CARTRIDGE` header into the expansion port and resets; `eject` takes it out. Attaching another cartridge ejects the first.

The cartridges follow the 1541 Ultimate / Ultimate 64 firmware (#425): its cartridge logic (`fpga/cart_slot/vhdl_source/all_carts_v5.vhd`, the Epyx timer in `slot_slave.vhd`) and its CRT loader (`software/io/c64/c64_crt.cc`). The loader puts each CHIP packet at bank × 16 KB (+ 8 KB for $A000/$E000) and mirrors a short ROM up to 8 KB. Past the highest bank the image repeats, up to a power of two of 16 KB banks.

| Type | Cartridge | Banking |
|------|-----------|---------|
| 0 | Normal | The header's lines: EXROM low = 8 KB, both low = 16 KB, GAME low = Ultimax. A `$DFFF` write of `$40-$7F` switches it off until reset (the Ultimate's addition) |
| 1 | Action Replay | Freezer; `$DE00`: 8 KB ROM bank (bits 3, 4, 7), mode (bits 0, 1, 5: 5 = 8 KB of RAM at ROML and IO2), bit 2 off, bit 6 unfreezes; IO2 shows ROM or RAM |
| 2 | KCS Power Cartridge | Freezer; an IO1 read maps 8 KB (A1 = 0) or 16 KB, a write takes it away or to Ultimax; IO2 is 128 bytes of RAM, a read of `$DF80-$DFFF` unfreezes |
| 3 | Final Cartridge III | Freezer; `$DFFF`: 16 KB bank (bits 0-1, 0-3 for 256 KB), mode (bits 4-5), bit 6 holds NMI, bit 7 off; IO1/IO2 show the ROM |
| 4 | Simons' BASIC | 8 KB; a write to IO1 adds ROMH (16 KB), a read of IO1 takes it away |
| 5 | Ocean type 1 | `$DE00` bits 0-5: an 8 KB bank at $8000. With chips at $A000, `$DE00` picks a 16 KB bank (16 KB mode) |
| 8 | Super Games | `$DFxx` bits 0-1: a 16 KB bank, bit 2 off, bit 3 locks the register |
| 9 | Atomic Power, Nordic Power | Action Replay with mode $22: ROM at $8000, the RAM at $A000-$BFFF (writes don't reach the C64's RAM); `$DE00/$DE01` read back the register |
| 10 | Epyx Fastload | 8 KB for 512 cycles after the last IO1 or ROML access; IO2 shows the ROM's last page |
| 11 | Westermann | 16 KB; a read of IO2 takes ROMH away |
| 13 | Final Cartridge I | Freezer; 16 KB; an IO1 access takes it away, IO2 brings it back; IO1/IO2 show the ROM |
| 15 | C64 Game System | An access to `$DE00+n` picks 8 KB bank n |
| 18 | Zaxxon | 16 KB; a read of $8000-$8FFF picks ROMH bank 0, of $9000-$9FFF bank 1 |
| 19 | Magic Desk, Domark, HES Australia | Ocean's 8 KB banks; bit 7 takes the cartridge away |
| 20 | Super Snapshot 5 | Freezer; `$DE00`: 16 KB bank (bits 2, 4, and 5 for 128 KB), mode (bits 0, 1), bit 3 off; 8 KB of RAM at ROML in mode 0; IO1 shows the ROM |
| 21 | COMAL 80 | `$DE00`: a 16 KB bank; bit 6 off (not on the grey one, subtype 1) |
| 32 | EasyFlash | `$DE00` bank (16 KB), `$DE02` mode (Ultimax at reset), 256 bytes of RAM at `$DF00` |
| 36 | Retro Replay, Nordic Replay | Action Replay with 32 KB of RAM; `$DE01` (each bit once): bit 1 banks the RAM in IO, bit 6 the REU compatible mapping (RAM at `$DE02-$DEFF`, the register read at `$DE00/$DE01`, nothing at IO2). Subtype 1 (Nordic Replay) adds mode $22 |
| 44 | EXOS | 8 KB in place of the KERNAL, wherever the PLA maps the KERNAL (the firmware copies it to the KERNAL's place) |
| 53 | Pagefox | `$DE80-$DEFF`: bank, mode; mode 2 maps 2 × 16 KB of RAM at $8000-$BFFF |
| 54 | Kingsoft Business Basic | Banks 0-2 are the ROMs for $8000, $A000 and $E000. An IO1 read: 16 KB ($8000, $A000). An IO1 write (and reset): Ultimax for accesses to $8000-$BFFF and $E000-$FFFF only ($8000, $E000), the C64's own map elsewhere |
| 60 | GMod2 | Ocean's 8 KB banks (`$DE00` bits 0-5); bit 6 takes the ROM away and selects the EEPROM; bits 5/4 its clock and data in; a read of `$DExx` has its data out in bit 7. A 2 KB M93C86 (`microwire_eeprom.vhd`), its contents from the CRT's `$DE00` chip |
| 64, 65, 66, 71 | Blackbox V8, V3, V4, V9 | As the firmware |
| 86, 88 | Protovision Megabyter, TwoMegabyter | `$DE00` bank, `$DE02` mode |
| 87 | Magic Desk Plus | `$DE00` bits 0-6: one of 128 8 KB banks, bit 7 takes the ROM away; a 256-byte window at `$DF00` onto 128 KB of SRAM or an 8/32 KB EEPROM (`$DE01` page, `$DE03` bit 5 SRAM, bit 0 its 64 KB half), served with the ROM off too. The header's revision (0-4) says which parts it has; they come from `GAME.sram` and `GAME.eeprom` beside `GAME.crt`, as the firmware and VICE keep them |

A cartridge sees every CPU write to $8000-$BFFF, whatever the PLA maps there; the C64's RAM takes it too. Pagefox's RAM relies on this. The KERNAL starts an 8 or 16 KB game through the `CBM80` signature at $8004; an Ultimax cartridge starts from its own reset vector. Other types (Expert, ...) are refused.

**Freezers.** `freeze` (CLI), Control > Freeze Cartridge (GUI) or MCP `freeze_cartridge` presses the freeze button, as `freezer.vhd` does: the cartridge raises NMI (and IRQ for the Action Replay family and Super Snapshot) and, once the CPU has pushed its state and fetches the vector, maps its ROM in Ultimax mode (KCS: 16 KB; Final Cartridge III: NMI held) so the vector comes from the cartridge. A write to its register (or KCS's `$DF80` read, an access to the Final Cartridge's I/O) unfreezes it. The vector fetch is the CPU's `setVectorPullHook`; the lines are the machine JSON's `cartridge_irq` and `cartridge_nmi`.

Where a real cartridge and the Ultimate differ, mmsim follows the real one, as VICE's tests (`carts/nordicpower`, `aracidtest`, `retroreplay`) measure it: the Action Replay drives its RAM onto $8000-$9FFF in mode $22 too (the read is the C64's RAM ORed with it); the Retro Replay has 32 KB, banked at $8000 by bits 3-4 whatever `$DE01` says, takes RAM writes at $8000 only in Ultimax mode, and reads its register back with the REU compatible mapping. The Ultimate gives it 64 KB and none of these. Business Basic's chips go where the VHDL addresses them (VICE's `kingsoft.c` layout; the firmware's loader leaves them where the VHDL never looks), and in Ultimax its $A000-$BFFF is open, as on the cartridge (the Ultimate serves ROM there). A write to IO1/IO2 never reaches the C64's RAM.

**Saving.** `cartsave [file]` (CLI), Control > Save Cartridge... (GUI) or MCP `save_cartridge` saves the cartridge as the Ultimate's Save Cartridge does (`C64_CRT::save_crt`, `save_store`): the `.crt` (the one it came from, or another) with an EasyFlash's flash and a GMod2's EEPROM as they are now, and a Magic Desk Plus's `GAME.sram`/`GAME.eeprom` beside it. Each file is written whole under a temporary name before it replaces the old one. As on the Ultimate, an EasyFlash's EAPI is replaced at load by the Ultimate's (`software/6502/eapi.tas`, which writes the flash through `$DE09` = `$65`), and the image's own goes back into the saved file. The banks are copied through the 1 MB of flash at load (`auto_mirror`), so a save has every 8 KB bank that isn't erased, copies included. A GMod2 image without an EEPROM chip gets an erased 2 KB one. Ejecting or replacing a cartridge with unsaved changes warns (CLI, MCP) or asks whether to save (GUI); nothing is saved without being asked.

Limitations: GMod2's flash is read-only. Zaxxon switches banks only on reads the PLA gives the cartridge. A cartridge's IO1/IO2 reads come before an REU's at the same address; writes to `$DE00-$DFFF` reach every device, as on the bus, and never the RAM underneath.

### 2.4 VIC-II Bank Selection
CIA2 Port A bits 1–0 (inverted) select which 16 KB window the VIC-II DMA engine sees:

| CIA2 PA bits 1–0 | VIC bank base |
|------------------|---------------|
| 11 (default) | \$0000 |
| 10 | \$4000 |
| 01 | \$8000 |
| 00 | \$C000 |

The machine factory installs a CIA2 Port A write callback that updates `VIC2::setBankBase()` on every write.

### 2.5 Interrupt Wiring
- **IRQ** (shared open-collector): VIC-II raster IRQ and CIA1 timer/TOD underflow both feed the CPU IRQ line.
- **NMI** (wired-OR, edge-triggered): CIA2's interrupt output and the RESTORE key (`restore`, GUI Page Up). RUN/STOP+RESTORE warm-starts BASIC. The GUI's screen pane has **RUN/STOP + RESTORE** and **RESTORE** buttons under Capture Keyboard.

### 2.6 Keyboard Matrix
CIA1 Port A drives columns (output, active-low); CIA1 Port B reads rows (input, active-low). The KERNAL scans by writing `\$FE`, `\$FD`, … to Port A and reading Port B. Only Port A bits set as outputs in the DDR select a column; inputs float high.

### 2.6.1 Drive 8
`Drive8` is an `iec_drive` (`IecDrive`, README-IEC), the line-level 1541 the C128 and Plus/4 use, on CIA2 Port A: bits 3-5 drive ATN, CLK and DATA through 7406 inverters, and bits 6-7 read CLK and DATA. A bit the DDR leaves as an input floats high, so its line is pulled low. It serves a host folder (where `LOAD"NAME",8` also finds `name.prg`) or a mounted image. Loads usually go through the KERNAL trap at `$FFD5` instead (README-CBM-HLE); without it, they run over the bus at 1541 speed. A true 1541, 1571 or 1581, the drive's own 6502 and DOS ROM, is `drive1541` (README-1541).

Key name strings passed to `MachineDescriptor::onKey`:

| Key | Name string | Key | Name string |
|-----|-------------|-----|-------------|
| Letters | `a`–`z` | Digits | `0`–`9` |
| Return | `return` | Delete | `delete` |
| Space | `space` | Shift (L) | `left_shift` |
| Shift (R) | `right_shift` | Ctrl | `ctrl` |
| CBM | `cbm` | Run/Stop | `run_stop` |
| Cursor right | `crsr_right` | Cursor down | `crsr_down` |
| F1/F3/F5/F7 | `f1` `f3` `f5` `f7` | Home | `home` |
| `+` / `-` | `plus` `minus` | `*` / `/` | `asterisk` `slash` |
| `@` / `:` | `at` `colon` | `;` / `=` | `semicolon` `equal` |
| `,` / `.` | `comma` `period` | £ | `pound` |
| ↑ (arrow up) | `arrow_up` | ← (arrow left) | `arrow_left` |

### 2.6.1 Joysticks
Two control ports on CIA1, as on the real machine (and in VICE): **control port 1** pulls Port B low, alongside the keyboard rows; **control port 2** pulls Port A low, alongside the columns. Port A's bits are outputs while the KERNAL scans the keyboard, so CIA1 reads its output bits back from the pins (`setOutputsReadPins`): a joystick on port 2 shows in `PEEK(56320)` either way. As on the hardware, moving joystick 1 can look like a key press to the KERNAL.

`onJoystick` port 0 is control port 1 ($DC01) and port 1 is control port 2 ($DC00), the one most games read (`primaryJoystickPort` = 1). Bits are active low: up, down, left, right, fire. Input: CLI `joy 1 up fire` (port 2); MCP `set_joystick`; the GUI's host controllers (the first one goes to control port 2).

In the machine JSON: `"joystick": [ {"device": "CIA1", "port": "B"}, {"device": "CIA1", "port": "A"} ], "joystickPrimary": 1`.

A joystick on port 2 holding a column line low selects that column, as on the hardware: keys held in it show on port B though the program drives the line high, so games see phantom keys (the keyboard's `ColumnPort` takes the joystick through `IPortDevice::addPull`).

### 2.7 ROM Files
Required in `roms/c64/` (not distributed; see `.gitignore`):

| File | Size | Contents |
|------|------|----------|
| `basic.bin` | 8 KB | BASIC V2 ROM (\$A000–\$BFFF) |
| `kernal.bin` | 8 KB | KERNAL ROM (\$E000–\$FFFF) |
| `char.bin` | 4 KB | Character ROM |

If any ROM file is absent the machine still initialises; the affected region reads as zeroes.

### 2.8 Datasette (Tape)
The C64 machine includes a Datasette device wired to the 6510 I/O port and CIA1:

| Signal | Source/Destination | Description |
|--------|--------------------|-------------|
| Motor | 6510 port bit 5 (active-low) | Enables tape transport when CPU drives bit 5 low. |
| Write | 6510 port bit 3 | Cassette write line from CPU to tape head. |
| Read pulse | CIA1 FLAG (`\$DC0D` bit 4) | Each incoming pulse sets the CIA1 FLAG interrupt. |
| Sense | 6510 port bit 4 (input) | Asserted by Datasette when a button is pressed/tape mounted. |

See [doc/README-DATASETTE.md](README-DATASETTE.md) for the full Datasette API.

### 2.9 Scheduler
One `schedulerStep` call executes one CPU instruction (via `ICore::step()`), then ticks all IORegistry devices by the returned cycle count. The GUI timer calls this in a tight loop for ~33 333 cycles per 33 ms frame (~1 MHz effective).

While a device holds the bus (an REU's DMA: `MachineDescriptor::busMasterStep`), each step runs one cycle of that instead of an instruction, and the devices tick as usual.

**The VIC-II takes the bus** (#266). `"scheduler": {"baSource": "VIC-II"}` in `machines/c64.json` hands the scheduler the VIC-II's BA line (`IBaSource`). BA follows VICE's cycle tables (`viciisc/vicii-chip-model.c`):
- **Badlines:** BA is low on cycles 12-54 of each badline. A badline is a line from `$30` to `$F7` whose low 3 bits equal YSCROLL, in a frame where DEN was set on line `$30`.
- **Sprites:** while a sprite's DMA is on, BA is low from 3 cycles before its two fetch cycles through them. Neighbouring sprites share the lead-in, so eight sprites on one line take 19 cycles. A sprite's DMA runs for 21 lines from the line matching its Y (42 when Y-expanded).

The 6510 stops on RDY only when it reads. After each instruction the scheduler walks its cycles, and each read cycle waits while BA is low. The core reports its write cycles (`ICore::lastStepWrites`):
- a store's last cycle;
- a read-modify-write instruction's last two;
- the pushes of PHA, PHP, JSR, BRK and interrupts.

The scheduler's answer to each access sync is the mask of the instruction's cycles that waited, for the opcodes whose result depends on RDY: SHA/SHX/SHY/SHS and ANE (README-6502). `~k` runs only cycle k's waits, so the CPU can look at its interrupt lines at the end of a stall: an IRQ or NMI raised while BA holds the cycle after the poll is taken after the instruction (VICE `maincpu_steal_cycles` counts a steal as a cycle of the interrupt's delay; `interrupts/irqdma`). That cycle is the last one, except in a taken branch that doesn't cross a page, which delays interrupts a cycle more: there it is the operand cycle.

So a badline costs 40-43 cycles depending on the instruction under it. The instruction's own memory accesses still happen when it starts; only the time it takes changes.

The REU waits too (VICE `reu.c` `reu_ba`): its reads wait while BA is low, and a write to the C64 still goes in the first cycle BA is low, then they wait too (`reu_clk_inc_post_write`; under 8 sprites that leaves 45 cycles a line, VICE `REU/bonzai/spritetiming`). Where sprite 0's DMA starts, the VIC-II pulls BA a cycle late, and the REU still gets that cycle (VICE `vicii_cycle_reu`; `IBaSource::baLowForDma`). A swap follows Denise instead (§2.10).

Tests (`src/libcore/test/test_machine_boot.cpp`):
- `vic2_ba_cycles`: the tables, PAL and NTSC.
- `c64_badlines_steal_cycles`: 25 x 43 cycles a frame under a loop of reads, between 40 and 43 each under `INC`, none with the screen off.
- `c64_sprite_dma_steals_cycles`: 21 x 19 for eight sprites, 21 x 5 for one.
- `c64_reu_waits_for_badlines`: the same copy takes 1000 cycles with the screen off, more with it on.

### 2.10 REU (RAM Expansion Unit)
A Commodore REU can be fitted in the expansion port (the machine's `port` expansion slot) once the machine is made:

```
expansion port reu 512K        # CLI: a 1750
expansion port reu 16M         # the largest
expansion port reu ram.reu     # a VICE .reu image (its size picks the unit)
expansion port save ram.reu    # the RAM as an image
expansion port remove
```

MCP `expansion` (`slot`, `device`, `option`, `save`) and the GUI's Control > Expansions... do the same. The machine resets after a change; the REU's RAM survives later resets.

It is the `reu` device plugin (`src/plugins/devices/reu/`), after VICE's `src/c64/cart/reu.c`:

| Reg | |
|-----|--|
| `$DF00` | status (a read clears bits 5-7 and the IRQ): IRQ, end of block, verify error, 256K chips, version 0 |
| `$DF01` | command: bit 7 execute, 5 autoload, 4 no `$FF00` trigger, 0-1 the type (C64 to REU, REU to C64, swap, verify) |
| `$DF02-$DF03` | the C64 address |
| `$DF04-$DF06` | the REU address and bank |
| `$DF07-$DF08` | the length (0 is 64 KB) |
| `$DF09` | the IRQ mask: bit 7 on, 6 end of block, 5 verify error |
| `$DF0A` | address control: bit 7 fixes the C64 address, 6 the REU address |

- The registers repeat every 32 bytes up to `$DFFF`; `$DF0B-$DF1F` read `$FF`.
- **Starting a transfer:** execute with bit 4 set starts at once. With bit 4 clear, the REU waits for any write to `$FF00`; the write still goes on to the RAM under the KERNAL. The REU then has the bus at once (AEC), so the second write of a read-modify-write instruction never reaches memory: `INC $FF00` starts a transfer and leaves RAM as it was, or with the ROM's byte in it when the KERNAL is in (VICE `REU/rmw-trigger`, which VICE itself fails).
- **Timing:** the CPU waits while the REU transfers one byte a cycle (a swap takes two). The VIC-II's badlines and sprite fetches pause the transfer (§2.9).
- **Swap and BA:** a swap alternates a read cycle and a write cycle, after Denise's `Reu::swap`, and the cycles alternate whether or not the access happens. A read goes ahead unless BA has been low for four cycles; a write waits for BA, but for the last byte. So on a badline the byte read at cycle 12 is read again at cycle 14, and its write waits for cycle 55.
- **C64C glue:** on a C64C, a DMA read made while BA is low returns the RAM under I/O, not the chip's register. That's the first read of a swap after BA falls, and a copy's read in the late sprite-0 cycle. The REU's `glue` option (`c64`, the default, or `c64c`) selects the board. There is no CLI or GUI control for it yet; the VICE test runner sets it (§2.15).
  - Verify stops at the first difference, plus one cycle when bytes were left. With one byte left, that byte is compared too.
  - A finished transfer leaves the registers past the block, with length 1. With autoload they are reloaded instead.
- **What the DMA sees:** the CPU's memory map, so I/O and ROMs are included. The 6510's port at `$00/$01` is not on the bus, so a transfer there writes the RAM underneath.
- **Sizes:**
  - 128K (1700, 64K chips: status bit 4 clear, wraps at 128 KB), 256K (1764) and 512K (1750).
  - 1M-16M behave like the "1750 XL" style units.
  - The REC's address counter wraps at 512 KB. A 1764's upper 256 KB are unbacked: reads float and writes are lost.
  - **Power-up contents:** the RAM comes up in VICE's pattern measured on a 1764 (`reu_init_ram`: `$FF`/`$00` alternating bytes, inverted every 256, plus blocks inverted as x1541 saw), not zeroes; what a read of an unbacked bank floats to depends on it (`REU/mirrors`, `REU/floatingbus`). An image file replaces it.
  - Above 512 KB the bank register's upper bits are a latch straight to the DRAM, so those units wrap at their size and each 512 KB wraps within itself.
- **IRQ:** the REU's IRQ goes to the expansion port's /IRQ, which is the `expansion_irq` line of the machine's shared IRQ.

Not modelled:
- The REU's pass-through doesn't arbitrate with a cartridge that also uses I/O2: the cartridge answers first.

### 2.11 GeoRAM / NeoRAM
The `port` slot also takes a GeoRAM (Berkeley Softworks' RAM expansion for GEOS), after VICE's `src/c64/cart/georam.c`:

```
expansion port georam 1M       # 512K, 1M, 2M or 4M (VICE: smaller units never existed)
expansion port georam ram.bin  # a raw image (its size picks the unit)
expansion port save ram.bin
```

| Address | |
|---------|--|
| `$DE00-$DEFF` | the selected 256-byte page of its RAM |
| `$DFFE` | the page within a 16 KB block (0-63), write-only |
| `$DFFF` | the 16 KB block (modulo the blocks fitted), write-only |

The two registers repeat in pairs from `$DF80`; reads there aren't driven. A reset clears them; the RAM stays. It has no DMA and no IRQ. One RAM expansion at a time: fitting a GeoRAM takes out an REU and the other way round.

### 2.12 SwiftLink / Turbo232 and the Hayes modem
The `rs232` expansion slot takes an RS-232 cartridge, as if fitted through a port expander, so it can sit beside an REU or GeoRAM. The cartridges follow VICE's `c64acia1.c` and `aciacore.c`:

```
expansion rs232 swiftlink           # a 6551 at $DE00 (or DF00, D700)
expansion rs232 turbo232 DF00
serial modem                        # its far end: a Hayes modem that dials the internet
```

- **SwiftLink:** a 6551 ACIA with a 3.6864 MHz crystal, so every rate in the control register doubles (19200 becomes 38400). Its IRQ output goes to /NMI, the C64's `expansion_nmi` line. Registers `$DE00-$DE03`: data, status (reading it releases the NMI), command, control.
- **Turbo232:** registers 4-6 read `$FF`. Register 7, the enhanced control register, picks 230400, 115200 or 57600 bps (bits 0-1) while the control register's rate is 0. It only takes a write then, and its bit 2 reads 1 while that rate is in use.

**The modem** (`serial modem`; `hayes_modem.{h,cpp}`) speaks to the terminal program (CCGMS, Novaterm, StrikeTerm...) in PETSCII:

```
ATDT particles.example.org          dial port 23 (telnet)
ATDT bbs.example.org:6400           any port
ATDT 192.168.1.10:23
```

| Command | |
|---------|--|
| `ATD`, `ATDT`, `ATDP` host[:port] | dial: CONNECT, or NO CARRIER |
| `+++` (a second of silence either side) | back to command mode, still connected: OK |
| `ATO` / `ATH` | back online / hang up |
| `ATZ`, `AT&F` | defaults |
| `ATE0/1`, `ATV0/1`, `ATQ0/1` | echo, verbose results, quiet |
| `ATI`, `ATSn=v`, `ATSn?`, `A/` | identify, S-registers, repeat |
| `&C0/1` | DCD always on (default) / DCD follows the carrier |
| `X`, `M`, `L`, `&D`, `&K`, `&W` | accepted, no effect (for terminals' init strings) |
| `AT*P0/1` | commands and results in ASCII / PETSCII (default) |
| `AT*T0/1` | online data passed as is (default) / translated PETSCII<->ASCII, for plain-ASCII hosts |
| `AT*N0/1` | raw TCP / telnet (default) |

- **Commands:** they are read as a terminal in lower-case mode sends them. Unshifted PETSCII letters, shifted ones and ASCII all work; backspace is PETSCII `$14`.
- **Results:** `\rOK\r`, `\rCONNECT\r`, `\rNO CARRIER\r`, `\rERROR\r`, in shifted PETSCII so they show in upper case.
- **Online:** bytes pass as they are, since C64 BBSes speak PETSCII over telnet.
  - With telnet on, the far end's option requests are answered: it may echo and suppress go-ahead, and nothing else is accepted. Subnegotiations are skipped, and a data `$FF` is doubled out and undoubled in.
- **Status lines:** while the modem is there, DSR is asserted. DCD is on (`&C0`, the Hayes default) or follows the carrier (`&C1`).
- **Connecting:** DNS lookup and the connection run without stopping the machine. A call gives up after 15 s.
- The far end hanging up gives NO CARRIER.

The C128 and MEGA65 have the same `rs232` slot. `serial modem` also works on the Plus/4's built-in ACIA and the IIc's serial ports, since they are 6551s too.

### 2.13 A second SID
The `sid2` expansion slot takes a second 6581, as fitted by stereo-SID cartridges and mods. The option is its address: `$D420` (the usual mod), `$D500`, `$DE00` or `$DF00`. The SID accepts any 32-byte boundary in `$D420-$D7E0` or `$DE00-$DFE0`.

```
expansion sid2 sid D420
expansion sid2 sid DE00
expansion sid2 remove
```

The front ends play one sound device, so the second SID's output is mixed into the first's, half of each (the JSON's `"linkTo": {"device": "SID", "as": "mix"}`, `SID6581::setLinkedDevice`). The C128 has the same slot at `$D420`, `$D700`, `$DE00` or `$DF00`; its second SID answers before the first, which is mirrored through `$D4xx`. Stereo output is not done yet.

### 2.14 1351 mouse and paddles
The `control1` and `control2` expansion slots (control ports 1 and 2) take a Commodore 1351 mouse in proportional mode, after VICE's `mouse_1351.c`, or a pair of paddles:

```
expansion control1 1351
expansion control2 paddles
mouse 10 -3 1                       # CLI: dx dy buttons (bit 0 left, 1 right); MCP mouse_input; the GUI's mouse
```

- **Position:** each count is one picture pixel. The position, modulo 64, goes to the SID's POTX and POTY as bits 1-6; bit 0, the real mouse's noise bit, stays 0. Moving up raises Y.
- **Buttons:** the left button is the port's fire (port 1: `$DC01` bit 4), the right button is up (bit 0).
- **Paddles:** paddle X on POTX, Y on POTY, 0-255, starting at 128; moving the mouse right turns X up, moving it up turns Y up, a picture pixel a count. The left button is X's fire (the joystick's left line, port 1 `$DC01` bit 2, port 2 `$DC00` bit 2), the right button Y's (right, bit 3).
- **Which port the SID reads:** CIA1 port A's PA6 high connects port 1's pots, PA7 high port 2's (the 4066 switches); a bit set as an input reads high. Both high: the two pots in parallel, the smaller count. Neither, or nothing fitted in the selected port: `$FF`. The KERNAL's keyboard scan leaves `$DC00` at `$7F` (port 1), so programs reading port 2's paddles set `$DC00` with interrupts off. The pots are read at once (the SID's 512-cycle conversion isn't modelled).
- **In the JSON:** `"linkTo": {"device": "SID", "as": "pots"}` (`"pots2"` for port 2), `"pointer": {"joystickPort": 0}` (1), and `"portWiring": [{"device": "CIA1", "port": "A", "from": "SID.potSelect"}]`. The host mouse goes to the device while it's fitted.

The slot is declared in `machines/c64.json` (`"expansions"`). Any JSON machine can offer devices this way: a device type, its options, an IRQ line and whether it can take the bus.

### 2.15 VICE's test programs
VICE's `testprogs` tree reports most results through its debug cartridge: a write to `$D7FF`, 0 for a pass. `DebugCart` (`src/libdevices/main/debug_cart.h`) catches that write, and the test `c64_vice_testprogs` runs every PAL "exitcode" program in `testbench/c64-testlist.in` the way VICE's testbench does. Each program is autostarted (injected, then `RUN`) and run until it writes an exit code or reaches its cycle limit. The injection leaves the KERNAL's device number (`$BA`) at 8, as VICE's autostart from drive 8 does: `general/fuxxortest/test-fuxxored` talks to the drive it was loaded from.

```
svn export https://svn.code.sf.net/p/vice-emu/code/testprogs ../refs/vice-testprogs   # or just the parts wanted
MMEMU_VICE_TESTPROGS=../refs/vice-testprogs bin/mmemu-test c64_vice_testprogs
MMEMU_VICE_TESTPROGS=../refs/vice-testprogs MMEMU_VICE_FILTER=Lorenz bin/mmemu-test c64_vice_testprogs
```

Without `MMEMU_VICE_TESTPROGS` the test does nothing; the programs aren't in the repository. The runner fits what a program's list entry asks for: an REU or GeoRAM of the size given (`reu512k`, `geo512k`), the new CIA (`cia-new`: both CIAs set to the 6526A). A disk image (`mountd64:`, `mountg64:`, `mountp64:`) goes on drive 8, and the program is loaded from it through the KERNAL (`LOAD"NAME",8,1`, then `RUN`), as VICE's disk autostart does. So is a program whose entry says to load it by name (`comment:load the test using "TEST" as filename`), from its own folder. `C64/autostart/defaults` checks what that load leaves behind (CIA1 timer B, the name under `$A000`). The `drive/`, `vdrive/` and `general/fuxxortest` programs get a true 1541 (`Drive1541`, README-1541) on CIA2 port A, and so does every disk with `MMEMU_VICE_TRUEDRIVE=1`. The runner mounts a scratch copy of a disk, since programs write to them (`drive/format` formats its disk). Programs for NTSC, the 8580 SID (`sid-new`), cartridges or other expansions are skipped, as are those VICE expects to fail or time out. `MMEMU_VICE_SHARD=k/n` runs every n-th program from the k-th, to split the list over n processes.

**Won't do** (`VICE_WONT_DO` in the runner: listed with the reason, counted apart from the failures, not run; `MMEMU_VICE_RUN` still runs them):

- `REU/floatingbus/floating3b` (#346): mmsim reads what the real C64 does (all 0), but needs about 1.74G cycles against the list's 1.5G. The program polls `LDA $DC0D / AND #2 / BEQ` while timer B counts timer A. On the old 6526, an ICR read in the cycle before timer B underflows drops its flag (the timer B bug; `CIA/ciavarious/cia8` has real-hardware references for it in cascade mode). mmsim meets it on 8 underflows, each costing another full cascade period (about 33M cycles). With no misses the test needs about 1.476G, so the limit leaves room for none. VICE fits only through its lazy timer updates: in cascade mode `ciat_single_step` → `ciat_set_alarm` simulates forward from timer B's last update, which here is the previous ICR read (`cia_update_tb` in `read_icr`). The underflow is therefore taken a few cycles early, and `rdi == rclk - 1` never matches in this loop. The Ultimate 64 times out on it as mmsim does; VICE and Denise pass.

What passes: all of Lorenz 2.15 (294), `VICII/spritesteal`, `REU/reutiming`, all 28 `REU/reutiming2` exitcode programs, the CIA shift register (`CIA/shiftregister`, 77 runs on both CIA models), TOD (`CIA/tod`, 29) and interrupt (`interrupts/cia-int`) programs, and every `CPU/` program in the list (97), the unstable SHA/SHX/SHY/SHS and ANE included, and the VIC-II's sprite collision, gap and X programs (`VICII/spritecollisions`, `spritegap`, `spritex`; README-VIC2 §2.3.1). The `reutiming2` references without `-m2` come from a C64C, so the runner sets the REU's `glue` to `c64c` for those, as Denise's runner does; the `-m2` ones come from a breadbin. `MMEMU_VICE_SCREEN=1` prints a failing program's screen, and `MMEMU_VICE_DUMP=<file>` saves its 64K. `MMEMU_VICE_RUN=<path>[,<cycles>]` runs one program by its path under the tree, list or not, and with `MMEMU_VICE_DUMP` keeps its memory whatever the result: e.g. `interrupts/irqdma/record1.prg`, whose measurements can be diffed against the reference data in `test1.prg`.

### 2.16 Cycle timing
On the C64 every CPU access happens on its own cycle: the 6502 core calls back before each access (`ICore::setAccessSync`), and the scheduler ticks the devices through that cycle first, waiting on BA for reads. So a CPU access in a cycle sees the devices as they are in that cycle. Interrupts are polled in an instruction's second-to-last cycle, before that cycle's access: an ICR read there (an operand fetched from the CIA) releases IRQ too late to stop the interrupt (VICE `interrupts/cia-int`). An REU transfer gets the same treatment (`IOHandler::setBusMasterSync`).

---

## 3. Dependencies
- [mmemu-plugin-6502](README-6502.md): Provides the MOS 6510 execution core (registered as `"6510"`).
- [mmemu-plugin-c64-pla](README-C64PLA.md): PLA banking controller.
- [mmemu-plugin-cia6526](README-6526.md): CIA1 (\$DC00) and CIA2 (\$DD00) — timers, TOD, I/O ports.
- [mmemu-plugin-vic2](README-VIC2.md): VIC-II video and raster IRQ.
- [mmemu-plugin-sid6581](README-SID.md): SID audio synthesis.

---

## 4. Implementation Details
- **Source location**: `src/plugins/machines/c64/`
- **Plugin**: `lib/mmemu-plugin-c64.so`
- **Registration name**: `"c64"`
- **Display name**: `"Commodore 64"`
- **License class**: `"proprietary"` (ROM images are not redistributable)
