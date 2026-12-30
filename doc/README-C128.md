# mmemu-plugin-c128: Commodore 128

The Commodore 128 in C128 mode, with the 40-column VIC-IIe and 80-column VDC screens, in C64 mode, and with its Z80, booting CP/M 3.0 (#22).
Memory map, MMU and keyboard after VICE (`src/c128/c128mem.c`,
`c128meminit.c`, `c128mmu.c`, `data/C128/gtk3_sym.vkm`).

## Profiles

| Profile | Machine |
|---------|---------|
| `c128` | Commodore 128, PAL (VIC-IIe 8566, 985248 Hz) |
| `c128-ntsc` | Commodore 128, NTSC (8564, 1022727 Hz) |

Both boot to BASIC 7.0 READY ("122365 BYTES FREE").

## Hardware

- **CPUs**: Zilog Z80 (boot BIOS, CP/M; see below) and MOS 8502, a 6510 with a seventh port pin: bit 6 reads the CAPS
  LOCK (ASCII/DIN) key. 1 MHz, or 2 MHz while VIC-IIe `$D030` bit 0 is set
  (BASIC `FAST`); time is counted at the 1 MHz clock. At 1 MHz the VIC-IIe's
  badlines (40-43 cycles) and sprite fetches (up to 19 cycles a line) stop the
  8502's read cycles, with BA as on the C64 (`doc/README-C64.md` §2.9); in FAST mode
  the VIC-IIe steals no cycles and the 40-column screen is still drawn (as in
  VICE; a real C128 shows garbage there, which is why BASIC's `FAST` blanks
  it).
- **MMU** (8722) with 128 KB RAM in two banks: see below.
- **Video**: 8564/8566 VIC-IIe, the C64's VIC-II plus `$D02F` (the extra
  keyboard lines K0-K2) and `$D030` (2 MHz, test). It fetches from the RAM
  bank RCR bit 6 picks, in the 16 KB bank CIA2 picks, and sees the C128
  character set at $x1000-$x1FFF of every 16 KB unless 8502 port bit 2 is
  set.
- **VDC** (8563) at `$D600`: registers, RAM (16 KB), auto-increment, block
  fill and copy, the status register (vertical blank from the frame timing),
  and the 80-column display: see below.
- **Sound**: 6581 SID at `$D400`.
- **CIAs**: CIA1 `$DC00` (keyboard, joysticks, IRQ, tape read on FLAG),
  CIA2 `$DD00` (VIC bank, serial bus, NMI with RESTORE).
- **Colour RAM**: 2 KB; 8502 port bit 0 picks the CPU's 1 KB half, bit 1 the
  VIC's.
- **Serial bus**: a line-level drive on unit 8 (CIA2 port A), serving the
  current folder or `disk mount 8 <folder or image>` (images are written
  back); LOAD, SAVE and DIRECTORY run through the real KERNAL. It is a 1571
  on **fast serial**: see below.
- **Datasette** on the 8502 port (motor, write, sense) and CIA1 FLAG.

## The Z80 and CP/M

The C128 powers on as the real one does: the **Z80** runs first, from its
boot BIOS (the KERNAL ROM's `$D000-$DFFF`), checks for a C64 cartridge and
the C= key, points the 8502's RAM vectors at a start-up routine and hands
over through MCR bit 0; the 8502 then takes its reset vector (as in VICE).
MCR bit 0 switches between the CPUs at any time (CP/M does it for every disk
access). The Z80 runs at an effective 2 MHz (its 4 MHz clock waits for the
VIC-II) and shares /IRQ with the 8502. The CLI's `cpu` lists both CPUs and
`cpu z80` / `cpu main` picks the one `regs`, `disasm` and `m` show.

The Z80's view (VICE `z80mem.c`, C128 mode): as the 8502's map, except that
in bank 0 `$0000-$0FFF` reads the BIOS (writes go to RAM at `$D000-$DFFF`),
with I/O in `$1000-$13FF` is colour RAM, and `$D000-$DFFF` is always RAM
(no I/O, no character ROM). I/O is reached with IN/OUT: ports `$D000-$DFFF`
are the chips (the MMU only while CR has I/O in), ports `$0000-$0FFF` RAM at
`$D000-$DFFF` of bank 0, any other port the memory at that address.

**CP/M 3.0**: mount a C128 CP/M boot disk and reset; the KERNAL finds the
boot sector ("BOOTING ..."), loads CP/M and starts it on the Z80, in 40 or 80
columns by the 40/80 key:

```
disk mount 8 cpm-boot.d64
reset
```

Commodore's 28 May 87 boot disk boots to `A>` and runs DIR (checked with
`28may87-1.d64` from the funet archive, `pub/cpm/sys/c128/system`). No disk
is included: Commodore and Digital Research hold the copyrights and the
images carry no distribution terms. Disk access goes through the 8502 and
the KERNAL's serial routines (no 1571 fast serial yet), so loading CP/M takes
about 15 s of machine time on fast serial (a minute on a 1541's slow
serial). CP/M's sector writes go straight to the image file (`REN`, `ERA`, `PIP` and saving
work; use a copy of a disk you want to keep unchanged).

## 1571 fast serial

The drive answers the C128 as a 1571 does, on fast serial (CIA1's shift
register, with SRQ as its clock; MCR bit 3 sets the direction). The C128
KERNAL shifts a byte out just before asserting ATN; the drive answers with
a byte when it is ready for the first command byte, and the KERNAL marks it
fast (`$0A1C` bit 6, `$E3AE`). From then on, outside ATN, data bytes go
through the shift registers in the usual handshake (the talker pulls CLK and
shifts the byte; the listener pulls DATA to acknowledge), and:

- **LOAD** uses the burst **fastload** (`U0` `$1F` + name, `$F3A1`): the drive
  reads the file and sends each 254-byte block after a status byte (`$00`),
  the last after `$1F` and a count, a byte for each CLK toggle of the C128;
  `$02` for a missing file.
- **Burst commands** (`U0` + bytes; the 1571 User's Guide, Appendix G):
  - **inquire disk** (status `$10`: GCR, 256-byte sectors) and **query disk
    format** (a GCR disk answers its status byte only) log the disk in; until
    then **read** and **write** answer `$1B`, disk change (CP/M then logs
    the disk in again: swapping disks works);
  - **read** (a status and 256 bytes a sector, a byte for each CLK toggle of
    the computer; T=1 sends the statuses only) and **write** (a byte for each
    CLK toggle of the drive, the status when the computer pulls CLK);
  - **format GCR** (no directory) fills every sector of the image as the
    drive formats it (`$4B`, then 255 `$01`); MFM format is a format error
    (`$16`) on a GCR image; write-protected images give `$18`;
  - **inquire status** reads or sets the last status (C=1 before a log-in:
    `$1B`, disk change); **sector interleave** reads or sets the soft
    interleave of multi-sector reads and writes;
  - the **CHGUTL** utilities (`U0>S`, `R`, `T`, `M`, `H`: OK; `U0>` + a device
    number 4-30 changes the unit).

  Several sectors go 5 on round the track by default, the order the C128's
  CP/M lays a track out in (its Z80 ROM's tables). A host folder answers
  `$0F` (no disk).

CP/M uses inquire, read and write, and boots about four times faster than
over slow serial. Its FORMAT program formats C128 disks with the burst
format (checked: "C128 Double Sided" on a blank D71, then DIR on it). C64 mode never announces itself, so it stays slow (as on a
real C128). The Plus/4 and C16 drives are not 1571s.

## MFM disks (CP/M formats)

The 1571 also reads and writes MFM disks, the formats of other CP/M
machines, through the burst commands; the C128's CP/M recognises Epson
QX10, IBM-8 SS/DS, KayPro II/IV, Osborne DD, Slicer and Epson Euro disks
(its `MFM$table`). They come as **ImageDisk** files (`.imd`, Dave
Dunfield's format: each track's cylinder, head, sector size, sector numbers
and data; a track whose size code is `$FF` gives each sector its own size),
mounted like any disk image (`disk mount 8 disk.imd`), or as **raw sector
images** (`.img`, `.dsk`: the sectors one after another, track by track and
side by side), whose geometry comes from their size: 160 KB / 180 KB IBM
(8 or 9 sectors numbered from 1, one side), 200 KB Kaypro II (10 sectors,
0-9), 320 KB / 360 KB IBM double sided, 400 KB Kaypro 4 (side 1 numbered
10-19); 40 cylinders of 512-byte sectors, interleave 1. A raw image is
written back raw.

- **inquire disk**: status `$80` + the sector size in bits 5-4 (`$A0` for
  512-byte sectors);
- **query disk format** (`U0` `$8A` + a track, as CP/M asks for track 4):
  the status of track 0 and of that track, then the number of sectors, the
  track number in the sector headers, the lowest and highest sector numbers
  and the interleave (physical steps from one sector number to the next);
- **read** / **write** (`U0` `$00` / `$02`, `+$10` for side 1): the
  cylinder from 0, the sector by the number in its header, the count;
  sector-size bytes after each status (sector not found `$x2`, nothing on
  that side `$x3`, a data error recorded in the image `$x5`). Writes go back
  to the `.imd` file;
- **format MFM** (byte 1 bit 7 set): the sector size, last track, sectors,
  first sector number, interleave, logical first track, track offset, fill
  byte, both sides (D) or one (S), an optional sector table; the tracks are
  rebuilt and the file written. An empty `.imd` (just its header) is a blank
  disk to format.

Commodore DOS commands on an MFM disk (LOAD, `$`, OPEN) answer `74,DRIVE
NOT READY`. Checked with CP/M: a Kaypro II disk (when CP/M offers KayPro
IV / II, the arrow keys pick and RETURN takes) lists with DIR, TYPE shows a
file, REN writes its directory; FORMAT "KAYPRO II" formats a blank `.imd`
(40 tracks of 10 x 512-byte sectors, 0-9).

## Function ROMs and cartridges

The C128 has two 32 KB function ROM slots (VICE `functionrom.c`,
`c128cart.c`): the **internal** one (a socket on the board) and the
**external** one (a cartridge). CR shows them where it picks 1 (internal) or
2 (external): the low 16 KB at `$8000-$BFFF` (bits 2-3), the high 16 KB at
`$C000-$FFFF` (bits 4-5, `$D000-$DFFF` too while I/O is off). A slot with
nothing fitted reads `$FF`.

`cart <file>` (CLI), File > Attach Cartridge (GUI) or MCP `attach_cartridge`
plugs a cartridge in and resets; `eject` takes it out; the Cartridge pane
shows it. The types are VICE's (`c128/cart/`); a `.crt` (`C128 CARTRIDGE  `
header) names its type at `$16`, a raw `.bin` (a 2-byte load address is
skipped) is taken by its size:

| Type (`.crt` type) | Image | Hardware |
|------|-------|----------|
| Generic (0) | raw 1-32 KB, or a `.crt` with up to two CHIPs at `$8000`/`$C000` of up to 16 KB | 32 KB at `$8000-$FFFF`, mirrored |
| Warp Speed 128 (1) | `.crt`, one 16 KB CHIP at `$8000` | mirrored at `$8000` and `$C000`; `$DE00`/`$DF00` read the ROM's `$9E00`/`$9F00` |
| Partner 128 (2) | `.crt`, one 16 KB CHIP at `$8000` | mirrored; 8 KB RAM as 64 banks of 128 bytes at `$DE00-$DE7F`, `$DE80-$DEFF` the ROM's `$9E80-$9EFF` and the bank register (bit 6 ends a freeze); writes to `$D600-$D60F` also go to the RAM. The **FREEZE** screen button (`key freeze`) raises NMI with the KERNAL's NMI vector forced to `$DEDE` |
| Comal 80 (3) | raw 96 KB, or six 16 KB CHIPs at `$C000` | 16 KB at `$C000`; `$DE00` bits 6-5 pick the chip, bit 4 its half; `$DF00` reads the ROM |
| Magic Desk 128 (4) | raw 64 KB-1 MB (a power of two), or up to 64 16 KB CHIPs at `$8000` | 16 KB at `$8000`; `$DE00` bits 0-5 pick the bank |
| GMod2-C128 (5) | `.crt`, 16 KB CHIPs by bank (0-31) | 512 KB of AM29F040 flash, the bank at `$8000` and `$C000`; `$DE00` bits 0-4 the bank, bits 4-6 the M93C86 EEPROM's data in, clock and select, bit 7 (read) its data out. Flash programming and erase work. `cartsave [file]` (CLI), Control > Save Cartridge... (GUI) or MCP `save_cartridge` writes the flash back as a type 5 `.crt` (erased banks left out) and the EEPROM beside it as `NAME.eeprom`, which is read back when the cartridge is plugged in (blank without it) |

VICE takes a raw image's type from its command line; here 96 KB means
Comal 80 and 64 KB or more Magic Desk 128 (GMod2 needs its `.crt`).

At reset the KERNAL polls the four halves (`$E26B`): one with `CBM` at
`$xx07` is noted, and one with `$01` at `$xx06` is called at `$xx00` (a
cartridge that starts itself). `.bin` and `.crt` are shared with the Plus/4
and the C64: each machine's handler is tried in turn, and the one that fits
the machine takes it.

The internal ROM goes in the board's ROM socket `function`: `rom function
<file>` (CLI; `rom` lists the sockets, `rom function remove` empties it),
Control > ROM Sockets... (GUI), or MCP `rom_socket`. It takes the same
images as a cartridge, and the machine resets. It stays fitted through
resets and cartridge changes.

## Screens: 40 and 80 columns

The frontends (GUI screen, CLI `screenshot`, MCP) show one screen, picked by
the **40/80 key** as VICE's single-window builds do: up shows the VIC-II's 40
columns, down the VDC's 80. The key locks, and the screen editor reads it at
reset to choose where BASIC prints: press it (`key 40_80 1`, or the GUI's
40/80 button) and reset for an 80-column start. Both screens are 768 x 544:
the VIC-II's frame doubled, the VDC's 768-dot lines drawn twice.

The VDC display follows VICE (`vdc.c`, `vdc-draw.c`), drawn a raster line at
a time as the chip runs:

- The video signal counts character rows of R9 + 1 lines, R4 + 1 rows a
  frame and R5 lines of vertical fine adjust; the display is enabled for R6
  rows; vertical sync starts at row R7 (about 25 lines on PAL, 21 on NTSC)
  and the picture starts when it ends. The status register's bit 5 is set
  outside the displayed rows. A line lasts (R0 + 1) x 8 dots at 16 MHz.
- Each character row's screen and attribute bytes are fetched as the row
  starts; the screen and attribute addresses (R12/R13, R20/R21) are taken
  after the last displayed row. Every line is drawn with the registers as
  they are then, so changes in mid-frame show (raster splits, VDC FLI).
- Interlace (R8 = 3, sync and video): the two fields go on alternate lines,
  each showing every other line of the characters.
- The left border follows the horizontal sync position R2; R34/R35 blank
  lines as VICE has them.

- Text: R1 columns of (R22 >> 4) + 1 dots, doubled in 40-column mode (R25
  bit 4), R6 rows of (R9 & 31) + 1 lines, character data on lines 0-R23;
  the screen at R12/R13, the character set at R28 bits 5-7 (16 or 32 bytes a
  character), R27 extra bytes a row.
- Attributes (R25 bit 6) at R20/R21: colour (bits 0-3), alternate character
  set (7), reverse (6), underline on line R29 (5), blink (4, rate R24 bit
  5). Without attributes R26 gives both colours (foreground high nibble).
- Bitmap mode (R25 bit 7): a byte per 8 dots a line; with attributes the
  low nibble is the foreground and the high nibble the background.
- The cursor at R14/R15, lines R10-R11, solid / off / blinking (R10 bits
  5-6); reverse screen (R24 bit 6); semigraphics (R25 bit 5); the R22
  displayed width; smooth scroll (R24 and R25 low bits).
- The 16 RGBI colours; the frame lasts (R4 + 1) x ((R9 & 31) + 1) + R5 lines
  of (R0 + 1) x 8 dots at 16 MHz.

Not drawn: interlace, register changes in mid-frame, the sync and
display-enable window (R2, R3, R7, R34, R35).

## C64 mode

`GO64` (and Y), or C= held while the machine resets, sets MCR bit 6 and the
C128 becomes a C64 until the next reset (which returns to C128 mode; keys
held through a reset stay down). As in VICE (`c128mem.c`, `c128mmu.c`):

- The memory map is the C64's, from the 8502 port's LORAM/HIRAM/CHAREN and
  a C64 cartridge's EXROM/GAME (the C64 PLA's 32 configurations, VICE
  `c64meminit.c`): BASIC 64 at $A000, KERNAL 64 at $E000, I/O or the C64
  character set at $D000, a cartridge's ROML/ROMH (8 KB, 16 KB, Ultimax),
  RAM elsewhere.
- RAM is the bank CR held at the switch; RCR's shared areas come from bank 0.
- The MMU's page pointers still move pages 0 and 1 (VICE
  `c128_mem_mmu_wrap_read`/`_store` in C64 mode): they are in bank 0 when the
  bottom of RAM is shared, otherwise in the C64's bank, swapped when P1
  points at page 0. The pages P0/P1 point at show pages 0/1 of their banks
  (for reads only when that is the C64's bank).
- There is no MMU: `$D500-$D5FF` read open bus and `$FF00` is plain ROM/RAM.
  The VDC stays at `$D600`, and the VIC-IIe keeps `$D02F`/`$D030` (2 MHz
  works in C64 mode).
- Colour RAM is the first 1 KB for both CPU and VIC-II; the VIC-II sees the
  C64 character set at $1000 and $9000 (banks 0 and 2), as on the C64.

### The light pen

CIA1 PB4 driven low (control port 1's light pen line) reaches the VIC-IIe
and the VDC. The VDC latches R16 (the character row the beam is on, from the
first displayed row) and R17 ((x - left border) / character width + 22, as
VICE's `vdc_lightpen_timing`), and sets status bit 6 until R16 or R17 is read.

### C64 cartridges

A C64 `.crt` (`cart file.crt`, any type the C64 takes) plugs into the
expansion port. Its EXROM/GAME lines show in MCR `$D505` bits 5/4 (low =
pulled), so the C128 KERNAL starts C64 mode at reset, as the real machine
does. C64 mode then maps it, and its I/O1/I/O2 answer at `$DE00`/`$DF00` (in
C128 mode too) beside an REU. The VIC-IIe doesn't fetch an Ultimax
cartridge's ROMH (its graphics in Ultimax mode come from RAM).

## Memory map (C128 mode)

The configuration register CR is at `$FF00` (always) and `$D500` (with I/O):

| CR bits | Area | Values |
|---------|------|--------|
| 0 | $D000-$DFFF | 0 I/O, 1 the high area's ROM or RAM |
| 1 | $4000-$7FFF | 0 BASIC low, 1 RAM |
| 2-3 | $8000-$BFFF | 0 BASIC high, 1 internal function ROM, 2 external, 3 RAM |
| 4-5 | $C000-$FFFF | 0 KERNAL (screen editor at $C000, character ROM at $D000 while I/O is off), 1/2 function ROMs, 3 RAM |
| 6-7 | all RAM | the bank (0 or 1) |

$0000-$3FFF is always RAM. `$FF00-$FF04` are always the MMU: a write to
`$FF01-$FF04` copies the preconfiguration register A-D (`$D501-$D504`) into
CR. Function ROMs are not fitted (they read `$FF`). Writes under a ROM go to
the RAM there.

Other MMU registers (`$D505-$D50B`):

- **MCR** `$D505`: bit 0 the CPU (1 = 8502), bit 6 C64 mode, bit 7 reads the
  40/80 key (1 = up, 40 columns), bits 4/5 the cartridge's GAME/EXROM.
- **RCR** `$D506`: shared RAM, 1, 4, 8 or 16 KB at the bottom (bit 2) and/or
  top (bit 3) of every bank, taken from bank 0; bit 6 the VIC-II's RAM bank.
- **P0L/P0H, P1L/P1H** `$D507-$D50A`: where page 0 and page 1 are; the page
  they move to answers at $0000/$0100 (they swap). The high byte is latched
  until the low byte is written.
- **Version** `$D50B`: reads `$20`.

`$D50C-$D5FF` read `$FF`.

## Keyboard

The C64 matrix on CIA1, plus three lines K0-K2 driven by `$D02F` and read on
CIA1 port B:

| Line | Bits 0-7 |
|------|----------|
| K0 | HELP, 8, 5, TAB, 2, 4, 7, 1 (keypad) |
| K1 | ESC, +, -, LINE FEED, ENTER, 6, 9, 3 |
| K2 | ALT, 0, ., up, down, left, right, NO SCROLL |

Key names: the C64's (`run_stop`, `cbm`, `ctrl`, `crsr_right`...), and
`help`, `esc`, `tab`, `alt`, `line_feed`, `no_scroll`, `kp0`-`kp9`,
`kp_plus`, `kp_minus`, `kp_period`, `kp_enter`, `up`, `down`, `left`,
`right` (the separate cursor keys). As in VICE: F9 = ESC, F10 = TAB,
F11 = ALT, End = HELP, Page Down = LINE FEED, F12 = CAPS LOCK. CAPS LOCK
(`caps_lock`) and 40/80 (`40_80`) lock: each press toggles them. RESTORE is
`restore` (Page Up in the GUI). The GUI's screen buttons: 40/80, RUN/STOP + RESTORE, RESTORE.

## ROMs

From `roms/c128/` (ftp.funet.fi, the US set VICE uses):

- `basic-4000.318018-04.bin`, `basic-8000.318019-04.bin` - BASIC 7.0
- `kernal.318020-05.bin` - screen editor ($C000), Z80 boot BIOS ($D000),
  KERNAL ($E000)
- `characters.390059-01.bin` - the C64 character set, then the C128 one
- `c64.251913-01.bin` - BASIC and KERNAL for C64 mode: the first half of
  `complete.318023-02.bin`, identical to the C64's 901226-01 / 901227-03

## REU and GeoRAM

The expansion port takes a Commodore REU at run time, as the C64's does (see `doc/README-C64.md` §2.10): `expansion port reu 512K` in the CLI, MCP `expansion`, or the GUI's Control > Expansions....

- It answers at I/O2 (`$DF00`) in both C128 and C64 mode.
- Its `$FF00` trigger sits beside the MMU's configuration register: any write there updates CR and starts an armed transfer.
- Its IRQ goes to both the 8502 and the Z80.
- The DMA goes through the 8502's view of memory, so the MMU picks the bank.
- The VIC-II's badlines and sprite fetches delay the DMA as they delay the 8502. A DMA doesn't start while the Z80 is running.
- BASIC 7.0's `STASH`, `FETCH` and `SWAP` work through the KERNAL's DMA call at `$FF50`.

A GeoRAM fits the same slot (`expansion port georam 1M`; see `doc/README-C64.md` §2.11), paged through `$DE00` in either mode.

An RS-232 cartridge (SwiftLink, Turbo232) fits the `rs232` slot, beside the RAM expansion: `expansion rs232 swiftlink [DE00|DF00|D700]`. Its IRQ output goes to the 8502's /NMI. `serial modem` puts a Hayes modem behind it that dials TCP (`ATDT host:port`); see `doc/README-C64.md` §2.12.

## Not yet emulated

- VDC changes within a line (a raster line uses the registers as they are
  when it is drawn, as in VICE) (#542)
- The VIC-IIe's Ultimax fetches from a C64 cartridge's ROMH
- Raw MFM images of other geometries (Osborne's 5 x 1024, 80 tracks): they
  need an ImageDisk file
