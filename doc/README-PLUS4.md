# mmemu-plugin-plus4: Commodore Plus/4 and C16

The Commodore 264 family (#9): a 7501/8501 CPU (a 6502 with an I/O port at
$00/$01) clocked by the TED (MOS 7360/8360), which also does the video,
sound, timers and keyboard/joystick input. See [README-TED.md](README-TED.md)
for the chip itself. The memory map and ROM banking follow VICE
(`plus4mem.c`, `ted-mem.c`).

## Profiles

| Profile | Machine | RAM | Clock |
|---------|---------|-----|-------|
| `plus4` | Plus/4, PAL | 64 KB | 1,773,447 Hz (TED double clock) |
| `plus4-ntsc` | Plus/4, NTSC | 64 KB | 1,789,772 Hz |
| `c16` | C16, PAL | 16 KB (mirrored) | as `plus4` |
| `c16-ntsc` | C16, NTSC | 16 KB (mirrored) | as `plus4-ntsc` |
| `c116` | C116, PAL | 16 KB (mirrored) | as `plus4` |
| `c116-ntsc` | C116, NTSC | 16 KB (mirrored) | as `plus4-ntsc` |

The C16 has no 3-plus-1 ROM and no ACIA. The C116 is the same machine in a
smaller case with a rubber keyboard (VICE models it as the C16). The CPU runs single clock while the
TED fetches the display and stalls on bad lines and attribute lines, as on
the real machine.

**RAM size**: the `ram` expansion slot fits 16K, 32K or 64K on any of them
(`expansion ram ram 32K`; VICE's `RamSize`). The RAM repeats through the
64K map (32K: `$8000` is `$0000` again), and a change powers the machine on,
so BASIC counts it: 12277, 28661 or 60671 bytes free. (No TED machine had
4 KB; VICE offers none either.)

## Memory map

| Range | Contents |
|-------|----------|
| $0000-$0001 | 7501 I/O port (tape, IEC, reads `& $DF`) |
| $0002-$7FFF | RAM (C16: 16 KB mirrored through $0000-$FFFF) |
| $8000-$BFFF | RAM, or the low ROM bank: BASIC 3.5, 3-plus-1 low, C1 low (cartridge port), C2 low |
| $C000-$FFFF | RAM, or the high ROM bank: KERNAL, 3-plus-1 high, C1 high, C2 high |
| $FC00-$FCFF | always the KERNAL while ROM is on |
| $FD00-$FD0F | 6551 ACIA (Plus/4) |
| $FD10-$FD1F | 6529 user port latch |
| $FD30-$FD3F | 6529 keyboard row latch |
| $FDD0-$FDDF | ROM bank select: address bits 0-1 pick the low bank, bits 2-3 the high bank (0 BASIC/KERNAL, 1 3-plus-1, 2 C1, 3 C2) |
| $FF00-$FF3F | TED registers ($FF00-$FF1F); a write to $FF3E selects ROM, $FF3F RAM. $FF20-$FF3D, and $FF3E/$FF3F read while ROM is selected, are the RAM or ROM underneath |

The TED fetches screen, colour and character data through the same banking
(its "fetch from ROM" bit picks ROM or RAM for character data).

## ROMs

From `roms/plus4/` (ftp.funet.fi, as in VICE):

- `basic.318006-01.bin` - BASIC 3.5
- `kernal.318004-05.bin` (PAL) / `kernal.318005-05.bin` (NTSC)
- `3-plus-1.317053-01.bin`, `3-plus-1.317054-01.bin` - the built-in
  software (Plus/4 only; F1 at the READY prompt starts it)

## Keyboard

The 8x8 matrix is read by writing a row mask to the $FD30 latch and a column
mask to $FF08; the TED latches the result. The host map follows VICE's
the matrix follows VICE's Plus/4 keymaps. Key names (as used by `type`,
`key` and the GUI) include `run_stop`, `home` (CLR/HOME), `delete`
(INST/DEL; `insert` is shifted), `control`, `cbm`, `escape` (the Plus/4 ESC
key), `help`, `pound` and `f1`-`f3`. Aliases: `alt`/`commodore` -> `cbm`,
`ctrl` -> `control`, `backspace` -> `delete`, `f8` -> `help`, `clr` -> `home`,
`kpeq` -> `equal`. Shifted keys: `f4`-`f6` are shifted `f1`-`f3`, `f7` is
shifted `help` (the key cap reads F7/HELP).

Both joystick ports are read through $FF08 (port 1 with bit 2 low, port 2
with bit 1 low).

## Loading and saving

Unit 8 is a serial-bus (IEC) drive at the line level (`IecDrive`,
`src/plugins/devices/iec_drive/`): the KERNAL's own serial routines talk to
it through the 7501 port ($01 bit 0 DATA, 1 CLK, 2 ATN out, a 1 pulling the
line low; bits 7 DATA and 6 CLK in, 1 = released). It serves the current
directory by default; `disk mount 8 <folder>` serves another folder and
`disk mount 8 <image>` a D64/D71/D80/D81/D82 image, through the same DOS as
the PET's IEEE-488 drive (images are written back: SAVE, scratch, rename;
see README-PET.md). LOAD, SAVE, VERIFY, `DIRECTORY`, `LOAD"$",8`,
OPEN/PRINT#/INPUT# and the error channel (`OPEN 15,8,15`) all work; a missing
file gives FILE NOT FOUND as on a 1541.

Transfers run at the speed of the serial protocol (about 1.4 ms per byte as
the drive sends), so a 10 KB program takes some 14 s of emulated time;
`--speed max` runs that in about a second.

`drives Drive8 mode true` puts a true 1541 on the same lines: its own 6502,
VIAs and DOS ROM (`roms/c64/dos1541.bin`) run with the D64 mounted, so
fast-loaders and drive code (`M-W`/`M-E`) work as on the hardware. The
7501 port reaches it as a C64's CIA2 port A would, and its clock follows the
TED's. `drives Drive8 mode dos` goes back to mmsim's drive with the image.

Units 9 and up go to the `kernal-fileio` intercept
(`intercept set kernal-fileio path DIR`). BASIC 3.5 keeps its strings in the
RAM under the ROM, so the machine supplies `MachineDescriptor::readRam` and
the KERNAL HLE reads file names and SAVE data through it.

## Tape

A 1531 datasette (device `Tape`) sits on the cassette port: motor on $01
bit 3 (low = running), write on bit 1 (shared with the serial CLK output),
read on bit 4, and the sense switch on the 6529 at $FD10 bit 2 (low = a
button down).

```
tape mount game.tap      # insert and press PLAY, then LOAD
tape record              # press RECORD & PLAY, then SAVE"NAME"
tape stoprecord
tape save out.tap        # write what was recorded
```

The read line is a level that flips on each half-wave, as in VICE's C16 tape
behaviour. A `C16-TAPE-RAW` version 2 TAP holds one half-wave per value
(value x 16 TED cycles); version 0/1 TAPs (C16 or C64 headers) hold full
waves, played as two equal halves. Recordings are saved as C16 version 2
TAPs (VICE writes version 1 for the Plus/4), starting on a falling edge of
the write line, the start of a wave.

## RS-232 (Plus/4)

A MOS 6551 ACIA (`Acia6551`, `src/plugins/devices/acia6551/`, after VICE's
`aciacore.c`) at $FD00 on the IRQ: data, status (a write is a programmed
reset), command and control registers; 50-19200 bps with characters taking
their real time on the wire; receive-full, overrun and transmit IRQs. The
C16 has no ACIA.

The far end is set with the CLI `serial` command:

```
serial loopback          # what is sent comes back
serial tcp:25232         # a TCP server on 127.0.0.1:25232; one client is the modem
serial none              # nothing attached (DCD and DSR not asserted)
```

The KERNAL sends from its IRQ handler, so open the channel with transmit
IRQs on, e.g. 1200 bps 8N1:

```
OPEN 2,2,0,CHR$(8)+CHR$(5)      : REM control $08, command $05
PRINT#2,"HELLO";
GET#2,A$
```

With a far end attached, ST reads 64 after RS-232 I/O: the KERNAL inverts
the ACIA's DSR bit into ST bit 6 (`EOR #$40` at $EB30).

## Graphics viewer

View > Graphics (TED) in the GUI, `gfx` in the CLI and `render_graphics` over
MCP show TED characters and bitmaps (`ted-char`, `ted-char-mc`), or follow the
character set or bitmap the TED is showing (`gfx chip-charset`). See
[README-graphics-viewer.md](README-graphics-viewer.md).

## Cartridges

`cart <file>` (CLI), File > Attach Cartridge (GUI) or MCP `attach_cartridge`
plugs a cartridge into the expansion port and resets; `eject` takes it out.
The Cartridge pane shows what is attached. As in VICE (`plus4cart.c`,
`plus4-generic.c`):

| Image | Where it goes |
|-------|---------------|
| raw `.bin`, 8 or 16 KB | C1 low ($8000, bank 2); an 8 KB image is padded with $FF |
| raw `.bin`, 32 KB | C1 low and C1 high ($8000 and $C000) |
| `.crt` with the `PLUS4 CARTRIDGE ` header, hardware type 0 (generic) | each CHIP packet: bank 0 = C1, 1 = C2; load address $8000 = low, $C000 = high; 4, 8 or 16 KB |
| raw `.bin`, 128 KB-2 MB, or `.crt` type 1 | **Magic Cart** (`magiccart.c`): a write to `$FDFE` picks the 16 KB bank C1 low shows (wrapping at the image's size); 8-128 CHIPs at $8000 |
| raw `.bin`, 4 MB, or `.crt` type 2 | **Multi Cart** (`multicart.c`): `$FDA0` picks the bank for C1 low and C1 high together, from the image's two halves (a raw image: the low half first); 128 or 256 CHIPs at $8000/$C000 |
| `.crt` type 3 | **1MB Cartridge** (`jacint1mb.c`): `$FE00` picks one of 64 banks for C1 low |

A ROM that is not there reads $FF. The KERNAL polls banks 3 to 0 at reset
($FC20-$FC55): a bank with `CBM` at $8007 is noted, and one with $8006 = 1
is called at $8000 with that bank in both halves, which is how a game
cartridge starts itself. The bank registers are write-only and go back to
bank 0 at reset. VICE takes a raw banked image's type from its command line;
mmsim goes by size, so a raw 1 MB Cartridge or 2 MB Multi Cart needs its
`.crt`. Speedy (type 4, a freezer) is refused.

**Internal C2 ROMs**: the `c2` expansion slot fits a ROM in the board's C2
sockets (bank 3; VICE's `c2lo`/`c2hi`): `expansion c2 rom speech.bin` (16 KB
is C2 low, 32 KB low and high). A cartridge's own C2 ROM takes precedence.

`.crt` is shared with the C64: the C64 loader takes files with the
`C64 CARTRIDGE` header and the Plus/4 one those with `PLUS4 CARTRIDGE `.

## Not yet emulated

- Tape fast-forward/rewind timing, wobble and the motor's run-down delay (#549)
- The Speedy freezer cartridge
