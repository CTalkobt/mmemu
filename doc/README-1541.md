# Commodore 1541, 1571 and 1581 (true drives)

`Drive1541` (`src/plugins/devices/drive1541/`, device type `drive1541`) is a 1541 at the chip level (#341). Its own 6502 runs the DOS ROM against two 6522 VIAs and a disk under a rotating head. The C64's usual drive 8, `IecDrive` (README-IEC), answers the serial protocol itself, which is enough for loading and saving. The true drive is for software that runs code in the drive, or reads the disk below the DOS: fast loaders, copy protection, VICE's `drive/` test programs.

In the GUI, the Drive Status pane has a type (1541, 1541-II, 1571, 1581) and a mode (mmsim DOS or True drive) under each Commodore drive. They send the same `drives` commands as the CLI, and follow it.

**The 1541-II** (#552; `drives Drive8 type 1541-II`, `Drive1541::MODEL_1541II`) is the 1541's hardware with its own ROM, `roms/c64/dos1541ii.bin` (251968-03), as VICE's `DRIVE_TYPE_1541II`.

The same class is a true 1571 or 1581 (#425; `setModel`, or `Drive1541(unit, model)`), wired as the C64 Ultimate's FPGA drives are (`cpu_part_1571.vhd`, `cpu_part_1581.vhd`). The serial bus and its timing are the 1541's; see the 1571 and 1581 sections below.

## The drive

| Address | Device |
|---|---|
| `$0000-$07FF` | 2K RAM (again at `$2000`, `$4000`, `$6000`: A11 and A12 low) |
| `$1800-$1BFF` | VIA1: the serial bus (16 registers, mirrored; again at `$3800`, `$5800`, `$7800`) |
| `$1C00-$1FFF` | VIA2: the disk head (likewise) |
| `$8000-$FFFF` | the 16K DOS ROM (`$C000-$FFFF`, mirrored at `$8000`) |

Other addresses read the last byte on the data bus (it floats; VICE testprogs `drive/openbus`). The ROM is `roms/c64/dos1541.bin`: 325302-01 and 901229-05, CBM DOS V2.6, as VICE's default 1541.

The drive runs at 1 MHz against the host's clock (`setClockHz`, the C64's 985,248 Hz on PAL). Each of the drive CPU's accesses brings the VIAs and the head to its cycle first, through the 6502's access sync. The CPU's dummy reads of RAM go on the bus too (the open bus gets them). The drive counts time in half microseconds, so that the 1571 and 1581 can run at 2 MHz: a CPU cycle is 2 of them at 1 MHz.

**Timing between the two machines.** Fast loaders move two bits every 8 cycles with a margin of about a cycle, so the serial bus is timed exactly:
- Each side's line changes are stamped in a common time unit (a host cycle is 2,000,000 units, a drive half microsecond `hostHz`), and the other side sees them from that time.
- The drive runs a few cycles behind the host (`tick()`), and catches up to the host's time when the host reads or writes the port.
- The drive's VIA samples the port at the start of its cycle.

## The serial bus (VIA1)

| VIA1 port B | |
|---|---|
| PB0 | DATA in (1 = low) |
| PB1 | DATA out (1 pulls low, through a 7406) |
| PB2 | CLK in |
| PB3 | CLK out |
| PB4 | ATN acknowledge (ATNA) |
| PB5-6 | device number jumpers (0 = unit 8) |
| PB7 | ATN in (also CA1, the DOS's ATN interrupt) |

DATA is also pulled low while ATN and ATNA differ. This XOR gate answers an ATN before the DOS gets to it. A bit the DDR leaves as an input floats high and pulls its line, as a 1 does.

The computer's side is an `IPortDevice` for its CIA port, as `IecDrive`'s: bits 3-5 drive ATN, CLK and DATA, and bits 6-7 read CLK and DATA.

## The disk (VIA2)

| VIA2 | |
|---|---|
| PB0-1 | stepper phase: the head follows it a half track at a time (half-tracks 0-83) |
| PB2 | motor |
| PB3 | LED |
| PB4 | write protect (0 = protected: the image file isn't writable) |
| PB5-6 | speed zone (0-3) |
| PB7 | SYNC (0 = under the head) |
| PA | the byte read, or the byte to write |
| CA1 | byte ready |
| CA2 | byte ready to the CPU's SO pin (V flag) |
| CB2 | 1 = read, 0 = write |

**The head** works on bits. The disk turns at 300 rpm, once every 200 ms (200,000 cycles at 1 MHz), and a track's 8 × size bit cells pass under the head in that time. So a turn takes the same time on every track, and in every speed zone (VICE testprogs `drive/rpm`).
- **Reading:** each cell is a bit. Ten 1 bits in a row are a SYNC (PB7 low), and restart the byte. After a SYNC, every 8 bits are a byte: PA latches it, CA1 pulses, and if CA2 enables it the CPU's V flag is set, which the DOS's `BVC *` loops wait for.
- **Writing:** the byte on PA is shifted out into the cells, a bit per cell, and the next byte is taken (a byte ready) every 8 bits.

**The stepper** has inertia (`drive/inertia`): the head moves a half track toward the coil only after the coil's phase has held for 1 ms, and each further half track takes as long again. A phase held for less, such as stepping out and back, or round all four phases, leaves the head where it was. The DOS steps every 14,000 cycles or so. When the head moves, it keeps its angle: its cell is scaled by the two tracks' sizes, as VICE's.

**Images:**
- **D64** (35 to 42 tracks, with or without the error bytes) is encoded with VICE's layout (`gcr.cpp`):
  - each sector is a SYNC, the header (`$08`, checksum, sector, track, ID2, ID1, `$0F`, `$0F`), 9 bytes of `$55`, a SYNC, the data block (`$07`, 256 bytes, checksum) and the zone's gap (8, 17, 12 or 9 bytes), and `$55` fills the rest of the track;
  - each track is turned on from the last by VICE's skew: the sectors' length, and the time a step takes (`drive/skew`);
  - the error bytes break the sector as VICE does: 2 a header ID of `$FF` (error 20), 3 no SYNCs on the track (21), 4 a data block ID of `$00` (22, but the data still reads), 5 a bad data checksum (23), 9 a bad header checksum (27), 11 ID1 changed (29);
  - tracks past the image's are unformatted (`$55`), and can be written.
- **G64** tracks are taken as stored, half-tracks included.
- **P64** (flux pulses, 3,200,000 positions a turn, range-coded) is read with BeRo's P64 reference decoder from VICE (`p64.cpp`, zlib licence). Each half-track's pulses become bit cells at the track's usual density, the cell clock restarting at each pulse, as VICE's `P64PulseStreamConvertToGCR` does. Pulse strengths and side 1 are ignored.
- Half-tracks with nothing on them have no flux (zeros).

Writes change the GCR tracks; only a D64's are saved (a G64's or P64's last until it's ejected). A D64's track is decoded back into its sectors, and written into the file (`diskfile::patch`, so gzip and zip images too) when the head leaves the track or the disk is ejected.

**The DOS's SEAK** (`$F3B1`) takes a block whose first GCR byte is `$52` for a header. A data block with the ID `$00` (error 22) starts with `$52` too. So which errors a program reads depends on where the sectors are when the head lands on a track, which is why the D64 layout and skew follow VICE's (`drive/scanner/scanner*e`).

## The 1571

`roms/c64/dos1571.bin`: 310654-05, the 1571's last ROM (the C64 Ultimate's `roms/1571.bin`; the CBM archive's `firmware/drives/new/1571/1571-rom.310654-05.bin` on funet.fi and zimmers.net).

| Address | Device |
|---|---|
| `$0000-$07FF` | 2K RAM |
| `$0800-$17FF` | reads `$FF` |
| `$1800-$1BFF` | VIA1: the serial bus (port B as the 1541's) and port A below |
| `$1C00-$1FFF` | VIA2: the disk head, as the 1541's |
| `$2000-$3FFF` | WD1770 (MFM disks; README-WD17XX) |
| `$4000-$7FFF` | 6526 CIA: fast serial (SP, CNT); FLAG is ATN |
| `$8000-$FFFF` | the 32K DOS ROM |

| VIA1 port A | |
|---|---|
| PA0 | track 0 sensor (0 = the head on track 1) |
| PA1 | fast serial direction (1 = out) |
| PA2 | side (head 0 or 1) |
| PA5 | 2 MHz (1): the CPU, VIAs and CIA run at 2 MHz; the disk turns as before |
| PA7 | byte ready (0 = a byte, while CA2 enables SO; held until VIA2's port A is read or written, the DOS's "clear pa1 in the gate array") |

The CIA's IRQ reaches the CPU, as on the real board (the 1571 DOS's IRQ handler reads its ICR for fast serial bytes). The Ultimate's VHDL leaves it unconnected.

The DOS starts in 1541 mode, as on a C64. `U0>M1` puts it in 1571 mode, reading both sides; so does a C128's fast serial byte. Images: D64, G64 and P64 (side 1 has no flux), D71 (35 tracks a side; side 1's headers carry track numbers 36-70, in tracks 1-35's speed zones and skew), G71 (`GCR-1571`: side 0's 84 half-tracks, then side 1's). A D71's tracks go back to the file as a D64's do.

**MFM disks** (#552) go to the WD1770:
- **IMG**: a raw dump of 512-byte sectors, its geometry from its size: IBM PC 160, 180, 320 and 360 KB, Kaypro II 200 KB, and Kaypro 4 400 KB with side 1 numbered 10-19, as the IEEE-488 drives' `openRaw`.
- **IMD** (ImageDisk): each track as recorded, keeping sector IDs and sizes, density, deleted data marks and data errors. Written sectors go back into the IMD. A track the WD1770 reformats keeps the IMD's layout.
- **DMK**: raw tracks. The WD1770 shares the head:
- The 6522's stepper moves it, since the WD's step outputs aren't wired.
- VIA1 PA2 picks the side.
- VIA2 PB2 turns the motor.

The GCR circuit reads noise from such a disk. Sectors the WD1770 writes go back into the file half a second after it settles, or on eject. Mounting one on a true drive makes it a 1571. The DOS reaches them through its burst commands (C128 CP/M).

## The 1581

`roms/c64/dos1581.bin`: 318045-02 (the C64 Ultimate's `roms/1581.bin`; the CBM archive's `1581-rom.318045-02.bin`). The 1581 runs at 2 MHz. Besides D81 it takes DMK (#552): raw MFM tracks, for disks a D81 can't hold (extra sectors, odd IDs, CRC errors). Writes go back into the DMK as they do into a D81.

| Address | Device |
|---|---|
| `$0000-$1FFF` | 8K RAM |
| `$2000-$3FFF` | reads `$FF` |
| `$4000-$5FFF` | 8520 CIA (16 registers, mirrored) |
| `$6000-$7FFF` | WD1772 (4 registers, mirrored; README-WD17XX) |
| `$8000-$FFFF` | the 32K DOS ROM |

| CIA port A | | CIA port B | |
|---|---|---|---|
| PA0 | side (0 = side 0) | PB0 | DATA in (1 = low) |
| PA1 | ready (0 = motor on and a disk in) | PB1 | DATA out |
| PA2 | motor (0 = on) | PB2 | CLK in |
| PA3-4 | device number jumpers | PB3 | CLK out |
| PA5 | power LED | PB4 | ATN acknowledge |
| PA6 | activity LED | PB5 | fast serial direction (1 = out) |
| PA7 | disk change (0 = changed; a step with a disk in clears it) | PB6 | write protect (0 = protected) |
| | | PB7 | ATN in |

DATA is pulled while the ATN acknowledge and ATN are both asserted (not the 1541's XOR). FLAG is ATN, and the CIA's IRQ is the CPU's only interrupt.

**The disk** is a D81 in the WD1772: 80 cylinders, two sides of ten 512-byte MFM sectors (FloppyDisk, README-WD17XX). Logical sectors 0-19 of a track are side 0's sectors 1-10, and 20-39 side 1's. The DOS sets PA0 low for side 0, which the real drive keeps on its head 1 (as the MEGA65's F011 finds). The controller's motor follows PA2. A D81 the controller wrote goes back to its file half a second after the last write, and on eject.

## The parallel cable

`drives Drive8 parallel on` (#552) fits VICE's standard parallel cable (as SpeedDOS, Dolphin DOS 2 and other parallel loaders use) between the C64's user port and a true 1541 or 1541-II. It does nothing in `dos` mode or on a 1571 or 1581.

| C64 | Drive |
|---|---|
| CIA2 port B (user port PB0-7) | VIA1 port A |
| CIA2 PC2 (pulsed by each `$DD01` read or write) | VIA1 CB1 |
| CIA2 FLAG | VIA1 CA2, in pulse mode (PCR `xxxx101x`: pulsed by each read or write of ORA `$1801`) |

The cable is the wired AND of what the two ports drive (an input floats high). The C64's side is time-stamped as its serial lines are, and its strobes reach CB1 one a cycle. The machine wires it through `iecWiring` `"parallelPort": {"device": "CIA2", "port": "B"}` (the C64 preset; not the C64 Ultimate's drives, nor the C128). Parallel loaders need their own drive ROMs (SpeedDOS, Dolphin DOS), which mmsim doesn't ship.

## Fast serial

The C128's fast serial reaches the true 1571 and 1581 a byte at a time, as mmsim's own drive does (`IecDrive`): a byte the computer's CIA shifts out goes into the drive's CIA while its direction is in, and a byte the drive's CIA shifts out goes to the computer while its direction is out. The bits on SRQ and DATA aren't modelled.

## The read circuit

The head turns the track's 1 cells into flux reversals at the density the track was written with. The read circuit is VICE's (`rotation.c`):

- **Clock.** The 16 MHz clock goes through UE7, which reloads with the speed zone (VIA2 PB5-6) and carries at 16. UE7's carry clocks UF4, and UF4's stage B shifts a bit in. The bit is 1 only at UF4's count 2, so a zone's bit is 4 × (16 − zone) clocks: 4 µs in zone 0, 3.25 µs in zone 3.
- **Clock recovery.** A flux reversal resets both counters. A track read a zone away from its own still reads; read further off, runs of 0s come out too long or too short and the sectors are lost.
- **Weak bits.** With no flux for 18-20 µs, the amplifier's noise starts giving random reversals, every 2-25 µs. Unformatted parts of a disk read as noise, as on a real drive.
- **Writing.** The same clock takes the bits of the byte from VIA2 PA. Written within 2 % of the track's density, each bit takes the next cell, as in VICE: an image's cells only approximate the bit rate, and a real disk has no grid for the bits to slip against (VICE `drive/format` times a track this way). Written in a wrong zone, each cell that passes under the head takes the last bit, so the track is written at the wrong density, as on a real drive.
- **Writing back.** Writes go back to a D64/D71 through a decoder that finds the SYNCs bit by bit, so a sector the drive rewrote is found wherever its write started.

## Not yet

- Fast serial at the bit level. VICE also moves it a byte at a time (`c128fastiec.c`, through the CIAs' `set_sdr`), so there is no bit-level reference.
- Flux images (SCP, HFE) for the 1571's and 1581's MFM disks.

## Tests

- `gcr_track_round_trip`: encoding and decoding GCR tracks.
- `p64_pulses_to_gcr_round_trip`: pulses at a GCR track's cell centres come back as its bits; files that aren't P64s are refused.
- `drive1541_error_map_job_codes`: a D64 with an error map; the DOS's read jobs return each error's code, and errors 22 and 23 still read the data.
- `via_t1_latch_reads_back`: the DOS loads T1 from its latch.
- `c64_true_drive_kernal_load`: a KERNAL `LOAD` from a D64 through the drive's DOS.
- `c64_true_1571_kernal_load`: a true 1571 loads from a D64 in 1541 mode; a file on a D71's side 1 fails in 1541 mode and loads after `U0>M1`, and a file saved then reaches the D71.
- `c64_true_1581_kernal_load`: a true 1581 loads from a D81, and a file saved reaches it.
- `drive1541_speed_zone_read_clock`: track 1 read in its own zone and a zone off gives its headers; two zones off, none.
- `drive1541_ii_model`: the 1541-II's ROM and its DOS's jobs.
- `drive1571_mfm_img`, `drive1571_mfm_imd`: the 1571's WD1770 reads an IMG's and an IMD's sectors under the stepper's head and VIA1 PA2's side, and a sector it writes reaches the file.
- `c64_true_1581_dmk`: a true 1581 loads from and saves to a DMK.
- `c64_parallel_cable_true_1541`: a byte each way over the parallel cable, with both handshakes.
- `c64u_true_drive_models`: the C64U's drive A in true mode becomes a 1581 when a D81 is mounted, and loads from it.
- `via_t1_counts_through_ffff_and_reloads`, `via_t2_eight_bit_mode`: the VIA timers.

VICE testprogs that pass: all of `drive/` and `vdrive/` in the list, and all of `general/fuxxortest`:
- `drive/viavarious` (19);
- `drive/1541-testsuite` (both disks), `defaults`, `diskid`, `format`, `iecdelay`, `inertia`;
- `drive/interrupts/timera`, `openbus`, `openbus2`, `rpm1`, `rpm2`, `rpm3`, `selftest`, `skew1`;
- `drive/scanner` 35, 40 and 42, from D64s (with and without error maps) and G64s;
- `drive/rpm` 1-3 from D64, G64 and P64, `drive/skew/skew2` (G64), `drive/hls-protection/hlstest` (G64);
- `vdrive/bustakeover`, `vdrive/sa-check`;
- `general/fuxxortest`, `test-fuxxored` included.

`drive/inertia` (Krill's drive-emu-check) is one that VICE fails ("EMU"): it steps out and back faster than the head can follow.

The VICE runner (README-C64 §2.15) uses the true drive for the list's `drive/`, `vdrive/` and `general/fuxxortest` programs. With `MMEMU_VICE_TRUEDRIVE=1` it uses it for every program. The list's G64 and P64 entries (`mountg64:`, `mountp64:`) run too: `hls-protection/hlstest`, `rpm1`-`rpm3` from both, `scanner35`/`40`/`42` and `skew2` (#364).
