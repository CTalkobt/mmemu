# MEGA65 Machine

The MEGA65 is a modern, high-end 8-bit computer that is highly compatible with the Commodore 64 and Commodore 65. It features the powerful 45GS02 CPU, enhanced video (VIC-IV), and a wide range of advanced peripherals.

---

## 1. Specifications

- **CPU**: 45GS02 (running at 40 MHz in Fast mode).
- **Video**: VIC-IV (compatible with VIC-II and VIC-III, supports Full Colour Mode and 80-column text).
- **Audio**: four SIDs (6581/8580), the OPL2 FM chip and four channels of audio DMA.
- **RAM**: 384 KB Chip RAM, expandable to 128 MB Attic RAM.
- **I/O**:
  - Dual CIA 6526 for legacy C64 compatibility.
  - F018B DMA Controller.
  - Math Acceleration Registers (Hardware Multiply/Divide).
- **Bus**: 28-bit physical address space (256 MB).

---

## 2. Memory Map (MEGA65 Mode)

| Range | Description |
|-------|-------------|
| `$0000 0000 – $000F FFFF` | 1 MB Chip RAM |
| `$0002 0000 – $000D FFFF` | ROM area (MEGA65.ROM) |
| `$0000 D000 – $0000 DFFF` | I/O Area (VIC-IV, SIDs, CIAs, DMA) |
| `$0FF8 0000 – $0FF8 7FFF` | 32 KB Colour RAM |

---

## 3. CPU Core (45GS02)

The MEGA65 uses the 45GS02 CPU, which features:
- **MAP**: Dynamic 28-bit memory mapping.
- **32-bit Ops**: Quad registers and arithmetic.
- **Base Page**: Relocatable zero-page.

See [README-45GS02.md](README-45GS02.md) for details.

---

## 4. Peripherals

### 4.1 VIC-IV Video
The VIC-IV supports traditional C64 modes plus advanced features:
- **H640**: 80-column text mode.
- **Locked (C64 mode)** (#491): viciv.vhdl draws with the same pipeline in every I/O mode (the knock only chooses the registers a program sees), so locked mode goes through the VIC-IV renderer too, from the pointers and geometry the hot registers derive from `$D011`/`$D016`/`$D018` and `$DD00`. Colours come from the VIC-IV palette (0-15 from bank 3 without PALROM; the ROM's GO64 writes the C64 colours there), glyphs from CHARPTR's full address (character ROM only at `$1000`/`$9000` in the first 64 KB), and an illegal mode paints palette entry 0. CHARPTR resets to `$0000`: the KERNAL's `$D018` write points it at `$1000`.
- **CHARY16** (`$D07A` bit 4, viciv.vhdl `charaddress`, cc45 #902): in V200 a character line is two physical lines. The first reads the character ROM's first 2 KB (address bits 10-0), the repeat its second 2 KB; in 16-bit text the repeat shows the glyph after a full-colour one (FCLRLO, or FCLRHI above glyph 255, unless colour byte 0 bit 4), so two glyphs interlace.
- **Text and bitmap modes** (`viciv.vhdl`, #467): each raster line the character generator paints the row's cells into a 1024-pixel raster buffer, and the display reads it from TEXTXPOS at CHRXSCL (`$D05A`, 120 = one buffer pixel a physical pixel in H640, two without). The VIC-II text, multicolour, ECM and bitmap modes, and the VIC-III attributes (`$D031` bit 5: blink, reverse, bold, underline; bold + reverse, or bold alone with `$D053` bit 4, selects the alternate palette), all work through it unlocked too.
- **FCM / NCM**: full-colour glyphs (`$D054` bit 1 for glyphs up to `$FF`, bit 2 above) come from glyph × 64, not the character set pointer: 8 bytes a line, `$00` the background, `$FF` the cell's colour. A nibble-colour cell (colour byte 0 bit 3, with CHR16) is 16 pixels of 4 bits, the low nibble on the left; nibble `$F` is the cell's colour, others its high nibble + the nibble.
- **CHR16** (`$D054` bit 0): two screen bytes and two colour RAM bytes a cell. Screen: glyph bits 7-0, then bits 12-8 (bits 4-0) and a right-hand trim (bits 7-5; colour byte 0 bit 2 adds 8 for NCM). Colour byte 0: bit 7 vertical flip, 6 horizontal flip, 5 alpha (blended with `$D054` bit 7), 4 GOTOX, 3 NCM; colour byte 1: the colour and attributes. Screen and colour RAM rows are LINESTEP (`$D058`) bytes apart. A `$FFFF` cell in a text row ends the row unpainted, and the next row starts right after it (viciv.vhdl `short_line`).
- **GOTOX / raster rewrite buffer**: a GOTOX cell paints nothing; the next cell goes to buffer pixel (glyph bits 9-0), so later cells draw over earlier ones. For the rest of the line its colour byte 0 bit 7 leaves 0 pixels unpainted (transparent), bit 6 puts the cells behind sprites, bit 3 makes colour byte 1 a row mask (one bit per character line), and screen byte 1 bits 7-5 move full-colour glyphs up by that many lines (down with bit 4). The display shows the buffer only up to the last pixel painted (a GOTOX paints nothing): after the last layer, a GOTOX to the right edge followed by more cells keeps the row visible to the edge. `$D07C` bit 3 stops the buffer wrapping at 1022. The buffer has two halves, painted on alternate lines: a pixel no cell paints keeps what its half held two lines before. A line has until the next line's fetch starts to paint (2592 clocks of 81 MHz in PAL, 2574 in NTSC). A CHR16 cell takes 12 clocks (16 full colour, 19 NCM, 8 a GOTOX), and the first line of a row fetches the screen row first, a clock per byte; what isn't painted in time is lost.
- **Palette**: 256 entries from a 4096-colour space, 4 banks. `$D070`: bits 7-6 the bank `$D100-$D3FF` edit, 5-4 the text, bitmap, bitplane and border bank, 3-2 the sprite bank, 1-0 the alternate bank. Colours 0-15 come from bank 3 unless `$D030` bit 2 is set.
- **Character set pointer** (`$D068-$D06A`): 0 at power-on (viciv.vhdl); `$D018` sets bits 13-11 and the VIC-II bank bits 15-14. Glyph and bitmap addresses are 20 bits, so bits 23-20 are unused, and `$01000-$01FFF` / `$09000-$09FFF` read the character ROM.
- **Bitplanes** (`$D031` bit 4, bitplanes.vhdl): the pixel starts as the border colour; then planes 0-7 in turn set their bit (`$D032` enables, `$D03B` complements, a disabled plane gives its complement). A 16-colour plane (`$D071`) instead sets bits (n mod 4)+3 to (n mod 4) to its 4-bit pixel, unless that is 0; later planes override earlier ones. Plane 2 is the foreground for sprite priority (`$D01B`). bitplane.vhdl's 16-colour stream gives each byte's low nibble and then 0 until the next byte arrives; mmsim takes that as one byte every two pixels (low nibble, then transparent), bytes 8 apart along the card layout. That timing is a guess: xemu has no 16-colour bitplanes, and no hardware has been measured.
- **Pixel sources**: `IVideoInspect::pixelSource()` reports what drew each pixel (the cell, glyph byte, sprite, bitplane bytes), for debuggers.
- **Raster frame** (`viciv.vhdl`; a MEGA65 measured by cc45 #955): `$D06F` bit 7 chooses PAL (63 cycles × 313 lines, the raster reading 0-312) or NTSC (65 × 263; the counter starts at 7 and holds at 262, and is read a line behind, so `$D012` reads 6-261 and a raster compare of 0-5 or 262 never matches). `$D05D` bit 6 (on at reset) is that one-line delay: off, the raster reads and matches one line on. xemu's frames are 0-311 and 0-262. HYPPO sets `$D06F` bit 7 from the SD card's configuration.
- **CIA TOD**: the CIAs' TOD input is the VIC-IV's frame (`iomapper.vhdl`), so it counts 50 Hz in PAL and 60 Hz in NTSC.
- **Phi clock**: the ~1 MHz clock of the CIAs, SIDs, the 1 MHz CPU speed and the VIC-II timing comes from the video frame (`pixel_driver.vhdl`): 63 cycles a raster, 984375 Hz, in PAL and 65, 1022727 Hz, in NTSC. Real time paces it.

### 4.2 F018B DMA Controller
The F018B handles high-speed memory transfers within the 28-bit address space:
- **Copy**, **Fill**, **Swap**, and **Mix** operations.
- Fractional step sizes for non-contiguous transfers.
- Each address steps up or down, as the job's direction bits say (F018A command bits 4/5, F018B bank bit 6). A downwards job starts at its address and goes down from there, wrapping within its megabyte as in gs4510.vhdl (#576), so a `memmove` that overlaps upwards copies from its last byte. The DMA doesn't reverse a job by itself: the program chooses the direction.
- Enhanced DMA mode with extended option lists.

### 4.3 Math Accelerator
Hardware registers at `$D768–$D77F` multiply and divide 32-bit numbers: the product is 64 bits, the quotient 32.32 fixed point with the VHDL divider's rounding (see README-MEGA65-MATH.md).

See [README-MEGA65-MATH.md](README-MEGA65-MATH.md) for detailed register maps and usage.

#### 4.3.1 Audio DMA

Four channels play samples from chip RAM in the background (`gs4510.vhdl`). Their mix plays through the same output as the SIDs.

| Register | |
|---|---|
| `$D711` | bit 7 AUDEN: the mix goes to the audio output; bit 6 a fetch is waiting (read only); bits 5, 4 (NOMIX), 3 stored |
| `$D712` | bits 7 / 6: the left / right side clipped (read only); bit 1 swaps left and right |
| `$D713` | bits 7-4 the IRQ flags of channels 0-3, bits 3-0 their IRQ enables |
| `$D714-$D717` | each channel's IRQ offset, in pages before the top address |
| `$D71C-$D71F` | pan volumes: the right side of channels 0 and 1, the left of 2 and 3 |
| `$D720` + 16 × *n* | channel *n*'s control: bit 7 enable, 6 repeat, 5 signed (the sample's sign bit is flipped), 4 sine (a 32-step sine table), 3 stop, 2 `sample_valid` (read only), 1-0 width (`00` low nybble, `01` high nybble, `10` 8-bit, `11` 16-bit) |
| +1-+3 | base address (where repeat restarts) |
| +4-+6 | time base: a sample every 2^24 / time base clocks of 40.5 MHz |
| +7-+8 | top address (16 bits): there the channel stops or, with repeat, restarts at the base |
| +9 | volume (channels 0 and 1 left, 2 and 3 right) |
| +A-+C | current address (it changes when +C is written) |
| +D-+F | timing counter (it changes when +F is written) |

- **Fetches** happen only while the CPU runs at 40 MHz. Below that, a channel stops after its first fetch until the CPU is back at full speed.
- **Bus**: a fetch takes the first clock after it is posted on which the CPU leaves chip RAM idle (or reads I/O or HYPPO RAM). The next fetch is posted 3 clocks later, so on an idle bus each fetch takes 3 clocks. The CPU reports its idle clocks per instruction; [README-45GS02-TIMING.md](README-45GS02-TIMING.md) shows each instruction's pattern. Stores, immediates and branches leave no idle clock, so a tight loop of them stops the fetches (GHDL: `gs4510.vhdl`). The F018 DMA pauses a copy or fill while a fetch waits.
- **`sample_valid`** is set by the first sample and is reset only by a power-off, not by a reset. It is not in the MEGA65 Book, and xemu reads it as 0 (cc45 #971).
- **IRQ**: when a channel's address reaches its IRQ point, it sets its flag, clears its enable and raises an IRQ. The CPU takes it only if I is clear; with I set the IRQ is lost.
- **Power-on**: every channel starts at its top address, so `$D720` reads with stop set (`$08`).
- **Mixing**: the channels' mix and the CPU's direct PCM registers (`$D6F8`-`$D6FB`) are the cross-bar mixer's sources 8/9 (`$D6F4`/`$D6F5`, audio_mixer.vhdl), with the SIDs (0/1) and the OPL2 (15).

### 4.4 Hypervisor (HYPPO)
The MEGA65 includes a privileged hypervisor mode implemented in the 45GS02 CPU:
- **HYPPO ROM** (`HICKUP.M65`, 16KB) is loaded at `$8000-$BFFF` in hypervisor mode.
- On reset, the CPU enters hypervisor at `$8100` (rather than reading the standard reset vector).
- **SYSCALL traps** ($D640-$D67F): user-mode writes trigger hypervisor entry at computed trap addresses.
- **Virtualisation control registers** ($D640-$D67F): in hypervisor mode, these provide read/write access to saved CPU state. A program (user mode) reads them as `$00`: `gs4510.vhdl` decodes them only in the hypervisor.
- **`$D67D`**, the hypervisor feature enables (`gs4510.vhdl`; `$2A` at power-on, `$6B` from HYPPO's reset):
  - bit 1 (JMP32EN) enables the flat 32-bit JMP/JSR (below);
  - bit 2 (ROMPROT) write-protects `$20000-$3FFFF` for everything but the hypervisor, CPU and DMA writes alike. HYPPO sets it before it starts the ROM; its `rom_writeenable` / `rom_writeprotect` traps clear and set it;
  - bit 3 (ASCFAST) is stored: the VHDL wires it to nothing. A locked ASC/DIN (CAPS LOCK) key runs a program at full speed regardless;
  - bit 4 (CPUFAST) is the force_fast that `POKE 0,65` sets and `POKE 0,64` clears;
  - bit 5 (F4502), cleared, lets C64-I/O code run as a 6502 (below);
  - bit 6, written 1, holds off IRQ and NMI, and for 65535 clocks (~1.6 ms) after it is cleared; it reads the IEC bus state (0);
  - bit 7 is the pending NMI, read and written.
- **Interrupts in the hypervisor**: none is taken. An NMI that arrives there stays pending (`$D67D` bit 7) and is taken after the exit; HYPPO clears it before starting the ROM.
- **Flat 32-bit JMP/JSR/RTS**: `CLD CLD` before `JMP $nnnnnnnn` (`$4C`, four operand bytes), `JMP ($nnnn)`, `JSR $nnnnnnnn`, `JSR ($nnnn)`, `JSR ($nnnn,X)` (X scaled by 4) or `RTS` jumps to a 32-bit address: its 16 KB page is MAPped in at `$4000-$7FFF` and PC = `$4000` + the offset in it. As in the VHDL, the code runs from the address + `$4000`, and only `JSR $nnnnnnnn` pushes a return address (4 bytes: the page of the last far jump and the PC's low 14 bits).
  - These follow runs on a real MEGA65 (issue #9). The reads of an indirect address or a far RTS's stack latch each byte one read late. The address's low byte is a byte of the instruction stream: for `($nnnn)` and `($nnnn,X)` the byte after the instruction, for `RTS` the second byte after the `$60`. Bytes 1-3 come from `$nnnn`+1..3, the scaled address +0..2, or SP+2..4.
  - `JSR $nnnnnnnn` pushes the next instruction's address + 1.
  - The first push, the top byte, is never written: SP drops by 4, but that stack byte keeps what was there (a byte left by `PHA`/`PLA` shows up as the top byte). The VHDL's memory process has no write data for that state.
  - So on a real MEGA65 a far `RTS` doesn't return to its far `JSR`. An address with bit 31 set is virtual: it is looked up in the four page registers `$D660-$D66F` (logical and physical page each), and a miss traps to the hypervisor (trap `$41`). `$D65D-$D65F` show the current page.
- Writing `$D67F` exits hypervisor mode and restores user-mode state.
- **RAM over a reset**: a reset keeps RAM, as a real MEGA65 does (a program sees what an earlier one left); only what the machine loaded at power-on is written back: the ROM image at `$20000` and the flash utility (`mflash.prg` or its stand-in) and freezer in bank 5 (#574). HYPPO runs the flash utility at `$50000` on its first boot after a reset, so a program that used bank 5 would otherwise be run instead of booting to READY.

The machine factory searches for `HICKUP.M65` in the `hyppo` paths of `machines/mega65.json` (`roms/mega65/`, the current directory, `~/.local/share/mmsim/`); `importmega65` extracts it from an installed xemu. If not found, the machine falls back to the standard C64 reset vector.

#### What booting to `READY.` needs

The boot follows the hardware: reset traps to HYPPO at `$8100`; HYPPO mounts the SD card, loads `CHARROM.M65` into the character WOM (`$FF7E000`) and `MEGA65.ROM` into `$20000-$3FFFF`, and leaves through `$D67F` to the ROM's reset vector. The emulator does not patch HYPPO or the ROM, and nothing depends on addresses inside them. You need:

- **`HICKUP.M65`** (above).
- **An SD card image** with `MEGA65.ROM` on it: the `sdcard` paths in `machines/mega65.json`, e.g. xemu's `~/.local/share/xemu-lgb/mega65/mega65.img`. Without one, HYPPO stops at its ROM menu.
- **The repository's `machines/` directory**: `machines/mega65.json` and the `roms/` paths are looked up relative to the current directory first, then `~/.local/share/mmsim/` and `/usr/local/share/mmsim/`. Run from elsewhere and an old copy there may be used; plugins come from the binary's own `../lib` first (whatever the current directory), then `./lib`, then `~/.local/lib/mmsim/plugins`.

A host ROM file (`mega65rom` paths, e.g. `roms/mega65/MEGA65.ROM`) is optional: it is preloaded at `$20000` for the no-HYPPO fallback, and HYPPO replaces it with the SD card's copy. ROM banking (`$01`, `$D030`) and the C64-mode character ROM read the RAM at `$20000-$3FFFF`; the VIC-IV draws characters from the character WOM.

### 4.5 Floppy drives (F011)

The F011 controller (`$D080-$D09F`, `src/plugins/devices/sdcard/main/f011.cpp`) runs drives 0 and 1 (units 8 and 9) for BASIC 65's DOS, in MEGA65 and C64 mode. It follows xemu's `f011_core.c`: a command completes at once and moves a whole 512-byte sector between the disk and the sector buffer at `$FFD6C00`.

- **The SD card's D81**: HYPPO mounts `MEGA65.D81` from the SD card at boot, through `$D68B` (bits 0-2 / 3-5: image enabled, present, writable) and the start sector in `$D68C-$D68F` / `$D690-$D693`. These registers can only be changed in the hypervisor. Bit 2 / 5 is set when the image may be written: the VHDL (`sdcardio.vhdl`) returns "not write protected" there, although the book labels it D0WP.
- **A host `.d81`**: CLI `disk mount 8 <file.d81>` (`disk eject 8`), the GUI's Drive Status pane, or MCP attaches an 800 KB image file to unit 8 or 9; it replaces the SD card's image until ejected, and writes go straight to the file. Swapping disks sets the disk-changed signal, so the DOS rereads the directory.
- **Disk buffers**: the 4 KB at `$FFD6000` hold the F011 buffer (`+$C00`) and the SD card buffer (`+$E00`). `$DE00` (after SD command `$81`) shows the one `$D689` bit 7 selects, except in the hypervisor, which always sees the SD card buffer.
- With no disk, `DIR` ends with `74,DRIVE NOT READY`.
- **The real drive**: `$D6A1` (`sdcardio.vhdl`) bit 0 / bit 2 put drive 0 / 1 on the real floppy drive instead of a D81 image; drive 1's bit is set from power-on, and outside the hypervisor a bit can be set but not cleared. HYPPO clears drive 0's when it mounts `MEGA65.D81`. In mmsim the "real" drive's disk is the one mounted on that unit (a host `.d81`, else the SD card's image).
- **Flux**: with the motor on, the track under the head turns as MFM (300 rpm, 2 µs cells: 100000 cells a turn), as the DMA's floppy modes and `$D6A0` see it. As on a 1581 disk the sides are swapped: head 1 (`$D080` bit 3 set) holds the sectors whose ID field says side 0.
- **Formatting** (`$A0`-`$AF`, the VHDL's `FDC(Auto)FormatTrack`) works only on a drive `$D6A1` puts on the real drive. BUSY goes up, and from the end of the next index pulse one turn of MFM goes down through the VHDL's encoder (`mfm_bits_to_gaps.vhdl`: 16 cells a byte, a two-byte buffer, `$D088`'s clock pattern latched with each byte), until the next index:
  - `$A0`/`$A4` (the MEGA65 ROM's `HEADER` uses `$A4`): the track itself: 13 bytes of gap, a track info block (`$65`, track, `$51`, encoding, `$D085`), then sectors numbered from 1 with ID fields from `$D084`/`$D086`, gaps of `$4E`/`$00`, and data the state machine's counter (`(62 + i) & $FF`; zeros on track `$27`, the directory). 10 sectors fit on a turn.
  - `$A8`/`$AC`: the same with no gaps between the fields (track at once).
  - `$A1`/`$A5`/`$A9`/`$AD`: unbuffered, the old C65 ROM's way: DRQ asks for each byte at `$D087`; LOST is set when the encoder runs dry.

  When the gate closes, each sector with good CRCs for the track and side under the head goes to the disk image. On a D81 image (not the real drive) the VHDL ignores the command but leaves BUSY set until the next command, so the ROM's `HEADER "NAME",ID` waits for ever there, as it would on a MEGA65; a short `HEADER "NAME"` (no ID) doesn't format.
- **Instant format** (not the hardware, off by default): `disk instant-format on`, or `"floppy": {"instantFormat": true}` in `machines/mega65.json`. A format command on a D81 image then completes at once, as in xemu. An automatic format (`$A0`/`$A4`/`$A8`/`$AC`) also fills the track's sectors as the real-drive format does: sectors 1-10 of the `$D084`/`$D086` track and side, when the head is there. So `HEADER "NAME",ID` formats the mounted image.
- **Disk changed** (`$D083` bit 0): set when a disk is mounted, swapped or ejected. It is cleared by selecting another drive, or by any `$D080` write with the motor bit off (sdcardio.vhdl's single disk-change latch).
- The read loopback (`$D1`) can't be turned on: the VHDL decodes commands with their low two bits cleared, so `$D1` is `$D0` (loopback off).

The MEGA65 installs no KERNAL intercept (`cbm.kernal.fileio`), so `LOAD`/`SAVE` always go through the ROM's DOS.

### 4.6 HYPPO call intercepts

Before HYPPO sees a user-mode trap, the machine's call intercepts may serve it (`machines/mega65.json`, `"intercepts"`; format in `machines/README-machines.md`). The default entry, `mega65.hdos` (`src/plugins/devices/mega65_hypervisor/main/hdos_handler.cpp`), serves these DOS calls (trap `$00`) from a host folder, the first of its `paths` that exists: get/select drive, disk size, chdir, opendir/readdir/closedir, openfile/readfile/closefile, closeall, findfile, loadfile, get last error, cdrootdir and loadfile-to-attic.

- **setname** (`$2E`) and **set transfer area** (`$3A`) are noted and still passed to HYPPO: the name is read from user memory at page Y, as HYPPO reads it, so findfile, openfile and loadfile see it. Keep both listed.
- `intercept set hdos filename <NAME>` overrides the name (empty: off); `intercept set hdos path <dir>` changes the folder; `intercept off hdos` hands every call to HYPPO.
- Remove a function from `functions` to let HYPPO serve it from the SD card; `"intercepts": []` for none. Without an `"intercepts"` key the machine uses this default list.

Not emulated: a physical drive (the "real" drive's disk is a mounted image), sector reads and writes through the drive's flux (they use the image directly, at once), `$D6A1` bits 1 and 3 (kept only) and 4-7 (read 0), the `$D6A2` data rate (DD only), 64 MB MEGA disk images (`$D68B` bits 6-7), D64/D71 image modes, the FDC interrupt, and the delays of a real drive.

See [README-45GS02.md](README-45GS02.md) for detailed hypervisor register maps.

---

### 4.7 Keyboard

A key goes into the keyboard matrix (the CIA scan sees the 64 C64 keys) and through the hardware scanner, which queues a typing event for BASIC 65 and programs. The codes are `matrix_to_ascii.vhdl`'s tables (`src/plugins/devices/mega65_io/main/mega65_key_tables.cpp`, generated from it).

| Register | |
|---|---|
| `$D610` | ASCII code of the event at the head of the queue, `$00` if empty (write: next event). F1-F14 are `$F1-$FE`, RUN/STOP `$03`, letters ASCII; an event with no ASCII code reads `$FF` |
| `$D619` | PETSCII code of the same event, `$FF` if empty (write: next event) |
| `$D60A` | bit 7 an event is waiting, bits 0-6 its modifiers. Writing bit 7 = 0 empties the queue and keeps it empty until bit 7 = 1 is written |
| `$D611` | modifiers held now: LSHIFT, RSHIFT, CTRL, MEGA, ALT, NO SCROLL, CAPS LOCK (bits 0-6); bit 7 (r/w) stops the modifiers choosing the table |
| `$D60F` | bit 0 cursor LEFT, bit 1 cursor UP held; bit 5 = 0 (not real hardware) |
| `$D615-$D617` | virtual keys: write a key number to hold that key, `$7F` to release; `$52` holds RESTORE, `$72` taps it. Read back as written |

The queue holds five events (one presented, four waiting); more are lost. The table follows the modifiers: MEGA, then ALT, then SHIFT (or cursor UP/LEFT), then CTRL, then CAPS LOCK. CAPS LOCK locks; it makes letters upper case.

Key numbers are CIA port A line × 8 + port B bit (A = 10, LSHIFT = 15, RSHIFT = 52, CTRL = 58, MEGA = 61, RUN/STOP = 63) and the C65 row: NO SCROLL 64, TAB 65, ALT 66, HELP 67, F9 68, F11 69, F13 70, ESC 71. Key 57 is the left arrow (`_`).

PC keys: ESC → RUN/STOP, F1 → ESC, F2 → ALT, F3 → CAPS LOCK, F4 → NO SCROLL, F5-F8 → F1/F3/F5/F7, F9-F12 → F9-F12, Alt → MEGA; Shift with an F key gives the even one.

A key held (also through `$D615`) repeats, as `matrix_to_ascii.vhdl` times it: the first repeat after ~0.31 s, then every ~44 ms, with the modifiers held then. A press within ~0.49 ms of the last accepted one is taken for a glitch (the VHDL's debounce). xemu does neither (cc45 #956).

`$D614` chooses a segment of the combined matrix (0-8: keys 8*n to 8*n+7) and `$D613` reads it, a 0 bit for a key down; segments 9 and up read `$FF`.

### 4.8 Buffered UARTs

Eight UARTs at `$D0E0-$D0EF` in the C65 and MEGA65 I/O personalities (`buffereduart.vhdl`; in C64 mode `$D0E0` is VIC-II space). Each has a 256-byte receive ring and a 256-byte send ring (255 bytes usable).

| Register | |
|---|---|
| `$D0E0` | bits 0-3 the UART the others show (8-15 read `$FF`); bit 4 loopback (UART *i* receives what UART 7-*i* sends); bits 5-7 IRQ enables (stored) |
| `$D0E1` | bit 6 RX empty, 5 TX empty, 4 RX full, 3 TX full; bits 0-2 per-UART IRQ enables (r/w) |
| `$D0E2` | the received byte presented; write to take the next |
| `$D0E3` | write a byte to send; reads the last byte written |
| `$D0E4-$D0E6` | bit-rate divisor: a bit lasts divisor + 1 clocks of 40.5 MHz, whatever the CPU speed |
| `$D0EC-$D0EF` | RX write, RX read, TX write, TX read pointers |

The VHDL never raises the UARTs' interrupt, so neither does mmsim. Nothing is connected by default; `serial uart<N>:<spec>` wires UART *N* to a link (`serial uart0:tcp:6400`, `serial uart1:loopback`, `file:PATH`).

### 4.9 RS-232 cartridge and modem
The `rs232` expansion slot takes a SwiftLink or Turbo232 on the expansion port (`expansion rs232 swiftlink [DE00|DF00|D700]`). It is a 6551 on /NMI, ticking with the 1 MHz devices at any CPU speed. `serial modem` puts a Hayes modem behind it that dials the internet (`ATDT host[:port]`, PETSCII); see `doc/README-C64.md` §2.12.

As on the hardware, `$DE00-$DFFF` are the cartridge's only while nothing else is mapped there:
- With CRAM2K set (`$D030` bit 0), colour RAM covers `$DC00-$DFFF`. BASIC 65 sets it, so use the SwiftLink in C64 mode (GO64) or clear the bit.
- With the SD card's sector buffer mapped, the buffer is at `$DE00-$DFFF`.

### 4.10 OPL2 FM synthesiser
The Verilog OPL2 in mega65-core (`src/verilog/opl2.v`, Greg Taylor's OPL3 FPGA cut down to the OPL2) is ported operator by operator: 18 operators, 9 channels, rhythm mode, its log-sine and exponent ROMs. It runs on the 40.5 MHz clock, a sample every 814 clocks (49754 Hz). Its `channel_b` (fm_right) is the mixer's source 15, whose gain is source 14's coefficient.

| Address | Access (slow_devices.vhdl) |
|---------|----------------------------|
| `$7FEFFFF` | bit 0: SFX cartridge emulation (read/write); reads bit 1 the sample clock, bit 2 its 128x clock |
| `$7FFDF40` (`$DF40`) | register address, with SFX emulation on |
| `$7FFDF50` (`$DF50`) | data: writes the addressed register |
| `$7FFDF60` (`$DF60`) | reads the key-on bits of channels 0-7 |
| `$FE000xx` | direct: a write sets register `xx`. A read gives the key-on bits: channels 0-7 at an even address, channel 8 in bit 0 (bits 7-1 set) at an odd one |

- **Registers** reset to 0, except `$C0`-`$C8`, which reset to 240: both outputs on. Writes there change only bits 3-0.
- **Latching**: register writes take effect at the next sample, when the chip latches them all.
- **`$DF40`-`$DF60`** reach the expansion port, and so the OPL2, only when nothing else is mapped there: no CRAM2K, no sector buffer, and not the Ethernet I/O personality.
- **Vibrato**: the Verilog's vibrato LFO advances every operator slot, 18 times a sample, and so does mmsim's.

### 4.11 VDC simulation
With `$D710` bit 2 (VDCSEN) set, `$D600`/`$D601` act as the C128 VDC's register port (gs4510.vhdl). The VDC's memory is a 640 x 200 hires bitmap in chip RAM at `$40000`. This needs all of the following:
- VDCSEN set (it resets to 0);
- the CPU not in the hypervisor;
- the MEGA65 or Ethernet I/O personality (`$D02F`). It does not apply in C64 or C65 I/O.

| Access | Effect |
|--------|--------|
| write `$D600` | selects a register |
| read `$D600` | `$80` (always ready) |
| write reg `$12`/`$13` | update address, high/low |
| write reg `$20`/`$21` | block-copy source, high/low |
| write reg `$1F` | stores at the update address, which then increments |
| write reg `$1E` | copies that many bytes (0 = 256) from the source to the update address |
| read reg `$1F` | the byte at the update address, which then increments (as on a C128) |
| other registers | ignored; read `$FF` |

- **Address mapping**: a VDC address *a* is a byte of an 80-byte-a-line bitmap. It lands at `$40000 + (a/80/8)*640 + (a/80)%8 + (a%80)*8`, the VIC's character-cell order.
- **Fill**: register `$1E` always copies. The VDC's fill mode (register 24 bit 7) isn't in the VHDL.
- **Reads**: the CPU's read of `$D601` (reg `$1F`) sets the shadow RAM's address to the update address and increments it; the shadow RAM keeps that address through the read's wait state. The combinational read path's remap to the copy source is overwritten by a later `else`, so it never takes effect.

### 4.12 GeoRAM (registers only)
gs4510.vhdl has the start of a GeoRAM emulation, but its `$DE00-$DEFF` window never reaches memory: the remap to `georam_page` is computed in both the read and write paths and then overwritten by a later `else long_address := real_long_address`. xemu has no GeoRAM, and HYPPO never writes the registers. mmsim models what is left:

| Register | Effect |
|----------|--------|
| `$D670` GEORAMBASE | hypervisor only; base, x 1 MB. Reads `georam_page(19..12)`: bits 7..2 as written, bits 1..0 the masked block's bits 7..6 |
| `$D671` GEORAMMASK | hypervisor only; block mask in 16 KB units, power-on `$08` (128 KB) |
| `$DFFF` / `$DFFE` | block / page, latched only when the write resolves to `$FFDxFFx`: the SD card's sector buffer or CRAM2K mapped, or the Ethernet personality. Otherwise they go to the expansion port |
| `$FFDxFFF` / `$FFDxFFE` | block / page: any write there latches (`write_long_byte`), a far store or a DMA job as well as the CPU's `$DFFx`, whatever is there too (I/O, the sector buffer, the Ethernet buffers) |

`georam_page` = base bits 19..14, then `(block & mask) << 6 | page`, rebuilt every clock (so the VHDL comment's default of the 256 KB mark is lost at once). In Ultimax mode the VHDL sends all of `$Dxxx` to the expansion port, so `$DFFx` never latches there; mmsim's MEGA65 takes no cartridge, so it is never in Ultimax mode.

### 4.13 Mouse and paddles
The `mouse` expansion slot fits one device on a control port: `expansion mouse <device> [port1|port2]` (default port 1). The host mouse moves it (the GUI's screen, the CLI's `mouse`, the MCP's mouse tool).

| Device | On the port |
|--------|-------------|
| `1351` | Commodore 1351, proportional mode: its position modulo 64 on the pots as bits 1-6; left button fire, right button up |
| `amiga` | Amiga mouse: horizontal quadrature on right/down, vertical on left/up (one step a host pixel); left button fire; right button on POTX (12 pressed, 255 released), POTY open |
| `paddles` | a pair of paddles: horizontal motion turns X (POTX, 0-255, from 128), up raises Y (POTY); the left button is X's fire (the left line), the right button Y's (the right line) |

Between the ports and the CIA and pots sits the core's input stage (`mouse_input.vhdl`), modelled per port:

- The pots are sampled every 514 cycles of the NTSC phi clock (~0.5 ms) and de-jittered: a change of 2 or less shows only if the value keeps moving the same way. The CIA lines pass straight through.
- `$D61B` (written by HYPPO from the SD card's configuration, `$DE05`): bit 0/1 enable Amiga mouse detection on port 1/2, bit 2/3 assume an Amiga mouse there (no de-jitter). Reading it gives the VHDL's `mouse_debug`: bit 0 port 1's pots at an edge, bit 1 port 1 in Amiga mode, bits 2-3 the same for port 2, bits 4-5 port 2's last left/up lines, bits 6-7 its last right/down.
- Detection: with the enable set and both pots at an edge (upper nybble `$0` or `$F`), up+down or left+right low together switch the port to Amiga mode. The quadrature lines then count a 7-bit X and Y that the pots read as a 1351 would (bits 5..0, bit 6 inverted, bit 7 = bit 6), starting from the pots' last value; the direction lines read high; POTX above 200 / below 40 (once it has been both) shows as up released / pressed. About 6.2 s (250,000,000 clocks) with every line high ends the mode.
- As in the VHDL, port 2's right button follows port 1's flags (`ma_amiga_rbutton_flags` in both), so it shows only when a mouse on port 1 has seen both levels.

The pots reach the SIDs as iomapper.vhdl and multisid.vhdl route them, by CIA1 port A bits 7..6 (as driven: output latch, inputs high):

| `$DC00` bits 7..6 | `$D400`/`$D420` POTX/POTY | `$D440`/`$D460` POTX/POTY |
|----|----|----|
| `01` | port 1 | port 2 |
| anything else | port 2 | port 1 |

`$D620`-`$D623` read port 1 X/Y and port 2 X/Y directly (c65uart.vhdl), whatever the CIA selects, after the input stage. A port with nothing on it reads `$FF` from its first sample.

### 4.14 Ethernet

The Ethernet controller (`ethernet.vhdl`, `src/plugins/devices/mega65_ethernet/`) is a 100 Mbit MAC. It sends and receives raw Ethernet frames; it has no IP layer. ARP, IP addresses (DHCP or static), UDP/TCP ports and etherload's listener are the MEGA65 program's own work, so the emulated MEGA65 is a machine of its own on the network, with its own MAC (`02:47:53:65:65:65` from power-on) and its own IP.

| Register | Use |
|----|----|
| `$D6E0` | read: bit 7 TX idle, 6 RX blocked (no free buffer), 4 remote control (DIP 2), 3 RX data valid, 0 reset. Write: bit 0 = 0 holds the controller and the PHY in reset, bit 1 = 0 the controller only; either restarts the RX ring |
| `$D6E1` | 7/6 RX/TX IRQ enable, 5/4 RX/TX IRQ (read), 3 video stream, 2-1 free RX buffers (read, 3 = 3 or more). Writing bit 1 0→1 takes the next received frame |
| `$D6E2`/`$D6E3` | TX size (12 bits; 98 from power-on) |
| `$D6E4` | read: the number of RX buffers (4). Write: a command: `$01` send, `$00` stop, `$10`/`$11` 10/100 Mbit, and the debug commands |
| `$D6E5` | 0 MAC filter, 1 no CRC check, 4 accept broadcast, 5 accept multicast (`$35` from power-on), and the clock phases |
| `$D6E6`-`$D6E8` | MIIM: register (bits 4-0) and PHY (7-5); writing `$D6E6` reads the register, writing `$D6E8` writes `$D6E7`/`$D6E8` to it. A transfer takes about 280 µs; the last value reads until then |
| `$D6E9`-`$D6EE` | the MAC address (debug values while the CRC check is off) |
| `$D6EF` | debug: the buffer pointers, TX state or frames sent |

The registers are decoded in the MEGA65 and Ethernet I/O personalities. The buffers are at `$FFDE800`-`$FFDEFFF`; in the Ethernet personality they are also all of `$D800`-`$DFFF`, in place of colour RAM, the CIAs and the sector buffer. Reads give the CPU's RX buffer and writes go to the TX buffer.

**Receiving.** There are four buffers: the CPU's, and three that frames fill in turn. When all three are full, RX is blocked and frames are lost. A frame is at +2 with its FCS, followed by `$EA`. +0 and +1 are its length (FCS included), with these flags in +1:
- bit 7: bad CRC;
- bit 6: sent to our MAC;
- bit 5: broadcast;
- bit 4: multicast.

A frame is kept if its CRC is good (or the check is off) and one of these holds:
- it is multicast and multicast is accepted;
- it is broadcast and broadcast is accepted;
- it is sent to our MAC;
- the MAC filter is off.

The RX IRQ stays set while a frame waits.

**Sending.** The CPU writes the frame (no preamble, no FCS) to the TX buffer, sets the size and writes `$01` to `$D6E4`. The controller pads it to 60 bytes and appends the FCS. Padding starts one byte late: the byte at the size still comes from the buffer. TX is busy for the frame's time on the wire plus the gap after it. The TX IRQ is set when the frame has gone and cleared by the next `$01`; it is set from power-on.

**The PHY** answers at MIIM addresses 0 and 1, as a KSZ8081RNA/RND (the board's PHY, per the MEGA65 book): ID `$0022`/`$1560`, 100 Mbit full duplex. Its link is up while NAT or a TAP interface is attached (or after `ethernet link up`). Other addresses read `$FFFF`.

**Etherload.** With DIP switch 2 (remote control) on, two things work:
- **Keycode frames:** a frame with `65GSKEYCODE` at buffer offset 100 carries a keycode at 110/111. Keycode `$8000` makes the hypervisor trap `$48` (HYPPO runs `ETHLOAD.M65`), but only while etherload is enabled. Other codes are PS/2 scan codes (bits 7-0, bit 8 extended, bit 12 released), which go to the keyboard as `ps2_to_matrix.vhdl` maps them (`src/plugins/devices/keyboard/main/mega65_ps2_keys.cpp`): into the matrix and through the scanner, as a virtual key is. UP/LEFT are CRSR DOWN/RIGHT with right SHIFT; NUM LOCK (HELP) toggles a joystick lock that turns W/A/S/D and left SHIFT into joystick 1 and the cursor keys and SPACE into joystick 2; the keypad codes `$7D`, `$7A`, `$6C`, `$69`, `$70`, `$73` are joystick lines always; CAPS LOCK toggles on release and PAGE UP is RESTORE. `$D612` bit 1 (PS/2 input, set from power-on) clear ignores them.
- **The beacon:** while etherload is enabled, an IPv6 UDP multicast to `ff02::1` port 4510 saying `mega65` goes out every second. Its source MAC, link-local address and checksum follow the MAC registers.

SHIFT+£ (ASCII `$E0` from the scanner) toggles etherload's enable. Every such event toggles it, key repeats included, and a reset clears it. The VHDL table's comment says MEGA+SHIFT+£, but with MEGA held the C= table is used and gives `$00`. The enable isn't readable by a program; on real hardware the power LED blinks cyan while it is on.

**The host side.** Two ways to connect the cable:

- **User-mode NAT** (`ethernet nat`, `src/plugins/devices/mega65_ethernet/main/user_net.cpp`): a small router on the far end, as QEMU's "user" network, with no TAP or root. The MEGA65's network is 10.0.2.0/24: DHCP gives it 10.0.2.15; 10.0.2.2 is the gateway and the host (connections to it reach the host's 127.0.0.1); 10.0.2.3 is DNS (forwarded to the host's resolver). The router answers ARP for every address but the asker's, so a MEGA65 set up by hand with any gateway works too. UDP and TCP go out through host sockets (so the MEGA65 appears as the host on the network); pings to 10.0.2.2/.3 are answered, others need the host's unprivileged ping sockets (`net.ipv4.ping_group_range`). `ethernet forward [addr:]hostport guestport` opens a host TCP port (127.0.0.1 unless given) whose connections reach the MEGA65's port, from 10.0.2.2: `ethernet forward 2323 23` and `telnet localhost 2323` reach a server on the MEGA65. Not modelled: IP fragments (dropped), TCP options past MSS, forwarding UDP into the MEGA65, IPv6.
- **A TAP interface** (`ethernet tap`): the MEGA65 is a machine of its own on the host's network, with its own MAC and IP.

The CLI's `ethernet` command:

```
ethernet                     status
ethernet nat                 user-mode NAT (DHCP 10.0.2.15, the host is 10.0.2.2)
ethernet forward [addr:]H G  with NAT: host TCP port H -> the MEGA65's port G
ethernet tap [tap0]          attach a Linux TAP interface (create it first:
                             sudo ip tuntap add tap0 mode tap user $USER; sudo ip link set tap0 up)
ethernet detach              no link
ethernet capture f.pcap|off  log every frame, both ways (emulated time stamps)
ethernet remote on|off       DIP switch 2
ethernet link up|down        the PHY's link, without a TAP
ethernet inject <hex>        a frame from the network (FCS added)
```

`machines/mega65.json` can set them at start: `"ethernet": {"tap": "tap0", "remoteControl": true, "capture": "frames.pcap"}`, or `{"nat": true, "forward": ["2323:23"]}` for NAT.

Debug features (ethernet.vhdl):
- **Video and CPU debug streams** (`$D6E1` bits 2-3, commands `$DC`/`$D4`/`$F1`/`$F2`): the VHDL's TX FSM never sends their frames (both branches begin `elsif false and`), so none go out. The bus monitor (`$D6E1` bit 2) still fills its 512-entry ring, an entry a clock with bit 3 (the video stream) or an instruction without; an entry at `$x70` of a 128-entry half (`$F1`, the default) or `$xF0` of a 256-entry half (`$F2`) while a frame is being sent arrests the CPU until the TX FSM is idle (`cpu_arrest`).
- **Raw RX capture** (`$DE`, `$D0` ends it): the RX FSM waits for the next frame, then records the RX pair for 2048 clocks of 50 MHz into the Ethernet side's buffer from offset 0, one byte a clock of four 200 MHz samples (newest in bits 7..6), and counts it as received; later frames are lost until `$D0`. mmsim's line is ideal, so each byte is one dibit four times: `$55` for the preamble, `$FF` for the SFD, the frame (FCS included) low dibit first (ten bytes a dibit at 10 Mbit/s), `$00` after the carrier.
- **Clock phases** (`$D6E5` bits 2-3 TX, 6-7 RX latch): kept and read back; they move the sampling by 5 ns steps, which changes nothing on an ideal line.
- **Back-to-back frames**: a frame starts on the wire the inter-frame gap (96 bit times) after the last one ends, even while the FSM still files that one (63 dibits). The FSM catches it if it is back in Idle by dibit 29 of the 32-dibit preamble, else it takes frame data for the preamble and rejects the frame; with the standard gap it is back at dibit 15, so none are lost. A TAP's frames queue (up to 256) in the meantime.

## 5. Development Status in mmsim

The MEGA65 implementation includes the **45GS02 CPU** with hypervisor support, **VIC-IV** video (VIC-II/III/IV modes, FCM, NCM), **F018B DMA**, **MAP MMU**, **Math Accelerator**, four SIDs, the OPL2, audio DMA, dual CIA, the **hardware keyboard scanner** and virtual keys, **buffered UARTs**, and **HYPPO hypervisor ROM** loading. Integration testing and further peripheral work is ongoing.

The keyboard registers, `$D67D`, the flat 32-bit jumps, the buffered UARTs, the divider and the raster frame were checked against mega65-core's VHDL (`c65uart.vhdl`, `matrix_to_ascii.vhdl`, `iomapper.vhdl`, `gs4510.vhdl`, `buffereduart.vhdl`, `fast_divide.vhdl`, `viciv.vhdl`) and cc45's hardware runs: `src/plugins/machines/mega65/test/test_mega65_io_accuracy.cpp`, `src/plugins/devices/vic4/test/test_vic4.cpp`.

#### 6502 personality

With `$D67D` bit 5 clear, the CPU decodes code as a 6502 (`gs4510.vhdl` emu6502). This needs all of the following:
- C64 I/O (`$D02F` personality C64);
- the CPU is outside the hypervisor;
- nothing is MAPped;
- the PC is not in the KERNAL test's range.

The VHDL means that test to keep the C65's C64-mode KERNAL on the 4502. But `reg_pc(15 downto 11) = "111"` compares as numbers, so in practice it covers `$3800-$3FFF` with HIRAM on, not `$E000-$FFFF`.

The 6502's documented opcodes run as the 4502 runs them. The other 106, the 4502's own opcodes, decode as the VHDL's 6502 table has them:
- **NOPs**: `$1A`, `$80`, `$04`, `$0C`, `$1C`, ... take their operands but read no memory.
- **LAX**: loads A and X.
- **SAX**: stores X, because the VHDL's store of A is overridden.
- **SLO, RLA, SRE, RRA, DCP, ISC**: only shift, increment or decrement memory; the accumulator half is gated off.
- **ANC, ALR**: AND, with the shift's flags.
- **ARR**: sets ROR's flags and writes the ROR of the operand to `reg_addr`, the CPU's address register, which an immediate instruction doesn't set: the address an earlier instruction left there (see below).
- **AXS**: only ANDs.
- **LAS**: loads the byte after the instruction.
- **`$EB`**: is SBC.
- **Traps**: XAA, AHX, SHX, SHY and TAS trap to the hypervisor (`$46`), and KIL too (`$47`).

Cycles are the NMOS 6502's.

**`reg_addr`**, where ARR writes, is kept as gs4510.vhdl's states leave it, by every instruction in either personality:
- the operand's address, for zero page, absolute, indexed and indirect modes (indirect: the final address, after the index);
- unchanged by implied, accumulator and immediate instructions (they skip `Cycle2`), and by RTS, RTI, BRK and interrupts;
- the operand byte in the low half, high half unchanged, for 8-bit branches (taken or not), PHW `#` and BBR/BBS (the zero-page address byte);
- the 16-bit offset for 16-bit branches;
- the target for JMP, JSR and BSR;
- the high byte's address for INW, DEW, ASW and ROW;
- for the flat 32-bit forms: the first operand byte in the low half (absolute), the pointer + 4 (`($nnnn)`), the scaled pointer + 3 (`($nnnn,X)`), SP + 5 (RTS).

So `LDA $2500 : SEC : ARR #$31` writes to `$2500`.
