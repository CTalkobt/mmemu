# CHANGELOG.md - mmsim (Multi-Machine Simulator)

All notable changes to this project will be documented in this file.

Version format: `MAJOR.MINOR.PATCH.GITHASH` (e.g., `0.4.0.abc1234`).
The canonical version is defined in the `VERSION` file at the repository root.

## [0.4.0] - Unreleased

### MEGA65: bank 5 restored at each reset (#574)

- A reset writes back what the machine loaded at power-on into bank 5 (the flash utility, `mflash.prg` or its stand-in, and the freezer), as it already did for the ROM at `$20000`. HYPPO's first-boot flag runs the flash utility at `$50000` again after a reset, so a program that had used bank 5 had its own data run instead of booting to READY.

### MEGA65: downwards DMA jobs (#576)

- An F018B (or F018A) DMA job that steps its source or destination down now goes down from the job's address. The second byte used to land 16 MB up, so an overlapping `memmove` copied from its last byte (cc45's `dma_mem.s45`) left all but one byte unchanged. As in gs4510.vhdl, the address wraps within its megabyte while it steps.

### Serial monitor: runs the machine and reports stops (#571), 28-bit addresses (#570)

- The serial monitor server runs the machine while the client lets it, as the MEGA65's monitor does: `T0` runs it (in real time unless `--speed max`), `T1`/`T2` stop it, a bare `T` steps one instruction. A breakpoint or write watch hit stops it and prints `!` and the registers, unprompted. `!` resets the machine. Each client starts with it stopped.
- An address with more than 4 hex digits is a 28-bit address on the machine's widest bus: on the MEGA65, `$FFD3xxx` reaches the I/O registers and `$0000D000` bank 0's RAM, as on the hardware's monitor. Four digits or fewer stay the CPU's view.

### True drives: the VIA shift register, the read clock (#552)

- **6522 shift register.** All eight ACR shift modes, after VICE `viacore.c`: in and out under T2, at phi2 and on CB1, and free-running out (the PET's CB2 sound mode). Reading or writing SR starts a byte, and eight bits set IFR bit 2.
- **The 1541/1571 read circuit** (VICE `rotation.c`):
  - The speed zone sets the read and write clock (UE7/UF4), and a flux reversal restarts it.
  - A track read two or more zones off its own loses its sectors.
  - With no flux for 18 µs, the amplifier's noise gives random bits.
- **The 1541-II** (`drives Drive8 type 1541-II`): the 1541 with its own ROM (251968-03, from the 1541 Ultimate's `roms/`).
- **1571 MFM disks:** IMG (IBM 160-360 KB, Kaypro II/4), IMD and DMK images go to its WD1770, under the head the 6522 steps. Writes go back into the file. **The 1581** takes DMK (raw MFM tracks) besides D81.
- **The parallel cable** (`drives Drive8 parallel on`, the C64): the user port to a true 1541's VIA1 port A, with PC2 on CB1 and CA2's handshake on FLAG, as VICE's standard cable. The CIA gains a PC output.
- **GUI:** the Drive Status pane chooses each Commodore drive's type and mode (mmsim DOS or True drive).
- **D64/D71 write-back** finds SYNCs bit by bit, so rewritten sectors are found wherever the drive's write began.

### C128: C64 cartridges, page pointers in C64 mode (#543), the light pen (#542)

- The light pen (#542): CIA1 PB4 low latches the VDC's R16/R17 and sets its status bit 6 (cleared by reading R16/R17), and the VIC-IIe's light pen.
- A C64 `.crt` plugs into the C128: EXROM/GAME show in MCR `$D505` (the KERNAL starts C64 mode at reset), C64 mode maps ROML/ROMH with the C64 PLA's 32 configurations, and I/O1/I/O2 reach the cartridge.
- In C64 mode the MMU's P0/P1 still move pages 0 and 1 (VICE `c128_mem_mmu_wrap_read`/`_store`).

### SID player: multi-SID, RSID environment, data under I/O (#555)

- Multi-SID tunes (v3/v4 `$7A`/`$7B`) get their second and third SIDs fitted at the header's addresses: the C64's `sid2` and new `sid3` slots (the SID's new `mix2` link; three SIDs at equal shares) or the C64 Ultimate's UltiSID 2 and socket 1.
- RSID tunes run after a reset and boot to READY, in VICE `psiddrv.a65`'s environment (CIA 1 at 60 Hz, acknowledging handlers, `$01` from init and the data's end, the song in A/X/Y and 780-782); BASIC RSIDs are RUN.
- Data loading into `$D000-$DFFF` goes into the RAM under the I/O area.

### Commodore datasette: winding, wobble and the motor (#549)

- Rewind and the new fast forward take time, at VICE's reel speeds (11-21 times playing speed), while the motor runs; `tape start` goes back at once.
- The motor takes 32000 cycles to start the tape and runs down for 32000 after the line drops (VICE `MOTOR_DELAY`).
- Playing speed wobbles by +/- 0.5% at 3 Hz (VICE's defaults; `tape wobble <percent> [hz]|off`).

### C128/1571: raw MFM images and variable sector sizes (#544)

- Raw `.img`/`.dsk` sector images of MFM disks, their geometry from their size (IBM 160/180/320/360 KB, Kaypro II/4), read and written back raw.
- ImageDisk tracks with variable sector sizes (size code `$FF` and its table).

### C64 and VIC-20: paddles (#553)

- A `paddles` device (the host mouse turns them) in the C64's `control1` and new `control2` slots and the VIC-20's new `control` slot; fire buttons on the joystick's left and right lines.
- C64: CIA1 PA6/PA7 choose which control port's pots the SID reads, as the 4066 switches do (both: the smaller count; neither: `$FF`); a 1351 mouse fits in port 2 too.
- VIC-20: the VIC's `$9008`/`$9009` read the paddles, `$FF` without.

### C64, C128: an REU and a cartridge on I/O2 (#557)

- Every device on the expansion port sees each read of `$DE00-$DFFF`; where an REU and a cartridge both drive it the bus has the AND of the two (VICE's I/O collision default). The C128 also gives every port device and the cartridge each write.

### C128: save the GMod2-C128 cartridge (#545)

- `cartsave` writes a GMod2-C128's flash back as a type 5 `.crt` and its M93C86 EEPROM beside it as `NAME.eeprom` (read back when it's plugged in); the cartridge reports unsaved changes as the C64's do.

### Plus/4, C16, C116: bank-switching cartridges and the internal C2 ROMs (#547)

- Magic Cart (`$FDFE`, raw 128 KB-2 MB or `.crt` type 1), Multi Cart (`$FDA0`, C1 low and high, raw 4 MB or type 2) and the 1MB Cartridge (`$FE00`, type 3), after VICE's `src/plus4/cart/`.
- A `c2` slot for the board's internal C2 ROM sockets (bank 3).

### Plus/4, C16, C116: RAM size (#548)

- A `ram` slot: 16K, 32K or 64K on any TED machine, repeating through the map as VICE's `RamSize`; a change powers the machine on.

### C64 and VIC-20: joysticks on the keyboard's column lines (#554)

- A joystick sharing the keyboard's column lines selects the columns it holds low (C64 port 2 on CIA1 port A; VIC-20 right on VIA2 PB7): keys held there show though the program selects none. `IPortDevice::addPull` gives a port device the other devices on its lines.

### PET: drives on units 9-15 (#550)

- `disk mount 9 <folder or image>` (up to 15) puts another drive on the IEEE-488 bus, each with its own folder or image and channels; `disk eject` takes it off again (unit 8 returns to the host folder).

### Commodore host folders: CBM file types (#551)

- The PET's drive and every `IecDrive` (C64, C128, VIC-20, Plus/4, C64U) read types from a host folder: `.prg`/`.seq`/`.usr` names (listed without the extension) and VICE's P00/S00/U00/R00 containers; other files stay PRG.
- OPEN's type letter picks among them (`64,FILE TYPE MISMATCH`); a write with no type is a SEQ on channels 2-14 (`NAME.seq`), a PRG on 0/1 (the plain name, as before). Scratch and rename go by CBM name.
- REL files as R00 containers: records written by `PRINT#`, positioned with `P`, read a record at a time; `50,RECORD NOT PRESENT`, `51,OVERFLOW IN RECORD`.
### Plus/4: the true 1541 answers (#546)

- The Plus/4's 7501 port drives the serial bus through the drive's CIA-port interface, so `drives Drive8 mode true` reaches the true 1541 as well as mmsim's DOS-level drive: `LOAD"$",8` and fast-loaders work through its own DOS ROM.
- 1541: VIA1 CA1 starts at the bus's ATN level at reset (`VIA6522::setCa1Level`), so the first ATN after power-on interrupts the drive even when the computer never asserted it before (the Plus/4; the C64 got away with it because its CIA starts with every line asserted).

### MEGA65: Amiga mouse, paddles, GeoRAM far writes, Ethernet debug (#558)

- The control ports pass through the core's input stage (`mouse_input.vhdl`, `Mega65MouseInput`): pots sampled every 514 NTSC phi and de-jittered; `$D61B` enables or assumes Amiga mouse translation per port (quadrature counted into 1351-style pots, the right button on POTX as up, the 6 s release timeout) and reads back `mouse_debug`.
- The `mouse` slot also fits an `amiga` mouse and `paddles` (the host mouse turns paddle X and Y; the buttons are their fires).
- GeoRAM: any 28-bit write to `$FFDxFFF`/`$FFDxFFE` latches the block/page (`write_long_byte`). The physical bus gives a write to each I/O window over an address until one takes it, and reads skip write-only windows.
- Ethernet: the raw RX capture (`$DE`/`$D0`) records the next frame's RX lines into a buffer; the bus monitor's ring arrests the CPU while a frame goes out (`cpu_arrest`; its stream frames are never sent, as in the VHDL); back-to-back frames start one inter-frame gap apart on the wire while the FSM files the last one, and one that starts too soon is rejected.

### C64 Ultimate: HTTPS in the HTTP target (#425)

- Built with OpenSSL (found with `pkg-config openssl`; optional), the HTTP target speaks TLS for `https://` URLs: TLS 1.2 or later, the server's certificate checked against the host's trusted ones and the URL's host name or address. A failed handshake or certificate answers `503 SERVICE UNAVAILABLE`. This goes beyond the firmware, which sends plain HTTP to port 443; without OpenSSL, mmsim does the same.
- Test: `u64_cmdif_http_tls` (a TLS server on the loopback with a certificate made by the test).

### C64 Ultimate: the command interface's HTTP target (#425)

- Command target 6 is the HTTP target (`http_target.cc`): 16 header and 16 body handles, headers from URLs, the JSON body builder (ints, booleans, strings, objects, arrays, encoded values, paths with `%n`/`[n]` indexes, query, move, remove), binary and URL encoded bodies, and object and raw exchanges, with the firmware's statuses.
- Exchanges run on a worker thread over the host's network (`uci network on`); the response parser follows the firmware's (status line, Content-Length or chunked or until close, interim responses passed over). As in the firmware, `https://` only selects port 443.
- Tests: `u64_cmdif_http_builder`, `u64_cmdif_http_exchange`.

### C64 Ultimate: the Software IEC drive and target (#425)

- The `c64u` machine has the Ultimate's Software IEC drive: a third serial-bus drive (`SoftIEC`) serving a host folder, in the firmware's three modes: UCI only (the default), on (on the bus too, unit 11) and off. `uci softiec uci|on|off`, `uci softiec folder <dir>`, `uci softiec unit <8-30>`.
- `$DF1B` gives the drive's number (31 with it off), as `announce_kernal_device` does.
- Command target 5 is the Software IEC target (`softiec_target.cc`): IDENTIFY, LOAD_SU and LOAD_EX (with verify) into the C64's memory, SAVE, OPEN, CLOSE, CHKIN (read ahead in parts, the unread bytes kept after an abort) and CHKOUT, with the firmware's one-byte statuses.
- The command interface tells a target how many reply bytes the C64 read when it aborts (`abort_offset`), and moves DMA bytes through the bus the C64's own accesses use.
- `IecDrive`'s unit goes up to 30 in dos mode (8-11 for a true drive).
- Tests: `u64_cmdif_softiec`, `c64u_software_iec`.

### Stereo sound on the Game Boy, SNES, X16 and Atari (#425)

- Game Boy: the APU's stereo output (NR50/NR51) goes to the host as stereo frames, each side through its own DC blocker, instead of being mixed to mono.
- SNES: the S-DSP's stereo output, with the MSU-1 and the Super Game Boy mixed into each side.
- X16: VERA's output (the PSG voices' left/right bits, stereo PCM and the YM2151's two outputs) as stereo; it was already mixed in stereo and averaged at the end.
- Atari: with the `pokey2` slot's second POKEY, the first plays on the left and the second on the right (they were mixed to mono at half level). POKEY always gives stereo frames, so fitting the second chip doesn't change the audio stream.
- A centred source keeps its old mono level on each side. The GUI plays these in stereo, and `recordaudio` and MCP write stereo WAVs.
- Tests: panning checks in `gameboy_machine_screen_sound_joypad` (NR51), `snes_dsp_voice` (VOL R = 0), `vera_psg_voice_produces_sound` (left only) and the Atari second-POKEY test (right only).

### C64 Ultimate: the command interface's network target (#425)

- Target 3 of the command interface is now the Ultimate's network target (`network_target.cc`), on the host's own sockets: identify, interface count, MAC and IP address, OPEN_TCP, OPEN_UDP, OPEN_UDP_LOCAL, CLOSE, READ, WRITE, SEND_TO, RECV_FROM and SET_PEER, with the firmware's replies, statuses and (newlib) error numbers.
- Off by default: `uci network on` (or the `UCI` device's `network` option) lets a program reach the host's network. The interface the program sees is the host's first IPv4 interface that is up.
- Reads never wait. One longer than a reply block comes in several parts (data more), with the status on the last. A C64 reset closes the program's sockets.
- The command interface can now defer a reply: socket commands run on a worker thread, as on the Ultimate, and the state reads Command Busy until they finish.
- Tests: `u64_cmdif_network_identity`, `u64_cmdif_network_tcp`, `u64_cmdif_network_udp` (against TCP and UDP servers on the loopback).

### True 1571 and 1581 drives (#425)

- `Drive1541` is now a true 1571 or 1581 too (`setModel`), wired as the C64 Ultimate's FPGA drives (`cpu_part_1571.vhd`, `cpu_part_1581.vhd`). The 1571 has the 1541's VIAs and head plus a 6526 CIA and a WD1770, 2 MHz through VIA1 PA5, side select and a byte-ready latch on VIA1 port A, and both sides of a disk. The 1581 has 8K of RAM, an 8520 CIA and a WD1772 at 2 MHz. The drive now counts half microseconds, so it can run at 1 or 2 MHz; the 1541's timing is unchanged.
- ROMs: `roms/c64/dos1571.bin` (310654-05) and `dos1581.bin` (318045-02), the Ultimate's own and the CBM archive's (funet.fi, zimmers.net).
- Images: D71 and G71 on the 1571, with side 1's headers numbered 36-70; D81 on the 1581. A D71's tracks go back to the file as a D64's do; a D81 half a second after the controller last wrote, and on eject.
- `IecDrive`'s true mode is now a true drive of its type: `drives a type 1581` in true mode loads the 1581's ROM, and mounting a D81 or D71 makes the drive a 1581 or 1571, as the Ultimate's drives do. Ultimate DOS mounts any of D64, D71, D81, G64 and G71 on a true drive. The C128's fast serial bytes reach the true drive's CIA.
- WD17xx: new variants WD1770 and WD1772 (no READY input; motor-on output in status bit 7; 6 turns of spin-up with h clear; MO off after 9 idle turns; the 1772's 2/3 ms step rates; no side compare). FloppyDisk reads and writes D81 images (80 x 2 x 10 x 512 MFM).
- GCR: `encodeTrack`/`decodeTrack` take the track number the headers carry.
- Tests: `c64_true_1571_kernal_load` (1541 mode from a D64; a D71's side 1 after `U0>M1`, and a save back into it), `c64_true_1581_kernal_load` (load and save on a D81), `c64u_true_drive_models`, `wd1772_motor_on_and_spin_up`, `floppy_d81_round_trip`.

### `run ready` by BASIC's main loop (#531)

- `run ready` now stops when the PC reaches the entry BASIC's main-loop vector (IMAIN, `$0302`) holds, after the program has left it, then runs on until the prompt shows. This works on the C64, VIC-20, C128, Plus/4 and MEGA65; a JSON machine names the vector with `readyPrompt.mainVector`. Before, it scanned the screen for `READY.`, which went wrong both ways: a program that printed `READY.` itself was stopped early, and one that ended on a bitmap screen ran to the step limit. The PET has no such vector and still scans the screen.

### Headless program runs (#522, #523)

- `run ready [n]` runs until the machine is back at BASIC's READY. after the program has left it (a program RUN from READY that returns), as xemu's `-prgexit`; `n` caps the steps. Before, `run` stopped only at a step count, a breakpoint or the CPU's own program end (for the 45GS02 the halt line), so a script had to guess how long a program takes.
- `--run` runs a BASIC program that way, then reads the commands on stdin; before, it ran without end and the piped commands were never read. `--steps n` caps it. `--screenshot file.png` and `--dumpmem file` (chip RAM `$00000-$5FFFF` through the physical bus, xemu's layout) are written when the run stops, then the CLI exits.
- Fixed: `run`'s step counter was an `int`: past 2^31 steps it overflowed and printed a status line every step. It and the step count (`run n`) are 64 bits now.
- Test: `cli_run_until_ready`.

### C64 cartridges (#425)

- The C64 and C64 Ultimate take banked cartridges, following the Ultimate's cartridge logic (`all_carts_v5.vhd`) and CRT loader (`c64_crt.cc`): Normal (8 KB, 16 KB, Ultimax), Simons' BASIC, Ocean type 1, Super Games, Epyx Fastload, Westermann, C64 Game System, Zaxxon, Magic Desk/Domark/HES, COMAL 80, EasyFlash, Pagefox, Blackbox V3/V4/V8/V9 and Megabyter. Before, only plain ROM cartridges loaded.
- `IOHandler::setCartridge(IC64Cartridge*)` replaces `setCartridgePort`. The PLA reads ROML/ROMH through the cartridge, so bank switches and access-driven changes take effect at once. The cartridge sees every write to $8000-$BFFF.
- The CHIP layout follows the firmware: bank × 16 KB, with the mode from the header's lines (it used to be guessed from the chips, as VICE does).
- Fixed: attaching a cartridge over another left the first one plugged in.
- VICE's `supergames` and `pagefox` (godot, writeram) cartridge tests pass.
- Freezer cartridges: Action Replay, Atomic Power/Nordic Power, Retro Replay/Nordic Replay, Final Cartridge I and III, Super Snapshot 5 and KCS Power Cartridge, after `all_carts_v5.vhd` and `freezer.vhd`. `freeze` (CLI), Control > Freeze Cartridge (GUI) and MCP `freeze_cartridge` press the button: NMI (and IRQ), then Ultimax ROM from the CPU's vector fetch (`ICore::setVectorPullHook`, the 6502's `m_onVectorPull`). The C64 JSON's interrupt managers gain `cartridge_irq`/`cartridge_nmi`, reachable through `MachineDescriptor::signalLines`.
- `IC64Cartridge::romWrite` returns true when the cartridge takes the write from the C64's RAM (Atomic Power's RAM at $A000); `IC64Cartridge::ramRead` lets a cartridge drive the bus over the C64's RAM at $8000 (the Action Replay in mode $22).
- Where a real Retro Replay differs from the Ultimate (32 KB of RAM, its banking, ROML writes only in Ultimax mode, the `$DE00` read with the REU compatible mapping), mmsim follows the real one.
- Fixed: a write to `$DE00-$DFFF` with a cartridge plugged in also wrote the C64's RAM underneath.
- VICE's `nordicpower` (12 CRTs, 7 programs), `aracidtest` (20) and `retroreplay` (3) cartridge tests pass.
- GMod2 (with its M93C86 EEPROM after `microwire_eeprom.vhd`, loaded from the CRT's `$DE00` chip), Magic Desk Plus (128 banks, the `$DF00` window onto SRAM/EEPROM, its store from `.sram`/`.eeprom` files beside the CRT), Kingsoft Business Basic and EXOS. The PLA asks the cartridge for a per-access Ultimax (`IC64Cartridge::dynamicUltimax`/`ultimaxAt`, Business Basic) and for the KERNAL (`kernalRead`, EXOS).
- Saving cartridges, as the Ultimate's Save Cartridge: `cartsave [file]` (CLI), Control > Save Cartridge... (GUI), MCP `save_cartridge` (97 tools). The `.crt` gets an EasyFlash's flash and a GMod2's EEPROM as they are now; a Magic Desk Plus's store goes to `.sram`/`.eeprom` beside it. Files are written under temporary names first. `ICartridgeHandler::save()`/`unsaved()`; ejecting or replacing a cartridge with unsaved changes warns, and the GUI asks whether to save.
- EasyFlash: the image's EAPI is replaced by the Ultimate's (`eapi.tas`, writing the flash through `$DE09`) and put back when saving; the banks are copied through 1 MB of flash (`auto_mirror`), so each keeps what is written to it.
- Tests: `c64_easyflash_saves`, `c64u_easyflash_saves` (a program writes the flash through the EAPI; the save and a reload), `c64_cart_store_saves`.
- The Ultimate's I/O beside a cartridge, after `configure_cart`: a type that has no room for them switches off the REU/GeoRAM and the command interface (`IC64Cartridge::ioProhibit`/`ioRequire`, the firmware's prohibit/require bits). An EasyFlash moves the command interface to `$DE18-$DE1F` and switches it on.
- `IORegistry::setWriteBroadcast`: with a cartridge plugged in, writes to `$DE00-$DFFF` reach every device, as on the bus. Fixed: the cartridge took every write there, so an REU beside any cartridge never saw its registers.
- Tests: `c64u_cartridge_io_rules`, `c64_reu_beside_cartridge`.

### Stereo audio (#425)

- `IAudioOutput::channels()`: a device says whether its samples are mono or stereo frames (L, R). The GUI opens ALSA with that many channels, and the CLI's `recordaudio` and MCP's audio recording write that many. Before, they guessed from the device's name or assumed mono.
- Fixed: the MEGA65's SIDs (`SidPair`), already stereo frames, played in the GUI as a mono stream, an octave low with half the samples dropped, and `recordaudio` wrote them into a mono WAV.
- The C64 Ultimate's SID mixer is stereo, with the firmware's pan law and pan settings (`sids ultisid1pan left5` ...; sockets default to left 3 / right 3, UltiSIDs to centre).

### C64 Ultimate: drives A and B (#425)

- The `c64u` machine has the Ultimate's two drives: A (on, unit 8) and B (off, unit 9), both on the serial bus. `IecDrive` gains the options `unit` (8-11), `power` and `type` (1541/1571/1581, set by the mounted image as the firmware does); the CLI's `drives` command lists and sets them.
- Ultimate DOS's mount, unmount and swap disk commands act on them, as `c1541.cc` does.
- Machine JSON: `iecWiring` takes `"devices"`, several drives on one bus (a wired AND).
- Ultimate DOS enters D64, D71 and D81 images as directories, as the firmware's file manager does: the disk's name as a volume entry, files under their FAT names (`HELLO.prg`), read, written back on close, stat'd, deleted, renamed and copied in and out.
- Each drive can be a true 1541 (`drives a mode true`, option `mode`): `Drive1541`, with its 6502 and DOS ROM, answers in place of mmsim's own drive, so fast loaders, copy protection and G64 images work. Ultimate DOS mounts G64 on it. `Drive1541` refuses a folder instead of throwing.

### C64 Ultimate: its command interface (#425)

- The `c64u` machine's Ultimate Command Interface (`u64_cmdif` device) at `$DF1B`-`$DF1F`, from the firmware's `command_protocol.vhd` and `command_intf.cc`: the registers, queues, states, error and IRQ. Off by default, as in the firmware; CLI `uci on`.
- Ultimate DOS (targets 1 and 2, `dos.cc`) on a host directory seen as `/Usb0/` (CLI `uci root <dir>`): files, directories, load/save REU, the clock. The control target (4): identify and hardware info.
- The Ultimate's REU leaves `$DF18`-`$DF1F` writes to the command interface.

### C64 Ultimate: its REU and GeoRAM (#425)

- The `c64u` machine's `port` slot fits the Ultimate's REU and GeoRAM (`"settings": {"model": "ultimate"}`, from the firmware's `reu.vhd` and `all_carts_v5.vhd`), 128K-16M, default 2M. The REU decodes only `$DF00`-`$DF1F`, masks its address to the size, starts a cycle late, stops a verify on the differing byte and drops its IRQ with the mask. The GeoRAM takes the REU's sizes and uses `$DFFE` bits 6-7 above 4M.
- Machine JSON: an expansion device's `"settings"` are set on it before its option.

### C64 Ultimate: its SIDs (#425)

- The `c64u` machine's SIDs (`u64_sids` device): two sockets and two UltiSIDs at the firmware's addresses (`$D400`-`$D7E0`, `$DE00`-`$DFE0`, or unmapped), its range splits (up to 4 SIDs per UltiSID, 8 in all; a dual SID in a socket), auto address mirroring, the UltiSID filter curves and the mixer's volumes, as in the Ultimate firmware's `u64_config.cc`. Options in the machine's JSON and the CLI's `sids` command; the SID scope shows each playing SID.
- The mixer's output is mono (the front ends play one channel), so its panning isn't heard.

### C64 Ultimate: the `c64u` machine with its turbo (#425)

- A new machine, `c64u` (Commodore 64 Ultimate), under Commodore: the C64 with the C64U's additions, starting as the firmware does (turbo off, so it runs cycle for cycle as the `c64`). Documentation: `doc/README-C64U.md`.
- Its turbo (`u64_turbo` device, from the Ultimate's documentation and firmware): the CPU at 1-64 MHz against the phi clock, with or without bad lines; the menu's Turbo Control (off, manual, registers, enable-bit) as device options and the CLI's `turbo` command; `$D031` speed and bad lines, `$D030` enable bit, `$D07A`/`$D07B` SuperCPU speed selects.
- The C64's scheduler takes a CPU clock ratio from a device (`ICpuClockRatio`): its CPU cycles per phi cycle and whether the CPU waits for BA. Machines without one are unchanged; with one, `deviceCycles()` counts phi cycles for pacing.

### MEGA65: the scheduler step keeps its speed state (#490)

- The step derives the CPU speed, the instruction timing, SLIEN and its clock ratios only when one of their inputs changes (hypervisor, force_fast, CAPS LOCK, the speed select bits, `$D710`, warp or the phi clock), not every instruction. Timing is unchanged (the same cycles, clocks and PCs as before); about 2% fewer host instructions at the READY prompt.

### MEGA65: I/O at its physical addresses, DMA line drawing from mid-card (#512)

- `$FFD0000-$FFD3FFF` is the I/O (gs4510.vhdl), in the mode bits 13-12 give: `$FFD0xxx` C64, `$FFD1xxx` C65, `$FFD2xxx` Ethernet, `$FFD3xxx` MEGA65, whatever `$D02F`, `$01` or MAP select (the CPU's own mode is kept). A far store or a DMA job without the I/O flag now reaches the palette at `$FFD3100` and the other registers; they went to RAM, so a program that loads its palette that way (cc45's `dma_copy_far(0xFFD3100, ...)`) showed the default colours.
- The F018 DMA's line drawing mode checks the 8x8 card boundaries on the whole address, the job's start included, and before the step (gs4510.vhdl): a row starting at x = 6 of a card moves to the next card after two pixels, not eight, and a Y step leaves a card after its row 7 (it left after row 6, as in xemu). Spans drawn from mid-card landed in the wrong columns.
- VELOCITY 65 (a cc45 road racer that draws with both) now looks as it does in xemu and on a MEGA65: its colours, and its road, signs and cars without ghosting.

### Devices ticked only when needed (#490)

- `IORegistry` takes a device off its tick list while it has nothing to do (`IOHandler::setTickNeeded(false)`) or until its next event (`parkTicksFor(n)`). It counts the cycles the device misses and hands them over in one tick before any read or write of it, when the device asks again (a register write, the host starting something) or when the event is due, so timers and IRQs land in the same instruction as before. A peek doesn't catch a device up; the CIA works out its timers' counts for one (`ticksOwed()`).
- MEGA65: the F018 DMA (between jobs), math unit (its counters), Ethernet (idle), keyboard (nothing to type), buffered UARTs (inactive), I/O stub (no key held), the CIAs (between timer and TOD events) and the SIDs (1024 cycles at a time) park; devices whose tick does nothing aren't ticked. The VIC-IV's speed bits are read inline.
- The MEGA65 at READY (40.5 MHz, no debugger) runs 13.7% fewer instructions (40.5 G against 47.0 G for 3 s).

### Debugger: execution history for a front end to read in bulk (#490)

- `DebugContext::history()` records every instruction (40-byte records: CPU cycles and the device clock, CPU and physical PC, A X Y Z B P SP, length, first 4 bytes, call/return/BRK/taken flags, and the interrupt that started a handler) every memory write the debugger's buses report (24-byte records: instruction sequence number, device clock, address, before/after, CPU or physical bus) and every memory map change (the map before it, for reverse steps). Three rings with rising sequence numbers, a dropped count and bulk reads of up to two spans. Off by default. For m65ide's recorder, so it no longer has to observe every instruction. See doc/README-EXECUTION-HISTORY.md.
- `DebugContext::setTraceEnabled(false)` turns off the debugger's own trace (and reverse step) for a front end that keeps the history instead. With the trace off and the history on and read every frame, the MEGA65 at READY with a debugger costs about 6% more than with the trace alone (18.3 G against 17.3 G cycles for 3 s).
- New interfaces: `ExecutionObserver::onInterrupt` (IRQ, NMI, trap; the 45GS02 reports them), `ICore::snapshotRegs` (the 45GS02 has it), `IMapController::physGeneration` (MapMmu's page-cache generation, so the history keeps a page's physical address), `ExecutionObserver::onMapChange` (MapMmu), `MachineDescriptor::deviceCycleCounter` and `rasterPosition` (the MEGA65's phi clock and VIC-IV raster, to place a stamp on a raster line).
- Benchmark options `MMSIM_BENCH_HISTORY` and `MMSIM_BENCH_NOTRACE`.

### Debugger: less work per instruction (#490)

- With a debugger attached, the MEGA65 at the READY prompt at 40.5 MHz takes about 5% fewer CPU cycles (`perf stat`: 17.9 G to 17.1 G for 3 s emulated; about 75% of real time to about 81%) and 5% fewer instructions. Without a debugger nothing changes.
- The 45GS02's per-step decode copies an instruction that lies inside a fast-read page in one go, and picks its branch or call target without a branch on the opcode. `step()` reuses one `DisasmEntry` instead of building and freeing its three strings on every instruction.
- `DebugContext::onStep` copies the decoded bytes into the trace at a fixed size, and its read-watch and stack-trace checks are inline (most instructions touch no stack). The trace ring moves on without a division, and a trace entry keeps what a step writes in its first cache lines.
- The remaining cost (about 4 G cycles of the 17 G) is spread over the decode, the trace entry and the extra branches; there is no single hot spot left.

### MEGA65: faster with a debugger attached (#490)

- With a debugger attached, as m65ide attaches one, the MEGA65 at the READY prompt at 40.5 MHz went from about 64% of real time to about 80% (without one, 111% to 119%). Nothing about emulated timing changes.
- The debugger says when it has nothing to do on a read (`ExecutionObserver::readsWanted`: no read watchpoints, heatmap or forwarding observers), worked out before each instruction. The 45GS02 then keeps its fast read path, and MapMmu and the memory buses skip the call. A read watchpoint added while running stops at the next read, as before.
- The debugger's view of each instruction classifies the opcode from a table built once; the trace buffer's new entry is inline.
- An idle SID envelope's skip is one step: the rate LFSR's cycle has a fixed length, so it takes the span modulo that length (it looped once a period, with two divisions each time). Audio DMA keeps its busy flag up to date instead of looking at its four channels after every instruction, and the MEGA65 no longer ticks the audio mixer, whose tick does nothing.
- The 45GS02's cycle count takes a short path for unprefixed instructions at 40.5 MHz.

### VIC-II: the invalid modes are black

- ECM with BMM, MCM or both is an invalid mode. The C64, C128 and other VIC-II machines drew ECM+BMM as ECM text in colour, and ECM+MCM as multicolour text in colour. A real VIC-II draws the display window black in all three, while the graphics still decode: their foreground covers sprites behind the background and collides with sprites.
- In bitmap mode, ECM now holds address lines 9 and 10 low, as it already did for the character code, for both the picture and the collisions. The MEGA65's VIC-IV doesn't do this (viciv.vhdl), and its invalid modes paint palette entry 0.

### MEGA65: resolvePhysical caches its answer per page (#500)

- `MapMmu::resolvePhysical` (the physical address an instruction fetch reads, used by physical breakpoints, the F018 DMA and m65ide's recorder on every instruction) went through the bank controller's ROM resolver and the MAP each time. ROM banks and MAP blocks are whole pages, so it now keeps one answer a page until `invalidateFastPages()`, which everything that changes the mapping already calls. Entries carry a generation, so one computed on another thread just before a change is never used after it. A lookup takes 3.5 ns instead of 11.6 ns; a test compares it with the uncached answer at every instruction through a HYPPO boot.

### Buses: separate read and write observers (#501)

- A bus had one observer for reads and writes, so a client that only needs writes (m65ide's recorder) sat in every read just to forward it. `IBus::setObservers(reads, writes)` gives each its own observer (either may be null); `setObserver()` still sets one for both, `getObserver()` returns the write observer and `getReadObserver()` the read one. Every bus's read path, the 45GS02's fast reads and the Game Boy's access hook follow the read observer.

### GDB: qMmemuFrame and qMmemuSymbols fixes (#498, #499)

- `qMmemuFrame` read SP from core register 3, which is Z on the 45GS02; it answered `0x00` with SP at `$BEFF`. It now reads the core's stack pointer register at its full width (SPH included on the 45GS02). `frameSize` is the bytes in use on SP's page instead of a constant 256.
- `qMmemuSymbols` JSON-escapes labels (a `"` or `\` broke the reply) and honours its pattern: empty for all, a glob with `*` or `?`, otherwise a substring, ignoring case. `qMmemuVariables` escapes names too.

### GDB: the picture over GDB (#497)

- `qMmemuVideo[:<frame>]` snapshots the machine's video output and replies with its size and frame number; `qXfer:mmemu-video:read::<offset>,<length>` sends the RGB bytes in qXfer chunks. A client that passes the frame it already has gets `"unchanged":true` and no new snapshot while no frame has finished. Advertised as `mmemu-video+`. For m65ide's GDB target, whose MEGA65 pane could only rebuild BASIC's text screen.
- `IVideoOutput::videoFrameNumber()`: the frames a chip has finished (the VIC-II, VIC-III and VIC-IV count them; 0 for chips that don't).

### VIC-IV: inspection reports the palette banks it draws with (#494)

- `IVideoInspect::paletteColor()` on the VIC-IV gave palette bank 0. At the BASIC 65 prompt that holds the C64 colours while the screen is drawn from the system palette, so debuggers (the graphics view, m65ide's Graphics tab and sprite editor) showed colours the machine doesn't. It now gives the bank `$D070` BTPALSEL draws text, bitmaps and the border with, colours 0-15 as the VHDL picks them (bank 3 without PALROM), locked or not (locked mode is drawn by the VIC-IV, #491).
- New `paletteBankCount()` and `paletteColorInBank(index, bank)`; `SpriteInfo::paletteBank` (SPRPALSEL) and `CharsetInfo::paletteBank`/`altPaletteBank` (BTPALSEL, ABTPALSEL). The graphics view colours sprites from their bank.

### MEGA65: locked (C64) mode is drawn by the VIC-IV (#491)

- viciv.vhdl draws with the same pipeline in every I/O mode: the knock at `$D02F` only chooses which registers a program sees. Locked mode was drawn by the VIC-II renderer, doubled; it now goes through the VIC-IV renderer like the other modes: the raster buffer, the VIC-IV's sprites, its pixel sources and the render thread, from the pointers and geometry the hot registers derive from `$D011`/`$D016`/`$D018` and `$DD00`.
- For the VIC-II's modes (text, multicolour, ECM, both bitmaps, scrolling, 38 columns, 24 rows, blanking, sprites, another `$DD00` bank) the picture is the VIC-II renderer's, pixel for pixel; a test compares them.
- Where they differ the VHDL wins: colours come from the VIC-IV palette (0-15 from bank 3 without PALROM; the ROM's GO64 writes the C64 colours there, an older ROM leaves the C65's), glyphs from CHARPTR's full address (a pointer left above 64 KB reads RAM there, not the character ROM), and an illegal mode (ECM with multicolour or bitmap) paints palette entry 0, not the screen colour.
- CHARY16 (`$D07A` bit 4, cc45 #902) is modelled: in V200 the repeated physical line of a character line reads the character ROM's second 2 KB (the first line its first 2 KB), and in 16-bit text shows the glyph after a full-colour one, as viciv.vhdl's `charaddress` and FetchCharHighByte do.

### Debugger: a debugger attached costs less on every instruction (#490)

- With a debugger attached (the IDE always has one) every instruction is decoded for it and every memory access reported to it. On the MEGA65 at its READY prompt at 40.5 MHz this took real time from 99% to 39% on the test host; it now takes it to about 64% (3 emulated seconds: 29.1 to 17.9 billion host cycles, 96.9 to 63.9 billion instructions). Without a debugger nothing changes.
- The 45GS02 decodes the instruction for the debugger from its fast-read table (plain RAM and ROM pages) instead of peeking each byte through the MAP unit, I/O dispatch and the bank controller. A test boots two machines to READY, one with the table off, and every decoded entry must be the same.
- `DebugContext` looks up the global observer list once, checks for read, write and execution breakpoints before calling into the breakpoint list, checks the KERNAL/BASIC call logs' level before calling their monitors, and keeps the register indices its stack trace needs; the rare paths (a breakpoint hit, forwarding to global observers) are out of line, so the per-access hooks need no stack frame.
- A benchmark, run only when asked: `MMSIM_BENCH=3 bin/mmemu-test "*bench_real_time*"` (`MMSIM_BENCH_DEBUG=1` attaches a debugger) prints how much of real time the MEGA65 runs at its READY prompt with the screen watched.

### Plugins: the binary's own lib directory comes first

- Plugins were looked up in `./lib` first, relative to the working directory, so `bin/mmemu-cli` started from another directory loaded the older copies in `~/.local/lib/mmsim/plugins` instead of its own (one of them crashed the CLI with "malloc(): invalid size"). The CLI, GUI and MCP server now search `../lib` beside the running binary first, when it holds mmsim plugins, then `./lib` and the installed directories as before.

### MEGA65: the VIC-IV draws its live frames on a render thread

- While something shows the screen the VIC-IV draws each raster line as it starts. The emulation thread still reads everything the line needs from memory then (the raster buffer's fetch and paint, the sprites' rows, the registers and the palette), so the frames are the same; a second VIC-IV on a thread of its own turns that into pixels: the background, the text read out of the raster buffer, alpha, sprites and pixel sources. A frame is shown once the thread has drawn all its lines. Bitplanes are still drawn on the emulation thread (and, until #491, the VIC-II personality). `MMSIM_VIC4_RENDER_THREAD=0` turns the thread off.
- `renderTextModes` is split into the fetch (`fetchTextLine`) and the display (`textFill`, `composeTextLine`); sprites take their rows from the job (`fetchSprites`). The VIC-III counts palette changes, so a job carries the palette as its line saw it.
- A test draws four frames of text and sprites with palette, memory and register changes during them, threaded and not: every pixel and pixel source is the same. The VIC-IV and MEGA65 tests run clean under ThreadSanitizer.
- In the m65ide benchmark max speed goes from 330% to 380% (raster-asm) and 512% to 628% (hello-c), with pixel sources 222% to 297% and 314% to 438%; real time, held by the CPU, is unchanged.

### Debugger: breakpoint checks and fast reads while the bus is observed (#480, #482)

- Breakpoint checks return at once when no breakpoint of their type exists (the list counts read and write watchpoints as it counts exec breakpoints), and a physical breakpoint's address is resolved once a check rather than once per breakpoint.
- MEGA65: the CPU's fast page reads no longer stop when a debugger observes the CPU bus or the physical bus. A fast read tells the observers what the slow path would: the physical bus's observer at the RAM's physical address (not for a ROM page, which the slow path takes from the bank controller), then the CPU bus's. The resolver reports which pages are RAM. A test boots two machines to READY, one without fast reads, and compares every read the observers see.
- The bank controller's ROM lookup returns before the `$D030` query below `$8000` and in `$D000-$DFFF`, and the query reads the VIC-IV's register directly rather than through `ioPeek`.
- In the m65ide benchmark real time goes from 38% to 47% (raster-asm) and from 22% to 31% (hello-c).

### MEGA65: idle devices cost less every cycle (#483)

- The VIC-II's sprite DMA lookup (`sprDma0In`, asked several times a cycle and once a pixel by the collision check) tried each of the eight sprites with a modulo; it is now one subtraction.
- The Ethernet controller syncs its 50 MHz clock only while something is pending (a frame in or out, an MIIM access, a beacon, a TAP or NAT link). Every register access and host frame syncs first, so the controller behaves the same.
- The machine skips working out the CPU's free chip-RAM clocks for the audio DMA while no channel is enabled and no fetch is waiting.
- In the m65ide benchmark (raster-asm), mmsim alone runs about 37% faster at max speed, and real time goes from 35% to 38%.

### MEGA65: the VIC-IV live renderer keeps its palette and character line map (#481)

- With the screen live the VIC-IV renders each raster line as it starts, and every line rebuilt the character line map for the whole frame and turned every pixel's palette entry into RGBA through a call into the VIC-III plugin. The VIC-III now keeps each palette entry as RGBA, updated on a `$D100`-`$D3FF` write, and the VIC-IV rebuilds the line map only when TEXTYPOS, the row count or CHRYSCL changes. In the m65ide benchmark (raster-asm) mmsim alone runs about 5% faster.

### MEGA65: the VIC-IV raster buffer's halves and raster time; `$FFFF` ends a CHR16 text row (#467 follow-up)

- The raster buffer has two halves, as in viciv.vhdl: each physical line is painted into one while the other is shown. A pixel that no cell paints keeps what that half held two lines earlier, where it used to show the screen colour. Pixels past the last one painted still show the screen colour. The buffer starts each frame with the screen colour; on the hardware it holds what the lines above the text painted.
- A line has until the next line's fetch starts to paint: 2592 clocks of the 81 MHz pixel clock in PAL (864 pixels at 27 MHz), 2574 in NTSC. Clocks are counted as the fetch and paint state machines spend them. Each cell takes 7 fetch clocks, 8 with CHR16, plus 8 for a full-colour glyph's bytes. It then waits for the paint of the cell before: 1 pixel a clock, plus 2 or 3 clocks around it. So a CHR16 mono cell takes 12 clocks, a full-colour one 16, a 16-pixel NCM one 19 and a GOTOX 8. The first line of a character row also fetches the screen row first, a clock per byte. Whatever isn't painted when the time runs out is lost. Before, a line could paint any number of cells.
- `$FFFF` in a CHR16 text row ends the row: viciv.vhdl's FetchTextCell marks the line short and PaintMemWait3 ends it, so the cell isn't painted. The next row starts right after the `$FFFF` cell, not LINESTEP on (`row_advance`). This undoes the unreleased #475 change, which read only the screen-row fetch's empty `$FFFF` case and missed FetchTextCell. xemu has the check compiled out (`#if 0`), but the VHDL decides. To show the layers to the right edge, put a cell after the closing GOTOX (it paints off the edge), then `$FFFF`.
- Not modelled: the rest of a glyph that was cut off mid-paint (the hardware paints it at the start of the next line), the sprite fetch that a long line delays, and glyphs fetched from HyperRAM.

### 45GS02: the interrupt window from a table (#479)

- `noteInterruptWindow` searched three opcode lists (about 120 compares) on every instruction, about a fifth of the MEGA65's time at real speed. A 256-entry table built from the same lists gives the same result; the m65ide benchmark's real-time setting went from 27% to 32% of real speed.

### GDB: MEGA65 physical breakpoints see ROM banked in by `$01` and `$D030` (#443 follow-up)

- A physical breakpoint (`Z0` with bit 31 set) compares the address the instruction is fetched from, which used to come from the MAP registers alone. It now also follows the ROM that the CPU port (`$01`) and `$D030` bank in, as gs4510.vhdl resolves reads: the KERNAL at `$2E000`, BASIC at `$2A000` and the character ROM at `$2D000`; `$D030` puts `$28000`, `$2A000`, `$2C000` and `$2E000` at `$8000`-`$FFFF`. A MAP'd block still wins. While the hypervisor runs, `$8000`-`$BFFF` is its memory at `$FFF8000`. So a breakpoint on the RAM at `$E123` no longer fires while the KERNAL ROM is there, and one on `$2E123` does. The CLI's logical-address memory view and a DMA list read through the CPU's MAP use the same addresses.

### MEGA65: VIC-IV bitplanes and the character set pointer, from the VHDL

- Bitplanes (bitplanes.vhdl): the pixel starts as the border colour and planes 0-7 are applied in order. A 16-colour plane (`$D071` bit n, one per plane, not per pair) sets colour bits (n mod 4)+3 to (n mod 4) to its 4-bit pixel unless it is 0, and a later plane overrides an earlier one. Plane 2 is the foreground for sprite priority: a `$D01B` sprite now goes behind it. Before, `$D071` paired planes into 2-bit layers, and bitplanes were never foreground.
- The 16-colour pixel stream follows bitplane.vhdl where it is deterministic: a byte's low nibble, then 0 (transparent) until the next byte. mmsim assumes one byte every two pixels, bytes 8 apart. That timing is a guess, since xemu has no 16-colour bitplanes and no hardware measurement exists.
- `$D068-$D06A` (CHARPTR) is 0 at power-on, as `character_set_address` in viciv.vhdl (it was `$02D000`). Glyph and bitmap addresses are 20 bits: CHARPTR bits 23-20 are ignored. The MEGA65 boot screen is unchanged.

### CLI: `-i` and `-t` wait for READY, as the GUI does (#455)

- On a Commodore machine, `-i game.prg` first runs the boot to READY, then puts the PRG in as LOAD does, setting BASIC's end-of-program pointers. Before, it was loaded at once and the boot cleared it. `--run` then types `RUN` for a BASIC program and runs the machine. `-t` text is typed once BASIC is at READY.
- `-i` (and `load`) put a CBM disk image (`d64`, `d71`, `d81`, ...) on the default drive (unit 8). Before, a loader copied the image's first file into memory.
- New command `ready [steps]`: run until BASIC waits at READY. `load` of a PRG at READY uses the machine's READY injection.

### GDB server: packet size and acks

- `qSupported` advertised `PacketSize=4096`, which is hex (16534 bytes), while an `m` reply can be up to 64 KB (128 KB of hex). It now advertises `20004`, enough for the largest `m` reply with its framing.
- After a reply, only an ack is read: `+`, or `-`, which now gets the reply sent again (up to 3 times). Before, any byte was taken as the ack. If the client sent its next packet without acking, the `$` was swallowed and the packet lost. A Ctrl-C crossing a stop reply is still dropped, as gdbserver drops it.

### MEGA65: VIC-IV text modes through the raster rewrite buffer (#467, part 2)

- The VIC-IV's text and bitmap modes are drawn as viciv.vhdl draws them: each raster line the character generator paints the row's cells, one after another, into a 1024-pixel raster buffer, which the display reads from TEXTXPOS at CHRXSCL (`$D05A`, now reset to 120). New: GOTOX and its flags (transparent, behind sprites, row mask, the full-colour Y offset), the right-hand trim, horizontal and vertical flips, alpha glyphs (blended with `$D054` bit 7), the VIC-III attributes (blink, reverse, bold, underline, the alternate palette, `$D053` bit 4 BOLDISALT), `$D07C` bit 3 (no buffer wrap), 10-bit CHRCOUNT, and the VIC-II multicolour, ECM and bitmap modes unlocked (before, they were drawn as plain text). The line ends at the last pixel painted, as on the hardware.
- Fixed against the VHDL: CHR16 glyph numbers are 13 bits (were 12); colour RAM is two bytes a cell with CHR16 (flags, then the colour) and its rows are LINESTEP apart; reverse is colour byte 1 bit 5 (it was taken from the trim bits); full-colour glyphs come from glyph × 64 (not the character set pointer + glyph × 64); a nibble-colour cell's left pixel is the low nibble.
- Palette banks (`$D070`): bits 5-4 select the text, bitmap, bitplane and border bank, 3-2 the sprites', 1-0 the alternate palette (mmsim had them in other bits), and colours 0-15 come from bank 3 unless `$D030` bit 2 is set.
- A CHR16 / RRB test screen (layers, flips, trims, attributes, row mask, NCM, the line's end) matches xemu pixel for pixel but for the right border's first column.

### `IVideoInspect`: what drew each pixel, VIC-II and VIC-IV (#467, part 1)

- `IVideoInspect::pixelSource(x, y, out)` says what drew a pixel of the last frame `renderFrame()` returned: the border, the background, a text cell, a bitmap cell, the bitplanes or sprite n; for a cell its screen and colour RAM addresses, character number and glyph row, for every kind the byte that held the pixel and its bits, and the palette index drawn (each bitplane's byte for bitplanes). Off until `setPixelSourceTracking(true)`, so it costs nothing otherwise. Implemented for the VIC-II and the VIC-IV in every mode it draws (locked, FCM/NCM, text, bitplanes, sprites), including frames drawn line by line with mid-frame register changes. For m65ide's Graphics pane: click a pixel of mmsim's own picture to see where it came from.

### GUI `-t` and `-i` PRG wait for READY on the C64, VIC-20, PET, C128 and C16/Plus/4 (#468)

- `CbmReadyPrompt` (`libcore/main/cbm_ready_prompt.h`) detects READY as VICE's autostart does: "READY." on the screen line above the cursor (the KERNAL's line pointer), the cursor in column 0 and shown (blink switch, or the TED's hardware cursor on the C16/Plus/4), and the keyboard buffer empty. It also injects a PRG, setting BASIC's end pointer (VARTAB; the C128's `$1210`) for a program at BASIC's start. The machine JSON gets a `readyPrompt` block (C64, VIC-20, PET); the C128 and Plus/4 factories set it in code. Addresses checked against each ROM at READY.
- The GUI therefore holds `-t` text until READY on these machines too (`-t 'LOAD"$",8\n...'` lost its first keys on a C64), and `-i x.prg` is copied in at READY with `--run` typing `RUN` (before, BASIC's start-up emptied the program pointers, so the PRG was invisible).

### CLI: the serial and VICE monitors step the whole machine (#465)

- The serial monitor's `N` and the VICE monitor's `step`/`next` ran only the CPU (`ICore::step()`), so the VIC, CIAs, SIDs and DMA stood still: a C64's raster never moved. They now step one instruction at a time through the machine's scheduler, with the same code as the GDB server (`machine_step.h`, after #439/#444). The serial monitor's `Z` history prints its cycle counts in decimal (some came out in hex).

### MEGA65: VIC-IV sprites in the `$DD00` bank; `IVideoInspect` reports the screen (#461)

- The VIC-IV's sprite pointer address `$D06C-$D06E` now works as in viciv.vhdl. It resets to `$0013F8`, and the legacy registers (hot registers) set it to the bank, the `$D018` screen bits and `$3F8` (bit 10 set in H640 or V400), which also clears 16-bit pointers. Each 8-bit pointer is read from `(address & ~7) + n`, and its data address takes bits 15-14 from that address: bank 1 with pointer `$40` reads `$5000`, not `$1000`. 16-bit pointers give LSB × 64 | MSB bits 5-0 << 14. Before, `$D06C-$D06E` = 0 meant "screen + `$3F8`", and no data address included the bank.
- `IVideoInspect::CharsetInfo::screenAddr`: the text screen the chip fetches from, in every mode (VIC-II: the bank + `$D018`; VIC-IV: SCRNPTR, or as the VIC-II when locked; TED: the video matrix; VERA: the layer's tile map). `NO_SCREEN` for ANTIC.

### CLI: the serial and VICE monitor servers follow machine switches (#459)

- `--serial-monitor-port` and `--vice-monitor-port` copied the CPU, bus and debugger pointers once, at startup, and kept using them after a `create` or `cpu` freed them, as the GDB server did before #453. Each command now takes `CliContext::machineLock` and serves the CLI's current machine; a switch waits for the command in progress. New `make test-monitor` (part of `make test`), which also runs `tests/serial_monitor_integration_test.py` against a MEGA65; its `Z` check now steps an instruction first, since the history is empty until one has run.

### MEGA65: the VIC-II bank from CIA2 `$DD00` (#457)

- CIA2 port A bits 1-0 now select the VIC-IV's 16 KB VIC-II bank, as on the C64; a line set as an input reads 1 (iomapper.vhdl `dd00_bits`). A bank change counts as a legacy register write (viciv.vhdl `last_dd00_bits`): with hot registers (`$D05D` bit 7) the screen and character pointers' bits 15-14 take the new bank at once. Before, the MEGA65 never wired the callback and the VIC always showed bank 0.

### GUI `-i`: disks on the default drive; a MEGA65 PRG and `-t` text wait for READY (#455)

- `-i` with a disk image (D64, D71, D81, ...) mounts it on the machine's default drive, as `disk mount 8` does: the lowest unit a drive reports (`IOHandler::defaultDiskUnit()`, 8 for the CBM drives, F011 and VERA; `IORegistry::mountDiskDefault`). Before, a loader copied the image's first file into memory, or the disk went to unit 1. The CLI's `-i` fallback uses the same default drive.
- A PRG for the MEGA65 is held until BASIC is at READY, since the boot clears memory: the machine's new `atReadyPrompt` hook looks for "READY." with the cursor under it, as xemu's `-prg` does. `injectPrg` then copies it to bank 0 and sets BASIC's end pointers (`$82/$83` and `$AE/$AF` at `$2001`, `$2D/$2E` at `$0801`). With `--run`, a BASIC program is started with `RUN`. `-t` text is also held until READY (after the PRG); the boot lost keys typed before it.

### GDB server: follows the CLI's machine switches (#453)

- `GdbServer` took the machine, CPU, bus and debugger once, at startup. After the CLI's `create` (which deletes them) or `cpu`, it used freed objects, and the connection dropped. It now serves `CliContext`'s current machine. The CLI holds `CliContext::machineLock` while it switches; the server holds it for each request and puts the client's breakpoints into the new debugger. A running `c` stops with `S05` for a switch. A generation counter detects the switch, since a new machine can reuse the old one's address.

### GDB server: continue keeps real time (#451)

- `c` sleeps while emulated time is ahead of the wall clock, with the same `RealTimePacer` as the CLI's `run`. Before, it always ran flat out, even with `--speed real` (the default). `--speed max` or `speed max` still runs unpaced.

### GDB server: continue has no step limit; a client leaving can't kill the emulator (#449)

- `c` runs until a breakpoint, a BRK, Ctrl-C, the client disconnecting or the server stopping. Before, it gave up after 100M steps (about 11 s of a raw6502 loop) and replied `S05` as if a breakpoint had been hit.
- Replies go out with `MSG_NOSIGNAL`: a client that disconnects during `c` no longer kills mmemu with SIGPIPE when the stop reply is sent.

### GDB server: physical memory and breakpoints, stepping, Z/B/SPH, fast exchanges (#442-#446)

- `m`/`M` with address bit 31 set reach physical memory (the MEGA65's 28-bit bus), such as bank 0 RAM under BASIC 65's ROM (#442).
- `Z0`/`z0` with bit 31 set are physical breakpoints, so ROM mapped at the same CPU address doesn't fire them (#443).
- `s` runs one instruction even at a breakpoint, and keeps ticking the machine until the CPU has run. `c` also starts with that instruction (#444).
- `TCP_NODELAY` and `TCP_QUICKACK` on the connection, and `QStartNoAckMode`: an exchange takes well under a millisecond, not 40 ms (#445).
- The 45GS02's `g` packet adds Z, B and SPH after P, with a target description. Writing the 8-bit SP keeps its high byte (#446).
- `qSupported` advertises `mmemu-physical+` and `QStartNoAckMode+`.

### F018B DMA: options $0A/$0B choose the list format (#447)

- Enhanced option `$0B` now selects the 12-byte F018B list even with `$D703` bit 0 clear, as `$0A` selects the 11-byte F018A list. As in gs4510.vhdl (`job_is_f018b`), each trigger starts from `$D703` and chained jobs keep the format.

### GDB server: step and continue run the whole machine (#439)

- The GDB remote server steps through the machine's scheduler (`schedulerStep`) when it has one, as the source stepper does, instead of only the CPU. Under GDB the VIC, CIAs, DMA, timers and their interrupts now keep time with the CPU: a loop waiting on `$D012` ends, and raster and timer IRQs fire. `test-gdb` checks a raster wait on the MEGA65 and the C64.

### Debugger: Continue skips a breakpoint for one instruction only (#438)

- `DebugContext::resume()` skips the breakpoint or BRK the machine stopped on only when the PC is still there, and only for the next instruction. Before, the skip stayed armed until that address next ran: after a reload and reset while paused at a breakpoint, or a pause somewhere else, it swallowed the next real hit there. Loading a machine clears it.

### 45GS02: IRQ and NMI entry from a GHDL simulation of gs4510.vhdl

- `tests/45gs02/ghdl/` now also runs IRQ and NMI cases (`irqgen.py`) at 40.5, 3.5 and 1 MHz, with `$D710` bit 1 (SLIEN) on and off. `run.sh` writes the results to `interrupts.csv`, and `README-45GS02-TIMING.md` has a new section on interrupts.
- When: an interrupt is no longer taken at the decode just after a single-cycle instruction (`CLC`, `TAX`, `NOP`, a `NEG` prefix, ...) until an implied, accumulator or immediate instruction has run, unless the instruction ends in `InstructionFetch` (read-modify-writes, pushes and pulls, jumps, taken branches and others). An interrupt no longer follows a Q or far instruction directly. Before, one was taken after any instruction.
- 40.5 MHz: an entry takes 8 clocks (the next opcode's decode, which is thrown away, then 7), or 7 straight after an instruction that ends in `InstructionFetch`, unless that instruction cleared `I` (the IRQ latch fills a clock later). Before, every entry took 7.
- 1, 2 and 3.5 MHz: an interrupt taken at a decode now also charges the opcode it pre-empts, at least 1 cycle, on top of SLIEN's 7. The CPU charges it (`setSlowInterrupts`). Before, an interrupt without SLIEN cost 7 40.5 MHz clocks.
- Tests: `gs02_interrupts_ghdl` (the simulated program, each interrupt taken after the same instruction in the same clocks), `gs02_interrupt_slow_charges`. `mega65_slow_interrupts` now expects exactly 7 cycles a SLIEN interrupt. Two MEGA65 tests stepped over `NOP`s before an interrupt and now use `LDA #`.

### Docs: how the 45GS02 timing was measured

- `doc/README-45GS02-GHDL.md`: how the GHDL simulation of `gs4510.vhdl` is set up, how to reproduce it, and how each instruction's clocks, bus pattern and slow-speed cycles are worked out, with what the figures don't cover.

### 45GS02: instruction timing and bus use from a GHDL simulation of gs4510.vhdl (#2)

- `tests/45gs02/ghdl/` simulates mega65-core's `gs4510.vhdl` in GHDL. It runs every opcode and its `NEG NEG` and `NOP` forms at 40.5, 3.5, 2 and 1 MHz and records each instruction's cycles and its chip-RAM use clock by clock. `run.sh <mega65-core>` regenerates the results (`timings.csv`), `bus_45gs02.h` and the new `doc/README-45GS02-TIMING.md`, a table of every form for MEGA65 programmers.
- 40.5 MHz: 361 of the 372 forms matched MEGAcyc's numbers already. Taken 8-bit branches and BBR/BBS no longer cost a clock more for a page crossing: that came from xemu's generic `_BRA`, and the VHDL has no such cost. `ADC [$nn],Z` and `LDA [$nn],Z` now take 10 clocks, like the other far `($nn),Z` reads (MEGAcyc: 14 and 13).
- 1, 2 and 3.5 MHz: a prefixed form now costs each byte's entry in the speed's `cycle_count_lut` column. Before, it used the 40.5 MHz counts, so `ORQ $nn` cost 9 cycles at 1 MHz, not 4. At 1 and 2 MHz, `BRA rrrr` now pays the taken-branch cycle and `BSR` no longer does. The extra cycle some 4502-only forms lose to the phi backlog is charged as measured.
- Taken 16-bit branches and BBR/BBS are decided from the flags and the bit, so a taken branch to the next instruction costs the taken time.
- Audio DMA: the CPU now reports, after each instruction, which of its clocks left chip RAM idle (`busFree()`). A fetch takes the first idle clock after it is posted, and the next one is posted 3 clocks later. Before, the CPU's chip-RAM accesses were a count taken as the instruction's first clocks. A loop of NOPs, loads, read-modify-writes, stores, `($nn),Y`, LDQ and JSR/RTS now takes 548 clocks and 56 fetches a pass, as in the simulation.
- Tests: `gs02_timing_every_form_ghdl` (the simulated program run at each speed, each instruction's cycles and idle clocks), `audio_dma_fetches_between_cpu_accesses_ghdl`, and a rewritten `audio_dma_fetch_waits_for_cpu`.

### MEGA65: instant format on D81 images (optional), the motor clears disk changed

- `disk instant-format on|off` (CLI), or `"floppy": {"instantFormat": true}` in `machines/mega65.json`. Off by default. When on, a format command on a D81 image completes at once, as xemu does, instead of leaving BUSY set as the VHDL does. An automatic format also fills the track's sectors as the real-drive format lays them down, so BASIC's `HEADER "NAME",ID` formats the mounted image.
- `$D083` DSKCHG is now also cleared by a `$D080` write with the motor bit off (sdcardio.vhdl). Before, only selecting another drive cleared it. After a disk was mounted, the DOS therefore always saw a disk change, and `FormatDisk` failed with `75,FORMAT ERROR`.
- Tests: `f011_instant_format_on_image`, and `f011_disk_change_on_swap_and_eject` now covers the motor-off clear.

### MEGA65: flat 32-bit JMP/JSR/RTS as a real MEGA65 runs them (issue #9)

- `JSR ($nnnn)` and `JMP ($nnnn)` take the address's low byte from the byte after the instruction, and bytes 1-3 from `$nnnn`+1..3. Before, they read all four from `$nnnn`. (`JSR ($nnnn,X)` already worked this way.)
- A far `RTS` takes the low byte from the second byte after its `$60`, and bytes 1-3 from SP+2..4. Before, it read SP+1..4.
- A far `JSR $nnnnnnnn` pushes the next instruction's address + 1. Before, it pushed the next instruction's address.
- The far JSR's first push, the top byte, is never written: SP drops by 4, but that byte of the stack keeps what was there (checked by leaving `$A5`/`$5A` there with PHA/PLA). Before, mmsim wrote the page number's top bits.
- Tests: `mega65_flat32_hardware_cases` (the three hardware runs that disagreed), plus updated `mega65_flat32_jsr_rts`, `_jmp_indirect`, `_rts_stack_page`.

### MEGA65: `reg_addr` as the VHDL keeps it (6502 personality ARR)

- The 45GS02 keeps the VHDL's 16-bit `reg_addr` for every instruction: the operand's address; unchanged by implied, accumulator and immediate instructions (which skip `Cycle2`); Cycle2's operand byte in the low half for 8-bit branches, BBR/BBS and PHW `#`; the offset for 16-bit branches; the target for jumps; the high byte's address for the word read-modify-writes; and the flat 32-bit forms' counts.
- The 6502 personality's ARR writes to all of it. It used to write to the operand plus the high byte of the last operand address, but an immediate ARR doesn't set the low byte, so `LDA $2500 : SEC : ARR #$31` writes `$2500`, not `$2531`.
- Tests: `gs02_reg_addr_every_opcode` (each opcode against the VHDL's mode table), `mega65_6502_personality_arr_writes` (after an absolute load and after a branch).

### MEGA65: F011 track format, `$D6A1`

- `$D6A1` (sdcardio.vhdl): drive 0 / 1 on the real floppy drive (bits 0 / 2; drive 1's from power-on); outside the hypervisor a bit can be set but not cleared. The "real" drive's disk is the one mounted on the unit.
- Track format `$A0`-`$AF` on the real drive: after the index pulse, one turn of MFM through the VHDL's encoder (16 cells a byte, a two-byte buffer, `$D088`'s clock pattern latched 62 clocks after each byte). `$A0`/`$A4` lay the track down as `FDCAutoFormatTrack` does (gaps, track info block, sectors 1-10 with the state machine's fill bytes, zeros on track `$27`), `$A8`/`$AC` with no gaps, `$A1`/`$A5`/`$A9`/`$AD` take each byte from `$D087` (DRQ, LOST when the encoder runs dry). The sectors with good CRCs go to the D81. On a D81 image the command is ignored and BUSY stays set until the next command, as in the VHDL.
- The flux model's sides follow the 1581 format: head 1 holds side 0's sectors (was side 1's).
- The read loopback (`$D1`) is documented as unreachable: the VHDL clears a command's low two bits before decoding it.
- `$D6A0`/`$D6A1` reach the SD card controller in the machine (the catch-all I/O registers answered them before).
- Tests: `f011_d6a1_real_drive_select`, `f011_format_track_automatic`, `f011_format_track_no_gaps_directory`, `f011_format_on_image_stays_busy`, `f011_format_track_unbuffered`.

### MEGA65: Ethernet keycodes to the keyboard, user-mode NAT

- Keycode frames' PS/2 scan codes reach the keyboard as ps2_to_matrix.vhdl maps them (`Mega65Ps2Keys`): the matrix and the scanner, UP/LEFT as CRSR + right SHIFT, the NUM LOCK joystick lock, keypad joystick lines (onto the joystick ports through `Joystick::setSecondary`), CAPS LOCK, RESTORE. `$D612` (power-on `$1F`) bit 1 gates them.
- `ethernet nat`: a user-mode NAT router on the cable (`UserNet`), as QEMU's user network: DHCP (10.0.2.15), ARP for any address, DNS forwarded to the host's resolver, UDP and TCP through host sockets (10.0.2.2 is the host's 127.0.0.1), ICMP echo, and TCP port forwarding into the MEGA65 (`ethernet forward [addr:]hostport guestport`). JSON: `"ethernet": {"nat": true, "forward": ["2323:23"]}`.
- Tests: `mega65_ps2_keys_*` (3), `mega65_ethernet_keycodes_reach_keyboard`, `user_net_*` (5), `mega65_ethernet_nat_answers`.

### MEGA65: Ethernet controller

- `$D6E0-$D6EF` and the buffers at `$FFDE800` (and `$D800-$DFFF` in the Ethernet I/O personality), as ethernet.vhdl has them.
  - Four 2 KB RX buffers, with the length, flags, FCS and `$EA` marker laid out as the VHDL files a frame.
  - The MAC, broadcast and multicast filter and the CRC check.
  - TX padded to 60 bytes (the byte at the size still from the buffer) with the FCS appended.
  - RX and TX IRQs on the CPU's IRQ line.
  - Wire time and the inter-packet gap on the 50 MHz RMII clock, at 100 or 10 Mbit.
  - MIIM to a KSZ8081 PHY, each transfer taking an MDIO frame's time.
- Etherload's hardware side: with DIP switch 2 (`ethernet remote on`), a `65GSKEYCODE` frame with `$8000` traps to the hypervisor (`$48`) while etherload is enabled. SHIFT+£ (ASCII `$E0`) toggles the enable, as iomapper.vhdl does. The once-a-second IPv6 beacon, with its MAC, link-local address and checksum kept up to date.
- The host side: a Linux TAP interface (`ethernet tap tap0`), a pcap capture (`ethernet capture f.pcap`) and injected frames (`ethernet inject <hex>`). The same settings can go in `machines/mega65.json` `"ethernet"`.
- `Mega65IoStub::setTypedHook`: each typing event the scanner makes.
- Tests: `mega65_ethernet_*` (11), `mega65_ethernet_in_the_machine`, `mega65_ethernet_etherload_trap`.

### MEGA65: 1351 mouse, pots at `$D620-$D623`

- A `mouse` expansion slot: a 1351 on control port 1 or 2 (`expansion mouse 1351 port1`), moved by the host mouse; left button fire, right button up.
- The control ports' pots reach the four SIDs by CIA1 port A bits 7..6 as iomapper.vhdl routes them (`01`: `$D400`/`$D420` port 1, `$D440`/`$D460` port 2; otherwise the other way), and `$D620-$D623` read them directly. An empty port reads `$FF`.
- The keyboard's column port drives only CIA1 port A lines set as outputs (cia6526.vhdl `portaout`): an input line floats high, so a program selecting the paddles with `$DC02=$C0`, `$DC00=$40/$80` reads joystick 2 and the keyboard correctly. Before, input lines latched low read (and scanned) as driven low.
- Test `mega65_mouse_1351_pots`.

### MEGA65: GeoRAM registers

- `$D670` GEORAMBASE and `$D671` GEORAMMASK (hypervisor only), and the `$DFFF`/`$DFFE` block/page latch, as gs4510.vhdl has them. The VHDL's `$DE00-$DEFF` window never reaches memory (its remap is overwritten), so mmsim has none either. `$D670` reads the masked block's bits 7..6 in its bits 1..0. Test `mega65_georam_registers`.
- `IORegistry::addWriteWatch` can pass the value written.

### MEGA65: OPL2 FM, the VDC simulation, `$D02F` knocks

- OPL2 FM synthesiser: a new `opl2` device plugin, ported from mega65-core's Verilog (`opl2.v` and its operator modules). It plays through the cross-bar mixer as source 15.
  - 18 operators, 9 channels, rhythm mode, and the log-sine and exponent ROMs taken from the Verilog's tables.
  - The operator pipeline is modelled at the clock each of its registers changes, a sample every 814 clocks at 40.5 MHz.
  - Access as slow_devices.vhdl decodes it: `$7FEFFFF` (SFX emulation, the sample clocks), `$DF40`/`$DF50`/`$DF60` (with SFX emulation on) and `$FE000xx` (direct).
- `SparseMemoryBus::addIoWindow`: devices at 28-bit physical addresses, used for the OPL2's slow-device addresses.
- VDC simulation (`$D710` bit 2, gs4510.vhdl): the C128 VDC's `$D600`/`$D601` register port.
  - It writes, and block-copies, into a 640 x 200 bitmap at `$40000` in the VIC's cell order.
  - It applies only outside the hypervisor, in the MEGA65 or Ethernet I/O personality.
  - Register `$1F` reads at the update address and moves it on, as the VHDL's read path (and a C128 VDC) does.
- `$D02F` follows viciv.vhdl: every write returns to C64 I/O unless it completes a knock with the write before it. A knock can therefore start on any write. The hypervisor's writes count too.
- The I/O registry keeps handlers at the same base address in the order they were registered (stable sort), so a handler can take precedence over the I/O stub at `$D600`.

### MEGA65: floppy write flux, `$D6A0`, and the DMAs' chip-RAM waits

- `$D6A0` (sdcardio.vhdl) drives the floppy drive's lines. The SD card
  device decodes it and passes it to the F011.
  - Writes: motor, side, step and its direction, and the write gate, all
    active low. `$D080` drives the same motor and side lines; the last
    write wins.
  - Reads: index, track 0, write protect and read data.
- Floppy write flux: with the write gate open, each byte of a DMA
  floppy-write COPY (`$0D`) is a flux transition under the head.
  - Closing the gate, stepping, or switching the motor or side decodes
    the track.
  - Each sector whose data field was written, with good CRCs for this
    track and side, goes to the disk image.
  - Intervals are rounded to whole cells, as a drive's data separator
    would, so odd DMA gaps don't drift.
  - The written flux stays under the head until the track is left.
- The audio DMA's fetches wait while the CPU uses chip RAM (gs4510.vhdl
  `is_pending_dma_access_lower`). The CPU counts its accesses below
  `$80000`, and a fetch in flight waits that many clocks.
- A DMA copy or fill byte waits while an audio fetch is in flight
  (`DMAgicCopyPauseForAudioDMA`). It waits only at 40 MHz, where the fetch
  can complete, so a job below full speed never stalls.

### MEGA65: four SIDs, floppy flux, flat-jump quirks, fetch and divider timing, slow interrupts

- Four SIDs (multisid.vhdl, iomapper.vhdl):
  - `$D400` (right), `$D420` (back), `$D440` (left) and `$D460` (front),
    repeated at `$D480`-`$D4FF`. In C64 I/O, `$D500`-`$D5FF` repeat them
    with the halves swapped.
  - `$D63C` bits 0-3 choose each SID's 6581/8580 filter.
  - With bit 4 set, each SID's pans are at +`$1D` (left) and +`$1E`
    (right). They reset to full right for `$D400`/`$D420` and full left
    for `$D440`/`$D460`.
  - The mixer's left and right SID sources are the sum of all four, each
    by its pan.
- A silent SID costs almost nothing: while every voice is released and
  silent and the filter has settled, the SID skips its oscillators and its
  envelopes' LFSRs jump ahead exactly. Four SIDs now run faster than two
  did before.
- Floppy flux: the disk in the F011's drive (a host D81 or the SD card's
  image) spins under the head while the motor is on (`$D080` bit 5).
  - The track is laid out in MFM as a 1581 formats it: gaps, sync marks,
    ID and data fields with their CRCs. One turn is 100000 cells of 81
    clocks (300 rpm at 40.5 MHz).
  - The DMA's floppy-read FILL (`$0E`/`$0F`) waits for each flux edge and
    writes the gap counter's top 8 bits. A real MEGA65 sees flux only from
    a physical drive: this is mmsim's choice.
  - Written flux (`$0D`) still goes nowhere.
- Flat 32-bit jumps (gs4510.vhdl Flat32 states):
  - `JSR ($nnnn,X)` enters the dereference a read late. The address's low
    byte is the byte after the instruction, and the other three bytes come
    from `$nnnn` + 4X.
  - The far RTS reads its four bytes from SP + 1 as one 16-bit address,
    running past the stack page with E set. SP wraps in the page, and SPH
    carries only with E clear.
- An audio DMA fetch takes 3 clocks (pending_dma_busy, the address, the
  byte), one channel after another. `$D711` bit 6 shows one in flight.
- The divider's busy time counts from the store's last cycle, where the
  write is, not from the start of the instruction. The CPU tells the
  divider which cycle of the instruction it is on.
- `$D710` (the CPU's control) resets to `$3B` and reads 0 in bits 6-7:
  - bit 0 (BADLEN): badlines stall the CPU;
  - bits 4-5 (BADEXTRA): a badline costs 40 + this many cycles, 43 at
    reset (mmsim charged 40);
  - bit 3 (BRCOST): taken branches cost extra at 1 and 2 MHz;
  - bit 1 (SLIEN): below full speed an IRQ or NMI is charged 7 cycles,
    and a BRK 7 more than its own. Without it an interrupt takes only its
    few 40.5 MHz clocks.

### MEGA65: DMA job options, the audio mixer, the CPU's PCM and 1-3.5 MHz timing, from the VHDL

- The DMA (gs4510.vhdl) now has its floppy and SID job options:
  - `$0D`: a floppy-write COPY holds the DMA for 2 × byte + 1 clocks per
    byte and writes nothing to the destination.
  - `$0E`/`$0F`: a floppy-read FILL. mmsim has no flux, as with an empty
    drive, so each byte after the first waits for the gap counter's
    4096-clock timeout and is 0.
  - `$10`: a SID-mode FILL. Each byte after the first waits for the next
    SID sample (every 919 clocks) and takes the right SID's top 8 bits.
- The DMA's options are reset at the end of a chain.
- `$D706` (ETRIGMAPD) reads the list through the CPU's view of memory.
- `$D707` (ETRIGINLINE) runs the job that follows the write in the code;
  the CPU continues after the list.
- The audio cross-bar mixer (audio_mixer.vhdl):
  - `$D6F4` selects a coefficient byte and `$D6F5` reads or writes it.
  - `$D6FC`/`$D6FD` read back a source or an output.
  - The speaker / HDMI pair is mixed from the SIDs and the PCM, each by its
    coefficient (|v| × (c + 1) >> 16), saturating, then the master volume.
  - mmsim's two SIDs (`$D400`/`$D420`) are the right SIDs: with HYPPO's
    stereo setting they play at $4040 left and $BEBE right, as the old
    fixed pan did.
- The CPU's 16-bit PCM registers (`$D6F8`-`$D6FB`) play through the mixer
  while `$D711` bit 7 is clear (audio_complex.vhdl `pcm_selected`).
- CPU timing at 1, 2 and 3.5 MHz follows gs4510.vhdl's `cycle_count_lut`:
  - At 1 and 2 MHz every opcode costs Graham's 6502 table, in either
    personality. The 4502-only opcodes, KIL slots there, cost 0.
  - There is no page-crossing penalty on indexed reads.
  - A taken 8-bit branch, BRA too, costs 1 more, plus 1 if the target's
    page differs from the next instruction's. A taken 16-bit branch costs
    1 more, and BBR/BBS nothing more.
  - At 3.5 MHz taken branches cost nothing more, and BIT, JSR and ROL abs
    take the VHDL's counts.
- The 6502 personality's illegal opcodes take their table entries.
- The 6502 personality's ARR writes its result to `reg_addr`, as ROR's
  microcode does: the operand is the low byte, and the high byte is left
  from the last instruction's address.

### MEGA65: the VIC-IV draws line by line, from its line buffer

- viciv.vhdl draws each raster line into a line buffer while the line before
  is shown, from the registers as they are then: a register written during a
  line shows from the next line. The border colour (`$D020`) is applied as
  each pixel goes out, so it changes mid-line. mmsim drew the whole frame from
  the registers at the end of the frame, so raster splits did not show.
- The VIC-IV now records the registers each line starts with (an entry only
  when something that drawing uses changes) and each `$D020` write with the
  beam's position. A frame whose registers changed during it is drawn in
  bands of lines, each from its own registers, with the border painted from
  the writes; the C64 (VIC-II) personality too.
- A frame without changes is drawn from the registers as they are, as before,
  so a register poked while the machine is stopped shows at once.
- While something shows the frames (the GUI, a screenshot: `renderFrame` was
  called in the last 50 frames), each line is drawn as it starts, from the
  registers and memory then, so screen, colour and character data written
  during a frame show from the next line too. A headless run draws nothing.
  With no new frame since the last three calls (the machine stopped), the
  registers and memory are drawn as they are.
- The VIC-II renderer (the C64, C128 and the MEGA65's C64 mode) scrolls:
  `$D011`/`$D016`'s YSCROLL and XSCROLL move the cells (YSCROLL 3 puts the
  first row at raster `$33`), what they uncover is background, and RSEL /
  CSEL clear narrow the window to 24 rows (4 lines off the top and bottom)
  and 38 columns (7 pixels left, 9 right), over sprites too. Drawn line by
  line, a scroll register written mid-frame splits the screen.
- The VIC-IV draws its text where its registers say (viciv.vhdl): at
  TEXTXPOS/TEXTYPOS (`$D04C`-`$D04F`), inside the border that the side
  border width (`$D05C`) and TBDRPOS/BBDRPOS (`$D048`-`$D04B`) leave, with
  DISPROWS (`$D07B`) holding the last row's number (rows - 1, as the VHDL's
  `display_row_count`). The hot registers set them as the VHDL does: 25 rows
  from physical line 104 (PAL; 42 NTSC), 4 VIC-II lines in for 24 rows, the
  text 3 lines up moved by the Y scroll, 50 rows in V400. Sprites are placed
  from the physical pixel and hidden by the border. The side border's edges
  (border_x_left/right) are kept, recomputed only when the VHDL does: a
  `$D05C`/`$D05D` write, a `$D06F` write outside the hypervisor, or a legacy
  register with the hot registers on.
- The VIC-IV's frame is 768x544: two lines per raster line, as viciv.vhdl
  outputs physical lines (it was 768x272, so screenshots are twice as high
  and the GUI's kept ratio is no longer squashed). V400 text shows its 50
  rows, a character line to each frame line; TEXTYPOS and the borders are
  exact to the physical line.
- VIC-IV bitplanes follow bitplanes.vhdl (unlocked, plain bitplanes drew text
  before): from the display's top-left moved by `$D03C`/`$D03D` (signed
  offsets, not a wrapping scroll), in 8x8 cards as the C64 bitmap (they were
  read as linear rows), odd planes from the second 64 KB and the address
  set's bits 3-1 / 7-5 as address bits 15-13. In V400 the frame's two lines
  of each raster line come from the odd and even sets; without it both from
  the even set (odd raster lines used the odd set before). H640 bitplanes
  show all 640 pixels, clipped by the border.
- VIC-IV CHRYSCL (`$D05B`, physical lines per character line - 1) sets the
  text's height, stepped as viciv.vhdl's chargen_y counter does (scale 2
  gives lines of 3 and 2); the hot registers set it to 1, or 0 in V400.
  `$D031` bit 0 (interlace) changes only the composite / 15 kHz output's
  fields (frame_generator.vhdl, pixel_driver.vhdl): the HDMI/VGA picture,
  which mmsim draws, shows every line of V400 each frame.

### MEGA65: faster at 40.5 MHz

- The cursor blinked slowly at 40.5 MHz because mmsim ran well below real
  time there. Its host cost per emulated second is now about half what it
  was.
- **I/O dispatch** looks up each page's handlers from the ranges they claim,
  instead of asking every handler, and devices with nothing to do in
  `tick()` are no longer ticked.
- **The audio DMA** does only its sample countdown while no channel is
  playing.
- **Reads** of RAM and ROM go through a page table in the MAP MMU, which the
  45GS02 reads directly. The table is cleared whenever something changes
  what a page shows: the CPU port, `$D030`, `$D02F`, MAP, the hypervisor,
  the I/O handlers or the memory layout. While a debugger watches the bus,
  reads take the slow path.
- A second pass takes the 40.5 MHz cost down by another ~40% (host cycles
  per emulated second, measured from the READY prompt); the same instructions
  run in the same order:
  - **The scheduler** works out the 40.5 MHz and phi clocks with a compare,
    dividing only when a whole clock is due, and reads the CPU speed once an
    instruction.
  - **Device ticks**: an instruction with no phi cycle (most at 40 MHz)
    ticks only the CPU-clocked devices.
  - **The audio DMA** is synced by the scheduler when its next event is due:
    every instruction while a channel plays or a fetch waits, a millisecond
    at a time while idle. Register accesses catch it up first.
  - **The math unit's** cycle counters (`$D7F2`-`$D7F9`) are taken from the
    machine's cycle count when read; it is no longer ticked.
  - **The SIDs** run 64 phi cycles at a time (`SID6581::setTickBatch`); a
    register access catches them up first, so OSC3, ENV3 and the output are
    unchanged.
  - **The buffered UARTs** skip their tick while no byte is waiting or being
    sent and no far end is wired; the I/O stub and the UARTs convert phi
    cycles to 40.5 MHz clocks without a division.
  - **The CPU** asks for `$D67D`'s interrupt deferral only when an interrupt
    could be taken.

### MEGA65: the audio DMA, the 6502 personality, DIVBUSY and NTSC's phi clock, from the VHDL

- **The audio DMA** is rewritten from `gs4510.vhdl`, and can be heard.
  - The math unit had been answering `$D711`-`$D75F`, so programs never
    reached the audio DMA.
  - The host played the audio DMA's mostly silent output in place of the
    SIDs. Its mix now plays through the SIDs' output.
  - The register map is the VHDL's:
    - the control byte's bits: signed, sine, stop, `sample_valid`, width;
    - the base, time base, top and current addresses, and the timing
      counter;
    - the pan volumes (`$D71C`-`$D71F`), swap and clipping (`$D712`), and
      the per-channel IRQs (`$D713`-`$D717`).
  - The engine is the VHDL's:
    - a 24-bit timing counter on the 40.5 MHz clock;
    - nybble, 8-bit and 16-bit samples, and the sine table;
    - stop or repeat at the top address;
    - fetches only with the CPU at 40 MHz;
    - the mix with its clipping.
  - `sample_valid` is set by the first sample and stays set until power-off
    (cc45 #971).
  - The audio IRQ is the CPU's one-shot `irq_internal`: dropped when I is
    set.
- **The 6502 personality**: with `$D67D` bit 5 clear, C64-I/O code runs as
  the VHDL's 6502 (`emu6502`). 106 opcodes decode as its 6502 table has
  them, with the VHDL's own illegal-opcode behaviour; KIL and the unstable
  opcodes trap to the hypervisor (`$47`, `$46`).
- **DIVBUSY**: `$D70F` bit 7 is set for up to 8 clocks while the divider
  runs, and `$D768` keeps the previous quotient till then
  (`fast_divide.vhdl`).
- **The phi clock follows the video standard**: 984375 Hz in PAL and
  1022727 Hz in NTSC (`pixel_driver.vhdl`), for the 1 MHz CPU speed, CIAs,
  SIDs, the UARTs' timing and real-time pacing. It was 985248 Hz (a C64's)
  in both.
  - The machine also counts the 40.5 MHz clock, which times the divider,
    the audio DMA and `$D67D`'s interrupt deferral.
- 20 new tests; the audio DMA's 19 old ones, written for the old register map,
  are replaced.

### MEGA65: key repeat, flat 32-bit jumps, all of $D67D, the divider and the raster frame, from the VHDL

The rest of what mmsim had not emulated or not checked against mega65-core's
VHDL.

- **Keyboard**:
  - A held key repeats (first after ~0.31 s, then every ~44 ms).
  - A press within ~0.49 ms of the last is dropped as a glitch, as
    `matrix_to_ascii.vhdl` does.
  - `$D613`/`$D614` read the keyboard matrix a segment at a time.
- **Flat 32-bit JMP/JSR/RTS** (`CLD CLD` before them, `$D67D` bit 1),
  including the virtual pages (`$D65D`-`$D66F`) and the page-fault trap
  `$41`. They follow the VHDL's own quirks: the code runs from the address
  + `$4000`, and the indirect far JSRs push nothing.
- **`$D67D` bits 3-7**:
  - bit 4 is the force-fast flag `POKE 0,65` sets;
  - bit 6 holds off IRQ/NMI for 65535 clocks after it is cleared;
  - bit 7 is the pending NMI;
  - bits 3 and 5 are stored (bit 3 has no effect in the VHDL either);
  - power-on reads `$2A`.
- **Interrupts in the hypervisor**: no interrupt is taken there any more. An
  NMI waits until HYPPO exits, as in the VHDL.
- **CAPS LOCK (ASC/DIN)** locked runs a program at full speed.
- **The hardware divider** works as the hardware's does:
  - it divides `$D770` by `$D774`, giving 32.32 fixed point at `$D768`;
  - it rounds as `fast_divide.vhdl` does, matching bit for bit on 3000
    random inputs;
  - a zero divisor keeps the last result.

  It was an integer divider on `$D760`/`$D764`, which the hardware doesn't
  have, and it wrote a remainder over `$D770`.
- **The raster frame** is a MEGA65's (cc45 #955):
  - PAL is 313 lines (`$D012` reads 0-312);
  - NTSC (`$D06F` bit 7, from the SD card's config) is 65 × 263, and
    `$D012` reads 6-261;
  - `$D05D` bit 6 delays the raster by a line.

  It was 312 lines, and `$D06F` didn't change the timing.
- **The CIA TOD clock** counts the VIC-IV's frames, so it runs at 50 Hz in
  PAL and 60 Hz in NTSC. The CIAs had been left on a 1.0227 MHz clock, which
  made their TOD count 60 Hz.
- **The buffered UARTs** count their bit rate in 40.5 MHz clocks whatever the
  CPU speed.
- 23 new tests.

### MEGA65: the keyboard scanner, virtual keys, $D67D and the buffered UARTs, as the VHDL has them

Checked against mega65-core's VHDL and cc45's runs on a real MEGA65.

- **Typing events come from the hardware's tables.** `$D610`/`$D619` codes
  are now generated from `matrix_to_ascii.vhdl` instead of a hand-made
  list. Before, F1-F8 gave C64 PETSCII codes at `$D610` and the cursor keys
  had no ASCII code; now F1-F14 are `$F1-$FE`, RUN/STOP is `$03`, the cursor
  keys are `$11`/`$1D`/`$91`/`$9D`, and an event with no ASCII code reads
  `$FF`. The table follows the modifiers held in the matrix (MEGA, ALT,
  SHIFT or cursor UP/LEFT, CTRL, CAPS LOCK). CAPS LOCK now locks.
- **The queue behaves as the hardware's:**
  - it is five events deep, and an empty one reads `$00` at `$D610` and
    `$FF` at `$D619`;
  - writing `$D60A` bit 7 = 0 keeps it empty until bit 7 = 1;
  - `$D611` bit 7 turns the modifiers off;
  - `$D60F` shows cursor LEFT/UP.
- **Virtual keys `$D615`-`$D617`**: a key number holds that key in the
  matrix and through the scanner, as cc45's headless key tests use them.
  `$7F` releases the key; `$52`/`$72` are RESTORE.
- **The C65 key row** (NO SCROLL, TAB, ALT, HELP, F9, F11, F13, ESC) is in
  the keyboard matrix. ESC is key 71; key 57 is the left arrow. F2, F4 and
  the other even F-keys are SHIFT with the odd one. PC F2 is the MEGA65's
  ALT; PC Alt is still MEGA.
- **`$D67D`**, the hypervisor feature enables, is stored and read back in
  the hypervisor. Bit 2 write-protects `$20000-$3FFFF` against everything
  but the hypervisor; HYPPO sets it before starting the ROM. A program now
  reads `$D640-$D67F` as `$00`, not `$FF`.
- **Buffered UARTs at `$D0E0`-`$D0EF`** (`buffereduart.vhdl`): eight UARTs,
  each with 256-byte rings, a bit-rate divisor and loopback mode.
  `serial uart<N>:<spec>` wires one to a link.
- A reset keeps RAM, as on the hardware; a test checks it.
- 15 new tests (`test_mega65_io_accuracy.cpp`), including BASIC 65 reading
  typed keys after a HYPPO boot. The boot test also checks that HYPPO
  write-protects the ROM.

### Each device lives in one plugin; plugins link the ones they use (#395)

- **No more duplicate copies.** 61 CPU and device sources were compiled
  into several plugins at once. The 6502, GTIA, VIC-II, SID, CIA, WD17xx,
  the 6551 and others each existed two to six times in the process. Since
  plugins load with `RTLD_GLOBAL`, which copy ran depended on load order,
  and AddressSanitizer stopped at startup with an ODR violation. Each
  device is now compiled into one plugin only, and the plugins that use it
  link to that plugin.
- **Hidden dependencies made explicit.** 19 plugins used code that only
  another plugin contained. For example, the BBC, Apple II and NES used the
  6502 plugin's code, and VIC-III used VIC-II's. They only worked because
  that plugin happened to load first. They now link to it.
- **Extensions link to their base:** VIC4 → VIC3 → VIC2, SID pair → SID,
  and SNES (Super Game Boy) → Game Boy.
- **New plugins for chips that several machines share:**
  - `spectrum_ay`: the AY-3-8910, used by the Spectrum, the Mockingboard
    and the Dragon/CoCo paks
  - `sn76489`: used by the BBC and the CoCo Game Master Cartridge
  - `coco_tape`: the cassette, used by the CoCo, Dragon, MC-10 and
    Model 100
  - `mc6847`
  - `serial_endpoint`
  The first three moved from the machine directories to `src/plugins/devices/`.
- Each plugin's soname is its file name, and it finds the plugins it links
  to in its own directory (`$ORIGIN`).

### Switching machines in the GUI no longer crashes (#391)

- **Load Machine from a running machine** (for example C64 → C16) crashed.
  The audio thread and the screen pane were still using the old machine
  after it was deleted. The audio stream now stops first, and the old
  machine is deleted only once no pane points at it.
- **Leaving an Apple II** wrote to its speaker after the speaker was
  freed: taking the cards out of their slots remixes the speaker. The
  speaker and the other parts are now deleted last. This probably caused the
  occasional `double free` a few switches later.
- **Sound samples are passed to the audio thread through a locked queue**
  (`SampleQueue`). The Apple II, IIgs, MC-10, CoCo/Dragon, TRS-80, Spectrum,
  Model 100, BBC Micro and Electron shared an unlocked `std::deque` with
  the audio thread, which could corrupt the heap.
- **Z80 and 8085 flags:** the register pane, the breakpoint-condition
  flags (`.Z`, `.C`, ...) and the tool runner now read F from AF's low byte.
  Before, the 16-bit loop ran past the 8 flag letters and read A's bits.
- Checked under AddressSanitizer: all 98 machines created and run in one CLI
  session, and about 60 GUI machine switches, running and paused.

### CoCo: DriveWire's virtual serial channels; NitrOS-9's headless builds run (#356)

- **The built-in DriveWire 4 server carries virtual channels**: NitrOS-9's
  `scdwv` devices (`/Term` 0, `/N1-/N13`, `/MIDI` 14, the windows `/Z1-/Z15`
  `$11-$1F`) open them with `OP_SERINIT` / `OP_SERTERM`, write with
  `OP_FASTWRITE` (`$80` + port), `SERWRITE` and `SERWRITEM`, and report
  paths with `SERSETSTAT` (SS.Open, SS.Close, SS.ComSt's 26 bytes). Bytes
  for the guest are offered when `dwio` polls (`OP_SERREAD`), round robin:
  one byte (`1 + port, byte`), several (`$11 + port, n`, then
  `OP_SERREADM`), a window's key (`$40 + n, key`) or the host's hang-up
  (`$10, port`: S$HUP to the guest's processes on it).
- **`drivewire` CLI command**: `drivewire channel CH tcp:PORT[,raw] |
  file:PATH | loopback | modem | none` gives a channel a far end (`nc
  localhost PORT` gets the headless console or a shell on `/N1`; text in
  is telnet-style, LF to CR); `drivewire type|send|read|hangup CH` work it
  from the CLI; `drivewire` alone lists the drives and channels. An
  in-process API (`hostWrite`, `channelOutput`, `hostClose`) for tests and
  frontends. A new `IOHandler::deviceCommand` hook carries it.
- **The virtual modem**: on a `/N` channel with no far end the lines the
  guest writes are DW4 API commands, as NitrOS-9's `dw` and `telnet` send
  them: `dw disk show`, `dw disk eject`, `dw server version`, `dw port show`
  answer and close the channel; `tcp connect HOST PORT` connects it to a
  TCP server; anything else answers `FAIL 208` (`tcp listen` for `inetd`
  is not there).
- **Network access is opt-in**: `tcp connect` answers `FAIL 205` until the
  host turns it on: `,net` on `expansion cart becker` / `serial drivewire`,
  `drivewire network on|off`, or the device option `network`.
- **Device switches**: a device can list on/off settings
  (`DeviceInfo::switches`, set through `IOHandler::setOption`). The GUI's
  Devices pane shows each as a toggle button; the CLI's new `devopt <device>
  [<key> <value>]` lists and sets them, `devinfo` shows them, and MCP's
  device info returns them. DriveWire's network access is the first.
- **Held device options**: `IOHandler::setOptionWhen` applies an option now,
  once the device's startup has finished (`started`: the device says when;
  for DriveWire, the guest's driver sending DWINIT / INIT), or after a delay
  of guest time (for devices the reset line doesn't reach). The CLI's
  `devopt ... when started|<seconds>` and a machine JSON's `{ "value": ...,
  "when": ... }` set them; `devinfo`, the GUI's Devices pane and MCP list
  the held ones. A header-only `DeferredOptions` helper does the holding.
- Fixed: Level 1's `dw` no longer hangs the machine when its channel
  closes. NitrOS-9 Level 1's `dwio` handles the close notice with
  `F$AProc` on each process holding the channel, and Level 1's `F$AProc`
  inserts a process that is already in the active queue a second time (its
  queue link then points at itself and the kernel loops). That happens
  when `dw` is waiting for a time slice, e.g. while `/N1` is listing a
  directory. The server now announces a close only once the guest has
  been quiet on DriveWire for 0.25 s (`CLOSE_QUIET`). The headless Level 1
  test now runs `dw disk show` while `/N1` is busy and checks both shells
  afterwards.
- Fixed: the DriveWire server read past a one-byte command (NOP, INIT,
  TERM, the resets) looking for SS.KySns, and could answer a stray byte.
- `OP_SERGETSTAT` SS.KySns answers 0 (Level 1's `scdwv` reads it; Level 2's
  doesn't, so a new command now drops answer bytes the guest left unread,
  on the Becker port and the bit banger). A channel's close is announced
  0.5 s after the guest last took a byte of it, so its reader runs first.
- With the local HDB-DOS builds, NitrOS-9 v3.3.0's `_becker_headless`
  (CoCo 3, CoCo 2) and `_dw_headless` (CoCo 3) disks boot to the shell on
  DriveWire channel 0 and run `dir` there, a second shell on `/N1`, and
  `dw disk show`, on Level 1 too (below).
- Tests: byte-level SERREAD single / multi-byte (SERREADM), window keys,
  closed-channel notice, round robin, writes per channel, SS.Open /
  SS.Close / SS.ComSt, SS.KySns, a cooked far end, the modem's `dw` and FAIL
  replies, `tcp connect` both ways and its hang-up, the CLI command;
  real-disk boots of the headless builds.

### CoCo: DriveWire over the bit banger; NitrOS-9's `_dw` builds boot (#356)

- **`serial drivewire[:BAUD][,cow]`** puts the built-in DriveWire 4 server
  on the CoCo's serial port, as a PC on the end of the bit-banger cable:
  the guest's 8N1 frames off PIA1 PA1 are its commands, the answers go down
  PB0 at the same rate, starting 500 us after the stop bit of the byte
  that completed the command (device option `turnaround`), back to back.
  57600 baud on the CoCo 1/2 and 115200 on the CoCo 3 unless given (38400
  for the CoCo 1 builds). `disk mount N FILE` puts an image in DriveWire
  drive N-1 while it's attached; refused while a Becker cartridge (in the
  port or a Multi-Pak slot) has its own server.
- **PB0 on the CoCo 1/2**: the receive line is now read by PIA1 port B
  there too (it was wired on the CoCo 3 only), sampled as the read's cycle
  starts.
- **The 6809's dead cycles in their place**: an instruction's VMA cycles
  before its operand's access (and the one inside a read-modify-write) are
  placed where the data sheet and XRoar have them and reported through a
  new dead-cycle hook (the HD6309's too); the CoCo's System counts them
  as they pass, so an `LDA $FF22` reads PIA1 on its 5th cycle rather than
  its 4th (they used to be added after the instruction). Cycle counts are
  unchanged.
- **`expansion cart dosrom ROM`**: a DOS ROM at `$C000` with no hardware
  and no autostart, for HDB-DOS built for the bit banger.
- With HDB-DOS built from ToolShed for the serial port (`hdbdw3cc3.rom`,
  `hdbdw3cc2.rom`, `hdbdw3cc1.rom`; steps in doc/README-COCO.md, local
  only), NitrOS-9 v3.3.0's `_dw` disks boot to the shell and run `dir`:
  Level 2 6809 and 6309 on the CoCo 3 (115200), Level 1 on the CoCo 2
  (57600) and CoCo 1 (38400).
- Tests: the 6809's bus-cycle order for 19 instruction forms; PB0 seen on
  the exact read cycle (CoCo 2, CoCo 3 at 1.79 MHz); the transport's
  framing and turnaround; a cycle-counted 6809 client in the drivers'
  style reading a sector with READEX at 57600 on a CoCo 2 and 115200 on a
  CoCo 3 (6809 and 6309), and failing at the wrong rate; real-disk boots
  of the four `_dw` builds when the ROMs and disks are present.

### GUI: the machine list is a tree of vendors

- **Load Machine** (Ctrl-L) shows a node per vendor, with that vendor's
  machines and the third-party machines compatible with them under it:
  Acorn, Apple, Atari, Bare CPU, Commodore, Nintendo, Sinclair, Tandy. Each
  machine reads "description [id]". A filter box keeps the machines whose
  id, description or vendor matches, opens their vendors, and Enter takes
  the first match.
- **The vendor comes from each machine's registration, not a list in the
  GUI.** `MachineDescriptor::vendor`, the 4-argument
  `MachineRegistry::registerMachine(id, factory, description, vendor)`,
  `MachinePluginInfo.vendor` and the machine JSON's `"vendor"` key carry
  it. A third-party machine names the vendor it's compatible with: the
  MEGA65 and Commander X16 under Commodore; the Dragons, Matra Alice and
  the Kyocera, NEC and Olivetti Model 100 siblings under Tandy. Machines
  without a vendor appear under "Other".
- **Plugin API 2.0:** `MachinePluginInfo` gained `vendor`, so the API's
  major version is now 2 and plugins built for 1.x are refused (the
  struct's size changed).
- The registry also records the plugin that registered each machine
  (`sourceOf`). `validate_all_plugins` checks that every plugin's machine
  has a vendor. New `MachineRegistry::unregisterMachine`.

### Model 100/200: the RAMPAC follows the card's logic, with banks; RAMDSK runs (#358)

- **The RAMPAC / Node Datapac now works the way the card does.** The model
  follows the Datapac's schematic and theory of operation (bkw777's
  NODE_DATAPAC); before, it came from VirtualT.
  - The byte counter wraps to byte 0 of the same 1 KB block. Before, it
    went on into the next block.
  - The card answers on every odd port in `$80-$8F`.
  - `IN $81` reads `$FF`, since the card can't drive the bus there. Before,
    it read back the block number.
- **Banks and sizes:** `expansion sysbus rampac512` adds a second bank at
  `$85`, `rampac1m` four banks (`$81 + 4n`, the MiniNDP), and `datapac128`
  the 128 KB Datapac. Smaller cards mirror the bank ports as the hardware
  does, which is how RAMDSK counts banks.
- **Checked with real software:** Paul Globman's RAMDSK (RAM100.CO and
  RAM200.CO), on the Model 100's and the Tandy 200's real ROMs. Its loader
  comes in over RS-232 with `LOAD "COM:..."`. RAMDSK then formats the card,
  saves itself to it, finds and formats the 512 KB card's second bank, and
  restarts from the menu with the file listed. It needs NODE_DATAPAC's
  `RAM100.DO` / `RAM200.DO` in `roms/m100/`.

### CoCo: DriveWire 4 over the Becker port; NitrOS-9's `_becker` builds boot (#356)

- **A built-in DriveWire 4 server** (`src/plugins/devices/drivewire`,
  `DriveWireServer`): the host side of the protocol as a byte stream in and
  out, independent of the transport (a bit-banger transport can feed it
  later). Virtual drives 0-255 backed by raw 256-byte-sector images,
  written through to the file or copy-on-write; `OP_READEX`/`OP_REREADEX`
  with the guest's checksum and E$CRC, DW3 `OP_READ`/`OP_REREAD`,
  `OP_WRITE`/`OP_REWRITE`, `OP_TIME` from the host clock, `OP_DWINIT`
  (answers 4), `OP_INIT`/`OP_TERM`/`OP_RESET*`/`OP_NOP`,
  `OP_GETSTAT`/`OP_SETSTAT`, `OP_SETTIME`; the virtual-serial opcodes are
  parsed and answer "no data" (`OP_SERREAD` 0, 0); `OP_PRINT` kept;
  named objects refused; unknown opcodes ignored; a stalled command
  dropped after 250 ms. Checked against the DriveWire 4 spec, NitrOS-9's
  `rbdw`/`dwio`/`clock2_dw`, HDB-DOS and pyDriveWire.
- **The Becker port** (`expansion cart becker [ROM][,cow]`, also in a
  Multi-Pak slot): `$FF41` status (bit 1: data waiting), `$FF42` data, to the
  built-in server; its optional ROM at `$C000` (HDB-DOS built for the
  Becker port). `disk mount N FILE` puts an image in DriveWire drive N-1;
  `expansion` lists the drives.
- With HDB-DOS built from ToolShed (`hdbdw3bc3.rom`, `hdbdw3bck.rom`; build
  steps in doc/README-COCO.md, the ROMs stay local), NitrOS-9 v3.3.0's
  `_becker` disks boot to the shell and run `dir`: Level 2 6809 and 6309 on
  the CoCo 3, Level 1 on the CoCo 2; `date` then shows the host's date.
- Tests: the server byte by byte (10), the Becker registers and a 6809
  stand-in reading a sector through the port on a CoCo 2; real-disk boots
  of the three `_becker` builds when the ROMs and disks are present.

### NitrOS-9 v3.3.0 boots on the CoCo 1, 2, 3 (6809 and 6309, floppy and CoCo SDC) and the Dragon 64 (#356)

- **Fix: a masked `SYNC` no longer ends the run.** The CLI, MCP and source
  stepper stopped at a 6809 `SYNC` with I and F set as "the program's
  end". On a machine that's a wait: a masked interrupt still ends `SYNC`.
  DragonDOS's `BOOT` waits for the disk's FIRQ that way, so NitrOS-9 never
  booted on the Dragon from the CLI. It now counts as an end only while
  nothing drives the CPU's /IRQ, /FIRQ or /NMI lines.
- **Real-disk tests:** `test_coco_real_roms.cpp` boots NitrOS-9's release
  disks when they're in `roms/coco/nitros9/` (not in the repository). Each
  build runs its shell and `dir` on the matching machine: Level 2 6809
  and 6309 on the CoCo 3, the CoCo SDC build from the SDC, Level 1 on the
  CoCo 1 and 2, and the Dragon 64 build.
- `Gime::ramByte()` reads the CoCo 3's RAM by physical address.

### Model 100/102: RXCMGR, the REXCPM's manager, installed and run (#358)

- **RXCMGR runs.** A test installs the REXCPM software as its
  documentation says: `rxcini.DO` from BASIC loads `RXC_12.BR` over
  `serial tpdd:DIR`, and after a power cycle `CALL 63012` puts RXCMGR in
  the menu. RXCMGR then runs from the menu (its groups, help and exit).
  It needs the REXCPM download's files in `roms/m100/`.
- **Fix:** turning the power switch off and on now resets the REXCPM's
  window registers, as the card's documentation says a power cycle does.
  Before, only power-on and the reset button did. (The install above passes
  either way: the registers are already in their default state by then.)

### Model 100/102: the REXCPM (#358)

- **The REXCPM** (Steve Adolph's 4 MB RAM card) fits with
  `expansion rex rexcpm FILE`. It takes the place of the computer's RAM and
  its option ROM through 16 KB and 32 KB windows, with write protection.
  The windows are set by a key of counted memory reads, as in VirtualT's
  model (also by S. Adolph).
- **Checked with the real Model 100 ROM and the card's own test** (REXCPM
  TEST v2): it finds 4 MB and passes its register, write-protection and
  RAM tests.

### CoCo: the Disto Super Controller II (#356)

- **`expansion cart sc2`** (or a Multi-Pak slot) fits Disto's floppy
  controller, from its instruction manual and schematic (SCII13.SCH):
  a WD1773 behind an FD-502-compatible latch, so Disk BASIC runs on it as
  is, plus the 256-byte **no-halt sector buffer** at `$FF74-$FF77`: in
  buffered mode the board serves the WD1773's DRQs itself and the CPU is
  never halted, with control bits for read/write, the NMI mask and INTRQ
  on the cartridge FIRQ, and bit 7 reading INTRQ. Jumper J3 (`alt`) moves
  the registers to `$FF58`. The Mini-Expansion Bus (`$FF50-$FF57`, FIRQ
  through J2) is decoded for add-on boards (none modelled yet).
- The manual's register table swaps data and control; mmsim follows MAME
  and NitrOS-9's `rb1773` (data `$FF74`, control `$FF76`). See
  `doc/README-COCO.md` for what is unverified.

### CoCo: Burke & Burke XT-RTC checked against the real board and boot ROM; its DS1215 clock (#356)

- The Burke & Burke emulation was written from memory. It has now been
  checked against the XT-RTC Rev D schematic, B&B's own OS-9 boot ROM
  (disassembled) and MAME's `isa/hdc.cpp`. The controller protocol as
  modelled is what the ROM does: the status values it waits for (`$09`
  clear, `$0D`, `$0B`, `$09`, `$07`), the six-byte DCB, `$0C`'s eight data
  bytes, the completion byte and request sense. A test runs the real ROM
  (when `roms/coco/xt-rtc/` has it) from the cartridge's ROM socket: it
  reads the geometry from sector 0, sends `$0C` and boots nine sectors of
  cylinder 128 from a hand-built image.
- **The XT-RTC's clock is now emulated.** It is a DS1215 Phantom Time Chip
  in ROM mode on /SCS: a cycle at `$FF40-$FF5F` with A2 low writes bit A0,
  and a read with A2 high reads bit D0. The 64-bit pattern opens the BCD
  time, which mmsim takes from the host.
- Corrected the description: the controller is not selected by /SCS.
  /IOR and /IOW come from R/W, and the controller's own 10-bit decode
  (with A4-A6 inverted) places it at `$FF50-$FF53`. What is still
  unverified is listed in `doc/README-COCO.md`.

### CoCo: /HALT seen an instruction late, DDEN read during the ID search: OS-9 Level 2 boots (#356)

- The 6809 samples /HALT at the end of an instruction, so a HALT raised in
  an instruction's last cycle (Disk BASIC's `LDB $FF4B` clearing DRQ, or
  the `STA $FF40` that re-enables it) is seen only after the next one.
  mmsim halted at once, which made the read loop stop before storing each
  sector's 256th byte when INTRQ's NMI came: every sector Disk BASIC read
  lost its last byte (`DOS` jumped into a corrupt boot track).
- The WD279x reads its DDEN pin as it searches for an ID, so selecting
  double density after writing READ SECTOR still finds the sector. OS-9's
  CoCo 3 boot driver does exactly that; mmsim fixed the density at the
  command's start and gave "record not found".
- With the real ROMs, `DOS` on a `coco3` with the FD-502 now boots the OS-9
  Level 2 system disk to its `Time ?` prompt; `mdir` lists the modules.

### Model 100: settled from the schematic; the REX flash's ID and CFI reads (#358)

- **Bar code reader:** BCR drives both RST 5.5 and port C bit 3, as the
  wand's output inverted through a Schmitt trigger. Port C bit 3 used to
  read the uninverted wand output; it now reads the same level as RST 5.5.
- **Confirmed from the Model 100 schematic** (the service manual's, as
  transcribed in hzeller's trs80-100-schematic):
  - port C bit 4 reads the ORIG/ANS switch while the modem is selected
    (SW1B through the 40H157);
  - `$D0` bit 5 (RP) is pulled up and comes from the modem connector;
  - `$D0` bits 6 and 7 are as mmsim had them.
- **REX flash:** autoselect reads give the manufacturer and device IDs
  ($01, $49), and CFI query reads give the Am29LV160D's table.

### Model 100/102/200: the Tandy Disk/Video Interface (#358)

- **The DVI (26-3806)** is emulated from its service manual: the box's own
  4 MHz Z80 runs its boot ROM and the DOS it loads from the system diskette.
  The portable's own ROM and DISK-BASIC talk to it, so nothing is
  high-level emulated. The findings from the scanned manual are written up
  in `refs/dvi/FINDINGS.md`. The hardware:
  - the 8255 in mode 2 at the portable's ports `$80-$83`;
  - the box's banked memory: 1 KB boot ROM, 4 KB RAM, 2-bit attribute RAM
    and character RAM;
  - the STS port: column mode, bank, drive selects, CPU hold during the
    display, VSRET, IBF, motor;
  - a WD1793 with the box's wait at `$40-$4F` and INTRQ as NMI;
  - an HD46505 driving 40/80 × 25 text through the character ROM, with
    reverse, blink and the cursor.
- **Using it:** `expansion sysbus dvi [DISK]` (or `disk mount 1|2`) fits
  it. The monitor is drawn under the LCD.
- **Checked with the real boot ROM, character ROM and Club100's system
  diskette:** the Model 100 loads DISK-BASIC at power-on, `LFILES 0` lists
  the diskette, and `SAVE`/`LOAD "0:..."` work on the image. `SCREEN 1,1`
  and `WIDTH 80` drive the monitor. The Tandy 200 works too.
- `Wd17xx::headLoaded()` exposes the HLD output.

### Model 100 family: TPDD2 disk images, the M10's national keys, the cold-start year (#358)

- **TPDD2 disk images** now have the drive's own file system in operation
  mode, as TPDD1 images already did:
  - each bank's FCB table is in its own sector (0 or 1);
  - the space management table has one bit per sector (track × 2 +
    sector), kept in both directory sectors;
  - chains link by that sector number;
  - format follows dl2's.

  Checked against Tandy's 26-3814 Utility Disk: its files list with the
  right sizes and read back whole. The used-sector count now leaves the
  directory sectors out, as the real disk's does, and a TPDD1 format flags
  sector 0, as dl2's does.
- **Olivetti M10:** `type` now types all of printable ASCII. Its national
  letter keys type `# { } \ @ |` and, shifted, `[ ~ ]`, found key by key
  from the real ROM.
- **Cold-start year:** the PC-8201A's year 83 (00 on the others) is the
  ROM's own default after a cold start, which also resets the clock to
  01/01. That is what the real machines show, so mmsim keeps it rather than
  writing in the host's year as VirtualT does.
- **Disk/Video Interface references:** the service manual and the DVI's
  ROM dumps were found (tandy.wiki); the DVI is still not emulated.

### TRS-80: Model 4 and 4P ROMs, more DOSes, the Stringy Floppy and RSHARD with their software (#372)

Real-ROM tests, all skipped when the files aren't in `roms/trs80/`:
- Radio Shack's Model 4 ROM (`model4.rom`, MAME's `trs80m4.rom`) boots
  LS-DOS 6.3.1, and LDOS 5.3.1 for the Model III in Model III mode.
- The real 4P boot ROM (`8075332.u69`, now taken as well as
  `model4p.rom`) boots LS-DOS 6.3.1 and TRSDOS 6.2.1. F3+P at reset loads
  `MODELA/III` from TRSDOS 6.2.1, waits for a disk swap, and then boots
  LDOS 5.3.1 in Model III mode.
- TRSDOS 1.3 (Model III), NEWDOS/80 v2.0 (Model I and III) and TRSDOS 6.2.1
  (Model 4 and 4P) boot and list their directories.
- The Exatron Stringy Floppy with its own ROM (xtrs's public-domain
  `esfrom.z80` assembled with zmac): `@NEW`, `@SAVE1` and `@LOAD1` on a
  wafer under Level II.
- The hard disk with Misosys's RSHARD on the 4P under LS-DOS: `RSHARD6` is
  installed, `RSFORM6` formats a blank `.hdv`, and `HDCHECK6`, copied on
  and run from the hard disk, reads every sector back with no errors.

TRSDOS 2.3 is still unchecked: the only image found is raw flux.

### CoCo / Dragon: bank-switched ROM Paks, Dragon 200-E and Professional, more Dragon DOSes (#355)

- ROM Paks over 16 KB: the Games Master Cartridge (`expansion cart gmc`,
  XRoar's gmc.c: bank at even `$FF40-$FF5F`, an SN76489 at odd ones) and
  MAME's banked Pak (`banked`, bank at `$FF40`). `cart`/`-i` auto-detect as
  XRoar: known CRCs keep their type (the CoCo 3's 32 KB Paks plain, Mind
  Roll, RoboCop, Predator banked), any other image over 16 KB is a GMC. A
  CoCo 3 sees a 32 KB Pak whole at `$8000-$FEFF` (A14 inverted to the
  cartridge). Checked with RoboCop, Predator, Super Pitfall, Rampage! (CoCo
  3) and Mind-Roll (CoCo 2) from the Color Computer Archive.
- Dragon 200-E (`dragon200e`): the Dragon 64 board with Eurohard's BASIC
  (`d200e_1/2`, falling back to the Dragon 64's), its 4 KB character
  generator (`d200e_26`) and the Spanish keyboard legends for typed text.
  Run with the Dragon 64 ROMs only (the 200-E's own were not available).
- Dragon Professional (`dragonpro`): PIA2 at `$FF24`, the AY-3-8912 driving
  the drive selects, a WD2797 at `$FF2C-$FF2F` (registers reversed), the
  8 KB boot ROM switched by PIA2 PA2 (XRoar dragonpro.c, MAME dgnalpha.cpp).
  Only stand-in ROMs: no real boot ROM was available.
- Dragon disk cartridges: Premier Delta (`deltados`: a WD2791 with its
  inverted bus, the latch at `$FF44`), and Cumana DOS, SuperDOS and DOSplus
  on DragonDOS's hardware (`cumana`, `superdos`, `dosplus`). With the real
  ROMs DragonDOS 1.0-4.2, SuperDOS E6/E8 and DOSplus 4.8-5.0 format, save,
  list and load; Delta 2.0 lists a directory; Cumana DOS untested (no ROM).
- WD17xx: Read Address raises INTRQ a byte time after its sixth DRQ (as
  XRoar's wd279x.c), not with it; DOSplus's DIR failed with `?BT ERROR`.
- `test_coco_real_roms.cpp`: boot / DOS / Pak checks that run when the
  user's ROMs are present and pass (saying so) without them.

### CoCo: Speech/Sound Cartridge, CoCo Max pack and CoCo Max 3 adapter (#355)

- The Speech/Sound Cartridge (`expansion cart ssc [TMS7040 ROM][,SP0256 ROM]`,
  or a Multi-Pak slot), after MAME's coco_ssc and Tandy's owner's /
  service manuals: `$FF7D` bit 0 holds it in reset, `$FF7E` data /
  status (BUSY, SBY, the sound activity circuit). Its TMS7040
  firmware runs on a new TMS7000 core (`src/plugins/devices/tms7000`,
  after MAME's), driving 2 KB of RAM, a new SP0256 speech processor
  (`src/plugins/devices/sp0256`: microsequencer and LPC-12 filter, after
  MAME / jzIntv) and the AY core shared with the Spectrum. Both chips'
  ROMs are the user's (`pic-7040-510.bin`, `sp0256-al2.bin` in
  `roms/coco/`); without the SP0256's, speech is silent but the
  handshake works. Run only with stand-in firmware: unverified with the
  real ROMs.
- The CoCo Max Hi-Res Input Pack (`expansion cart cocomax`, CoCo 1/2):
  the A/D at `$FF90-$FF97` as MAME's coco_max, moved by the host mouse.
- A cartridge's sound (the Orchestra-90's too) now reaches the CoCo
  through the analog multiplexer's cartridge input (source 2), as the
  SSC's owner's manual sets it up, instead of always being mixed in.
- The CoCo Max 3 hi-res adapter on the CoCo 3's joystick ports
  (`expansion joyright cm3`): the hi-res ramp started by PIA0 PA0-PA3
  low, with MAME's (unmeasured) timing.

### Matra Alice: checked with its own BASIC (#357)

- The Alice (4K)'s Micro Color BASIC (`alice.rom`, CRC f876abe9 as MAME's
  and XRoar's; from Daniel Coulom's DCAlice site as `alice4k.rom`) boots on
  the `alice` profile with 3142 bytes free (19526 with the 16K pack), runs a
  program typed through the ROM's AZERTY key table, and CSAVEs and CLOADs a
  `.k7`. New real-ROM tests `mc10_rom_alice` and `mc10_rom_alice_csave_cload`
  (skipped without the ROM).

### Matra Alice 32 and Alice 90; the Thomson EF9345 (#357)

- New profiles `alice32` (8 KB of RAM at `$3000`) and `alice90` (32 KB),
  as MAME has them: the MC-10's 6803, keyboard (AZERTY; the Alice 90
  reads the highest column strobed only), cassette and serial port, a
  16 KB ROM at `$C000` (`alice32.rom`, the user's) and the EF9345 at
  `$BF20`. Without the ROM a stand-in says so on the EF9345's screen.
- The EF9345 display processor (`src/plugins/devices/ef9345`, after
  MAME's ef9345.cpp): its command set through R0-R7 with the busy flag
  and times, 16 KB of video RAM, 40 columns of 24- and 16-bit codes and
  80 columns of 12-bit codes, the service row, ROR's scrolling origin,
  double size, flash, conceal, negative, underline, the cursor, insert
  modes, quadrichrome characters; the character ROM is the user's
  (`ef9345.rom`; MAME's `charset.rom`). The picture is 336 or 492 x 270.
- With the real ROM the Alice 32 and 90 boot Micro Color BASIC 1.0
  (7238 and 31814 bytes free), run a program, and CSAVE and CLOAD a
  `.k7` (the `.c10` format; `.k7` now loads and records too).

### CoCo FD-500 / FD-502: `$FF40` bit 5 polarity (#355)

- Bit 5 of the disk latch is density (1 = double) and the NMI enable, as
  MAME's coco_fdc (DSKREG) and XRoar's rsdos.c have it; mmsim had it
  inverted, so real Disk BASIC got `?IO ERROR` on every disk access. With
  the real Disk BASIC 1.1 ROM `DIR` now lists a real disk on the CoCo 2
  (FD-500) and the CoCo 3 (FD-502). The two FD-500 unit tests used the
  inverted value and are corrected.

### CoCo storage: the CoCo SDC and Burke & Burke hard disk interface (#356)

- The CoCo SDC (`expansion cart sdc FOLDER[,FIRMWARE[,BANK]]`, or a
  Multi-Pak slot; CoCo 1, 2 and 3), after the CoCo SDC User Guide v4: a
  host folder as the SD card; FDC emulation as an FD-502 (the latch and a
  WD1793 whose drives 0-1 are the mounted images); command mode (`$43` to
  `$FF40`) with the guide's commands, parameters and status bits: logical
  sector read / write (single-sided LSN flag, 8- or 16-bit transfers),
  stream, mount / mount raw / mount new, image info and size, set / get
  directory, listings, make directory, delete, disk sets, version.
  DSK (geometry by size; over 2880 sectors a hard disk), JVC, VDK and SDF
  images; STARTUP.CFG; 8 x 16 KB flash banks with the DIP switches' bank
  at reset. Not yet checked with SDC-DOS or a real card.
- Burke & Burke CoCo XT (`expansion cart burke IMAGE[,ROM]`): the
  register map from its manual (`$FF50` data, `$FF51` status / reset,
  `$FF52` jumpers / start, `$FF53` select mode; no interrupts), the
  controller's BIOS ROM socket at `$C000` with A4-A6 inverted, and a
  WD1002-style XT controller with two raw image drives (its protocol is
  not in the manual: unverified).
- The Disto SC-II / SCSI adapter is not done: no reference documents it.

### CoCo 3 GIME: mid-line changes, artifact colours, PAL composite, Disto 1-2 MB, serial EI2 (#356)

- Mid-line GIME changes: a line is drawn as the beam goes (XRoar's
  model), up to where the beam is when a write's cycle ends, before each
  write to the GIME's registers, the palette, the SAM bits or PIA1 port B;
  palette, mode, CSS and offset changes part way along a line show from the
  next byte on. The border and horizontal timing are taken at the line's
  left border, as on XRoar.
- NTSC artifact colours in the VDG-compatible graphics modes on composite
  (`expansion monitor composite bluered` / `redblue`, or the Artifact
  button): the line through a composite encoder and decoder, a sample a
  pixel tick; runs of one colour keep their colour; VMODE BPI swaps the
  phase. The GIME's subcarrier phase against the dots is unmeasured, so it
  is the setting.
- PAL composite (`coco3p`): the RGB outputs at their measured levels (0, 1,
  1.6, 2 V) rather than the RGB monitor's; MOCH doesn't affect it.
- Disto 1-2 MB (`expansion ram ram 1M` / `2M`): page register bits 6-7 bank
  the RAM in 512 KB, `$FF9B` bits 0-1 the video's bank; both read back.
- Serial EI2: the bit banger's receive line (PIA1 PB0, `serial in:FILE`,
  8N1 at the port's rate) raises EI2 at each start bit; its polarity is
  documented as unverified.
- Checked against XRoar: VSC row heights, reset state, interrupt and timer
  rules match; the keyboard's EI1 is now re-read on each PIA0 write, and a
  CM-8 pulls PIA1 PB3 low (monitor detect).
- Tests: mid-line palette, border, mode and CSS changes, the Disto banks,
  the artifact decoder, PAL composite, the receive line, EI2 on the machine,
  2 MB through the bus, the monitor options.

### HD6309: DAA, undefined postbytes, prefix pairs, PC as an operand (#356)

These follow hoglet67's 6809Decoder, whose rules were checked against real
parts.
- DAA: with C set and A in `$80`-`$99`, the 6309 adds its own correction
  (C=1 A=`$80` gives `$00`; the 6809 gives `$E0`). V is now bit 7 of the
  result XOR C, on the 6809 core too.
- The seven indexed postbytes the 6309 leaves undefined (`[,-R]`, and
  `[n16]` with R bits other than 00) take the illegal-instruction trap: MD.IL
  is set and the CPU vectors through `$FFF0`, in 21 cycles (23 native). The
  disassembler shows them as `???`.
- `$10`/`$11` after a page prefix traps, as on a real 6309. It no longer
  chains as on the 6809.
- In ADDR ... CMPR, PC reads one byte further on (the prefetch), and
  ADDR/ADCR leave H alone. TFM with a bad register now takes 23/25 cycles
  and sets Z from W.
- Cycles were checked against the decoder's measured 6309 table, every
  opcode in both modes and all 256 indexed postbytes. This fixed TIM (4 /
  5+ / 5), ORCC/ANDCC (3 in native mode as well) and JSR indexed in native
  mode (6+).
- Not modelled, and listed in `doc/README-6809.md`: PC as an inter-register
  destination landing late, the native-mode SYNC flag bug, and SWI
  interrupted by NMI.
### MC-10 and MC6803 leftovers; the real ROMs boot (#357)

- `test_mc10_roms.cpp`: with the user's ROMs in `roms/mc10/`, Micro Color
  BASIC 1.0 boots with and without the 16K pack (19526 / 3142 bytes free),
  runs a program, CSAVEs and CLOADs it back, and LLISTs; MCX BASIC 2.1
  boots on the MC-10 (all three menu choices) and, AZERTY, on the Alice.
  Without the files the tests say so and pass.
- The printer's ready line is P22 (the RS-232 receive pin), as BASIC's
  printer routine reads it; LLIST waited for ever before. P23 is CTS.
- RS-232 input on P22: `serial loopback` and `serial tcp:PORT` (both ways),
  8N1 at the port's baud rate.
- The MCX-128 is decoded from its GAL's equations: the MC-10 keeps
  `$4000-$4FFF` while P1 is 0, the registers repeat to `$BF7F`, the
  keyboard/VDG is `$BF80-$BFFF`, the SRAM is addressed straight with A16
  from P0/P1. The 6803's writes to its own RAM and registers reach the
  SRAM under them. The VMC-10 build of the ROM (24-byte header) loads.
- Program packs: a cartridge handler for `.rom` / `.bin` (`cart`, `-i`,
  the GUI, MCP).
- MC6801/6803: the bi-phase SCI format; port 3's IS3 handshake (latch,
  flag, IRQ1, SC2 strobe); STBY and STBY PWR; internal writes seen on the
  external bus (`onInternalWrite`). The address trap is the HD6301's, not
  the 6801's.

### TRS-80: the real ROMs and DOSes boot (#354)

- `test_trs80_roms.cpp`: with the user's ROMs in `roms/trs80/`, Level I and
  Level II BASIC and the Model III ROM come up and answer `PRINT`; LDOS
  5.3.1 boots on the Model I and III, and LS-DOS 6.3.1 on the 4P (xtrs's
  free boot ROM): each takes the date and lists its directory. Without the
  files the tests say so and pass.
- `doc/README-TRS80.md`: what has been checked, and how to make the free 4P
  boot ROM work on timed hardware.

### TRS-80 add-ons: hard disk, Stringy Floppy, hi-res, Orchestra (#354)

- The Radio Shack hard disk interface: a WD1010 at `$C8-$CF` with the
  board's `$C0`/`$C1`, four drives, Matthew Reed's `.hdv` images (read,
  written back), multiple-sector commands; after xtrs.
- The Exatron Stringy Floppy (Model I): eight wafer drives at `$F0-$F7`,
  `.esf` wafers read and written as xtrs and TRS32 do, the Exatron's ROM at
  `$3000` (`esf.rom`, optional).
- The hi-res graphics boards (Model III/4): Radio Shack's and Micro-Labs'
  Grafyx Solution, 640 x 240, alone or XORed over the text, the Model 4's
  offsets and overlay, the Model III Grafyx's port `$FF` mode.
- The Orchestra-85 (Model I, `$B9`/`$B5`) and Orchestra-90 (III/4,
  `$79`/`$75`) DACs, mixed into the sound.
- The Model I's second cassette recorder (`$37E4` bit 0; `tape 2 ...` in
  the CLI) and the RS-232 board's sense switches (`expansion rs232 rs232
  300-7E1`).
- Video waits (Model III/4, port `$EC` bit 5) on the mask-programmed
  CRTC's fixed raster; the Model 4's CRTC registers are kept as written.
- Tests in `test_trs80_addons.cpp`. Booting the real ROMs and DOSes is
  still unchecked (no ROMs in mmsim).

### Model 100/200 add-ons: modem, bar code wand, RAMPAC, REX flash (#358)

- The built-in 300-baud modem (Model 100 and Tandy 200): an MC14412
  between the UART and a "phone line" that is any serial endpoint (`serial
  modem:tcp:PORT`, `modem:file:PATH`, `modem:loopback`). Port B bit 3
  switches the UART between RS-232 and the modem; the 100's `$A0` (line
  relay, carrier on) and port B bit 7 (the line, dial pulses), the 200's
  ORIG/ANS, MEN and CALL bits drive it. The far modem's tone is played on
  `$D0` bit 0 (the 200: port C bit 4), which the ROMs time to detect the
  carrier themselves; the 100's ORIG/ANS switch reads on port C bit 4
  (`serial modem:originate` / `modem:answer`). Pulse dialling is decoded;
  a TCP caller rings. With the real ROMs TELCOM dials, connects and
  goes on line on the 100 and the 200.
- The bar code reader: a wand on port C bit 3 and RST 5.5, swiped over a
  Code 39, EAN-13, UPC-A or raw pattern (`serial barcode:code39:TEXT`).
- RAMPAC / Node Datapac: 256 KB at ports `$81`/`$83`, persisted to a host
  file (`expansion sysbus rampac FILE`).
- REX and REX#: the option-socket flash card's read-driven command
  interface and AMD-style program / erase, the 1 MB image written back to
  its file (`expansion rex rex FILE`, `rexsharp`). REX Manager 4.8 runs
  and refreshes its RAM backup into the flash (checked locally).
- The Disk/Video Interface is documented as not emulated (no reference
  for its bus protocol). Details in README-M100 "Add-ons".

### Model 100/102/200: verification and tuning; 8251 sync mode, LCD busy timing, TPDD image file system (#358)

- Typed and pasted text keeps pace with the ROM's keyboard scan (columns
  0-7 read together, once a scan): SHIFT goes down 2 scans before its key
  and up 2 after, keys are held 3 scans and released 2, and typing waits
  while the ROM's type-ahead count (found in the ROM) is high. With the
  real ROMs a mixed-case line types exactly on all three models and 15
  pasted BASIC lines are stored intact (the old 60 / 40 ms pace, with SHIFT
  pressed together with the key, kept 5 of 15). A key the host repeats
  stays down once, so the ROM's own key repeat runs and SHIFT no longer
  sticks; the GUI's Page Up is CODE.
- Port polarity checked against the ROMs' code: port C's /BUSY high and
  BUSY low is the ready printer the ROM waits for; /CTS and /DSR active
  low (MAME, VirtualT); `$D0` bits 5-7 read 1 and bit 0 is only counted
  for a modem carrier. The Model 200's 8251 is clocked by the 81C55's
  TIMER OUT at x16 (its ROM's baud table); its /CTS stays asserted
  (wiring unknown).
- `LPRINT` sends CR alone at a line end, as the ROMs do: `serial
  printer:PATH` now writes CR LF (an auto-LF printer), `printer-raw:PATH`
  the bytes as sent.
- `CSAVE` / `CLOAD` with `.wav` checked on the 100 and the 200; cassette
  recordings are saved at 44.1 kHz (at 22.05 kHz `CLOAD` misread a bit),
  and a re-synthesised analog tape at 22.05 and 48 kHz with speed error
  loads. `coco::Tape::setWavRate`.
- LCD busy flags: the HD61830 holds busy for MAME's per-instruction clock
  counts (`setClockScale`; the Model 200 at 1.2288 MHz); the HD44102s are
  ticked with the CPU clock (busy time still 0: no reference gives it).
- The 8251's synchronous mode: sync characters, fill on an empty buffer,
  hunt / SYNDET (internal or the ESD pin), EH; and its /CTS input.
- TPDD: operation mode on a TPDD1 disk image uses the drive's own file
  system (pdd.sh's FCB table, space management table and sector chain):
  directory, open / read / write / append, delete, rename, format. TS-DOS
  lists and saves to such an image.

### NEC PC-8201A, Olivetti M10, Kyotronic 85 (#358)

- Three new machines join the Model 100 family, all built on the same
  `m100::System`: `pc8201a` (alias `pc8201`), `m10` and `kc85`. The Model
  100/102/200 behave as before.
- PC-8201A: port `$A0` switches the banks. `$0000-$7FFF` can be the ROM,
  the option ROM or RAM bank 2 or 3; `$8000-$FFFF` can be internal RAM,
  nothing, or bank 2 or 3. RAM is 16, 32, 64 or 96 KB. Port `$90` drives
  the cassette motor, the RTC's STB, the printer strobe and the serial
  select. Ports `$80-$8F` are the ROM cassette's address latches. The
  cassette tones (1200 or 2400 Hz, picked by SOD) come from MAME's
  hardware modulator. The keyboard has its own JIS-style layout, with
  five function keys and STOP (MAME `pc8201a`).
- M10 and Kyotronic 85: the Model 100 without its modem port. The M10's
  matrix is wired differently (MAME `olivm10`) and its ROM types AZERTY;
  `type` follows that layout.
- ROMs: `pc8201a.rom`, `m10.rom`, `kc85.rom` in `roms/m100/`. VirtualT's
  `PC8201rom.bin`, `M10rom.bin` and `KC85rom.bin` are accepted too. New
  tests use stand-in ROMs only (`test_kyocera_siblings.cpp`). See
  README-M100.

### VICE test programs: G64 and P64 disks on the true drive (#364)

- The 1541 reads P64 images (flux pulses): BeRo's P64 reference decoder
  from VICE (`drive1541/main/p64.cpp`, zlib licence), with each half-track's
  pulses turned into bit cells as VICE's `P64PulseStreamConvertToGCR` does.
- The VICE runner mounts the list's G64 and P64 entries (scratch copies)
  on the true drive: `drive/hls-protection/hlstest`, `drive/rpm/rpm1`-`rpm3`
  (G64 and P64), `drive/scanner/scanner35`, `40`, `42` and `drive/skew/skew2`
  (G64). All 11 pass.
- Test `p64_pulses_to_gcr_round_trip`.
- VICE test list: 906 passed, 0 failed, 1 won't do of 907 (was 895 of
  896); the won't-do is `REU/floatingbus/floating3b` (#346).

### VICE runner: `floating3b` as "won't do" (#346)

- The VICE test-program runner now has a won't-do list (`VICE_WONT_DO`):
  programs listed with the reason mmsim keeps its behaviour, counted apart
  from the failures. First entry: `REU/floatingbus/floating3b`. mmsim reads
  the real C64's result, but the old CIA's timer B bug (real in cascade mode,
  `cia8`) costs it 8 extra cascade periods past the VICE-calibrated 1.5G
  cycle limit. VICE fits only because its lazy cascade alarm never meets the
  bug in that loop. Details in README-C64 §2.15.

### SID: the 6581's noise writeback fitted to real-chip samplings (#347)

- The 6581's noise writeback rules are fitted to VICE testprogs
  `SID/wb_testsuite`'s samplings (OSC3 on two 6581s, all 64 noise
  combinations) and to `SID/wf12nsr`'s real-chip data:
  - in pulse + noise (`$C`) the output pulls OSC3 low at once, but the
    register only through a shift (a clocked one, or the test bit's rise
    after one);
  - a change to noise alone writes nothing back, except from `$F` when the
    test bit rose with `$F` selected (`SID/noiselfsrinit`);
  - releasing the test bit from `$D`-`$F` into `$C`-`$F` pulls the taps of
    output bits 4-6 low.
- New tests: `sid_noise_writeback_6581_matches_samplings` (the suite's
  sequence against all 64 sampled combinations, unstable ones against either
  chip), `sid_noise_writeback_6581_matches_wf12nsr`,
  `sid_noise_writeback_6581_test_bit_rising_with_f`.
- All 102 SID programs in the VICE list pass (were 93). VICE test list:
  895 pass / 1 fail of 896; the one left is `REU/floatingbus/floating3b`
  (#346, a known failure).

### VIC-II: the collision registers' delayed clear and DMA delay's idle fetch (#343, #344)

- Reading `$D01E` / `$D01F` clears the register only after the next cycle's
  pixels have been drawn (VICE vicii-cycle.c clear_collisions), so a
  collision in the 12 pixel times after the read is lost: VICE testprogs
  `VICII/spritevssprite` now passes (as on Hoxs64 and the Chameleon; VICE
  fails it).
- DMA delay: a badline started by a `$D011` write while the VIC-II is idle
  makes the first g-access after the write read `$38FF` instead of the idle
  `$3FFF` (6569 / 6567R8, after the test's measurements; some 8565s read
  `$3807`), which the sprite-background collisions see: `VICII/vsp-tester`
  now passes (only Denise and Z64K did). It timed out before: with both
  collision reads 0 it ran `INC $0000`, which wrecked the CPU port.

### 1541: a bit-level head, head inertia, VICE's D64 layout (#360)

- The true drive's head works on bits: the disk turns once every 200,000
  cycles (300 rpm) whatever the speed zone, and the head reads and writes
  the track's 8 x size bit cells as they pass. Ten 1 bits are a SYNC; a
  byte is ready every 8 bits after one. VICE testprogs `drive/rpm/rpm3`
  (which writes a track of one long SYNC and times a turn) passes.
- The head follows the stepper with inertia: it moves a half track only once
  a phase has held for 1,000 cycles, so a step out and back too quickly
  leaves it in place (`drive/inertia`, Krill's drive-emu-check, which VICE
  fails). On a step it keeps its angle, scaled between the track sizes.
- D64s are laid out as VICE's: its gaps (8, 17, 12, 9 bytes), a tail gap,
  each track's skew, and its error encodings (2: header ID `$FF`, 11: ID1
  changed). Tracks past the image's are unformatted and writable; empty
  half-tracks have no flux. The DOS's SEAK takes an error-22 data block
  (ID `$00`) for a header, so where the sectors sit decides what the
  error-map scanners read: `drive/scanner/scanner35e`, `40e`, `42e` pass.
- VICE runner: an injected PRG leaves the KERNAL's device number at 8, as a
  load from drive 8 does; `general/fuxxortest/test-fuxxored` passes.
- Test `drive1541_error_map_job_codes`: the DOS's read jobs on a D64 with an
  error map return each error's code, and errors 22 and 23 still read.
- VICE test list: 884 pass / 12 fail of 896 (was 878 / 18). The 12 left are
  the SID `wb_testsuite` (9, #347), `floating3b` (#346), `spritevssprite`
  (#343) and `vsp-tester` (#344).

### A true-drive 1541 (#341)

- New device `drive1541` (`Drive1541`, plugin `mmemu-plugin-drive1541`): a
  1541 at the chip level.
  - Its own 6502 runs the DOS ROM (`roms/c64/dos1541.bin`, CBM DOS V2.6)
    at 1 MHz against the host's clock.
  - 2K RAM, VIA1 (the serial bus, with the ATN acknowledge XOR) and VIA2
    (the head).
  - A disk as GCR tracks: D64 encoded as the DOS formats it (error bytes
    included), G64 as stored. Writes are decoded back into the D64.
  - The computer's side is an `IPortDevice` for a CIA port. See
    `doc/README-1541.md`.
- The 6502 has an SO pin (`setOverflow`): the 1541's byte-ready sets V.
- The 6522 VIA's T1 latches read back at `$x6`/`$x7`; the 1541 DOS loads T1
  from them.
- The 6522 VIA's timers follow VICE's `viacore.c`:
  - T1 counts N, ..., 0, `$FFFF`, then reloads, in one-shot mode too. Its
    flag comes the cycle after it reads 0, armed by a T1CH write (once in
    one-shot mode). PB7 follows T1.
  - T2 counts through `$FFFF` with one IRQ per write. It is an 8-bit timer
    with the shift register on it, and takes a cycle to switch to or from
    PB6 counting.
  - IER reads with bit 7 set. See `doc/README-6522.md`.
- The drive's serial bus is timed exactly, for the fast loaders' 2-bit
  transfers:
  - each side's changes are stamped in a common time unit and seen from
    then;
  - the drive runs behind and catches up when the C64 touches the port;
  - its VIA samples the port at the start of the cycle.
- The drive's address decoding is a 1541's: RAM and the VIAs mirrored
  through `$7FFF`, the rest open, reading the bus's last byte. The CPU's
  dummy reads of RAM reach the bus.
- The VICE runner uses the true drive for the `drive/`, `vdrive/` and
  `general/fuxxortest` programs (every program with
  `MMEMU_VICE_TRUEDRIVE=1`). It mounts a scratch copy of each disk, since
  `drive/format` formats its disk.
- VICE testprogs that pass:
  - all 19 of `drive/viavarious`;
  - `drive/1541-testsuite` (both disks), `defaults`, `diskid`, `format`,
    `iecdelay`, `interrupts/timera`, `openbus`, `openbus2`, `rpm1`, `rpm2`,
    `selftest`, `skew1`;
  - `drive/scanner` 35, 40 and 42;
  - `vdrive/bustakeover`, `vdrive/sa-check`;
  - `general/fuxxortest/ef2-inst1`.

  878 pass / 18 fail of 896 (was 840 / 56), no regressions.

### Tandy Model 100 / 102 / 200 (#334)

- New `mmemu-plugin-m100.so` (`src/plugins/machines/m100`): machines
  `model100` (alias `m100`), `model102` and `model200` on the 8085 core at
  2.4576 MHz, with the memory and I/O maps of the Model 100 Technical
  Reference, VirtualT and MAME's `kyocera.cpp`.
  - Model 100/102: the 32 KB ROM, RAM down from `$FFFF` (100: 8-32 KB;
    102: 24 or 32 KB; the `ram` expansion slot), and the option ROM
    socket switched by port `$E0` bit 0. The ten-HD44102 240x64 LCD, the
    81C55 (keyboard columns, LCD selects, RTC pins, the speaker / baud
    timer), the IM6402 UART (RST 6.5), the uPD1990AC clock (TP on RST
    7.5) and the keyboard matrix at `$E0`.
  - Tandy 200: the 72 KB ROM in banks (main, MULTIPLAN, option) through
    port `$D0`, 24-72 KB of RAM in three 24 KB banks at `$A000-$FFFF`,
    the HD61830 240x128 LCD, the RP5C01 clock and an 8251 USART.
  - The speaker from the 81C55's TIMER OUT (or port B bit 5) to the audio
    output; the LCD in two colours, doubled; the host keyboard by position
    (the GUI now sends the Model 100's keys positionally).
  - `serial` attaches the UART: `loopback`, `file:`, `tcp:`, `tpdd:DIR`,
    `tpdd2:DIR` or a disk image; `serial printer:PATH` captures the
    parallel printer. The cassette is `.wav` through SOD/SID (the CoCo
    plugin's recorder). The power switch (TRAP, then power-off) and the
    reset button are screen buttons; snapshots cover the whole machine.
  - Option ROMs: `rom optrom FILE`, `cart FILE.bin`, `-i FILE.rom`.
  - The ROMs are the user's (`roms/m100/m100.rom`, `m102.rom`, `t200.rom`,
    gitignored; MAME's and VirtualT's file names are accepted too). Without
    one, a generated stand-in says so on the LCD. `roms/m100/hardware.sym`
    names the ports and the RST vectors.
- New 8251 USART device (`src/plugins/devices/i8251`): asynchronous mode
  (mode and command instructions, internal reset, TxRDY / RxRDY / TxEMPTY,
  overrun, framing and parity errors, DSR) on a `SerialEndpoint`, clocked
  by TxC/RxC; synchronous mode is accepted but not run.
- TPDD: "M1\r" now holds across the status request until TS-DOS's CRs
  end the DME session, as VirtualT's server does; TS-DOS 4.00 lists a
  host directory.
- Tests: each machine boots a stand-in that draws on its LCD, the memory
  maps and option ROM switching, the keyboard scan, RST 7.5 from the clock,
  the timer-driven speaker, UART loopback (IM6402 and 8251), a TPDD
  directory read through `serial tpdd:DIR`, the printer, the Tandy 200's
  RAM and ROM banks, the clocks' ports, power, snapshots and the cassette;
  8251 unit tests. With the real ROMs (not in the repository) the three
  machines boot to the menu, BASIC runs, `OPEN "COM:..."` and `LPRINT`
  reach their files, Multiplan starts on the 200, and TS-DOS 4.00 (an
  option ROM) reads the TPDD.

### Intel 8085 CPU (#334)

- New `mmemu-plugin-8085.so` (`src/plugins/8085`) with the `I8085` core,
  for the Tandy Model 100/102/200's Oki MSM80C85. It registers core `8085`,
  an Intel-mnemonic disassembler and a line assembler for ISA `8085`, and a
  `raw8085` machine with 64 KB of RAM.
- The core has the 8080 set plus RIM/SIM, with the 8085's T-states. It also
  has the undocumented DSUB, ARHL, RDEL, LDHI, LDSI, RSTV, SHLX, JNK, LHLX
  and JK, and the undocumented V and K flags as Ken Shirriff's die analysis
  describes them. As on the 8085, ANA sets AC and bit 3 reads 0.
- Interrupts:
  - TRAP is edge- and level-sensitive. RST 7.5 is a rising-edge latch.
    RST 6.5 and 5.5 are level-triggered, and all three are masked by SIM.
    INTR reads its vector (RST n or CALL nn) through a callback.
  - The priorities are TRAP > 7.5 > 6.5 > 5.5 > INTR. EI's delay, RIM
    (including the IE value after a TRAP) and waking from HLT are
    emulated.
  - An acknowledge hook reports each interrupt taken, and RIM/SIM expose
    SID and SOD.
- The GDB server reports the 8085's registers in GDB's Z80 order (AF BC DE
  HL SP PC).
- Tests cover every instruction group, the V/K flags, the cycle counts,
  each interrupt kind and the assembler round trip. With
  `MMEMU_8080_TESTS` set, they also run TST8080, 8080PRE, CPUTEST and Ian
  Bartholomew's 8085 exerciser (8085EXM, real-8085 CRCs) under a CP/M BDOS
  stub. See `doc/README-8085.md`.

### Model 100 devices (#334)

- The Tandy Model 100/102/200's peripheral chips as standalone devices,
  ready for the machine plugin: the HD44102 column driver and the Model 100's
  ten-chip 240x64 panel (`M100Lcd`, MAME/VirtualT geometry), the Model 200's
  HD61830 controller (graphic and character modes; a generated stand-in for
  the HD61830A's internal font), the 8155/MSM81C55 RAM-I/O-timer (all four
  port C modes, the four timer output modes), the IM6402 UART, the
  uPD1990AC clock (with the uPD4990A as a variant) and the Model 200's RP5C01
  clock, both running on emulated time from host time plus an offset.
- `SerialEndpoint` (`src/plugins/devices/serial_endpoint`): `none`,
  `loopback`, `file:`, `tcp:` and registered schemes as one reusable object.
- The Tandy Portable Disk Drive (TPDD and TPDD2) as a serial endpoint:
  operation mode on a host directory (with TS-DOS sub-directories and the
  DME request), the TPDD1's FDC mode and the TPDD2's sector cache on a
  `.pdd1`/`.pdd2` or raw disk image.
- `doc/README-M100.md` (devices); unit tests for each device, including the
  composed Model 100 bitmap and a TPDD conversation through the IM6402.

### HD6309 CPU (#332)

- New `HD6309` core (`src/plugins/6809/main/cpu6309.{h,cpp}`), core name
  and disassembler ISA `6309`, and a `raw6309` machine. It subclasses
  `M6809` and is a drop-in for it. The 6809 core is unchanged, except that
  its internals are now protected rather than private.
- Registers E, F, W, Q, V and MD. Emulation and native mode, counted bus
  cycle by bus cycle: the 6809's counts in emulation mode and the 6309's in
  native mode. Native-mode interrupt frames include E and F, and FM makes
  FIRQ stack the entire state.
- All the 6309 instructions: the E/F/W/D/Q group, the inter-register ops,
  PSHSW/PULSW/PSHUW/PULUW, TFM (interruptible and restartable), the bit
  ops, MULD/DIVD/DIVQ, SEXW, LDMD, BITMD and AIM/OIM/EIM/TIM. Also the W
  indexed modes, the E/F/W offsets, and TFR/EXG with the 6309's register
  codes.
- Illegal-instruction and divide-by-zero traps through `$FFF0`, with MD bits
  6 and 7.
- `doc/README-6809.md` lists the references and the choices made where they
  disagree. `test_cpu6309.cpp` checks emulation mode against the 6809 core on
  random programs, and the cycle counts against Atkinson's table.

### Color Computer 3 (#332)

- The TCC1014 GIME (`src/plugins/devices/gime`): the MMU (two tasks of eight
  8 KB page registers over 128 or 512 KB, 128 KB mirroring as on the board,
  the constant page, the MC1/MC0 ROM maps, TY), the SAM bits it keeps (V, F,
  R1 for 1.79 MHz, TY), the interrupt controller (`$FF92`/`$FF93`: TMR,
  HBORD, VBORD, EI2, EI1 keyboard, EI0 cartridge; reads acknowledge), the
  12-bit timer at the line rate or 3.58 MHz with the 1986 (+2) and 1987 (+1)
  counts, and the video: 32/40/64/80-column text with attributes (colours,
  underline, blink) in the GIME's font, 1/2/4-bit graphics at 16-160 bytes a
  row up to 640x225x4 and 320x225x16, 192/200/225 lines, lines per row, the
  vertical and horizontal offsets and the 256-byte virtual row, VSC, the
  border, 50/60 Hz, the 64-colour palette on an RGB (CM-8) or composite
  monitor, and the VDG-compatible modes through the palette with the GIME's
  lower case. Horizontal timings per revision after XRoar's measurements.
- `coco3` and `coco3p` (PAL) in the coco plugin: the CoCo 2's PIAs, keyboard,
  joysticks (the hi-res interface and the mouse), sound, cassette, bit banger
  and cartridge port (ROM Paks, the Multi-Pak, the FD-502 with Disk BASIC
  1.1, the Deluxe RS-232 Pak, the Orchestra-90) around the GIME, its /IRQ
  and /FIRQ with the PIAs'. `coco3.rom` (32 KB, user-supplied) from
  `roms/coco/`; expansions `ram` (128K/512K), `monitor` (composite/rgb),
  `gime` (1986/1987). `coco3h`: the same with the HD6309 and 512 KB.
- Tests: the GIME's MMU, ROM modes, palette, timer and interrupts on both
  revisions, each video mode family's pixels, the offsets, and a CoCo 3
  running a stand-in ROM with a 40-column screen.
### VICE's test programs: VIC-II collision IRQs and the sprite DMA state machine (#345, #342)

- `$D019` reads and writes, and `$D01A` writes, see the sprite collisions so
  far. While a collision IRQ is enabled and unflagged, the collisions are
  evaluated every cycle, so the IRQ comes in the cycle of the collision.
  VICE testprogs `interrupts/irq-ackn-bug/irq-ack-vicii` passes.
- Sprite DMA and display are VICE's per-sprite state machine:
  - `mc`, `mcbase` and the Y-expansion flip-flop;
  - the DMA checks in cycles 55 and 56 (56 and 57 on NTSC), MCBASE in 16,
    the display check in 58;
  - the `$D017` sprite crunch.

  They replace working the DMA out from the Y register. DMA runs on when Y
  moves or the sprite is disabled, and restarts straight after it ends; BA,
  the Phi1 fetch value and the collisions follow it.
- Without DMA, a sprite's data register loads the CPU's last bus value
  (`ICore::lastBusData`, `IBaSource::setPhi2Source`) and an idle fetch.
- VICE testprogs `VICII/spriterestart` and `general/fuxxortest/ef2-inst2`
  pass. `test-fuxxored` still needs `ef2-inst1` (a true drive, #341).
  840 pass / 56 fail of 896, no regressions.

### VICE's test programs: C64/autostart/defaults, loaded from disk (#348)

- The C64's drive 8 is now the line-level 1541 the C128 and Plus/4 use
  (`iec_drive`, `IecDrive`), in place of `VirtualIECBus`, whose loads stalled
  after `LOADING`. `IecDrive` is an `IPortDevice` for a CIA port, and the C128
  uses that instead of its own adapter. Its host-folder DOS also tries
  `<name>.prg` for a name without an extension.
- The VICE runner honours `mountd64:`, and a list comment asking for the
  program to be loaded by name. It types `LOAD"NAME",8,1` and `RUN`, as
  VICE's disk autostart does, instead of injecting the program.
- CIA reset clears PRA and PRB to 0, as on a 6526; they were `$FF`.
- An undriven CIA port bit floats high. On CIA1 Port A it no longer selects a
  keyboard column. On the serial port its 7406 inverter pulls the line low.
- The runner gives drive 8 a scratch folder (`/tmp/mmemu_vice_drive8`) when
  nothing is mounted: `REU/QuickReuTest` saves its log to it.
- VICE testprogs: both `C64/autostart/defaults` entries pass. Honouring
  `mountd64:` adds 21 list entries: `defaults` and two `SID/resid-test`
  programs pass, and 18 in `drive/` and `vdrive/` fail because those
  directories aren't exported (#341). 837 pass / 59 fail of 896, no
  regressions.

### VICE's test programs: the SID's oscillators and envelopes as reSIDfp (#317)

- The SID's waveform and envelope generators are ported from reSIDfp
  (libsidplayfp, GPL-2.0-or-later), into a new `sid_voice.cpp`. The noise LFSR
  now shifts in two phases after accumulator bit 19 rises, with reSIDfp's
  writeback rules. TEST holds the shift and lets the LFSR fade to 1s. With no
  waveform selected, the output floats, then fades. The 8580's OSC3 is a
  cycle late for triangle and saw. The accumulators power up at `$555555`.
- The envelope: a 15-bit rate LFSR, the gate pipeline, ENV3 a cycle late and
  a power-up level of `$AA`.
- Reading a write-only SID register halves what is left of the data bus
  value's life, as reSIDfp, and clears the value when that reaches 0.
- VICE testprogs SID: 93 of 102 pass, up from 17. The 9 left are
  `wb_testsuite` cases that reSIDfp fails as well.

### TRS-80 MC-10 Micro Color Computer and the MC6803 (#333)

- New CPU plugin `mmemu-plugin-6801`: the **Motorola MC6801/MC6803** (cores
  `6803` and `6801`): the 6800 set with the 6801's additions (MUL, ABX,
  ADDD/SUBD/LDD/STD, PSHX/PULX, LSRD/ASLD, BRN, JSR direct, CPX with all
  flags), the data sheet's cycle counts, the undocumented opcodes as XRoar
  found them, NMI/IRQ1/IRQ2/SWI/WAI, and the on-chip peripherals: 128 bytes
  of RAM, the modes, ports 1-4 with their DDRs, the free-running counter
  with output compare and input capture (TOF/OCF/ICF and their clearing
  sequences), the SCI (rate generator, TDR/RDR, overrun/framing, wake-up)
  and RAM control. Motorola-syntax disassembler and a line assembler
  (toolchain ISA `6803`); `raw6803` (64 KB) for the debugger. See
  `doc/README-6803.md`.
- New machines `mc10`, `mc10-4k` and `alice` (`mmemu-plugin-mc10`): the
  MC6803 at 0.89 MHz, the shared MC6847 VDG driven from the `$BFFF` latch
  and fetching the internal RAM itself, 4 KB at `$4000`, the keyboard
  matrix (port 1 columns, rows at `$BFFF`, row 6 on P21), 1-bit sound, the
  cassette (`.c10`/`.cas`/`.wav`, load and save; a `.c10` with `-i` types
  CLOAD and plays), the serial printer port on P20 decoded to a file (raw
  or the TP-10's 32-column paper). Expansion port: the 16K RAM pack (by
  default), program packs at `$5000`, and the MCX-128 (128 KB, its BASIC
  EPROM). The Matra Alice: PAL, AZERTY. Micro Color BASIC is the user's
  (`roms/mc10/mc10.rom`, or `MMEMU_MC10_FIRMWARE`); without it a stand-in
  says so. See `doc/README-MC10.md`.
- The CoCo's cassette code also reads and writes `.c10`.

### TRS-80 Model I, III, 4 and 4P (#330)

- New machines `trs80m1` (Level II BASIC with the Expansion Interface),
  `trs80m1l1` (Level I), `trs80m3`, `trs80m4` and `trs80m4p`
  (`mmemu-plugin-trs80`), on mmsim's Z80 and WD17xx: each model's memory
  map (the Model 4's port `$84` maps, 32K banks of 128 KB and video page;
  the 4P's boot ROM at port `$9C`), the keyboard matrix at `$3800`, 64 x 16
  / 32 x 16 text with 2 x 3 block graphics (the Model I without D6 unless
  `expansion lowercase` fits the lower case mod; the III/4's special and
  alternate characters; the Model 4's 80 x 24 and inverse video), the
  40 Hz (Model I EI), 30 Hz and 60 Hz (Model 4 at 4 MHz, `speed 4`) clock
  interrupts, the Model III/4 interrupt and NMI latches (`$E0`, `$E4`),
  the Model 4's sound bit (`$90`).
- Disks: the Model I EI's FD1771 (with a Percom or Radio Shack doubler:
  `expansion doubler`) and the III/4's FD1793 with INTRQ to NMI and the
  `$F4` WAIT released by DRQ; DMK, JV1 (also as `.dsk`) and JV3 by `-i` or
  `disk mount 1` (= drive `:0`); the GUI's drive pane shows them.
- Cassette `.cas` (250, 500 and 1500 baud, xtrs's pulse shapes; the III/4's
  high speed through its rise/fall interrupts) and `.wav`, play and record;
  the printer port to a file (`serial printer:PATH`); the RS-232 board's
  TR1602 (`serial loopback`, `file:`, `tcp:`); /CMD programs by `-i`.
- ROMs are the user's, in `roms/trs80/` (git-ignored) or
  `MMEMU_TRS80_FIRMWARE`, with a built-in font when there is no character
  generator ROM; `roms/trs80/hardware.sym` names the I/O. Tests use
  hand-assembled stand-in ROMs. See `doc/README-TRS80.md`.
- The CoCo's `.cas` loader now also mounts a `.cas` on another machine's
  recorder (both plugins take the extension).

### VICE's test programs: the fuxxortest programs and the SID's data bus

- **Runner:** a list directory without its trailing `/`
  (`../general/fuxxortest,...`) is joined with one, so the eight fuxxortest
  programs are found.
- **SID data bus** (reSID 1.0): a write-only or unused register reads the last
  value written or read on the chip, which fades to 0 after `$1D00` cycles
  (6581) or `$A2000` (8580); before, each register read back its own last write.
- VICE programs now passing: `general/fuxxortest` `ef1-nmi`, `ef2-inst3`,
  `ef2-inst4a`, `ef2-inst4b`, `ef2-inst4c`; `SID/busvalue`. Still failing: `ef2-inst1` (needs a
  true drive), `ef2-inst2` (a sprite collision on the line a sprite's DMA
  starts), `test-fuxxored` (all of them in one).
  Test: `sid_bus_value_fades`; `mega65_integration_dual_sid` reads each SID's bus.

### VICE's test programs: open I/O, the light pen and the VIC-II's Phi1 fetches

- **Open I/O:** a read of `$DE00-$DFFF` that no cartridge answers returns the
  VIC-II's Phi1 bus value (machine JSON `"openBus"`).
- **Phi1 fetches:** idle fetches outside the g-accesses are from `$3FFF`; a
  g-access in the idle state reads `$39FF` with ECM.
- **VIC-II registers:** bits that aren't there read 1 (`$D016`, `$D018`,
  `$D019`, `$D01A`), as VICE.
- **Light pen:** CIA1 PB4 driven low triggers it (CIA port B write callback,
  `"portBWriteCallback": "light_pen"`): a cycle later, once a frame, latching
  `$D013`/`$D014` and the light pen IRQ (VICE `vicii-lightpen.c`).
- **Frame start:** the frame begins in cycle 1 of line 0, as VICE: through
  cycle 0 `$D011`/`$D012` still read line 311; line 0's raster IRQ and the
  light pen's frame reset come a cycle later.
- VICE programs now passing: `C64/openio/gauntlet`, `VICII/lplatency`,
  `VICII/phi1timing`; `VICII/split-tests/lightpen` (all 1280 bytes as a real 6569).
  Tests: `vic2_unused_bits_read_one`, `vic2_light_pen`, `vic2_raster_wraps`.

### TRS-80 Color Computer 1, 2 and 2B (#331)

- New machines `coco` / `coco2`, `coco1` and `coco2b` (`mmemu-plugin-coco`):
  the 6809E with three new chips, each reusable: the **MC6847 VDG** (every
  alphanumeric, semigraphics and graphics mode, CSS, mid-line mode
  changes, NTSC timing with HS/FS, PMODE 4 artifact colours off /
  blue-red / red-blue, and the **MC6847T1**'s lower case on the 2B), the
  **MC6883 SAM** (its control register at `$FFC0-$FFDF`, map types 0 and
  1, 4/16/64K multiplexing, the video address counter's dividers, CPU
  rates with the address-dependent "speed-up poke") and the **MC6821 PIA**
  (a new device: mmsim's 6520 clears port B's flags on a write and starts
  at `$FF`, the 6821 doesn't).
- 4, 16, 32 or 64 KB (`expansion ram`); the keyboard matrix from the host
  keyboard; analog joysticks through the DAC and comparator (host stick,
  pad or mouse); DAC, single-bit and cartridge sound; cassette `.cas` and
  `.wav` (play, record, save) with the motor relay; the bit banger to a
  file (`serial file:`).
- Cartridges: ROM Paks (`.ccc`, `.rom`; `cart` or `-i`) start themselves
  through the CART FIRQ; the Multi-Pak Interface (`$FF7F`, four slots),
  the Orchestra-90, the Deluxe RS-232 Pak (the 6551) and the FD-500 disk
  controller (Disk BASIC, its latch and a WD2793 with HALT on DRQ and NMI on
  INTRQ; JVC/VDK/DMK images with `disk mount 1` = DRIVE 0, or `-i`) through
  `expansion`.
- BASIC ROMs are the user's, in `roms/coco/` (git-ignored) or
  `MMEMU_COCO_FIRMWARE`; `roms/coco/hardware.sym` names the I/O. Tests use
  hand-assembled stand-in ROMs. See `doc/README-COCO.md`.
- The **Hi-Res Joystick Interface** (Radio Shack 26-3028) on either port
  (`expansion joyright hires` / `joyleft hires`, `normal` to take it off):
  as MAME's model, writing the DAC 0 starts a ramp and the comparator rises
  560 µs + position × 4856 µs / 1023 later, so a timing loop reads the stick
  far finer than the DAC's 64 steps; the host mouse moves the stick on it.
- The MC6821's **IRQ delay** (tRS3): /IRQ follows an active Cx1/Cx2 edge 1
  us later (as XRoar), timed from the VDG's HS/FS edge itself; the flags
  read set at once.
- The SAM's video counter under mid-line V changes (the divider "glitches")
  and mid-frame F and rate changes, tested step for step against XRoar's
  model.

### Dragon 32 / Dragon 64 and PAL timing (#331)

- New machines `dragon32`, `dragon64` and `tano` (the NTSC Dragon 64) in
  `mmemu-plugin-coco`, from the CoCo's code: the Dragon keyboard matrix
  (rows rotated), 16 KB BASIC at `$8000`, the parallel printer port (PIA0
  port B data, PIA1 PA1 STROBE, PB0 BUSY, CA1 /ACK; `serial file:`), PIA1
  PB2 as the RAM size (Dragon 32) or ROM select (Dragon 64: the second,
  64K-mode BASIC), PIAs decoded at A2 low, and the Dragon 64's 6551 at
  `$FF04` (`serial loopback` / `tcp:` / `modem`).
- **DragonDOS** cartridge (`expansion cart dragondos`): its ROM, a WD2797 at
  `$FF40`, the latch at `$FF48` (drive, motor, density, precomp, NMI
  enable), DRQ on CART (FIRQ) and INTRQ to /NMI; VDK/JVC/DMK images with
  `disk mount 1` (or `-i`) = DragonDOS's drive 1. ROM cartridges `.dgn`.
- **PAL timing** in the MC6847 (`setPal`, as XRoar's vdg_pal): the board
  stops the VDG for 50 blank lines a frame (312 lines, 50 Hz; the Dragon 64
  without HS during them); the PAL crystals (14.218 MHz Dragon, 14.23753 MHz
  CoCo) time sound, tape `.wav`, disk and serial; no artifact colours. A PAL
  CoCo too: `cocopal` (HS inverted to PIA0 CA1).
- ROMs are the user's, in `roms/dragon/` (ignored) or
  `MMEMU_DRAGON_FIRMWARE`; `roms/dragon/hardware.sym` names the I/O. See
  `doc/README-DRAGON.md`.

### WD17xx floppy disk controller and disk images (#330, #331)

- New device plugin `wd17xx`: the Western Digital FD1771, FD1791/1793/1795/1797,
  WD2791/2793/2795/2797 and WD1773 floppy controllers, for the CoCo's
  FD-500 cartridge and the TRS-80 Model I/III/4. All Type I-IV commands
  (Write Track formats from the raw stream with `$F5`-`$F7`), status bits
  per command type, INTRQ and DRQ as callbacks or signal lines, the
  inverted data bus, side compare / side select output and 1771 data marks
  and sector lengths of each variant.
- Timing in machine cycles: step rates, head settling, a 300 RPM disk with
  index pulses, a byte every 32 us (MFM) / 64 us (FM), lost data when the
  CPU is late, record not found after five index pulses.
- Four drives with motor, ready, write protect and side; images held as raw
  tracks (DMK-style) with JVC, VDK, DMK, JV1 and JV3 loaders and savers;
  writes go back to the file. See `doc/README-WD17XX.md`.

### CLI: `-i` attaches cartridges; `.<instruction>` on non-6502 CPUs

- `load` (and so `-i`) attaches a file that no image loader or drive takes
  as a cartridge, as `cart` does: `mmemu-cli -m gameboy -i game.gb` (it
  said "No loader found"). `cart` takes a quoted path too.
- `.<instruction>` no longer falls back to the 6502 assembler on CPUs
  outside the 65xx family (a typo valid as 6502 became 6502 bytes on a
  Game Boy or Z80), and on those it runs the instruction just below the
  stack rather than at `$0200` (cartridge ROM on the Game Boy, where the
  write went to the mapper). The bytes it borrows are put back, at `$0200`
  too.

### VICE's test programs: REU, GeoRAM and power-up RAM

- **Power-up RAM:** the C64's RAM comes up in VICE's pattern (two `$00`, then
  `$FF`/`$00` in fours, inverted every 16K), not zeroes: a JSON bus's `"ramInit"`
  (`"c64"` or the pattern's values; `ram_init_pattern.h`). The REU's RAM comes up
  in VICE's 1764 pattern. Random bit flips are left out, so runs repeat.
- **$00/$01:** a 6510 write there also stores the VIC-II's Phi1 bus value in the
  RAM underneath (VICE `zero_store`), which the REU sees. The VIC-II estimates
  its Phi1 fetch per cycle from VICE's tables (`IBaSource::phi1Value`).
- **VIC-II mirrors:** the C64 decodes the VIC-II through `$D000-$D3FF` (VIC-II
  `decode` option), so the unused `$D0FE` reads `$FF`.
- **REU and BA:** a write to the C64 goes in the first cycle BA is low only, as
  VICE's `reu_clk_inc_post_write` (45 free cycles a line under 8 sprites).
- **$FF00 trigger:** the REU takes the bus at once, so `INC $FF00`'s second write
  never reaches memory.
- **Collisions:** the VIC-II keeps its graphics and sprite fetches as they
  happen while sprites are on; the vertical border flip-flop is modelled, and
  idle graphics collide in an opened border.
- **Runner:** `MMEMU_VICE_RUN` takes the list's options (`reu256k`, `cia-new`) and
  prints the cycles a program took.
- VICE programs now passing: `C64/raminitpattern` (3), `C64/bankio`,
  `general/ram0001`, `REU/mirrors256k`, `REU/floatingbus` (`floating4a`,
  `floating4b`), `REU/cpuport`, `REU/rmw-trigger` (2; VICE fails these),
  `REU/bonzai` (`checkchar`, `spritetiming`), `GEO-RAM/newtest-auto`.
  `floating3b` reads what the real C64 does but takes 1.74 billion cycles to
  its 1.5 billion limit: its wait loop's ICR reads hit the old CIA's timer B
  bug 8 times out of 54 underflows.
  Tests: `ram_init_pattern_c64`, `cpu6510_port_write_stores_phi1_in_ram`,
  `vic2_decode_window`.

### Game Boy: AGE's oam-write-dmgC left out of the survey

- Its starred row (the writes 2 machine cycles in) lands on the mode edges,
  and on a real DMG its result changes from line to line within one run,
  with when the LCD was last turned off (its author's note, unexplained);
  AGE's own emulator leaves it out (`build/test-blacklist.txt`). The DMG
  survey is now 119 PASS, 0 FAIL.

### Game Boy Color: the PPU half a dot from the CPU

- Each speed switch moves the LCD half a dot from the CPU (AGE's "LCD
  alignment offsets"): in double speed, the CPU reading every other dot,
  nothing shows; back at normal speed the PPU is a whole dot on, and the
  CPU sees it at dot phases it otherwise never does. Modelled as a PPU
  dot more on each switch back to normal speed with the LCD on. AGE's `lcd-align-ly-cgbE` and `spsw-mode0-cgbBCE` pass.
- The CGB's LY by the dot, as AGE's (either speed): a line's number from its
  fourth dot, the one before ANDed with it on the third (the LY & (LY + 1)
  glitch), LY 153 for 5 dots. Without a speed switch the CPU only ever
  reads it on the fourth dot of four, where it is as before.
- The DMG checks for interrupts a dot before the machine cycle's end: one
  the PPU raises on a cycle's last dot (mode 0 with SCX & 7 at 3 or 7) is
  taken a cycle later. AGE's `stat-int-dmgC-cgbBCE` passes on the DMG; the
  halted DMG's check is unchanged (Mooneye's `hblank_ly_scx_timing-GS`).
- With the noise channel above, the surveys: CGB 192 PASS, 0 FAIL,
  3 skipped; DMG 119 PASS, 1 FAIL (AGE's `oam-write-dmgC`,
  whose starred row its author finds changing with when the LCD was last
  turned off, and here from line to line).

### Game Boy: the noise channel as SameBoy

- The noise channel (APU channel 4) is SameBoy's rather than Mesen2's
  period timer: a free-running 14-bit counter counted every divisor (2 MHz
  cycles, 2 for divisor 0) whose bit `NR43 >> 4` rising clocks the LFSR, so
  an NR43 write mid-note keeps the counter's phase; the trigger's first
  count from the cycle alignment (`prepare_noise_start`); NR43 written as
  the counter reloads reloading it with the new divisor; the shift's
  intermediate value on an NR43 write stepping or glitching the LFSR (the
  CGB as a CGB-E, the DMG as SameBoy's DMG); the DMG's trigger delayed 6
  cycles off alignment and its feedback latched on the counter bit's
  falling edge; the counter running on with the channel off until the DAC
  is turned off.
- SameSuite's `channel_4_freq_change` now passes (the other channel 4
  tests, `cgb_sound` and `dmg_sound` still pass).

### Game Boy Color: the test ROMs

- With the PPU, CPU, speed switch and APU timing below: the CGB survey is
  189 PASS, 3 FAIL, 3 skipped (was 157 PASS, 38 FAIL); the DMG survey, now
  with AGE's DMG-C tests, 118 PASS, 2 FAIL (the 109 that passed still do).
- Mooneye's `boot_div-cgbABCDE`, `boot_hwio-C` and `unused_hwio-C` check
  what Nintendo's CGB boot ROM leaves (DIV's phase, its chime in PCM12, the
  palette indexes): they run with your own `roms/gameboy/cgb_boot.bin`
  (or `MMEMU_GB_FIRMWARE`) and are skipped otherwise.
- `oam_bug`'s CGB picture was made with `X<<3` (white `$F8F8F8`): compared
  within 7 per channel.
- Still failing: AGE's `lcd-align-ly-cgbE` and `spsw-mode0-cgbBCE`
  (half-dot PPU alignment after a speed switch), and on the DMG
  `oam-write-dmgC` and `stat-int-dmgC-cgbBCE`.

### Game Boy Color: CPU, speed switch and APU timing

Where the hardware-verified test ROMs differ from Mesen2 (which fails all of
these), SameBoy's and AGE's timings:

- **HALT** looks at the interrupts a machine cycle in, as it fetches the next
  opcode (the CGB at the cycle's end, the DMG three clocks in). With one
  pending and IME set it doesn't halt: the interrupt is taken and returns to
  the HALT. The HALT bug's opcode is the one fetched in that cycle. AGE's
  `ei-halt`, `halt-prefetch` (CGB and DMG) and `halt-m0-interrupt` (DMG; on
  the CGB with the PPU's mode 0 timing fix), SameSuite's `ei_delay_halt`.
- **Speed switch:** STOP resets DIV once (a machine cycle late; a TIMA or
  frame sequencer bit that rose in that cycle isn't seen falling, but at
  262 kHz) and the CPU halts 32,769 machine cycles while the timer, PPU and
  APU run on, so DIV is back at 0 after it; an interrupt ends the pause, and
  one already pending skips it. The speed changes a cycle into the pause
  going to double speed, two going back. After every other switch to double
  speed the frame sequencer runs a cycle late (AGE's). Mesen held DIV at 0
  for 33,941 machine cycles of the old speed. AGE's `spsw-stop-prefetch`,
  `spsw-tima-cgbE`, `spsw-interrupts-cgbE`, `spsw-ch2-lc-delay`, `spsw-div`.
- **APU:** SameBoy's envelope (a countdown, the clock raised on the frame
  sequencer bit's rising edge), so a period written from 0 steps the volume
  two steps later; a square's frequency high bits going from 7 to less as
  its timer reloads, and the sweep's change on the reload clock, take effect
  in that reload; channel 1's sweep holds its addend just after a trigger;
  the sweep's overflow turns the channel off 2 clocks after the step.
  SameSuite's `channel_1_freq_change_timing-cgbDE`,
  `channel_1/2_nrx2_speed_change`, `channel_1_sweep_restart(_2)`.
- The DMG half of the survey also runs AGE's three DMG-C HALT tests.
- Still failing: AGE's `spsw-mode0` (the PPU a dot out after switching back to
  normal speed, half-dot alignment) and SameSuite's `channel_4_freq_change`
  (needs SameBoy's counter-based noise channel and its NR43 glitches).
- With the PPU timing below, `halt-m0-interrupt` passes on the CGB too.

### Game Boy Color: PPU timing as the AGE tests

- c-sp's AGE tests (verified on a CPU CGB E and a DMG C) win where they and
  Mesen2 differ, with SameBoy's timings: 18 of the 19 AGE LY, STAT, OAM and
  VRAM tests that failed on the Game Boy Color now pass (`ly-cgbE`/`-ncmE`,
  `stat-mode-cgbE`/`-ncmE`/`-ds`, `stat-int`, `stat-mode-sprites`(`-ds`),
  `stat-mode-window` (`-ds`, `-ncm`), `oam-read-cgbE`/`-ncmE`, `oam-write`,
  `vram-read`); `lcd-align-ly-cgbE` doesn't (below).
- The first line after the LCD is turned on ends mode 3 a dot sooner; the
  window costs mode 3 6 dots (7 at WX 0); an object at X 0 always 11 dots,
  whatever SCX; the DMG's WX 166 opens no window.
- The CGB: the mode 0 interrupt and OAM reads a dot after mode 0 (in double
  speed mode 0 itself a dot later); VRAM reads blocked from mode 3, not 4
  dots before it; OAM writes blocked from a line's first dot (2 dots in, in
  double speed) and through to mode 3; LY 153 for 8 dots; LY in double speed
  2 dots into a line.
- `gb_rom_survey`'s DMG half also runs AGE's DMG-C tests. `stat-int-dmgC-cgbBCE`
  passes on the CGB but not the DMG, whose mode 0 interrupt stays on mode
  0's dot (a dot later breaks Mooneye's `hblank_ly_scx_timing-GS`).
- `lcd-align-ly-cgbE` needs the double-to-single speed switch's length
  (mmsim holds the CPU 67,882 dots; the hardware, as SameBoy, 131,080) and
  the PPU a half-dot apart from the CPU after an odd switch (its "LCD
  alignment offsets" and the LY & (LY + 1) glitch), which a dot-stepped PPU
  can't show.

### VICE's test programs: CIA mirrors and the 6502's dummy reads

- **CIA mirrors:** the C64 decodes each CIA through its whole page, its 16
  registers repeating (`$DC00-$DCFF`, `$DD00-$DDFF`). The CIA has a `decode`
  option for the window (default 16 bytes), set to `0xFF` in `machines/c64.json`.
- **Dummy reads (NMOS 6502):** an indexed access (`abs,X`, `abs,Y`, `(zp),Y`)
  reads the address before the carry into its high byte one cycle before the
  real one: on a page crossing, and always for stores and read-modify-write
  instructions. With I/O there it has its effects: `STA $DC0D,X` and
  `LDA $DCFD,X` acknowledge a CIA's interrupts. Plain memory is skipped. The
  Apple II turns them off (`setDummyReads(false)`), as AppleWin has none and its
  Disk II follows AppleWin's timing.
- VICE programs now passing: `CIA/mirrors`, `CIA/dd0drw`, `CIA/dd0dtest` (both
  CIA models).
  Tests: `cia_decode_window`, `cpu6502_indexed_dummy_reads`.

### Game Boy: an SM83 assembler, GDB for any CPU, the SGB's boot ROM from a file

- **SM83 assembler** (`sm83_asm.h`, the `sm83` toolchain's): a line
  assembler for the CLI's `asm`, the GUI and MCP. Everything the SM83
  disassembler writes reads back as the same bytes (all 511 opcodes are
  checked), plus `LDI`/`LDD`, `(HLI)`/`(HLD)`, `(C)`, `LDH ($44),A`, ALU
  operands without `A,`, `DB`/`DW`.
- **GDB server, by the CPU:** the 6502 family keeps GDB's 6502 layout; the
  SM83's `g` packet is AF, BC, DE, HL, SP, PC (GDB's Z80 order); any other
  CPU (Z80, 6809, 65816, ARM, SPC700) gets its visible registers in the
  core's order instead of the 6502's. Added `p`/`P` and a target
  description (`qXfer:features:read:target.xml`) for non-6502 CPUs.
  `c` stopped wherever the next opcode was `$00`, the 6502's BRK, which is
  NOP on the SM83 and Z80: now only on the 65xx CPUs.
- **Super Game Boy:** Nintendo's boot ROM for its Game Boy, if you have it,
  from `roms/snes/sgb_boot.bin` (`sgb2_boot.bin` for the SGB2) or
  `sgb_bios.bin` (Mesen's names, 256 bytes); otherwise SameBoy's, built in.
  The cartridge description names the file.

### VICE's test programs: interrupts under the VIC-II's DMA

- **IRQ/NMI during a stall:** an interrupt raised while BA holds the cycle
  after the poll is now taken after the instruction, as VICE's
  `maincpu_steal_cycles` does (a steal counts as a cycle of the interrupt's
  delay). That cycle is the last, but in a taken branch that doesn't cross a
  page (which delays interrupts a cycle more) it is the operand cycle. The
  access sync takes `~k` to run only cycle k's BA waits.
- **Runner:** `MMEMU_VICE_RUN=<path>[,<cycles>]` runs one program from the tree
  (e.g. irqdma's `record*.prg`) and `MMEMU_VICE_DUMP` keeps its memory, to diff
  measurements against a test's reference data.
- VICE programs now passing: all of `interrupts/irqdma` (17 runs); `record1`
  and `record5` match the real C64's 16384 measurements each.
  Tests: `cpu6502_irq_during_stall_of_last_cycle`,
  `cpu6502_irq_during_stall_of_taken_branch`.

### Game Boy Color

- **`gameboycolor` (also `gbc`, `cgb`)**: the Game Boy Color on the Game Boy
  core (`gb::Gameboy::Model::Cgb`), each part as Mesen2 handles the CGB:
  double speed (KEY1 and STOP, the PPU and the APU keeping their time), VRAM
  bank 1 and the background's attributes (palette, bank, flips, priority),
  work RAM banks 1-7, the colour palettes (auto-increment, blocked in mode
  3), objects' palettes and banks, object order by OAM index and LCDC bit 0
  as the objects' master priority, HDMA (general and per HBlank), the
  CGB's OAM DMA conflicts, PCM12/PCM34, wave RAM while playing, the length
  counters cleared at APU power on, `$FF72-$FF75`, RP as a stub, the tile
  fetch glitch, and no OAM corruption or STAT write bug. `.gb` and `.gbc`
  files attach; `gameboy` stays a DMG.
- **Boot**: SameBoy's open source CGB boot ROM (MIT, as Mesen embeds it) is
  built in, `roms/gameboy/cgb_boot.bin` (2304 bytes) replaces it. It
  colourises a DMG cartridge and turns on the DMG compatibility mode (KEY0).
  `setSkipBootRom()` starts at `$0100` in Pan Docs' CGB state instead, a DMG
  cartridge getting the default compatibility colours (c-sp's).
- **Screen**: 15-bit colours, each channel X as `(X << 3) | (X >> 2)`.
  The debugger's memory shows the VRAM and work RAM banks selected.
- **Shared with the DMG and the SGB**: the square channels' duty waveforms
  in Mesen's current phase (SameSuite's `channel_1/2` duty, delay, restart
  and volume tests now pass as in Mesen); the MBC3's clock runs in real
  time. The DMG survey stays 109 PASS, 0 FAIL.
- **Tests**: `cgb-acid2` in `gb_blargg_tests` (0 pixels differ);
  `gb_rom_survey`'s CGB half (`MMEMU_GB_SURVEY=cgb` alone): Blargg's suites
  against their CGB pictures and singles, `cgb-acid2`, `cgb-acid-hell`,
  Mooneye's acceptance/misc, SameSuite and AGE tests for CPU CGB E: 157
  PASS, 38 FAIL. Mesen2, built from its source and run on the same list,
  fails the same 38 and Mooneye's `div_write` (passing here). Unit tests
  `gb_cgb_*` and `gameboy_color_machine`.

### Game Boy: oam_bug's 7-timing_effect, run as built

- That test prints 20 corrupted-OAM dumps, 10,525 bytes, to cartridge RAM
  from `$A004` with no end check; past `$BFFF` the text overwrites its own
  code in work RAM, on a DMG as here. The survey now undoes those writes
  (`TextSpill` in `test_gameboy_roms.cpp`) and the test passes its CRC check
  over all of the text: 109 PASS, 0 FAIL (was 108 PASS, 1 FAIL). No emulator
  change.

### VICE's test programs: VIC-II sprite collisions

- **Sprite collisions:** the C64's VIC-II never set `$D01E`/`$D01F`. They now
  come from a port of VICE's sprite sequencer (`vicii-draw-cycle.c`), run pixel
  by pixel over each line: X from VICE's cycle tables, a sprite started where
  X matches, shifted per pixel with X expansion and multicolour pairs, and paused
  during its own DMA (the sprite gap). Sprite pixels against each other (border
  included) and against foreground graphics inside the display window; each
  register's IRQ fires when it goes from 0.
- **Timing:** a read of `$D01E`/`$D01F` sees the pixels of the cycles before it;
  a sprite register write takes effect at its cycle. PAL never puts out X
  `$1F8`-`$1FF`, so a sprite there doesn't show.
- VICE programs now passing: `VICII/spritecollisions` (11), `spritecollclear`,
  `spritegap` (2), `spritex` (2), `spritey`, `split-tests/spritescan`.
  Tests: `vic2_sprite_sprite_collision`, `vic2_sprite_gap_pal`,
  `vic2_sprite_background_collision`.

### VICE's test programs: the 6510's unstable opcodes and JSR

- **SHA, SHX, SHY, SHS:** if the read cycle before the store waits for the
  VIC-II's DMA (BA), the value stored drops the `& (H+1)`; a page crossing
  still puts the ANDed value in the address's high byte (VICE `6510dtvcore.c`
  `SET_ABS_SH_I`). The scheduler's access sync now answers with the cycles of
  the instruction that waited (`ICore::setAccessSync`).
- **ANE ($8B):** the 6510's constant is `$EF`, as VICE; ANDed with `$EE` when
  the operand fetch waits for BA. Other 6502s keep `$EE` (`setAneMagic`).
- **JSR:** reads its address's high byte after pushing the return address, so
  a JSR whose high byte is on the stack page jumps to what it pushed.
- VICE programs now passing: `CPU/sha` (10), `CPU/shxy` (11), `CPU/shs` (5),
  `CPU/ane` (3), `CPU/jsrselfmod`; every `CPU/` program in the list passes.
  Tests: `cpu6502_shx_ba_wait_drops_and`, `cpu6502_ane_magic_rdy`,
  `cpu6502_jsr_reads_high_byte_after_push`.

### Game Boy: the boot ROM's hand-off, exact

- **Without a boot ROM (DMG):** the divider's internal counter starts at
  `$ABCA` (Mooneye's `boot_div-dmgABCmgb`: DIV's value and phase) with the
  clock counter that Mesen's serial port runs off in step with it
  (`boot_sclk_align-dmgABCmgb`), and P1 reads `$CF` (both select lines
  low, `boot_hwio-dmgABCmgb`).
- **The SGB:** Nintendo's SGB boot ROM takes a machine cycle less for each
  1 bit of the header it sends, SameBoy's (the one run here) the same time
  for either; at its hand-off DIV is moved by the difference, from the
  270 bits of `boot_div2-S`'s header, where the two agree (`boot_div-S`).
- **The joypad interrupt** comes when one of P10-P13 falls (Pan Docs), not
  on any change to `$FF00`'s reading: a select line written with nothing
  pressed no longer raises it (Mesen did; the SGB boot ROM's packets left
  IF's bit 4 set, `boot_hwio-S`).
- The survey (`MMEMU_GB_SURVEY=1 gb_rom_survey`) also runs the combined
  `oam_bug.gb` against its picture: 108 PASS, 1 FAIL (was 102 PASS, 6
  FAIL). The one left, `oam_bug` 7-timing_effect, corrupts OAM as
  hardware does (its CRC matches, and test 7 passes in the combined ROM)
  but its 20 OAM dumps overflow the 8 KB of cartridge RAM it copies its
  text to, into its own code in work RAM.

### Game Boy: a standalone machine with the SM83 debugger

- **`gameboy` (also `dmg`)**: the DMG core the Super Game Boy uses
  (`gb::Gameboy`, after Mesen2) as a machine of its own, from
  `lib/mmemu-plugin-gameboy.so` (the core's objects are linked into both
  it and the SNES plugin). `.gb`/`.gbc` cartridges attach through the CLI
  `cart`, the GUI and MCP; the screen (160x144, DMG greens), the sound
  (mono, 44.1 kHz) and the joypad (keys, host gamepad, joystick) are
  wired up; battery RAM is saved to `<rom>.sav` (or read from `.srm`) and
  the MBC3's clock to `<rom>.rtc`. An optional `roms/gameboy/dmg_boot.bin`
  is run if present.
- **SM83 as an `ICore`**: registers `A F B C D E H L SP PC` (flags
  `ZNHC`; `AF BC DE HL IME` by name), stepping, breakpoints (an interrupt's
  dispatch is its own step, so a breakpoint on a handler stops at its
  first instruction), read/write watchpoints on the CPU's data accesses,
  the trace and memory views.
- **SM83 disassembler** with the CB-prefixed opcodes (registered as the
  `sm83` toolchain), and the hardware registers' symbols
  (`roms/gameboy/hardware.sym`).

### SNES PPU: mosaic and offset-per-tile as Mesen

- **Mosaic:** the rows come from Mesen's line counter (reloaded on line 0
  and when the mosaic is turned on from off; stepped at the end of each
  line) instead of `(line - 1) % size`, so a mosaic turned on mid-frame
  starts its block there. Interlaced hi-res holds the row twice over and
  the character fetch drops the odd field; mode 7 holds the row after its
  vertical flip. In modes 5 and 6 a mosaic (any size) gives both
  half-pixels the even one.
- **Offset-per-tile:** BG3's entries are addressed as Mesen (column and
  row straight into the map, the vertical entry 32 words on and wrapping
  in the map); mode 6 applies the offset to the half-pixel scroll; a
  16x16 tile's half comes from the BG's scroll register.
- Test: `snes_ppu_mosaic_as_mesen`.

### SNES Super Game Boy, and a Game Boy core

- **A Game Boy (DMG) core**, `gb::Gameboy` in
  `src/plugins/machines/gameboy/` (after Mesen's `Core/Gameboy`): the SM83
  timed per machine cycle with Mesen's interrupt, HALT (and HALT bug) and
  EI timing; the timer, OAM DMA with its bus conflicts, the joypad and the
  serial port; the dot-by-dot PPU (pixel FIFO, sprite fetches, window,
  STAT timing, the DMG quirks, OAM corruption); the four-channel APU with
  Mesen's quirks; ROM, MBC1/MBC1M, MBC2, MBC3 (clock, MBC30) and MBC5
  cartridges. Without a boot ROM it starts in the state the DMG's leaves.
  See doc/README-GAMEBOY.md. Tests: `gb_*`; with c-sp's gameboy-test-roms
  in `../refs`, Blargg's `cpu_instrs`, `instr_timing` and `mem_timing` pass
  and `dmg-acid2` matches its reference picture (`gb_blargg_tests`);
  `MMEMU_GB_SURVEY=1` runs a wider survey (`gb_rom_survey`: the rest of
  Blargg's DMG tests and Mooneye's acceptance tests, 102 PASS, 6 FAIL: the
  `boot_div`, `boot_hwio` and `boot_sclk_align` tests, which need the boot
  ROM's exact timing, and `oam_bug` 7-timing_effect; `boot_regs-sgb` passes
  with the SGB boot ROM).
- **The Super Game Boy** (after Mesen's `SuperGameboy`): load a `.gb` and it
  goes in the SGB, its BIOS from `roms/snes/SGB1.sfc` or `SGB2.sfc` (not
  included); or attach the BIOS (chipset `$E3` / game code `042J`) and put
  a Game Boy cartridge in the new `gameboy` expansion slot. The ICD2's
  registers at `$6000-$7FFF` (LCD row buffers, joypad packets, four
  players' buttons, the Game Boy's reset and clock divider), the Game Boy
  at the master clock / 5 (SGB2: 20.97 MHz / 5), SameBoy's open source SGB
  boot ROM sending the header packets, the Game Boy's sound mixed into the
  S-DSP's output, its battery RAM and MBC3 clock saved beside it. Tests:
  `snes_sgb`, `snes_sgb_battery_and_sgb2`.

### SNES PPU: per-dot background fetches

- **As Mesen:** the BG tilemap and character data are fetched ahead of
  the beam, 8-pixel column c in dots 8c-8c+7 in each mode's slot order
  (offset-per-tile reading BG3's entries for the next column), and drawn
  from what was fetched. A mid-line change to the scroll, the map or
  character bases, the BG mode or the mosaic now reaches the tiles at the
  next column fetched (a tile boundary) instead of the next pixel; the fine
  scroll still applies as each pixel is drawn. Nothing is fetched in forced
  blank or mode 7. Test: `snes_ppu_bg_fetch_midline`.

### SNES PPU: VRAM, CGRAM and OAM during the picture

- **As Mesen:** VRAM writes are dropped during the picture (the address
  still steps) and reads give 0; CGRAM accesses outside H blank go to the
  colour the PPU is reading (0 on the backdrop); OAM accesses go to the
  sprite being evaluated or fetched, and `$2104` writes reach the high table
  too; sprites are evaluated for `$213E` even when not shown; `$2100` in
  forced blank on vertical blank's first line reloads the OAM address.
  Test: `snes_ppu_access_during_picture`.

### VICE's test programs: the CIA's serial port, TOD and new model

- **More of VICE's test list runs:** the runner fits an REU or GeoRAM of the
  size a program asks for, the new CIA (`cia-new`) and the default 6581, and
  `MMEMU_VICE_SHARD=k/n` splits the list over processes. About 1000 of the
  list's programs come prebuilt in VICE's `testprogs` tree.
- **The 6526A** (CIA `model` option: `6526`, `6526A`, `mega65`): its interrupt
  flag pipeline after VICE's `CIA_MODEL_6526A` (IRQ a cycle sooner, flags
  cleared a cycle after a read, no timer B bug).
- **The serial port shifts** (after VICE's `sdr_delay`): a byte written to SDR
  goes out on timer A's underflows, 16 for a byte, SP two cycles after the
  last bit, with VICE's edge cases on a direction change. It was a stub that
  finished at once; the MEGA65's CIAs keep that (model `mega65`). The C128's
  fast serial now sends a byte when it has shifted out.
- **TOD after VICE:** counts mains ticks (50 Hz on PAL machines) through the
  3-bit ring counter CRA bit 7 sets, BCD digits as 4-bit counters, hour 12
  flips AM/PM, stopped after reset, the alarm checked on writes too. It was
  `clockHz / 10` cycles a tenth.
- **Fix:** the 6502 polls interrupts before its second-to-last cycle's access:
  an ICR read there (an operand fetched from a CIA register) no longer stops
  the interrupt.
- **Machine JSON:** a device takes `"options": { "key": "value" }`, given to
  its `setOption` (rawMega65's CIAs: `"model": "mega65"`).
- VICE programs now passing: `CIA/shiftregister` (77 runs, both CIA models),
  `CIA/tod` (29), `interrupts/cia-int` (4).

### SNES MSU-1

- **The MSU-1**, after Mesen: with `<rom>.msu` beside the ROM (tracks
  `<rom>-<n>.pcm`) or `msu1.rom` in its folder (tracks `track-<n>.pcm`),
  `$2000-$2007` give the status, the data port and `S-MSU1`, and take the
  data pointer, the track, the volume and play/repeat. Tracks (44.1 kHz
  PCM with a loop point) are resampled into the DSP's output (Hermite, as
  Mesen). Test: `snes_msu1`.
- **Fix:** the APU's resampling to 44.1 kHz gave silence for about one
  output sample in four (where a DSP sample makes two); it now repeats the
  sample.

### REU: swap timing, sprite 0's late BA and the C64C glitch (#309)

- **A swap alternates read and write cycles**, after Denise's `Reu::swap`.
  A read goes ahead until BA has been low for four cycles, and a byte read
  again replaces the one before; a write waits for BA, but for the last
  byte. On a badline the last read is at cycle 14 and its write at 55.
- **The REU gets the first cycle of sprite 0's DMA**, where the VIC-II pulls
  BA late (VICE `vicii_cycle_reu`): `IBaSource::baLowForDma`.
- **The C64C glue (`glue` = `c64c`, an REU option):** a DMA read made while
  BA is low returns the RAM under I/O.
- **VICE's `REU/reutiming2`:** all 28 exitcode programs pass, against 10
  before. In VICE's own testbench results x64sc passes 12 of them; Denise
  passes all 28. The runner sets the C64C glue for the programs whose
  references come from a C64C, and `MMEMU_VICE_DUMP` saves a failing
  program's memory.

### SNES Satellaview (BS-X)

- **The BS-X cartridge and the Satellaview**, after Mesen: the BIOS
  cartridge (chipset `$E5`) or a `.bs` memory pack in it (the BIOS from
  `roms/snes/bsx.bin`, not included); its registers at `$00-$0F:5000` laying
  out the pack, the 512 KB PSRAM and the BIOS as Mesen's page table; the
  flash pack's commands; the Satellaview's streams at `$2188-$219A`, with
  the time channel (the host's clock or `snes::setSatellaviewDate`) and
  channels played from `roms/snes/satellaview/BSX<channel>-<n>.bin`. The
  BIOS's RAM is one save, `roms/snes/bsx.srm`.
- **Cartridges with a pack slot** (game code `Zxxx`, maker `$33`): the pack
  mapped as Mesen, saved beside the ROM as `<rom>.bs`.
- Tests: `snes_bsx_map`, `snes_bsx_pack`, `snes_bsx_satellaview`,
  `snes_bsx_pack_slot`.

### SNES Sufami Turbo

- **Bandai's Sufami Turbo**, mapped as Mesen: slot A's cartridge (`.st`, or
  any file starting `BANDAI SFC-ADX`) attaches as usual, slot B's through
  `expansion slotb cart <file>`. The BIOS at `$00-$1F`, the slots' ROMs at
  `$20-$3F` and `$40-$5F`, their RAMs (2 or 8 KB by the game, as Mesen) at
  `$60-$63` and `$70-$73`, each saved beside its file. The BIOS is
  `roms/snes/sufamiturbo.sfc`, not included. Test `snes_sufami_turbo`.

### SNES region by hand and the Justifier

- **The region can be chosen by hand**, as Mesen's setting: CLI/MCP
  `expansion region auto|ntsc|pal`, the GUI's Control > Expansions,
  `snes::setRegion`. Auto follows the cartridge's header; a change powers
  the console on again. Test `snes_region_override`.
- **Konami's Justifier** in a controller port (`expansion port2
  justifier`), after bsnes since Mesen has none: its 32-bit report with
  the signature, triggers, STARTs and active gun; each latch swaps the
  active gun, which latches the PPU's counters every frame it points at the
  picture. Gun 1 follows the host mouse. Test `snes_justifier`.

### VICE's test programs and the 6502's read-modify-write (#304)

- **The NMOS 6502 writes twice in a read-modify-write instruction** (`ASL`,
  `LSR`, `ROL`, `ROR`, `INC`, `DEC`, `DCP`, `ISC`...): the value it read,
  unchanged, then the result. So `ASL $D019` and `INC $D019` now acknowledge
  a VIC-II interrupt, as raster code expects; before, the interrupt was never
  cleared and such programs hung in their IRQ handler. The 65C02 still writes
  once. Test `cpu6502_rmw_writes_twice`.
- **VICE's debug cartridge** (`DebugCart`, a write to `$D7FF` is the exit
  code), and the test `c64_vice_testprogs`. It runs VICE's PAL "exitcode"
  programs from a local copy of VICE's `testprogs` (`MMEMU_VICE_TESTPROGS`).
  `MMEMU_VICE_SCREEN=1` prints a
  failing program's screen.
- **The 6526 CIA is cycle-exact for the old 6526** (C64 breadbox), after
  VICE's `ciatimer`/`ciacore`: the timers run a per-cycle pipeline of start,
  force-load and one-shot bits (a started timer decrements from the third
  cycle, a force load lands two cycles after the write, the period is latch
  + 1), the interrupt flags go through the old 6526's delay line (IR and the
  IRQ output one cycle after a flag; two after enabling the mask of a set
  flag; an ICR read clears the flags at once and IR two cycles on), timer B
  counts timer A underflows one by one, PB6/PB7 carry the timer outputs
  (pulse or toggle), and the timer B bug. Steady counting is skipped in bulk.
  The 6502 core, with access sync, now also fetches opcodes and operands on
  their own cycles (code run from the CIA's registers), latches an NMI edge
  between polls, polls RTI in its fourth cycle with the pulled I, and runs
  BRK/IRQ/NMI sequences without a poll at the end (an NMI by their fourth
  cycle takes over the vector; a later one waits for the handler's first
  instruction). Fetches below the I/O area skip the sync (the new
  `IBus::isPlainMemory`). Tests `cia_timer_start_delay`,
  `cia_timer_force_load_delay`, `cia_timer_one_shot_stops`,
  `cia_icr_read_clears`, `cia_irq_delay`, `cia_irq_on_mask_enable`,
  `cia_timer_b_counts_ta_exactly`, `cia_tick_bulk_matches_single`.
- **The 6510's port at `$00`/`$01` reads as VICE's:** all 8 direction bits
  read back; bit 5 reads 0 as an input and bit 3 what was last driven on it;
  the unconnected bits 6 and 7 keep the charge last driven on them for
  350000 cycles.
- **The VIC-II's raster line moves on in the line's first cycle**, as a CPU
  access in that cycle sees it (it moved a cycle early, in the last cycle of
  the line before), and BA is looked up a cycle on to match. Code timed by
  `$D012` now meets sprite DMA where real code does.
- **REU DMA accesses on their own cycle:** the C64 brings its other devices
  up to an REU access's cycle before it, as for the CPU (the new
  `IOHandler::setBusMasterSync`); a transfer reading the CIA's timer read it
  a cycle early.
- **Results:** Lorenz's 6510 suite (2.15) passes, all 294 programs (263
  before); and VICE's `VICII/spritesteal`, `REU/reutiming` and
  `REU/reutiming2` `e2`, `f`, `f2`, `g`, `g2` (and their `-m2` versions).
  Still failing: `reutiming2` `e`, `e3` and the swap tests (`e4`-`e6`, `f3`,
  `f4`, `g3`, `g4`), where the real REU, reading I/O as BA falls, gets the
  RAM underneath once.

### C64 and C128: the VIC-II takes the bus (#266)

- **BA cycle by cycle**, after VICE's viciisc cycle tables: badlines hold it
  on cycles 12-54, and each sprite with its DMA on from 3 cycles before its
  fetches (eight sprites on a line: 19 cycles). The badline condition now
  uses raster lines `$30-$F7` and DEN on line `$30`.
- **The 6510/8502 waits on read cycles only:** the 6502 core reports each
  instruction's write cycles (`ICore::lastStepWrites`), so a badline costs
  40-43 cycles depending on the instruction.
- **The C64** gets this through `"scheduler": {"baSource": "VIC-II"}`; it
  had no cycle stealing before. **The C128** replaces its flat 40-cycle
  badline backlog and gains sprite DMA; FAST mode still takes nothing.
- **The REU** waits for BA as VICE's `reu_ba` does.
- **Tests:** `vic2_ba_cycles`, `c64_badlines_steal_cycles`,
  `c64_sprite_dma_steals_cycles`, `c64_reu_waits_for_badlines`, and sprite
  DMA in `c128_badlines_and_fast_mode`.

### Acorn Electron Plus 1

- **The Plus 1** on the Electron's new `edge` slot
  (`expansion edge plus1 [printer-file]`), after Elkulator's `adc.c`,
  `parallel.c` and `mem.c`.
  - **ROM:** `roms/electron/plus1.rom` (from the Elkulator 1.0 release) in
    page 12.
  - **Cartridges:** two slots, `cart1` (pages 0-1) and `cart2` (pages 2-3),
    for 16 or 32 KB images.
  - **Joysticks:** two on the ADC at `&FC70`, with fire buttons in `&FC72`.
  - **Printer:** the Centronics port at `&FC71`, written to a file.
- **Tests:** `electron_plus1_joystick_adval`, `electron_plus1_printer`,
  `electron_plus1_cartridge`.

### SNES mouse, Super Scope and multitap

- **The controller ports take a pad, the SNES Mouse, the Super Scope or a
  multitap** (after Mesen's devices): CLI/MCP `expansion port1|port2
  <device>`, the GUI's Control > Expansions. The mouse and the Super Scope
  follow the host mouse. The Super Scope makes the PPU latch its counters
  where it points. The multitap's pads are players 2-5 (`onGamepad` ports
  1-4).
- **The auto joypad read follows Mesen's timing**: it starts at a 256-clock
  boundary after clock 130 of the vblank line and clocks the devices
  themselves through a 256-clock strobe and 16 read/shift steps of 128
  clocks, with `$4212` bit 0 set while it runs.
- A `$213F` read clears the counter latch flag only while `$4201` bit 7 is
  set (Mesen).
- Tests: `snes_auto_joypad_timing`, `snes_multitap`, `snes_mouse`,
  `snes_super_scope`.

### SNES PAL

- **PAL cartridges run on a PAL console**, chosen by the header's
  destination code as Mesen's Auto region: a 21.281 MHz master clock, 312
  lines a frame (313 for the even interlaced field), `$213F` bit 4, and real
  time at 50 frames a second. The cartridge line shows `PAL`. Test
  `snes_pal_region`.

### SNES H/V IRQ counters

- **The H/V timer IRQ follows Mesen's counters**: H and V tick every 4
  clocks (also during DRAM refresh). The `$4211` flag is set a tick after
  they match `$4207-$420A` and the CPU sees it the tick after. `VTIME` 0 now
  fires at clock 6 of line 0, and `HTIME` 339 at the start of the next line
  (it never fired before). Writing `$4207-$420A` to the current position
  raises the IRQ; a `$4211` read before the CPU has seen it doesn't clear
  it. Test `snes_hv_irq_timing`.

### SNES APU port latch delay

- **The SPC700 sees a port write a cycle late** when the main CPU writes
  `$2140-$2143` in the second half of an SPC700 cycle, as Mesen (Kishin
  Douji Zenki needs it). A write in the first half is seen at once. Test
  `snes_apu_port_latch_delay`.

### Spectrum DivMMC

- **A DivMMC** on the 48K/128K/+2's new `edge` slot
  (`expansion edge divmmc card.img`), after Fuse's `divmmc.c`/`divxxx.c`.
  - **Hardware:** 8 KB EEPROM, 128 KB RAM, ports `$E3`/`$E7`/`$EB`, CONMEM
    and MAPRAM.
  - **Automapping** on the traps Fuse uses, through a new opcode-fetch hook
    on the Z80 (`IZ80FetchHook`).
- **An SDHC card in SPI mode** (`spectrum::SpiSdCard`, after libspectrum's
  `mmc.c`) on a raw image file; writes go to the file.
- **esxDOS** (`roms/spectrum/esxmmc.bin`) is local only: it has no
  redistribution licence.
- **Checks:** esxDOS 0.8.9 boots from a FAT16 card, and `.ls` and `.mkdir`
  work. Tests: `spectrum_spi_sd_card`, `spectrum_divmmc_paging`,
  `spectrum48_divmmc_esxdos`.

### SNES interrupts, open bus and the SPC700's TEST register

- **Interrupts held off after DMA** (Mesen's IrqLock): when DMA or HDMA ran
  in an instruction's last cycle, the IRQ, and an NMI that rose then, wait
  one more instruction. `W65C816::holdInterrupts` does it for the SNES only.
- **NMI timing:** the `$4210` flag rises at clock 2 of the NMI line, the
  CPU sees it at 6, and a read before 6 doesn't clear it; `$4211` can't
  clear the IRQ flag in its first 4 clocks (as Mesen).
- **Open bus:** the write-only PPU registers give PPU1's latch only at
  `$21x4-6`/`$21x8-A`, else the CPU's open bus (`$2137` too); `$4212`'s
  horizontal blank starts after dot 274.
- **The SPC700's TEST register** (`$F0`): wait states, the timer rate with
  them, the timers' global enable/disable, and RAM writes on or off. SPC700
  accesses now take their time as they happen.
- **Tests:** `w65c816_hold_interrupts`, `snes_open_bus`,
  `snes_apu_test_register_writes`, `snes_apu_test_register_wait_states`.
  krom's CPU tests: 585 PASS. Of the 74 demo pictures, two animations
  (StarWars, 8x8BGMap8BPP32x32) are caught a frame or so further on: their
  vblank waits poll `$4210`, and a read in clocks 2-5 of the NMI line now
  leaves the flag set, as on the hardware.
- `MMEMU_SNES_SHOTS_ONLY=<text>` runs only the demo pictures whose name
  contains it.

### SNES DMA and HDMA timing

- **DMA and HDMA take Mesen's time:** they start at the CPU's next cycle
  but one after they're asked for (even in WAI), line up on 8 master
  clocks, cost 8 clocks of overhead, 8 a channel and 8 a byte, then line
  up on a CPU cycle. HDMA pays for its table reads and indirect addresses.
  The DRAM refresh and HDMA setup move with the master clock's position in
  8, as Mesen.
- **Work RAM and `$2180`:** a DMA between them writes nothing (A to B) or a
  meaningless byte (B to A), as Mesen.
- **Tests:** `snes_dma_timing` measures a 16-byte DMA. krom's CPU tests (585
  PASS) and all 74 PPU and Super FX demo pictures are unchanged.

### SNES multiply/divide timing

- **The 5A22's multiplier and divider take their time**, as Mesen's
  `AluMulDiv`: 8 and 16 CPU cycles, a bit a cycle, so a read too soon sees
  the partial result, and a write while one runs doesn't start another.
  They no longer answer at once.
- **Tests:** `snes_muldiv_timing` reads partial and finished results from a
  65816 program. krom's CPU tests still give 585 PASS, 0 FAIL.

### Atari second POKEY

- **A second POKEY** (the stereo upgrade, after atari800's `STEREO_SOUND`)
  in the new `pokey2` slot: `expansion pokey2 pokey`.
  - **Bus:** `$D210-$D21F` (AUDF/AUDC/AUDCTL/STIMER/SKCTL; reads 0).
  - **Sound:** clocked by the first POKEY and mixed with it at half level
    each (`POKEY::setSecond`).
- **Test:** `atari_second_pokey`.

### CLI: paths with spaces

- **`load` takes a quoted path** (`load "DOS 3.3 System Master.dsk"`), and
  `-i`/`--mount` quotes what it passes. Before, a path with a space was cut
  at the space ("No loader found"). Test: `cli_load_quoted_path`.

### SNES ST018

- **The ST018** (`snes::St018`, after Mesen) for Hayazashi Nidan Morita
  Shougi 2: an ARMv3 core (all modes and banked registers, the barrel
  shifter, multiplies with zaydlang's carry and timing, block transfers,
  swaps, exceptions) and its byte link to the SNES at `$3800-$3804`.
  Firmware from `roms/snes/st018.rom`.
- **Tests:** the core matched Mesen's own ARM core, compiled standalone,
  over 30 million random instructions; a hand-assembled program checks
  the link.

### SNES ST010 and ST011

- **The ST010 and ST011** (Seta's uPD96050, after Mesen) for F1 ROC II and
  2dan Morita Shougi: the DSP-1's `NecDsp` with the larger program, data
  ROM, RAM and stack. Registers at `$60`, the RAM at `$68-$6F` saved as the
  battery. Firmware from `roms/snes/st010.rom`/`st011.rom`, like the DSP-1.
- **Tests:** a hand-built uPD96050 firmware and cartridge.

### Apple II Saturn 128K

- **A Saturn Systems RAM card** in slot 0 of the II and II+, in place of
  Apple's 16K language card: `expansion slot0 saturn 128K` (or `64K`).
  - **Banking** (after AppleWin's `Saturn128K`): 16 KB banks at
    `$C084-$C087`/`$C08C-$C08F`, the language card's other switches, and
    write-enable on any two odd accesses in a row.
  - **Power-on:** write-protected.
- **Checks:** the DOS 3.3 System Master loads Integer BASIC into it. Test:
  `apple2_saturn_128k`.

### Apple II No-Slot Clock

- **A No-Slot Clock** (`apple2::NoSlotClock`, Dallas DS1216, after AppleWin's
  `NoSlotClock.cpp`) in the new `clock` socket of the II, II+, IIe and IIc:
  `expansion clock nsc`.
  - **Where:** under the internal `$C3`/`$C8` ROM, or the II/II+'s `$F8` ROM.
  - **Protocol:** the 64-bit pattern on A0 opens it; it then reads out the
    host's local time in BCD on D0.
- **Checks:** NS.CLOCK.SYSTEM's own clock routine sets ProDOS's date and
  time with it. Test: `apple2_no_slot_clock`.

### SNES OBC1

- **The OBC1** (`snes::Obc1`, after Mesen) for Metal Combat: Falcon's
  Revenge: its sprite-table ports over the battery RAM at `$7FF0-$7FF6`.
- **Tests:** checked with a hand-built cartridge.

### SNES SPC7110

- **The SPC7110** (`snes::Spc7110`, after Mesen; bsnes' decompressor) for
  Far East of Eden Zero, Momotarou Dentetsu Happy and Super Power League 4:
  - **Map:** the program megabyte and three 1 MB data ROM windows.
  - **Decompression, the data port and the multiply/divide unit.**
  - **The RTC-4513 clock** in Far East of Eden Zero, saved as `<rom>.rtc`.
- **Tests:** decompression checked against Mesen's own decompressor on the
  same data, plus the map, data port, ALU and clock.

### Apple II mouse card

- **An AppleMouse II card** (`apple2::MouseCard`, after AppleWin's
  `MouseInterface.cpp`) fits in slots 1, 2, 4, 5 or 7 of a II, II+ or IIe
  while the machine runs: `expansion slot4 mouse`.
  - **Hardware:** its 6821 PIA, the 68705's command protocol (position,
    clamps, buttons, interrupt status) and its firmware
    (`roms/apple2/MouseInterface.rom`, AppleWin's resource), paged into
    `$Cn00` by port B.
  - **Interrupts:** /IRQ on movement, a button or the vertical blank, which
    the bus now passes to cards (`SlotCard::vbl()`).
  - **Input:** the host mouse (GUI, CLI `mouse`, MCP `mouse`) moves it.
- **Checks:** Applesoft's `PR#4` / `IN#4` mouse input reads it back.
  Test: `apple2_mouse_card` drives the firmware's entry points.

### SNES S-DD1

- **The S-DD1** (`snes::Sdd1`, after Mesen; Andreas Naive's public-domain
  decompressor) for Star Ocean and Street Fighter Alpha 2:
  - **Banking:** the 1 MB ROM banks at `$C0-$FF` and the `$20-$3F`
    mirroring.
  - **Decompression:** a DMA from the S-DD1 receives decompressed data.
- **Tests:** banking and mirroring, plus the DMA's bytes checked against the
  decompressor itself.

### SNES Cx4

- **The Capcom Cx4** (`snes::Cx4`, after Mesen) for Mega Man X2 and X3:
  - **Execution:** the program cache, all instructions, the 48-bit
    multiplier and buffered bus accesses.
  - **DMA, suspend and the STOP IRQ.**
  - **Data ROM:** the built-in maths table comes from Mesen's source, so no
    firmware file is needed.
- **Tests:** checked with a hand-built cartridge.

### SNES SA-1

- **The SA-1** (`snes::Sa1`, after Mesen) for Super Mario RPG, Kirby Super
  Star and others. It is a second 65C816 at 10.74 MHz with its I-RAM, and
  includes:
  - **Memory:** the MMC's ROM banks, the BW-RAM windows, bitmap views and
    write protection.
  - **Control:** reset/wait, messages and interrupts both ways, and the
    replaceable vectors.
  - **DMA:** with character conversion types 1 and 2.
  - **Arithmetic:** multiply, divide and multiply-accumulate.
  - **Bit reader:** the variable-length bit reader.
- **Tests:** two hand-built cartridges check it, as there are no free SA-1
  test ROMs. The H/V timers and memory-conflict waits are left out, as in
  Mesen.

### SNES battery saves

- **Battery-backed RAM saved to `<rom>.srm`**, the format Mesen and snes9x
  use. It covers both the cartridge RAM and the Super FX's. The file is
  loaded when the cartridge goes in, written within a second of a change
  and again when the cartridge is removed.

### SNES Super FX

- **The GSU** (`snes::Gsu`, after Mesen) for Super FX cartridges (Star Fox,
  Yoshi's Island...):
  - **Instructions:** all of them, with the instruction cache, the buffered
    ROM/RAM accesses and the multipliers.
  - **PLOT/RPIX:** at 2/4/8 bpp, through the pixel caches.
  - **Map:** the Super FX memory map, the ROM/RAM handover (SCMR), and the
    STOP IRQ.
  - **Timing:** the GSU is kept in step with the 65816.
- **krom's 31 GSU instruction tests:** 585 PASS, 0 FAIL in the survey.
- **krom's 27 drawing demos:** they draw; 24 match his reference pictures
  pixel for pixel.
- **HDMA cancels a general DMA on its own channel** (as Mesen), including a
  channel still waiting its turn. This fixes krom's demos that start both
  at once.

### SNES DSP-1

- **The NEC uPD7725** (`snes::NecDsp`, after Mesen) for DSP-1, 1B, 2, 3 and
  4 cartridges (Pilotwings, Super Mario Kart...). It is found by the
  header's chipset byte, and the title picks the firmware as Mesen does.
- **Registers:** at the LoROM and HiROM addresses, and run lazily up to the
  CPU's time.
- **Firmware:** local only. Use `roms/snes/dsp1b.rom` etc. (gitignored), or
  `MMEMU_SNES_FIRMWARE`, or a ROM image with the firmware appended. Without
  it the cartridge is refused, with a message naming the file it needs.
- **Tests:** a hand-assembled uPD7725 program checks the core and the
  cartridge interface without any Nintendo firmware.

### SNES picture

- **Drawn to the dot:** the PPU draws each line up to the current dot before
  every register write, so mid-line changes (by the CPU, DMA or HDMA) split
  the line. Sprites are fetched in the previous line's horizontal blank.
- **Hi-res:** modes 5 and 6 and pseudo-hires give true 512-pixel lines, the
  sub screen in the even pixels.
- **Interlace:** 448-row pictures, a field a frame, with double-height BGs in
  modes 5/6 and OBJ interlace. Interlaced frames alternate 262 and 263
  lines; otherwise line 240 of every other frame is 4 clocks short.
- **Overscan:** 239 lines, and vertical blank starting at line 240.
- **Colour math and brightness as Mesen:** clip-to-black cancels halving,
  and brightness 0 is black.
- **`$2137`** latches the H/V counters (with `WRIO` bit 7), on Mesen's dot
  count. krom's H-IRQ palette demos (64/128 colours a tile row) now show
  their pictures.
- **Changing picture sizes:** the GUI follows the frame size from frame to
  frame (256x224 up to 512x478).
- **`MMEMU_SNES_SHOTS=<dir>`:** saves a PNG of every krom PPU demo.

### Front ends
- **Expansion slots can save and load images:**
  - CLI: `expansion <slot> save <path>`.
  - MCP: `expansion` with `save`.
  - GUI: "save its memory as an image..." in Control > Expansions..., and "(an image file...)" as an option.
  - Any JSON machine can declare its own slots with `"expansions"`: a device type, its options, an IRQ line and whether it can take the bus (`IOHandler::busMasterCycle`, `MachineDescriptor::busMasterStep`).
- **Expansion slots: devices fitted after a machine is made.** A machine lists them in `MachineDescriptor::expansionSlots`, each with the devices that fit and their options (a memory size, for example, through `parseMemorySize`).
  - **CLI:** `expansion [slot] [device [option]|remove]`.
  - **MCP:** the `expansion` tool.
  - **GUI:** Control > Expansions....
  - The machine resets after a change.
  - The first use is the IIe's RamWorks III. The C64/C128 REU will follow (#264).
- **GUI screen pane:** with key buttons stacked under Capture Keyboard (the IIgs's RESET and REBOOT, for example), the picture now sits beside that column when that's larger, instead of always below the lowest button. The IIgs picture grows from about 688 to 805 pixels wide in a 1280-pixel window.
- **`-i` mounts disks** in `mmemu-cli` and `mmemu-gui`, as does the CLI's `load`. An image that no program loader or cartridge takes is offered to unit 1 of the machine's drives (`IORegistry::mountDisk`, as `disk mount 1` does). So `-m apple2gs -i system.2mg` and `-m apple2e -i game.dsk` boot the disk; before, `-i` only loaded programs.

### NES accuracy
- **A cycle-exact 2A03** (`nes::Cpu`, after Mesen's `NesCpu`) replaces the 6502 core's instruction-level run on the NES.
  - **Bus cycles:** every cycle is a bus access, with the dummy reads, the read-modify-write double writes and the stack's dummy reads.
  - **Clocks:** the PPU runs on a master clock between each access's halves, and the APU is clocked every cycle.
  - **Interrupts:** NMI and IRQ are sampled at the end of each cycle.
  - **DMA:** OAM DMA and the DMC's fetches take the CPU's read cycles, with the DMA unit's register side effects.
  - **Base core:** `MOS6502`'s state is now `protected` so the 2A03 can extend it. Other machines are unchanged.
- **APU:**
  - The DMC's fetches are DMA requests, with Mesen's start/stop delays.
  - Length counter halt and reload writes take effect after the frame counter step.
  - The `$4017` write delay follows the CPU cycle's parity.
- **PPU:**
  - A second `$2007` read within 6 dots is ignored.
  - The sprite overflow flag is set on the dot the evaluation reaches the 9th sprite.
- **Test-ROM survey** (`MMEMU_NES_SURVEY=1`):
  - **Coverage:** it now reads results from the screen and from CRCs as well, and covers 12 more suites (the 2005 blargg APU/PPU tests, sprite hit, VBL/NMI timing, branch and CPU timing, MMC3 v1 and IRQ, `cpu_test5`).
  - **RESET timing:** it waits before pressing RESET again, so tests that measure after a reset get to finish.
  - **Results:** 158 of 158 pass, up from 64 of about 100. The only failures are the 3 tests of other MMC3 revisions.
- **Speed:** about 6.7× real time on the NES, down from about 9×.

### SNES / Super Famicom
- **New machines: `snes` and `superfamicom`** (#15), after Mesen2 (GPL-3.0). See `doc/README-SNES.md`.
  - **CPU and timing:** the 65816 core on a master-clock bus, where accesses take 6, 8 or 12 clocks by region (FastROM included). Each 1364-clock line has its DRAM refresh, HDMA at hblank and NMI at line 225.
  - **Internal registers:** H/V timer IRQs, multiply/divide, the WRAM port, and auto and serial joypad reads.
  - **DMA and HDMA:** all 8 modes, with direct and indirect HDMA tables.
  - **Cartridges:** LoROM, HiROM and ExHiROM, detected from the header, with battery RAM. `.sfc` and `.smc` files; copier headers are skipped.
  - **PPU:** drawn a line at a time. Modes 0-7 (offset-per-tile, mode 7 with EXTBG), 128 sprites with the line limits, windows, main and sub screens, colour math, mosaic and brightness.
  - **Sound:** a new SPC700 core, which passes all 254,000 SingleStepTests and also shows in the debugger. With it come the IPL ROM, ports, timers and the S-DSP (BRR, ADSR/GAIN, Gaussian interpolation, noise, pitch modulation, echo FIR), resampled to 44.1 kHz.
  - **Tests:** `spc700_single_step_tests`, ten `snes_*` machine tests, and krom's CPUTest ROMs (`MMEMU_SNES_SURVEY=1`: 127 PASS, 0 FAIL across the 65816 and SPC700 sets), plus his Twinkle music demo.
  - **Also seen running:** krom's PPU demos and Tecmo's Monster Farm Jump.

### NES / Famicom
- **New machines: `nes` and `famicom`** (#14), after Mesen2 (GPL-3.0). See `doc/README-NES.md`.
  - **CPU:** the 2A03, the 6502 core with three new switches: `setDecimalDisabled` (no decimal mode), `setUnstableMagic` (LXA/XAA use `$FF`) and `setIrqPollLatency` (one more instruction runs after CLI before an IRQ). There is also a new `softReset()` for the RESET line. All are off by default, so the other 6502 machines are unchanged.
  - **PPU (2C02):** dot by dot. Background fetches and the loopy scroll registers, 8 sprites a line with the overflow bug, sprite 0 hit, the `$2002` vblank race, the `$2007` read buffer, odd-frame dot skip, open-bus decay, emphasis and grayscale.
  - **APU:** two pulses, triangle, noise, the DMC (with fetch stalls), and the frame counter with its IRQ. Mixed with the nesdev nonlinear formulas to 44.1 kHz.
  - **Cartridges:** iNES and NES 2.0 `.nes` files. Mappers 0 NROM, 1 MMC1, 2 UxROM, 3 CNROM, 4 MMC3 (with the A12 scanline IRQ) and 7 AxROM.
  - **Machine:** OAM DMA (513/514 cycles), two controllers (gamepad, joystick or keyboard), and NMI/IRQ sampled before an instruction's last cycle. Inserting a cartridge powers the console on; reset is the RESET button.
  - **Tests:** `nes_*` unit tests (14), plus `nes_test_roms_survey`, which runs the nes-test-roms collection when it is present. Passing: `instr_test` v3/v5, `instr_timing`, `apu_test`, `cpu_reset`, `ppu_vbl_nmi` 1-4 and 9-10, `ppu_open_bus`, `oam_read`/`oam_stress`, and `mmc3_test_2` 1-3 and 5.

### VIC-20
- **RAM expansions fitted at run time:** every VIC-20 profile has a `ram` expansion slot (`expansion ram ram 16K`).
  - Presets 3K, 8K (the default), 16K, 24K, 32K and 35K (VICE's `-memory`), or any blocks by number or name (`1,5`).
  - BASIC's start-up message checks each preset (`vic20_ram_expansion_slot`): 6655, 11775, 19967 and 28159 BYTES FREE.
  - In JSON: `"ramExpansionSlot"` over the existing `"ramExpansions"` blocks.
  - See `doc/README-VIC20.md` §2.2.1.

### Commodore 64 / 128
- **1351 mouse** in the C64's control port 1, fitted at run time (`expansion control1 1351`), after VICE's `mouse_1351.c`.
  - Its position goes to the SID's POTX/POTY, which read `$FF` until now.
  - The left button is fire and the right is up.
  - New interfaces `IPointerDevice` and `IPotSource`. JSON expansions gain `"pointer"`, which routes the host mouse to the device.
  - The GUI now forwards mouse events to the machine's handler as it is at the time, so a mouse fitted later works.
- **A second SID,** fitted at run time on the C64 and C128 (`expansion sid2 sid D420`).
  - Addresses: `$D420`, `$D500` (C64), `$D700` (C128), `$DE00` or `$DF00`.
  - It is mixed into the first SID's output (`SID6581::setLinkedDevice("mix")`).
  - JSON expansions can now link a fitted device to one of the machine's (`"linkTo"`).
  - See `doc/README-C64.md` §2.13.
- **SwiftLink and Turbo232 RS-232 cartridges,** in a new `rs232` expansion slot on the C64, C128 and MEGA65 (`expansion rs232 swiftlink`), after VICE's `c64acia1.c` and `aciacore.c`.
  - A 6551 at `$DE00`, `$DF00` or `$D700`, with rates doubled by its 3.6864 MHz crystal, interrupting on /NMI.
  - The Turbo232's enhanced control register gives 57600, 115200 and 230400 bps.
  - `Acia6551::setMode()` adds these modes.
- **A Hayes modem that dials the internet:** `serial modem` on any 6551 (SwiftLink, Turbo232, the Plus/4, the IIc).
  - Commands and results are in PETSCII: `ATDT host` (telnet, port 23) or `ATDT host:port` opens a TCP connection, without stopping the machine while it connects.
  - `+++` with guard times, `ATO`, `ATH`, `ATZ`, `ATE`/`V`/`Q`/`I`/`S`, `A/`, and the usual init-string commands are accepted.
  - mmsim's extensions: `AT*T1` translates PETSCII<->ASCII online, `AT*N0` gives raw TCP, `AT*P0` makes commands ASCII.
  - Telnet negotiation is answered and stripped.
  - DSR is on while the modem is there, and DCD follows the carrier.
  - See `doc/README-C64.md` §2.12.
- **MEGA65 fix: C64-mode I/O no longer hidden by colour RAM.** The colour-RAM stub asked for CRAM2K by reading `$D030` through the bus, which reads `$FF` in VIC-II personality. So in C64 personality it took `$DC00-$DFFF`, CIAs included, as colour RAM. It now reads the register itself.
- **MEGA65 fix: the SD card's sector buffer only claims `$DE00-$DFFF` while it is mapped there.** Otherwise that range belongs to the expansion port, as on the hardware.
- **GeoRAM / NeoRAM, 512 KB-4 MB,** in the C64's and C128's expansion port (`expansion port georam 1M`), after VICE's `georam.c`.
  - A 256-byte page of its RAM at `$DE00`.
  - The page (`$DFFE`) and 16 KB block (`$DFFF`) registers are write-only, mirrored from `$DF80`, and taken modulo the size.
  - Raw images can be loaded and saved.
  - The C128's port now takes any of these devices (`C128Bus::setPortDevice`), with I/O1, I/O2 and `$FF00` passing on to a cartridge when the device doesn't answer.
  - See `doc/README-C64.md` §2.11.
- **REU (RAM Expansion Unit), 128 KB-16 MB** (#264), fitted at run time in the C64's and C128's expansion port (`expansion port reu 512K`), after VICE's `reu.c`.
  - The 8726 REC's registers at `$DF00`.
  - All four transfer types, with fixed addresses, autoload, the `$FF00` trigger and the end-of-block and verify IRQs.
  - The CPU waits while the DMA runs, one byte a cycle.
  - The 1700/1764/1750 and 1750 XL wraparounds.
  - `.reu` images can be loaded and saved.
  - C128 BASIC 7.0's `STASH`, `FETCH` and `SWAP` work.
  - See `doc/README-C64.md` §2.10.

### Atari 8-bit
- **Extended RAM on the XL/XE,** fitted at run time (`expansion ram xe 128K`), banked into `$4000-$7FFF` by PORTB as atari800 does.
  - 128K (130XE), 192K, 320K Rambo, 320K Compy-Shop, 576K and 1088K.
  - On the 130XE and Compy-Shop types, ANTIC has its own bank selection (bit 5).
  - See "Extended RAM" in `doc/README-ATARI.md`.

### Apple II
- **Super Serial Card,** fitted at run time in slot 1, 2, 4, 5 or 7 (`expansion slot2 ssc 9600`), after AppleWin's `SerialComms.cpp`, with its firmware (`roms/apple2/SSC.rom`, from AppleWin's resources).
  - The DIP switches are at `$C0n1/2` and the 6551 at `$C0n8-B`.
  - The ACIA is a Synertek SY6551: its command register resets to 0, which tells the firmware to set the chip up (`Acia6551::setResetCommand`).
  - `serial modem` puts the Hayes modem behind it. Applesoft's `PR#2:PRINT "ATI"` gets the modem's answer (`apple2_super_serial_card`).
- **Apple II slots take cards:** slots 1, 2, 4, 5 and 7 each take a Mockingboard or an SSC (`SlotCard`).
  - The bus now selects a card's `$C800` expansion ROM when its `$Cn00` page is touched, and lets it go at `$CFFF` (I/O STROBE).
  - Cards' `$C0n0` registers are decoded for every slot.
- **The Hayes modem's `&C`:** `&C0` (the default, as Hayes) keeps DCD on, and `&C1` makes it follow the carrier. The SSC's firmware only sends with DCD on.
  - Command mode ignores bit 7, except for PETSCII's shifted letters, so an Apple's characters and a C64's shifted RETURN work.
- **Mockingboard in slot 4 or 5,** fitted at run time on the II, II+ and IIe (`expansion slot4 mockingboard`), after AppleWin's `Mockingboard.cpp` and MAME's `a2mockingbd.cpp`.
  - Two 6522 VIAs (the `via6522` device) drive two AY-3-8910s (the Spectrum 128's AY core) at 1.0205 MHz, through BC1/BDIR//RESET on port B.
  - The VIAs' IRQs reach the 6502. The II, II+ and IIe now take /IRQ from cards: before, only the IIc's IOU and ACIAs could interrupt.
  - The six voices are mixed into the speaker's sound (`Apple2Speaker::setMix`).
  - `apple2_mockingboard` checks the driver's register sequence and read-back, a 125 Hz tone in the output, and timer-1 IRQs through the monitor's `$03FE` vector.
  - See "Mockingboard" in `doc/README-APPLE2.md`.
- **RamWorks III in the IIe's aux slot,** fitted once the machine is made. The IIe and enhanced IIe now have an `aux` expansion slot that takes `ext80` (the extended 80-column card, the default) or `ramworks3` with 128 KB to 16 MB.
  - Writes to `$C071/3/5/7` select a 64 KB bank for the aux switches; the video stays on bank 0.
  - Banks past the fitted memory float.
  - A power cycle selects bank 0.
  - See `doc/README-APPLE2.md`.
- **SmartPort devices on the disk port: the UniDisk 3.5** (#12), for the IIc's 32 KB ROMs and the IIgs. High-level, after Clemens (`clem_smartport.c`) and the IIgs Firmware Reference. See "SmartPort devices on the disk port" in `doc/README-APPLE2.md`.
  - **The device "UniDisk"** (`smartport_bus.{h,cpp}`, units 1-4): the IWM's phases drive the bus (reset, enable, REQ) and its sense line reads ACK. The bytes it writes and reads are packets: INIT (the last unit replies `$FF`), STATUS (the DIB), READBLOCK, WRITEBLOCK, FORMAT and CONTROL, standard and extended. They are served from `.po`, `.hdv` or `.2mg` images of any size, and written back to the file.
  - **IIc:** ProDOS 2.4.3 boots from it as slot 5 (`apple2c_unidisk_boots`).
  - **IIgs:** when only the UniDisk holds disks, there are no Apple 3.5 drives (their registers read 1, as with none connected). Slot 5 then boots the UniDisk, and GS/OS 6.0.1 comes up to the Finder and writes to it (`apple2gs_unidisk_gsos`).
  - **The DIB's type:** a UniDisk 3.5's own DIB type (`$01`) makes GS/OS use its UniDisk driver, which needs the drive's 65C02 firmware. So units report type `$02`, a block device, still named "UNIDISK 3.5".
  - **CLI:** `disk mount <unit> <path> [device]`. The third word, any part of a drive's name, picks the drive: `disk mount 1 disk.po unidisk`.
  - **Test:** `smartport_bus_packets` drives the bus as the firmware does.
- **Apple IIc ROMs 00, 03 and 04** (#12), as MAME runs them.
  - **Profiles:** `apple2c-rom00`, `-rom03` and `-rom04`.
  - **The IWM in slot 6:** its mode, status and handshake registers sit in front of the 5.25" drives. The SmartPort bus answers as empty.
  - **ROMs 03 and 04** also get the 1 MB memory expansion at `$C0C0-$C0C3`: a 24-bit pointer and an auto-incrementing data register.
  - **Booting:** each comes up with "Check Disk Drive.", and DOS 3.3 boots. These ROMs were refused before.
  - **Test:** `apple2c_32k_roms`.
- **Apple IIc: the mouse** (#12, after MAME `apple2e.cpp` `update_iic_mouse`).
  - **Movement:** steps toggle X0/Y0, one an axis a scanline, with the direction on X1/Y1 (`$C066`/`$C067`).
  - **Interrupts:** the XY interrupt fires on the chosen edge. `$C015`/`$C017` read the flags and `$C048` clears them.
  - **Button:** `$C063`, inverted.
  - **Firmware:** the ROM's mouse firmware reads it from Applesoft.
  - **Test:** `apple2c_mouse_firmware`.
- **Apple IIgs ROM 03 and saved battery RAM** (#12).
  - **ROM 03:** profile `apple2gs-rom03`, 256 KB in banks `$FC-$FF`, with KEGS's ROM 03 differences:
    - **ADB:** version 6, an 8-byte sync, commands `$12`/`$13`, the inverted repeat rate and the special keys at `$0C`.
    - **`$C036`:** bit 6 is the power-on flag.
    - **SmartPort bus:** ROM 03 polls the disk port's bus (ENABLE2), and the IWM answers as with nothing fitted.
    - **GS/OS 6.0.1** boots to the Finder.
  - **Battery RAM:** saved per ROM in `~/.local/share/mmsim` (or `$MMEMU_DATA_DIR`), so the Control Panel's settings persist. The test binary uses a scratch folder.
  - **Tests:** `apple2gs_rom03_boots`, `apple2gs_bram_persists`.
- **Apple IIgs: the serial ports** (#12), a Zilog 8530 SCC after KEGS `scc.c`. Port 1, the printer port, is channel A; port 2, the modem port, is channel B.
  - **Registers and timing:** the register pointer, WR0 commands and WR9 resets, the baud rate generator and character timing.
  - **Interrupts:** Rx, Tx and zero count, through RR3 and the RR2B vector.
  - **Host link:** `serial loopback` / `serial tcp:PORT` attaches port 1, then port 2.
  - **Firmware:** the ROM's printer port firmware prints through it (`PR#1`).
  - **Tests:** `apple2gs_scc_registers`, `apple2gs_scc_printer_port`.
- **Apple IIgs: Ensoniq DOC sound** (#12), the ES5503 after MAME `es5503.cpp` v2.4.
  - **Oscillators:** 32, with free-run, one-shot, sync/AM and swap modes. A zero sample or the table's end halts them, with interrupts through `$E0`, and the highest enabled oscillator sounds three times over.
  - **Timing:** 7.16 MHz, so 26.3 kHz with all 32 oscillators.
  - **The sound GLU** (`$C03C-$C03F`) gives the DOC's registers and its 64 KB of RAM, with the master volume.
  - **Output:** resampled to 44.1 kHz and mixed with the speaker into one audio device.
  - **Heard:** the ROM's start-up beep, and Block Out's title sound.
  - **Test:** `apple2gs_doc_sound` checks the beep, a square wave's pitch, and a one-shot's halt and interrupt.
- **Apple IIgs: the ADB mouse** (#12, after KEGS `mouse_read_c024`).
  - **Registers:** `$C024` gives the X then the Y delta (7 bits signed, the button in the Y read's bit 7). `$C027` has data-waiting (bit 7), Y-next (bit 1) and the interrupt enable (bit 6).
  - **No lost clicks:** moves queue up, and a button change starts a new entry.
  - **Scaling:** the front ends' picture-pixel moves are scaled to Super Hi-Res.
  - **GS/OS:** the Finder's menus open with it.
  - **Tests:** `apple2gs_adb_mouse`; `apple2gs_boots_gsos` now opens the Special menu.
- **Apple IIgs: WOZ, 1.44 MB disks and hard disks** (#12).
  - **3.5" WOZ2:** the drive now works on bit streams. The IWM's latch rule makes nibbles from them, writes put 8 bits a byte at the head and keep a track's length, and a track goes back as bits to the WOZ or decoded into the sectors of a `.po`. The Disk II's WOZ parser accepts INFO disk type 2 and the 5.25" drive refuses it.
  - **Weak bits:** after three zero bits, a bit reads as noise (the MC3470, as KEGS models it), so tracks with weak bits read differently on each revolution. Qix's copy protection passes and Block Out boots, both woz-a-day originals.
  - **The SmartPort card in slot 7,** after KEGS `smartport.c`:
    - **Images:** any size (hard disks, 1.44 MB), as `.po`, `.hdv` or `.2mg`.
    - **Calls:** boot, ProDOS calls and SmartPort calls (standard and extended Status with the DIB, Read, Write, Format, Control), served at the ROM's `$C70F` trap by a PC intercept.
    - **Booting:** GS/OS System 6 boots from a 5 MB hard disk image to the Finder.
  - **Writes:** the 3.5" drive now writes back only the changed sectors (`diskfile::patch`).
  - **Tests:** `apple2gs_woz35_weak_bits`, `apple2gs_boots_woz_originals`, `apple2gs_smartport_boots` (1.44 MB, through both entries) and `apple2gs_boots_hard_disk`.
- **Apple IIgs: the drives** (#12).
  - **5.25" (slot 6):** the Disk II emulation behind the IWM. The IWM's mode and status registers sit in front, and CYAREG's slot 6 motor bit slows the CPU to 1 MHz. DOS 3.3 boots.
  - **3.5" (slot 5), after KEGS `iwm.c`:**
    - **Images:** 800 KB `.po`/`.hdv`, `.2mg` and DiskCopy 4.2.
    - **Track format:** the ROM's own GCR nibblisation, with zoned sector counts, 2:1 interleave and 10-bit syncs, at 2 us a bit.
    - **Drive registers:** status reads and LSTRB commands through the phases and `$C031` SEL.
    - **Writing:** paced by the handshake register, and decoded back into the image.
    - **Firmware:** the ROM's SmartPort firmware boots, reads and writes these disks.
  - **Tests:** `apple2gs_boots_525`, `apple2gs_drive35_format` (all 160 track sides round-trip), `apple2gs_boots_35` (a boot block that reads block 1599, on track 79 side 1) and `apple2gs_writes_35`.
  - **GS/OS:** System 6.0.1's System Disk boots to the Finder in Super Hi-Res, and writes to its disk (`apple2gs_boots_gsos`, skipped without the disk).
- **CLI:** `run`'s progress line shows the PC by the bus width: `$XXXX`, `$BB:XXXX` on the 65816, or the MEGA65's 28 bits. It used to split every PC as 8 + 20 bits.
- **Apple IIgs, stage 2: Super Hi-Res** (#12, after KEGS `video.c` and `sim65816.c`).
  - **Modes:** 320 and 640 pixels, with 16 palettes from bank `$E1` and fill mode, shown as 640 x 400 inside the border.
  - **Line by line:** each line is drawn as the beam reaches it, so palette and SCB changes between lines show.
  - **Scan-line interrupt:** set from bit 6 of a line's SCB through `$C023`, cleared by `$C032`.
  - **Test:** `apple2gs_super_hires`.
- **Apple IIgs, stage 1** (#12): profile `apple2gs`, ROM 01 on the 65C816, after KEGS (`moremem.c`, `adb.c`, `clock.c`, `doc.c`).
  - **Speed and memory:** 2.8 MHz, with 1 MHz cycles on the Mega II side. 4 MB of fast RAM, and banks `$E0`/`$E1` shadowed from `$00`/`$01` (`$C035`). STATEREG, the language card, the slot ROM register and the IIe switches.
  - **Interrupts:** the VBL, quarter-second and one-second interrupts; interrupt vectors come from the ROM.
  - **Devices:** ADB at command level with the keyboard and modifiers; the clock and battery RAM; the DOC's registers and RAM; an idle SCC; the IWM's registers, with no drives. The Apple II video modes use the IIgs text colours and border.
  - **Booting:** it shows the start-up screen, then "Check startup device!". Control-Reset gives Applesoft.
  - **The ROM:** it stays local (gitignored); the README says where to download it. A dump with its 64 KB halves swapped is put in order when it loads.
  - **The 65C816 core:** it now reports vector pulls (`vectorPull()`).
  - **Tests:** `apple2gs_boots`, `apple2gs_memory_map`. See `doc/README-APPLE2.md`.
  - **Not yet:** Super Hi-Res, DOC sound, the drives and the mouse.
- **WDC 65C816 core** (#12, for the Apple IIgs): `mmemu-plugin-65816.so`.
  - **Coverage:** native and emulation modes, every instruction and addressing mode, and decimal mode. Each bus cycle comes in the data sheet's order, including the conditional ones.
  - **Checked:** all 5,080,400 of Tom Harte's SingleStepTests match on registers, memory, cycle counts and the full sequence of bus accesses. The suite is kept beside the repository.
  - **Also:** a disassembler, the `raw65816` machine, and an interrupt test. See `doc/README-65816.md`.
- **Apple IIc** (#12): profile `apple2c`, after MAME's `apple2e.cpp`. It's an enhanced IIe with the IIc's differences:
  - the internal `$C100-$CFFF` ROM is always in;
  - the IOU's switches and interrupts (VBL, mouse);
  - the serial ports as two 6551 ACIAs at `$C098` and `$C0A8`;
  - the built-in drive in slot 6, and the 40/80 switch.
  - **Booting:** with no disk it shows "Check Disk Drive."; DOS 3.3 and ProDOS boot and run in 40 or 80 columns.
  - **The ROM:** ROM FF (`roms/apple2/apple2c-ff.rom`) stays local: it's gitignored, and the README says where to download it. The tests skip without it.
  - **Not yet:** the 32 KB ROMs (the 3.5" drive, the memory expansion) and the mouse's movement.
  - **The 6551 ACIA:** it gains `irqAsserted()`.
  - **Tests:** `apple2c_boots`, `apple2c_iou_and_serial`.

### BBC Micro
- **Sideways RAM,** fitted at run time (`expansion swram ram 64K`, or banks such as `4,5,C`).
  - While ROMSEL picks a RAM bank, writes to `&8000-&BFFF` go into it, and MOS finds a ROM image written there at power-on.
  - Banks holding BASIC or the DFS are refused.
  - See "Sideways RAM" in `doc/README-BBC.md`.
- **Acorn ARM core and the ARM Evaluation System** (#13).
  - **The core:** `mmemu-plugin-arm.so`, an ARM1/ARM2 with the 26-bit PSR in R15. It covers data processing with the barrel shifter, MUL/MLA (ARM2), LDR/STR, LDM/STM with `^`, B/BL, SWI, the four modes with banked registers, and the exceptions, plus a disassembler. On about 160,000 random instructions it agrees with b-em's `arm.c`, apart from that core's documented departures from the datasheet. That comparison found two bugs in the new core, both fixed. See `doc/README-ARM.md`.
  - **The system:** profile `bbcb-arm`, after b-em's `arm.c`. It has 4 MB of RAM; the 16 KB ROM (`roms/bbc/armeval100.rom`, from b-em) is copied to 0 at reset; the Tube is at `$1000000`.
  - **Booting:** it boots to "Acorn ARM Second Processor 4096K" and the Supervisor's `A*` prompt.
  - **Tests:** `arm2_*`, `bbc_tube_arm`.
- **Motorola 6809 core and the 6809 Second Processor** (#13).
  - **The core:** `mmemu-plugin-6809.so`, after the MC6809 data sheet: all documented instructions and indexed modes with their cycle counts, FIRQ/IRQ/NMI (NMI armed by loading S), CWAI, SYNC, SWI1-3, and a disassembler. On about 160,000 random instructions it agrees with GCC6809's simulator (b-em's mc6809nc) in registers, memory and cycles, apart from that simulator's DAA bug. See `doc/README-6809.md`.
  - **The second processor:** profile `bbcb-6809`, after b-em's `6809tube.c`. The ROM is at `$F800` until the Tube is touched, the Tube is at `$FEE0`, and the vectors are at `$FEF0`. The Tube's IRQ goes to FIRQ and its NMI to IRQ.
  - **Booting:** it boots to J.G. Harston's client 1.05a (`roms/bbc/6809tube.rom`, from b-em) and its `6809>*` prompt.
  - **Tests:** `m6809_*`, `bbc_tube_6809`.
- **The Z80 Second Processor** (#13): profile `bbcb-z80`, after b-em's `z80.c`.
  - **Hardware:** a Z80 at 6 MHz with 64 KB. The client ROM 1.21 (`roms/bbc/z80tube121.rom`, from b-em) is paged in at `$0000` until the Z80 runs above `$7FFF`, and again on NMI.
  - **Tube:** on the Z80's I/O ports. IM 2 takes its vector from `$FFFE` (the Z80 core's new `setInterruptVector`).
  - **CP/M:** with Acorn's CP/M system disc (b-em `discs/cpm1.dsd`), CP/M 2.2 boots and `DIR` lists the disc.
  - **Second processors generally:** the BBC's code now takes each kind's CPU, buses, reset and clock ratio.
  - **Test:** `bbc_tube_z80_cpm`.

### ZX Spectrum
- **The 128K's AY-3-8912** (#242), after Fuse's `ay_engine.c`:
  - tone, noise, envelope and mixer, at the CPU clock / 2, stepped every 32 T-states;
  - Westcott's measured levels, mixed with the beeper;
  - `$FFFD` / `$BFFD`, and the AY registers restored from `.z80` snapshots;
  - test: `spectrum128_ay_tone`.
- **Spectrum tapes and snapshots** (#242), after Fuse and libspectrum.
  - **Tapes:** `.tap` and `.tzx` (also gzipped or zipped) are played as EAR pulses. TZX blocks 0x10-0x15, pause/stop, set level and loops are supported; information blocks are skipped. They go through CLI `tape`, the GUI tape pane and `load`.
  - **ROM traps:** LD-BYTES and SA-BYTES traps load and save standard blocks at once, with the registers as the ROM leaves them. `tape save` writes SAVEd blocks as a `.tap`.
  - **Loader detection:** turbo loaders start and stop the tape themselves, as in Fuse's `loader.c`.
  - **Snapshots:** `load` takes `.sna` (48K, 128K) and `.z80` (versions 1-3, 48K and 128K/+2); a `.tap`/`.tzx` resets the machine and starts loading.
  - **Tests:** `spectrum48_tape_trap_save_load`, `spectrum48_tape_pulses_load`, `spectrum_tzx_blocks`, `spectrum48_sna_snapshot`, `spectrum_z80_snapshots`. libspectrum's malformed test tapes mount without crashing.
- **ZX Spectrum 48K, 128K and +2** (#242): profiles `spectrum48`, `spectrum128`, `spectrumplus2`, in `mmemu-plugin-spectrum.so`, after Fuse (GPL-2.0-or-later) and libspectrum's timings. See `doc/README-SPECTRUM.md`.
  - **Memory:** the 16 KB ROM and 48 KB of RAM. The 128K and +2 add eight RAM banks and two ROMs, paged through `$7FFD` (with the screen in bank 5 or 7, and the lock bit). ROMs from Fuse (Amstrad permits their distribution) are in `roms/spectrum/`.
  - **Contention:** memory and I/O contention in Fuse's 6,5,4,3,2,1,0,0 pattern, applied per Z80 bus cycle. Frames are 69888 T-states (48K) or 70908 (128K), with /INT held for 32 or 36 T-states.
  - **The ULA:** the 256 × 192 screen with its border, 320 × 240, drawn as the beam passes, so mid-frame border and screen changes show. FLASH and BRIGHT are supported, along with the floating bus.
  - **Ports:**
    - `$FE`: the keyboard half-rows, EAR in, the border, MIC and the beeper.
    - `$1F`: the Kempston joystick, from the host joystick.
  - **Typed text:** typed text goes to the ROM's key buffer (`LAST_K`) at the moment the ROM reads a key. In 48 BASIC the keywords become tokens, as K mode enters them.
  - **Host keys:** letters, digits and Enter as on the Spectrum. Shift is Caps Shift; Ctrl, Alt and the right Shift are Symbol Shift; Backspace, the arrow keys and Escape (BREAK) are their Caps Shift combinations.
  - **Tests:** `spectrum48_boots`, `spectrum48_typed_basic`, `spectrum48_beep`, `spectrum48_contention`, `spectrum48_floating_bus`, `spectrum128_boots_and_pages`.
- **Z80 timing per bus cycle** (#242), for the Spectrum's contended memory.
  - **Per access:** the core now advances its T-state clock on each bus cycle in Fuse's order: the M1, memory reads and writes, the internal cycles with the address left on the bus, and I/O. A bus sees each access's T-state.
  - **Contention hook:** a machine adds wait states through `IZ80Timing`.
  - **Smaller changes:** PUSH writes the high byte first, as the Z80 does. HALT keeps PC on itself and refetches every 4 T-states, as in Fuse.
  - **Tests:** `z80_fuse_core_tests` runs Fuse's 1356 core tests (`tests/z80/fuse`, GPL-2.0-or-later). Every bus event, T-state, register and memory change matches. ZEXDOC and ZEXALL still pass.

### Disk images
- **Disk images inside `.gz` and `.zip` files** (#233), after AppleWin's `CheckGZipFile`/`CheckZipFile`.
  - **Formats:** every disk format: the Commodore `.d64`/`.d71`/`.d80`/`.d81`/`.d82`/`.g64`/`.imd`, Atari `.atr`, Apple II `.dsk`/`.do`/`.po`/`.nib`/`.woz`, BBC `.ssd`/`.dsd`, the MEGA65 F011's `.d81` and the X16's SD card image.
  - **Format detection:** a `.gz` takes its format from the inner name (`x.d64.gz` is a `.d64`); a zip from its first entry with a disk extension.
  - **Writing:** the image is recompressed and the archive replaced through a temporary file. Floppies are written back per sector or track, as before. The F011 and the X16 SD card hold an archived image in memory and save it once writes have stopped for a second, and on eject.
  - **Read-only:** a zip with more than one file (as AppleWin does), and archives the host won't let us write.
  - **Shared layer:** `diskfile::` in libdevices (`disk_file.h`), with a small zip reader/writer on zlib (stored and deflated entries); hosts now link `-lz`.
  - **Front ends:** the GUI Mount dialog lists `.gz` and `.zip`; the CLI `disk mount`, `load` (`.d64`, `.atr`, ...) and MCP `mount_disk` accept them.
  - **Tests:** `disk_file_*` (gzip and zip round trips, a multi-file zip read-only, writes to a `.d64.gz`, a zipped `.d64`, `.nib` and `.ssd.gz` kept after remounting, an SD card zip saved on detach). Checked on the Plus/4: `SAVE` to a zipped and a gzipped `.d64`, read back by the system `unzip` and `gzip`.

### BBC Micro
- **BBC Micro Tube and 6502 Second Processor** (#13): profile `bbcb-6502`, after b-em (`tube.c`, `6502tube.c`).
  - **The Tube ULA:** at `&FEE0`, with its four FIFOs and the control flags, giving the BBC an IRQ and the second processor an IRQ and NMI.
  - **The second processor:** a 65C02 at 3 MHz with 64 KB and its 2 KB boot ROM (`roms/bbc/6502tube.rom`).
  - **DNFS:** DNFS 1.00 (`roms/bbc/dnfs100.rom`) replaces DFS 0.90 for its Tube host code.
  - **Checked:** "Acorn TUBE 6502 64K"; BASIC runs on the second processor (`PAGE` `&800`, `HIMEM` `&8000`).
  - **BREAK:** it now also restarts the video and the 8271, as b-em's does, and the second processor if there is one.
  - **Tests:** `bbc_tube_6502`.
- **Acorn Electron** (#13): profile `electron`, in the BBC plugin, after Elkulator (GPL-2.0-or-later). It starts at BASIC's `>` prompt in Mode 6. See `doc/README-ELECTRON.md`.
  - **CPU and memory:** a 2 MHz 6502 with 32 KB RAM the ULA shares; the CPU waits for it (Modes 0-3 hold it off each visible line, otherwise RAM runs at 1 MHz). OS 1.00 and BASIC 2 (`roms/electron/`).
  - **The ULA:**
    - video: Modes 0-6, the palette, 312/313-line frames, 640 x 512;
    - interrupts: display end, RTC, power-on, cassette;
    - ROM paging, with the keyboard read through pages 8/9 and the quirk for pages 0-7;
    - the square-wave sound.
  - **Cassette:** the BBC's UEF code, now shared as `UefTape` with hooks the BBC wires to its ACIA and the Electron to its ULA. Includes recording.
  - **Keyboard:** the 14 x 4 matrix by position, FUNC function keys, BREAK. Typed text keeps its case with SHIFT+CAPS LK.
  - **Not yet:** Plus 1, Plus 3.
  - **Tests:** `electron_boots_basic`, `electron_typed_basic`, `electron_mode2_graphics`, `electron_sound_tone`, `electron_tape_save_and_chain`.
- **BBC Micro joysticks and Model A** (#13):
  - **ADC:** the uPD7002 at `&FEC0` (b-em `adc.c`): conversions of 4 or 10 ms, ending on the System VIA's CB1. The frontends' joysticks drive its channels, so `ADVAL(1)` and `ADVAL(2)` read the sticks; the fire buttons are on the System VIA as before.
  - **Model A:** new profile `bbca`. 16 KB seen at `&0000` and `&4000`, OS 1.20 and BASIC 2, and no User VIA, ADC or disc.
  - **Tests:** `bbc_joystick_adc`, `bbc_model_a`.
- **BBC Micro cassette** (#13):
  - **Tapes:** UEF tapes, gzipped or plain, after b-em (`uef.c`, `tape.c`, `serial.c`, `acia.c`). Mount with CLI `tape mount` or the GUI tape pane (`*.uef` in its file dialogs).
  - **Serial ULA:** the motor relay and the RS423/cassette switch, at `&FE10`.
  - **ACIA:** the 6850 now has receive, DCD (carrier, interrupting), CTS and transmit, in place of the stub. In cassette mode sending takes a byte time; the OS times its output by it, so b-em's instant transmit sends each byte several times.
  - **Playback:** a byte time per step: carrier, data, gaps, and the baud-rate chunk.
  - **Recording:** `tape record`/`tape save` writes what the OS sends as a UEF, with idle stretches as carrier tone.
  - **Checked:** `SAVE` to a recording, then `CHAIN ""` on a fresh machine; b-em's `Welcome_B.uef` loads and runs to its welcome screen.
  - **Build:** the BBC plugin and the test binary now link zlib (`-lz`).
  - **Tests:** `bbc_uef_playback`, `bbc_tape_save_and_chain`.
- **BBC Micro discs** (#13):
  - **Controller:** the Intel 8271 at `&FE80`, after b-em (`i8271.c`, `sdf-acc.c`). It has the commands DFS uses (read, write, verify, read ID, format, seek, specify, drive status, special registers), moves data a byte at a time by NMI, and uses b-em's timing.
  - **DFS:** Acorn DFS 0.90 in sideways slot 14 (`roms/bbc/dfs09.rom`, from b-em).
  - **Images:** `.ssd` and `.dsd` (DFS drives 2 and 3 are the second sides), 40 or 80 tracks. Writes go back to the file; a read-only file mounts write-protected.
  - **Drives:** 0 and 1 are units 0 and 1 in CLI `disk mount`, MCP `mount_disk` and the GUI drive pane ("Drv 0", file filter `*.ssd;*.dsd`).
  - **Checked:** `*CAT`, `SAVE` and `CHAIN` on a blank disc, and SHIFT+BREAK booting b-em's demo disc.
  - **Tests:** `bbc_dfs_image_layout`, `bbc_dfs_save_and_chain`.
- **BBC Micro Model B** (#13): profile `bbcb`, new plugin `mmemu-plugin-bbc.so`, after b-em (GPL-2.0-or-later). It starts at BASIC's `>` prompt in Mode 7.
  - **CPU and memory:** an NMOS 6502 at 2 MHz with 32 KB RAM. OS 1.20 at `&C000`, and sideways ROMs at `&8000` chosen by ROMSEL (`&FE30`), with BASIC 2 in slot 15. ROMs and the teletext font are from b-em, in `roms/bbc/`.
  - **I/O:** `&FC00-&FEFF`, with the 1 MHz bus adding 1-2 cycles to FRED, JIM and the slow SHEILA devices.
  - **Video:** `BbcVideo` (`src/plugins/devices/bbc_video`), a port of b-em's `video.c`. The 6845 CRTC, the video ULA (Modes 0-6, the palette, flashing colours, the cursor) and the SAA5050 for Mode 7 (colours, graphics, hold, double height, backgrounds, flash, with the SAA5050's character rounding). The picture is 832 x 624.
  - **VIAs:** both 6522s as b-em has them, counting in 2 MHz half-cycles. The System VIA's slow data bus carries the keyboard and the SN76489, and its IC32 latch sets sound enable, keyboard autoscan, the screen size and the LEDs. Vsync is on CA1 and the keyboard on CA2.
  - **Keyboard:** the matrix, with named keys placed by position (b-em's physical map) and BREAK, which resets only the 6502 (a program survives it). Typed text keeps its case, pressing CAPS LOCK when needed; Shift reverses Caps Lock only in SHIFT+CAPS LOCK mode.
  - **Sound:** the SN76489 at 4 MHz on 44.1 kHz audio, with the BBC's 15-bit noise register.
  - **Other:** a 6850 ACIA with nothing attached (the OS's IRQ handler polls it first), and joystick fire buttons.
  - **Checked:** OS 1.20 and BASIC 2 boot. Mode 7 colours, graphics and double height, Mode 1 and Mode 2 graphics, BREAK and `OLD`, and `SOUND` were looked at in screenshots and on the audio output. The GUI runs it, with a BREAK button.
  - **Not yet:** cassette, disc, the ADC, the Tube, and other models (A, B+, Master, Electron).
  - **Tests:** `bbc_boots_basic`, `bbc_break_keeps_program`, `bbc_mode1_graphics`, `bbc_typed_text_case`, `bbc_sound_tone`.

### MEGA65
- **45GS02 cycle-accurate instruction timing** (#4): each instruction now takes the cycles in xemu's timing tables (`cpu65.c`, `cpu65_mega65_timings.h`), chosen by the CPU speed. Before, the count came from ad-hoc per-instruction increments.
  - 1 and 2 MHz: 6502 timing, plus the page-crossing cycle for indexed reads.
  - 3.5 MHz: 65CE02 timing.
  - 40.5 MHz: the table measured on hardware with LGB's MEGAcyc.
  - At every speed: prefix bytes are charged as the NEG/NOP they are, the 32-bit (NEG NEG / NOP / NEG NEG NOP) forms have their own counts, and branches cost xemu's extra cycles when taken and on a page change.
  - The machine picks the table from its speed select on every step; the hypervisor always runs at full speed.
  - Generated tables: `src/plugins/45gs02/main/timings_45gs02.h`.
  - Checked: the MEGA65 boots to READY, and the four 45GS02 validation programs and the MCP tests pass.
  - Not modelled: the extra cycle on `$D019` read-modify-write instructions.
  - Tests: `gs02_timing_fast`, `gs02_timing_slow_and_c65`.

### Repository
- **45GS02 validation: `advanced.s` passes again**: `tests/45gs02/validate.py` now assembles with `ca45 -O0`. ca45's default `-O2` dropped `sta $10` before `INW $10` and the loads after it (its redundant-load and dead-store passes don't see INW/DEW write memory), so the INW check read stale values and reported `$FF`. mmsim's INW was right all along; all five checks give `$01`.
- `mmsim.dump` and `xmega65.dump`, written by `tests/45gs02/validate.py` during `make test`, are no longer tracked and are now in `.gitignore` (they had been committed by accident again in #205).

### Apple II
- **WOZ disk images** (#12): `.woz` (WOZ1, WOZ2) in the Disk II, bit by bit after AppleWin (`Disk.cpp`'s WOZ path, `DiskImageHelper.cpp` `CWOZ1Image`/`CWOZ2Image`): INFO/TMAP/TRKS; bit cells at the disk's optimal bit timing (Border Zone's 3.5 us); the sequencer with the MC3470 head window (fake/weak bits), the 7 us latch hold, `$C08D` resetting it; quarter-track stepping; the head's place kept across tracks (cross-track sync); AppleWin's T0S0 and track-seam jitters; writes shifted out a bit at a time, back into the file with the header CRC, new tracks added (a blank WOZ formats). The 13-sector boot ROM (`roms/apple2/DISK2-13sector.rom`) for a WOZ2 that boots DOS 3.2. Checked with the WOZ reference test images: the DOS 3.3/3.2 masters, the cross-track sync, half-track, fake-bit, latch, offset-stream and copy-protection titles reach their menus or play; Border Zone, Wings of Fury and The Apple at Play on the IIe. GUI disk dialog lists `.woz`. Tests: `disk2_woz_parse`, `disk2_woz_new_track`, `disk2_woz_quarter_tracks`, `apple2_woz_boot_sector`, `apple2_woz_dos33_init`.
- **Apple //e and enhanced //e** (#12): profiles `apple2e` (6502) and `apple2e-enhanced` (65C02, MouseText), after AppleWin (`Memory.cpp`, `LanguageCard.cpp`, `Keyboard.cpp`). 64 KB main RAM with the built-in language card, an extended 80-column card with 64 KB aux RAM; the IIe switches (80STORE, RAMRD, RAMWRT, INTCXROM, ALTZP, SLOTC3ROM, 80COL, ALTCHARSET, double hi-res on `$C05E`/`$C05F`) and their status reads at `$C011-$C01F` (vertical blank at `$C019`, `$C07F` on the enhanced IIe); the internal `$C100-$CFFF` ROM with the `$C3xx`/`$CFFF` rule for the `$C800` ROM; ALTZP's aux language card. Control-RESET resets the switches, language card and video modes. Keyboard: lower case with Caps Lock (on at power-on), any-key-down at `$C010`, Open/Closed Apple (`alt`/`right_alt`) as buttons 0/1. The video's IIe modes (80 columns, double lo-res/hi-res, the alternate set) now show. Checked: both built-in self-tests pass ("System OK", "KERNEL OK"); DOS 3.3 with `PR#3` in 80 columns; ProDOS 2.4.3 with its 127-block `/RAM` in aux memory. The GUI now sends Caps Lock as `caps_lock` (also used by the C128 and X16). Tests: `apple2e_memory_switches`, `apple2e_self_test`, `apple2e_keyboard_and_80_columns`.
- **Disk II** (#12): the Disk II interface card in slot 6 with two drives, after AppleWin (`Disk.cpp`, its "authentic" .dsk/.nib path): the 16-sector P5 boot ROM (`roms/apple2/DISK2.rom`) at `$C600`; the stepper (four phases, a step taking effect 10 cycles on, two adjacent magnets off in quick succession leaving the head put), the motor (running on for a second after off), drive select, the read/write and load/shift sequencer modes, write-protect sense. The disk passes a nibble every 32 cycles; reads within 6 cycles see a partial nibble; an empty drive reads noise. Images (`DiskImageHelper.cpp`): `.dsk`/`.do` (DOS order), `.po` (ProDOS order; `.dsk` order found from the catalog), nibblized a track at a time with 6-and-2 encoding (volume 254, AppleWin's track skew) and denibblized back into the file when the head leaves a written track or the drive stops; `.nib`. Units 1 and 2 in CLI `disk mount`, the GUI drive pane (`S6,D1`) and MCP `mount_disk`. The II+ now boots the disk at power-on (without one it waits, as the real machine; RESET gives Applesoft). Checked: DOS 3.3 System Master boots, CATALOGs, SAVEs and RUNs a program after a reboot; ProDOS 2.4.3 boots to Bitsy Bye. Not yet: WOZ, 13-sector (DOS 3.2) disks. Tests: `disk2_six_and_two`, `disk2_track_roundtrip`, `disk2_stepper_and_protect`, `apple2_disk_boot_sector`, `apple2_dos33_save`.
- **Apple ][ and ][+** (#12): profiles `apple2` (Integer BASIC, the monitor) and `apple2plus` (Applesoft, the autostart monitor), new plugin `mmemu-plugin-apple2.so`, after AppleWin (GPL-2.0-or-later). A 6502 at 1.020484 MHz; 48 KB RAM; the 16 KB language card (`LanguageCard.cpp`: banks, read/write enables, the double-read rule, RMW); the soft switches at `$C000-$C07F` (keyboard latch and strobe, speaker, video modes, annunciators, buttons, paddle timers at 11.04 cycles a step); the floating bus for switches without data and empty slots; I/O accesses on their own cycle within the instruction. Video: `Apple2Video`, a port of AppleWin's NTSC renderer (its default colour TV with 50% scan lines; text, lo-res, hi-res with fringes, mixed, page 2, mode changes in mid-frame; the IIe's 80-column and double modes for later), 560 × 384. The speaker on 44.1 kHz audio. Keyboard by name (US layout, Shift and Control) or typed text, upper case; the RESET screen button. ROMs from AppleWin's resources in `roms/apple2/`. The GUI sends the Apple II positional keys. Tests: `apple2_*` (17). Disk II and the IIe come next.

### Commodore 128
- **1571 MFM disks** (#224): MFM disks of other CP/M machines as ImageDisk (`.imd`) files, through the 1571's burst commands (the 1571 User's Guide, Appendix G, as the C128's CP/M sends them in `cxdisk.asm`/`fast8502.asm`): inquire disk (MFM status with the sector size), query disk format (track 0 and the asked track's status, sectors, header track, lowest/highest sector, interleave), read and write by cylinder, header sector number and side, any sector size, written back to the file; format MFM (size, tracks, sectors, numbering, interleave, sides, sector table). READ/WRITE now answer disk change (`$B`) until INQUIRE DISK or QUERY logs the new disk in, so CP/M notices a swapped disk. Checked with CP/M 3.0: a Kaypro II disk lists (DIR), shows a file (TYPE) and takes a REN; FORMAT "KAYPRO II" formats a blank `.imd`. Commodore DOS commands on an MFM disk give 74,DRIVE NOT READY. GUI disk dialog lists `.imd`. Tests: `image_dos_mfm_imd`.
- **Bank-switching C128 cartridges** (#224): VICE's C128 cartridge types (`c128/cart/`), by `.crt` hardware type or raw image size: Warp Speed 128 (ROM at `$DE00`/`$DF00`), Partner 128 (8 KB banked RAM at `$DE00`, `$D600-$D60F` writes, the FREEZE button forcing the NMI vector to `$DEDE`), Comal 80 (6 × 16 KB at `$C000`), Magic Desk 128 (up to 64 × 16 KB at `$8000`), GMod2-C128 (512 KB AM29F040 flash with programming and erase, after `flash040core.c`, and the M93C86 serial EEPROM, after `m93c86.c`). The C128 bus now has a cartridge interface: the function ROM window, I/O1/I/O2, writes under the ROM, reset and freeze. New screen button FREEZE. Tests: `c128_bank_switching_carts`, `c128_partner128`, `c128_gmod2`.
- **VDC raster: interlace and mid-frame changes** (#224): the 80-column screen is now drawn a raster line at a time as VICE does (`vdc.c` `vdc_raster_draw_alarm_handler`, `vdc-draw.c`): character rows of R9 lines, R4/R5 frame height, display enable for R6 rows, vertical sync at R7, each row's screen and attribute bytes fetched as it starts, screen and attribute addresses taken after the last displayed row. Register changes in mid-frame show from their line on (raster splits, VDC FLI tricks); interlace (R8 = 3) draws the two fields on alternate lines; the left border follows R2; R34/R35 blanking; the status vertical-blank bit from the display enable. Tests: `vdc_render_text`, `vdc_render_bitmap` (now run the chip), `vdc_raster_split`, `vdc_interlace`.
- **C128 badlines and FAST mode** (#224): at 1 MHz each badline now stops the 8502 for about 40 cycles while the VIC-II fetches (25 a frame); in FAST mode (`$D030` bit 0) the VIC-IIe steals nothing and the 40-column screen is still drawn, as in VICE (`vicii-badline.c`, `vicii-fetch.c`: no cycle stealing while `fastmode`). The Z80 is not stopped. Tests: `c128_badlines_and_fast_mode`.
- **1571 burst format, query and status** (#224): on disk images, after the 1571 User's Guide (Appendix G): format GCR (no directory) fills every sector as the drive formats it (`$4B`, 255 × `$01`) and writes the image back; query disk format (GCR: the status byte); inquire status (read or set; disk change `$1B` before a log-in); sector interleave (the soft interleave of multi-sector bursts, 5 by default); the CHGUTL utilities (`U0>S/R/T/M/H`, `U0>` + device number); READ's T bit (statuses only). CP/M's FORMAT now formats C128 disks (checked: "C128 Double Sided" on a blank D71, then DIR). MFM format answers a format error. Tests: `image_dos_burst_format_query`.
- **C128 internal function ROM socket** (#224): new ROM sockets on the machine (`MachineDescriptor::romSockets`): CLI `rom [socket] [file|remove]`, GUI Control > ROM Sockets..., MCP `rom_socket`. The C128's `function` socket takes the internal function ROM (a raw 1-32 KB image or a C128 `.crt`), and the machine resets. Tests: `c128_function_roms` (now fits it through the socket and empties it).

### Atari 2600
- **Atari 2600** (#11): profiles `atari2600` and `atari2600-pal` (new plugin `mmemu-plugin-atari2600.so`), after Stella (GPL-2.0-or-later). The 6507 (the 6502 core with 13 address lines); a port of Stella's TIA (playfield, players, missiles, ball, the delay queue, HMOVE, collisions, fire buttons and paddle readout, sound, NTSC/PAL/SECAM palettes, the VSYNC-driven frame) and RIOT 6532 (`M6532.cxx`: RAM, ports A/B, the interval timer, the PA7 edge flag). The TIA and RIOT are clocked lazily, up to the cycle of each read, with writes applied on the instruction's last cycles; WSYNC holds the CPU to the end of the line. Cartridges `.a26`/`.bin` with Stella's type detection: 2K, 4K, F8/F6/F4, their Superchip variants, E0, 3F, FA. Joysticks on SWCHA/INPT4-5; console switches on F1-F8 as in Stella, GUI buttons RESET and SELECT. See `doc/README-A2600.md`. Tests: `riot6532_*`, `tia_*` (15), `a2600_boot_ram`, `a2600_wsync`, `a2600_f8_banks`, `a2600_inputs`.
- **GUI: `-i` attaches cartridges**: an image given with `-i` (or File > Load Image) that no image loader takes is now tried as a cartridge for the current machine.

### Commodore 128
- **C128 1571 fast serial** (#22): the C128's drive is a 1571 on fast serial: the KERNAL's announce byte before ATN and the drive's answer mark it fast (`$0A1C`); data bytes then go through CIA1's shift register in the usual handshake; LOAD uses the burst fastload (`U0` `$1F`); the burst commands inquire disk, read and write (several sectors 5 on round the track, as the C128's CP/M expects) on disk images. CP/M boots about four times faster and reads and writes on fast serial; C64 mode stays slow. Worked out from the C128 KERNAL (`$E33B-$E5FA`, `$F3A1-$F502`), CP/M's sources and the burst command set. New: CIA 6526 serial data register (stored, an output hook, `receiveSerialByte`), `IecDrive::setFastSerial`, burst replies in the DOSes (a binary `U0` command runs at UNLISTEN, not at a CR). Tests: `image_dos_burst_commands`, `c128_fast_serial_load`.
- **C128 function ROMs and cartridges** (#22): the internal and external (cartridge) 32 KB function ROMs where CR picks them, after VICE (`functionrom.c`, `c128cart.c`, `c128/cart/generic.c`); C128 cartridges from raw 1-32 KB `.bin` images (mirrored) or `.crt` files (`C128 CARTRIDGE  `, generic, CHIPs at `$8000`/`$C000`); the KERNAL's reset poll starts one marked `$01` at `$xx06`. CLI `cart`/`eject`, GUI Attach Cartridge and the Cartridge pane, MCP `attach_cartridge`. Tests: `c128_function_roms`.
- **Cartridges: one extension, several machines**: new `ImageLoaderRegistry::attachCartridge` tries every handler registered for the file's extension on the current machine and keeps the first that attaches (a `.bin` is a Plus/4 or a C128 cartridge); the CLI, GUI, MCP and snapshot restore use it. Tests: `cartridge_attach_tries_each_handler`.
- **Disk images: writing files** (#22): SAVE, OPEN `,S/P/U,W` (written on CLOSE), `@0:` replace, `,A` append, `S0:` scratch and `R0:` rename on D64/D71/D81/D80/D82 images, written back to the image file. Blocks come from the BAM as in VICE (`vdrive-bam.c`): the first next to the directory track, then the drive's interleave; a full directory sector chain grows on the directory track; DOS errors 63 FILE EXISTS, 72 DISK FULL, 01 FILES SCRATCHED. For every machine that mounts images (PET, Plus/4/C16, C128). Checked from C128 BASIC on a blank D64 (`SAVE`, `DLOAD`, `DIRECTORY`; the file at 17/0 as a 1541 puts it, BAM counts consistent). Tests: `ieee488_disk_image_writes_files`; the write-protection test now uses a read-only file.
- **Disk images: block writes** (#22): `U2`/`UB` and `B-W` write a `#` buffer to a track and sector, straight back to the image file (as VICE does); read-only image files answer `26,WRITE PROTECT ON`. CP/M on the C128 can now change its disks (checked: `REN` on a copy of the 28 May 87 boot disk). Saving files (SAVE, `,W`) on images is still write protected. Tests: `image_dos_block_write`.
- **C128 Z80 and CP/M 3.0** (#22): the C128 now powers on through its Z80 boot BIOS and hands over to the 8502 through MCR bit 0, which switches the CPUs at any time; the Z80's view of memory and its IN/OUT ports as in VICE (`z80mem.c`); /IRQ to both CPUs; the Z80 at an effective 2 MHz. A C128 CP/M boot disk boots to `A>` in 40 or 80 columns and runs DIR (checked with Commodore's 28 May 87 disk; no disk is included). New CLI `cpu [n|name]` lists the CPUs and picks the one `regs`/`disasm`/`m` show; the CLI debugger now observes every CPU. Typed keys on the C128 are held ~100 ms (CP/M's scan missed shorter presses). Tests: `c128_z80_view`.
- **Disk images: direct access** (#22): `#` buffer channels with `U1`/`UA` and `B-R` block reads and `B-P` (what the C128's boot sector and CP/M use); block writes still report WRITE PROTECT ON. Tests: `image_dos_direct_access`.
- **Zilog Z80 core** (#22): new plugin `mmemu-plugin-z80.so` with the `Z80` core (`z80`), its disassembler and a `rawz80` machine. All documented and undocumented instructions, the undocumented X/Y flags, MEMPTR, the SCF/CCF Q latch, T-state timing, interrupt modes 0-2, NMI, HALT and the EI delay, 16-bit I/O ports. Frank Cringle's ZEXDOC and ZEXALL (GPL, now in `tests/z80/`) pass every group (`MMEMU_ZEX=1 bin/mmemu-test z80_zex`). See `doc/README-Z80.md`. Not yet wired into the C128.
- **C128 C64 mode** (#22): `GO64`, or C= held at reset, switches to C64 mode (MCR bit 6) as in VICE: the C64 memory map from the 8502 port with BASIC/KERNAL 64 and the C64 character set, RAM in the bank CR held, RCR's shared areas from bank 0, no MMU (open `$D500`, plain `$FF00`), the VDC and `$D02F`/`$D030` still there, the first colour RAM half; a reset returns to C128 mode. The C64-mode ROM is now the US 251913-01 (`roms/c128/c64.251913-01.bin`, the first half of 318023-02, identical to the C64's ROMs) instead of 325182-01, a national version whose keyboard tables turned `;` into `.` on the US keyboard. Keys held through a reset stay down (only typed text is released). Tests: `c128_c64_mode`, `c128_c64_mode_memory`.
- **C128 80-column screen** (#22): the VDC draws its display (after VICE `vdc-draw.c`, `vdc.c`): text and bitmap modes, attributes (colour, alternate set, reverse, underline, blink), monochrome, 40-column double-pixel mode, cursor and its blink, reverse screen, semigraphics, the R22 displayed width, smooth scroll, the RGBI palette, frame timing from the registers (and the status vertical-blank bit from it). The frontends show the VIC-II's 40 columns or the VDC's 80 by the 40/80 key, as VICE's single-window builds do; the screen editor starts in 80 columns with the key down at reset. GUI screen buttons: 40/80, RUN/STOP + RESTORE, RESTORE. Tests: `vdc_render_text`, `vdc_render_bitmap`, `c128_boots_80_columns`.
- **Commodore 128, C128 mode** (#22): profiles `c128` and `c128-ntsc` (new plugin `mmemu-plugin-c128.so`), booting to BASIC 7.0 READY on the 40-column screen. After VICE (`c128mem.c`, `c128meminit.c`, `c128mmu.c`): the 8722 MMU with CR at `$FF00`/`$D500`, the preconfiguration registers, 128 KB RAM in two banks, shared RAM, page 0/1 relocation; the 8502 (the 6510 core with a seventh port pin, CAPS LOCK); the VIC-IIe (`$D02F` keyboard lines, `$D030` 2 MHz, with BASIC `FAST` running the CPU at 2 MHz), 2 KB colour RAM in two halves, the C128 character set; SID, two CIAs, the C128 keyboard (HELP, ESC, TAB, ALT, LINE FEED, NO SCROLL, keypad, cursor keys, CAPS LOCK, 40/80), joysticks, RESTORE, a serial drive on unit 8 and the datasette. See `doc/README-C128.md`.
- **MOS 8563 VDC, registers and memory** (#22): new `Vdc8563` (after VICE `vdc-mem.c`): the `$D600`/`$D601` interface, 16 or 64 KB RAM with R28 address translation, auto-increment, block fill and copy, status. The 80-column display is not emulated yet.
- **VIC-II**: with no character ROM of its own the VIC-II now fetches characters through its DMA bus (it read `$FF`), so a machine can map the character ROM itself (the C128 does).

### Commodore 64
- **C64 PLA: GAME/EXROM and all 32 memory configurations** (#213): the PLA now maps from VICE's tables (`c64meminit.c`, `c64mem.c`), with the cartridge's EXROM and GAME lines as configuration bits 3 and 4. 16 KB games (ROML at $8000, ROMH at $A000) and Ultimax cartridges (ROMH at $E000, open $1000-$7FFF and $A000-$CFFF, $01 ignored) now map; ROML follows LORAM/HIRAM. The `.crt` handler lays the CHIP packets out as VICE's generic cartridge does (8 KB, 16 KB, Ultimax) and hands them to the PLA and the VIC-II through a new `IOHandler::setCartridgePort`; the VIC-II sees ROMH at $3000-$3FFF of each bank in Ultimax mode. Cartridge ROM is no longer a bus overlay, so the VIC-II no longer sees it in its bank at $8000.
- **C64 PLA: $D000 with LORAM but not HIRAM**: `$01 = $35` now shows I/O and `$31` the character ROM, as on the real C64 (they showed RAM), and writes to $D000-$DFFF go to RAM instead of the I/O chips while RAM or the character ROM is mapped there. New tests: `test_c64_pla.cpp` (5).
- **C64 cartridges were never mapped**: `cart` reported "Attached" but the ROM never appeared, because the 6510's port wrapper (`MOS6510::PortBus`, the CPU's data bus, which the CLI, GUI and MCP hand to cartridge handlers) did not pass `addRomOverlay`/`removeRomOverlay` (or `isHaltRequested`) on to the system bus. An 8 KB cartridge at $8000 now shows and autostarts through CBM80. (Now mapped by the PLA: see below.)

### Commodore Plus/4 and C16
- **TED (MOS 7360/8360)** (#9), the Plus/4 and C16 video, sound, timer and keyboard-latch chip, ported from VICE (`ted*.c`, palette from `ted-color.c`/`video-color.c`): new plugin `mmemu-plugin-ted.so`, device type `ted`, for the Plus/4/C16 machine to come.
- **Plus/4 and C16 machines** (#9): profiles `plus4`, `plus4-ntsc`, `c16` and `c16-ntsc` (new plugin `mmemu-plugin-plus4.so`). The 7501 CPU runs on the TED clock, single clock during the display and stalled on bad lines; ROM banking through $FDD0 and $FF3E/$FF3F as in VICE (BASIC 3.5, KERNAL, 3-plus-1); keyboard through the $FD30 latch and $FF08; both joysticks. Both machines boot to READY and run BASIC; F1 starts 3-plus-1 on the Plus/4. See `doc/README-PLUS4.md`.
- **Plus/4 and C16 serial-bus drive** (#9): unit 8 is a line-level IEC drive (new `IecDrive`) on the 7501 port's ATN/CLK/DATA lines, driven by the KERNAL's own serial code, serving the current folder or `disk mount 8 <folder or D64/D71/D80/D81/D82>` through the PET's DOS (`CbmHostDos`/`CbmImageDos`). LOAD, SAVE, `DIRECTORY`, OPEN/PRINT#/INPUT# and the error channel work; a missing file gives FILE NOT FOUND.
- **MOS 6551 ACIA** (#9): the Plus/4's RS-232 at $FD00 (new `Acia6551`, after VICE's `aciacore.c`): registers, programmed reset, 50-19200 bps character timing, receive/overrun/transmit IRQs. New CLI `serial loopback|tcp:PORT|none` (and `IOHandler::attachSerial`) sets the far end; a TCP client becomes the modem. BASIC `OPEN 2,2,0,CHR$(8)+CHR$(5)` / `PRINT#2` / `GET#2` work through the KERNAL.
- **Plus/4 and C16 tape** (#9): a 1531 datasette on the cassette port ($01 bits 1, 3 and 4, sense on $FD10 bit 2), `tape mount|play|record|stoprecord|save`. New Plus/4 behaviour in the Datasette (VICE's C16 tape behaviour): the read line is a level flipping each half-wave; `C16-TAPE-RAW` version 2 TAPs play as half-waves, version 0/1 as full waves; recordings are saved as C16 version 2 TAPs. SAVE to tape and LOAD back work through the KERNAL.
- **Plus/4 and C16: $FF20-$FF3F reach RAM/ROM** (#9): the machine now passes on what the TED leaves to memory, as in VICE (`plus4mem.c`): reads of $FF20-$FF3D (and $FF3E/$FF3F while ROM is selected) give the ROM or RAM underneath instead of $FF, and writes to $FF20-$FF3D land in RAM. New machine tests for the ROM/RAM banking ($FF3E/$FF3F, $FDD0-$FDDF, $FC00-$FCFF always the KERNAL) and the C16's 16 KB mirroring.
- **TED graphics viewer** (#208): View > Graphics (TED) (pane `graphics-ted`), `gfx` and `render_graphics` on the Plus/4, C16 and C116. New formats `ted-char` and `ted-char-mc` (characters, or 8x8 bitmap cells); the TED implements `IVideoInspect` (121-colour palette, video-chip reads with ROM or RAM per $FF12 bit 2, and the character set or bitmap it is showing with its colours), so "chip-charset" follows $FF12/$FF13 and the text or bitmap mode.
- **Commodore 116** (#9): profiles `c116` and `c116-ntsc`, the C16 in its smaller case (16 KB, no 3-plus-1 or ACIA; VICE's "C16/116").
- **Plus/4, C16 and C116 cartridges** (#209): the expansion port's C1 low/high ROMs (bank 2 at $FDD0-$FDDF) and C2 (bank 3), from raw 8/16/32 KB `.bin` images or VICE `.crt` files (`PLUS4 CARTRIDGE `, generic), loaded as VICE does (`plus4cart.c`, `plus4-generic.c`). The KERNAL's reset poll finds and starts an autostart cartridge. CLI `cart`/`eject`, the GUI's Attach Cartridge (now also `*.bin`) and Cartridge pane, MCP `attach_cartridge`. See `doc/README-PLUS4.md`.
- **Cartridge factories can share an extension**: `ImageLoaderRegistry` keeps every factory registered for an extension and uses the first that accepts the file; the C64 `.crt` factory now turns down files without the `C64 CARTRIDGE` header, so the Plus/4's `.crt` files reach the Plus/4 handler.
- **KERNAL HLE reads RAM under ROM**: new `MachineDescriptor::readRam`, used by the `kernal-fileio` intercept for file names and SAVE data, because BASIC 3.5 keeps its strings and programs where the ROM is banked in.
  - Registers `$FF00-$FF3F` with VICE's read-back of unused bits; `$FF20-$FF3D` (and `$FF3E/$FF3F` while ROM is in) fall through to RAM/ROM as in VICE.
  - Three 16-bit timers at the single clock (timer 1 reloads from its latch, timers 2/3 run on; a low-byte write stops, a high-byte write starts), IRQ flags/enables/summary in `$FF09/$FF0A`, raster compare IRQ (9 bits; immediate when the current line is written), raster line `$FF1C/$FF1D` (writable) and horizontal position `$FF1E`, PAL 312 / NTSC 262 lines of 114 double-clock cycles.
  - Video a line at a time into a 384x288 (PAL) / 384x242 (NTSC) frame: standard text with 128/256 characters, flashing and the hardware cursor, multicolour and extended colour text, hires and multicolour bitmaps, illegal modes, idle state, X/Y scroll, 24/25 rows, 38/40 columns, display enable; VICE's attribute/character fetch sequence and row counters; character/bitmap data from ROM or RAM (`$FF12` bit 2) through the machine's fetch hook. The 121-colour palette as VICE computes it (PAL or NTSC).
  - Sound: two voices with 10-bit frequencies, noise on voice 2, volume, DA mode, as VICE generates it, at 44100 Hz.
  - Machine hooks: video fetch, `$FF08` keyboard/joystick latch, `$FF3E/$FF3F` ROM select; single-clock windows (`cpuSingleClock()`, also forced by `$FF13` bit 1) and the 86-cycle DMA of bad and attribute lines (`cpuBlocked()`), for the scheduler.
  - Not emulated: mid-line splits (changes apply per line), the colour-write grey dot, open side borders, light pen. See `doc/README-TED.md`.
  - Tests: `test_ted.cpp` (23): unused bits, `$FF20-$FF3F`, ROM select, keyboard latch, timers 1-3 and IRQ acknowledge, raster compare IRQ (incl. bit 8 and the current line), PAL/NTSC lines, horizontal position, palette entries against VICE's formula, text (reverse, scroll, 38 columns, 24 rows, display off, flash, cursor), multicolour/extended text, hires and multicolour bitmaps, character ROM fetches, single clock and DMA, voice/volume/noise/DA sound, device info.

### Debugger
- **RUN/STOP + RESTORE and RESTORE buttons** on the GUI screen pane, under Capture Keyboard, for the C64, VIC-20 and MEGA65 (the PET keeps its **Trigger NMI** button). Each machine lists its buttons (`"ui": {"screenButtons": [{"label", "keys", "tooltip"}]}`, `MachineDescriptor::screenButtons`, replacing `nmiButtonKey`); a button holds its keys while pressed, and at least 150 ms per click, since a quick click could press and release between two emulation slices and be missed. RUN/STOP + RESTORE warm-starts BASIC on all three (stops `10 GOTO 10`, clears the screen; checked in the CLI on the MEGA65, by tests on the C64 and VIC-20, and the buttons seen in the GUI). Tests: `c64_run_stop_restore_button`, `vic20_run_stop_restore_button`, `pet_nmi_button` (updated).
- **Graphics (VERA)** for the Commander X16 (pane id `graphics-vera`): sprites 8-64 pixels at 4 or 8 bpp (`vera-spr<W>-<B>`) and tiles 8/16 pixels at 1/2/4/8 bpp (`vera-tile<W>-<B>`), read from VRAM through the chip, with VERA's colour rules (index 0 transparent, palette offset on indices 1-15 only). It follows any of the 128 sprites (a number box in the pane: address, depth, size and palette offset from the attributes at $1FC00) and either tile layer (tile base, size and depth from the layer registers; 1 bpp tiles in the map's most common colours). VERA now implements `IVideoInspect`, which gains `layerCount()`/`layerCharsetInfo()` and VERA sprite/tile fields. CLI `gfx chip-sprite 0-127` and new `gfx chip-layer <0|1>`; MCP `render_graphics` takes the VERA formats and a `layer`. Tests: `x16_vera_video_inspect`, `x16_ui_panes`, `gfx_vera_palette_offset`; checked on an X16 at READY with `MOUSE 1`: the KERNAL character set in white on blue and the mouse pointer sprite (16x16, 8 bpp at $13000), in the CLI and GUI.
- **Graphics (ANTIC/GTIA)** for the Atari 8-bit (pane id `graphics-antic`): the graphics viewer for ANTIC and GTIA. Formats `antic2` (character modes 2/3, 2 colours), `antic4` (modes 4/5, 4 colours), `player` and `player-2line` (players and missiles at single- and double-line resolution). It follows players 0-3 and the missiles (PMBASE and DMACTL, as ANTIC fetches them, in COLPMn) and the character set (CHBASE, in the text mode the display list uses most, in GTIA's COLPF/COLBK colours and NTSC/PAL palette): ANTIC now implements `IVideoInspect`. The pane hides the VIC-IV-only palette offset and nibble swap, and starts at the ROM character set ($E000). CLI `gfx chip-sprite <n>` / `gfx chip-charset` (VIC sprites 0-7, Atari players 0-3 and 4 = missiles; `vic-sprite`/`vic-charset` remain) and MCP `render_graphics` take the Atari's formats. Formats now carry a chip family; a machine that lists none gets the VIC ones. Tests: `atari_antic_video_inspect`, `atari_ui_panes`; checked on an 800XL at BASIC's READY (the ROM character set in the screen's colours) in the CLI and GUI.
- **Panes per machine**: each machine lists the debugger panes its hardware supports (`"ui": {"panes": [...]}`, `MachineDescriptor::uiPanes`), and the GUI hides the rest: `graphics-vic`, `sidscope`, `cartridge`, `tape`, `drive`, `mega65`. Panes for any machine (console, CPU, memory, ...) always show. Control > Attach/Eject Cartridge are disabled on machines without a cartridge port. A machine that lists nothing gets every pane.
  - PET: Tape. VIC-20: Tape, Cartridge, Graphics (VIC). C64: Tape, Drive, Cartridge, SID Scope, Graphics (VIC). MEGA65: Drive, Cartridge, SID Scope, MEGA65 Status, Graphics (VIC). Atari: Drive, Cartridge. X16: Drive.
  - The PET and VIC-20 have no Drive pane: their disk access goes through the KERNAL intercept, with no drive device to show.
- **Graphics (VIC)**: the sprite/character viewer is now named for what it shows (pane id `graphics-vic`; a saved layout that had "Graphics" open shows it closed once). It offers only the formats of the machine's video chip (`"ui": {"graphicsFormats": [...]}`): VIC-20 characters, C64 VIC-II sprites and characters, every format on the MEGA65; none on the PET, Atari or X16, which do not have a VIC. CLI `gfx formats` lists the machine's formats and `gfx`/MCP `render_graphics` reject others (MCP defaults to the machine's first format). New VIC-I formats `char16` and `char16-mc` (8x16 double-height characters). Atari (player/missile, ANTIC modes) and VERA (sprites, tiles) viewers are to follow as their own panes.
- Tests: `machine_ui_capabilities`, `atari_ui_panes`, `x16_ui_panes`, `gfx_vic1_double_height_characters`.

### Commodore Fixes (PET)
- **PET tape** now saves and loads (2001 and 4032, checked from BASIC: `PRESS PLAY & RECORD ON TAPE #1`, `WRITING T`; then `FOUND T`, `LOADING`, RUN). Its lines were wrong: the sense line named a PIA pin (`pb6`) the 6520 does not offer, so the tape had none. Now as VICE wires cassette #1: sense on PIA1 PA4, motor on PIA1 CB2, write on VIA PB3 (was VIA CA2 and PB7). `tapeWiring` accepts declared signals (moved after the signals in the loader). Test `pet_tape_lines`.
- **PET 8032 keyboard**: the business keyboard used the graphics keyboard's matrix (a comment said they were the same), so most keys typed the wrong characters or moved the cursor. Its matrix now comes from the 8032 editor ROM's decode table ($E6D1), cross-checked against VICE's business keymap; characters without a key of their own (`"`, `!`, `(`, `*`, `=`, `+`, ...) are typed with SHIFT, as their legends are. Typing every symbol on an 8032 gives the right screen codes; `DLOAD`/`DSAVE`/`DIRECTORY`/`LOAD"$",8` on its drive 8 work. Test `pet_business_keyboard_positions`.
- **Disk images on the PET's drive 8** (#21): `disk mount 8 <image>` serves a D64, D71, D80, D81 or D82 image, read-only, through the IEEE-488 drive (`CbmImageDos`): LOAD with wildcards, the directory as Commodore's drives send it (name, ID, DOS type, types and flags, blocks free, BASIC lines linked at $0401), PRG/SEQ/USR files, the error channel; writes answer `26,WRITE PROTECT ON`. Checked from BASIC 4 on a 4032 with a D64 and a D80. The GUI's drive pane offers D71/D80/D82 too.
- **Disk image fixes** (shared with the C64's drive): the D80/D82 header (disk name, ID, DOS type) is at 39/0, not 38/0 (VICE `vdrive-bam.c`: "the first BAM block with the disk name is at 39/0"); blocks free follow CBM DOS for every format, leaving out the directory track (an empty 1541 disk: 664, was 683), with the D71's second side, the D81's two BAM sectors and the D80/D82 bitmap blocks chained from 38/0 (they read the first one only). New `getDosType()`. Tests: `d64_free_blocks_leave_out_the_directory_track`, `d80_open_dir_read` (free blocks, DOS type), the IEEE drive's image tests.
- **PET IEEE-488 bus and drive 8** (#21): the bus is wired to PIA1, PIA2 and the VIA as on the real board (after VICE), and drive 8 on it serves a host folder: `LOAD`, `SAVE`, `LOAD"$",8`, BASIC 4's `DLOAD`/`DSAVE`/`DIRECTORY`/`DS$`, sequential files, the error channel. The drive answers the three-wire handshake (DAV/NRFD/NDAC) and the commands under ATN, sends again a byte the PET cuts off before UNTALK (as Commodore's drives do), and stays silent for a missing file (BASIC 4: `?FILE NOT FOUND`; BASIC 2 retries until STOP, as its ROM does). The Drive Status pane is now on the PET; `disk mount 8 <folder>` picks the folder. Checked from BASIC on the 2001 and 4032. The 8032 could not be checked: its keyboard input is wrong, also on master (a separate problem).
  - The X16 HostFS's DOS is now `CbmHostDos` (`src/plugins/devices/ieee488/`), shared by both; the `$` listing's load address is a setting ($0801 on the X16, $0401 on the PET).
  - The 2001 needed the VIA's vertical retrace on PB5 (its screen editor waits for it); it had read the output latch by chance. New loader options: `frameAccumulator.retraceSignal`/`retraceCycles`, `portWiring`, `pinWiring`, and `"DEV.line"` in a device's `lines`; `IOHandler::namedPort`, port getters on the 6520 PIA.
  - New plugin `mmemu-plugin-ieee488.so` (device `ieee488_bus`). Tests: `test_ieee488_bus.cpp` (5).
- **PET NMI button**: the PET has no RESTORE key and nothing drives its NMI line, but its ROMs send an NMI to BASIC's warm start through `$0094`, and owners often added a pushbutton for it. mmemu models that button, not a RESTORE key: the GUI's **Trigger NMI** button below **Capture Keyboard** on the screen pane (PET only), or the key name `nmi` in the CLI and MCP. It breaks a running `10 GOTO 10` into `READY.` on the 2001 and 4032 (checked in the CLI). New `kbdWiring.nmiKey` and `MachineDescriptor::nmiButtonKey`. Test `pet_nmi_button`.
- **PET typing**: the CLI's `type` and MCP's `type_string` sent capitals as SHIFT+letter, which is a graphics character on a PET, so typed BASIC came out as graphics. Capitals are now plain key presses. Unknown key names (such as `restore`) are now rejected instead of silently accepted.

### Commodore Fixes (NMI and RESTORE)
- **VIC-20 NMI**: VIA1 now drives the CPU's NMI and VIA2 alone drives IRQ, as on the real machine; both were on IRQ.
- **C64 NMI**: CIA2's interrupt output now reaches NMI. The machine file named it as an NMI source, but the loader attached it to a device NMI output the CIA does not have, so it was not connected.
- **RESTORE key** on the VIC-20 (pulls VIA1 CA1 low) and C64 (straight to NMI): key name `restore`, GUI Page Up as in VICE. RUN/STOP+RESTORE warm-starts BASIC on both, checked in the CLI.
- Loader: new `sharedNmi` signal type (wired-OR NMI, chip interrupt outputs as sources, extra named `lines`) and `kbdWiring.restore`. A plain `nmi` line now fires only on a rising edge.
- Tests: `vic20_restore_is_nmi`, `c64_restore_is_nmi`.

### Commodore Fixes (tape)
- **VIC-20 tape** now saves and loads: `SAVE` to the datasette, then `LOAD` and `RUN` from the recorded `.tap`, checked from BASIC. The lines were wired to the wrong pins; now they match VICE and the KERNAL: sense on VIA1 PA6 (was PB6, which the KERNAL never reads), motor on VIA1 CA2 (was VIA2 PB3), write on VIA2 PB3 (was PB7), read pulses on VIA2 CA1 (was VIA1 CA1, the RESTORE line). New VIA input-pin lines `pa0`-`pa7` let a peripheral hold a port A pin.
- **Datasette recording** stored every edge of the write line as a pulse, so a recorded `.tap` held half-cycles at twice the count. It now stores one pulse per cycle, from one 0→1 transition to the next, as VICE does. A C64 `SAVE` to tape loads back (checked from BASIC; not tried with the old recorder); the PET's recording uses the same code but was not tried.
- Tests: `vic20_tape_lines`, `via6522_port_a_input_pin_lines`; `datasette_recording` now checks the stored pulse lengths.

### Input
- **VIC-20 joystick** now on the right lines, as in VICE: up, down, left and fire on VIA1 PA2-PA5 (`$911F`), right on VIA2 PB7 (`$9120`), shared with keyboard column 7. Before, it was on VIA1 port B (the user port). The machine JSON's `joystick` can put each switch on a chosen bit of several ports (`lines`, new `JoystickPins`). The keyboard's column port now drives only the bits set as outputs, so a program can read PB7. Test `vic20_joystick_on_via1_and_via2`; checked from BASIC.
- **VIC-20 keyboard matrix** fixed against VICE: `:` is its own key (was typed as SHIFT+`;`, which gives `]`, so typed BASIC lines with `:` failed), `-` and `↑` (arrow) moved to their real positions, and cursor up/left are SHIFT+down/right (the matrix has no keys for them; left did nothing before). `]` can be typed.
- **C64 joysticks**: both control ports, on CIA1 as on the real machine: control port 1 on Port B with the keyboard rows, control port 2 on Port A with the columns. CIA1 reads its output bits back from the pins (new `IOHandler::setOutputsReadPins`), so `PEEK(56320)` sees port 2 while the KERNAL drives the columns. `onJoystick` port 1 is control port 2. The machine JSON's `joystick` now takes an array of ports and `joystickPrimary`; a port shared with the keyboard reads both. The MEGA65 gets the same wiring: before, its control port 1 was not connected and `onJoystick` port 1 drove Port B.
- **Host USB controllers in the GUI**: game controllers and joysticks, read through SDL2's game-controller API (optional at build time), drive the machine's joystick ports. The C64, MEGA65 and Atari get a 5-bit joystick: D-pad, hat or left stick, and any face button for fire. The Commander X16 gets SNES pads with the buttons matched by position. The first controller goes to the port most software reads (`MachineDescriptor::primaryJoystickPort`: the C64's control port 2); **Control > Swap Joystick Ports** swaps the first two. Controllers can be plugged in and out while it runs, and the status bar names each one. New `MachineDescriptor::joystickPorts` and `cbmJoystickBits()`. The CLI `joy` and MCP `set_joystick` check the port number.
- Tests: `c64_joysticks_on_cia1`, `cia_outputs_read_pins_when_enabled`, `host_pad_buttons_map_by_position`, `host_pad_ports_follow_the_machine`, MCP (C64 `$DC00`). The SDL code was checked with SDL virtual controllers: plugging and unplugging, D-pad, stick, buttons, and a plain joystick's hat. No physical controller was available.

### Commander X16
- **Host folder as unit 8 (HostFS)** (#16): the `x16.hostfs` intercept, ported from x16-emulator's `ieee.c`, serves the current directory as IEEE unit 8 by intercepting the KERNAL's IEEE API (LISTEN/SECOND/CIOUT/MCIOUT/UNLSN/TALK/TKSA/ACPTR/MACPTR/UNTLK): `LOAD`, `SAVE`, `DOS"$"` (with CMDR-DOS's filters), `OPEN`/`GET#`/`PRINT#`, the error channel and the DOS commands `CD`, `MD`, `RD`, `S:`, `R:`, `P`, `T`, `U0>`. While an SD card is mounted it steps aside on unit 8, as x16-emulator does. CLI: `intercept set x16.hostfs path|startin|unit <value>`. See `doc/README-X16.md`. Tests: `test_x16_hostfs.cpp`.
- **SNES pads and mouse** (#16), after x16-emulator's `joystick.c` and the SMC mouse in `i2c.c`/`smc.c`: four pads on VIA1 port A (BASIC `JOY(1..4)`; -1 until a pad is used), and the PS/2 mouse through the SMC with the wheel (`MOUSE 1`, `MX`/`MY`/`MB`). New generic `MachineDescriptor::onGamepad` (SNES-style buttons) and `onMouse` hooks; CLI `joy <port> [buttons]` and `mouse <dx> <dy> [buttons] [wheel]` (`joy` also drives CBM joysticks through `onJoystick`), MCP `set_joystick` and `mouse_input`; the GUI screen pane sends the host mouse to machines that have one. Tests: `x16_snes_pads_shift_buttons_and_presence`, `x16_smc_mouse_packets`, `x16_basic_reads_gamepad_and_mouse`, MCP. The GUI mouse could not be driven from the test desktop (XWayland), so it is checked by build only.
- **SD card** (#16): VERA's SPI port now has an SD card in SPI mode (`SdCardSpi`, after x16-emulator's `sdcard.c`) backed by a raw image file, read and written block by block. Mount it as unit 8 (CLI `disk mount 8`, the GUI drive pane, which now lists `*.img`, or MCP), or put it at `roms/x16/sdcard.img`. On a FAT32 image, BASIC's `SAVE`, `DOS"$"`, `LOAD` and `RUN` work. See `doc/README-X16.md`. Tests: `test_sdcard_spi.cpp`.
- **YM2151 FM sound** (#16): `src/plugins/devices/ym2151/` wraps ymfm's OPM (Aaron Giles, BSD-3-Clause, vendored in `src/third_party/ymfm`) with x16-emulator's glue: busy flag and timers in chip clocks, writes while busy dropped, timer IRQs on the X16's shared line. VERA mixes it into its output as `(psg + pcm) * 2 + ym` (new `Vera::setExternalAudio`), resampled from 55,930 to 48,828 Hz. BASIC's FM commands play: `FMNOTE 0,$4A` gives 440 Hz. Tests: `test_ym2151.cpp`.
- **Commander X16 machine (`x16`, #16)**: boots the R49 ROM (`roms/x16/rom.bin`, not in the repository) to BASIC's READY in the CLI, GUI and MCP, and runs BASIC including VERA graphics (`SCREEN`, `LINE`) and PSG sound (`PSGNOTE`/`PSGFREQ`). See `doc/README-X16.md`.
  - **Machine** (`src/plugins/machines/x16/`, after x16-emulator's `memory.c`/`via.c`): WDC 65C02 at 8 MHz; RAM, bank registers `$00`/`$01`, 512 KB banked RAM, 32 ROM banks; VIA1 (I2C, NES lines, IEC port) and VIA2; slow-I/O wait states.
  - **I2C** (`x16_i2c.cpp`, after `i2c.c`/`smc.c`/`rtc.c`): the SMC (keyboard buffer, version, reset/NMI requests) and the MCP7940N RTC (BCD time from the host clock, NVRAM), bit-banged through VIA1 port A as open-collector lines.
  - **Keyboard**: key names to IBM key numbers through the SMC; CLI `type`/MCP `type_string`; the GUI sends keys positionally (and now names the backslash and backtick keys).
  - **Interrupt vectors**: the 6502 core gains a vector-pull hook (the 65C02's VPB pin); the X16 uses it to select ROM bank 0 for the vector fetch while `$01` keeps the interrupted bank — without it the first IRQ in another bank jumped to `$AAAA`.
  - **VERA** (`src/plugins/devices/vera/`, `mmemu-plugin-vera.so`, ported from x16-emulator's `video.c`, `vera_psg.c`, `vera_pcm.c`, `vera_spi.c`): registers, VRAM and address ports, layers (text/tile/bitmap), 128 sprites with collisions, composer and display window, VGA/NTSC/240p timing, interrupts, the full FX set, 16-voice PSG and PCM audio at 48,828 Hz, SPI. Side-effect-free peeks.
  - Tests: `test_vera.cpp` (16), `test_x16_i2c.cpp` (3), `test_x16_machine.cpp` (boot to READY and a typed line; the vector-pull hook).

### Project
- **Licence: AGPL-3.0-or-later**: mmemu is now licensed under the GNU Affero General Public License v3 or later (`LICENSE`, the unmodified text from gnu.org). Anyone distributing it, or running a modified version as a network service, must share the source under the same terms. `CONTRIBUTING.md` asks for changes to be offered back via https://github.com/CTalkobt/mmemu and describes the workflow, including DCO sign-off. `NOTICE` credits reSID, reSIDfp and atari800 (all GPL-2.0-or-later, so compatible) and states that the ROM images in `roms/` are not covered. The README gains a License section.

### Debugger
- **65C02 assembler**: the CLI `asm`/`.` commands (and MCP assembly) on 65C02 machines such as the Commander X16 accept the CMOS instruction set: `STZ`, `TRB`/`TSB`, `BRA`, `PHX`/`PHY`/`PLX`/`PLY`, `INC A`/`DEC A` (`INA`/`DEA`), the new `BIT` modes, `(zp)`, `JMP (abs,X)`, `WAI`, `STP`, `RMBn`/`SMBn` and `BBRn`/`BBSn zp,target`; the NMOS illegal opcodes are rejected. Test `assembler65c02_round_trips_every_opcode` disassembles every documented 65C02 opcode and assembles it back.
- **WDC 65C02 core** (#16, for the Commander X16): `MOS65C02` (core and disassembler ISA `65C02`) adds the CMOS instruction set to the 6502 plugin: STZ, TRB/TSB, BRA, PHX/PHY/PLX/PLY, INC/DEC A, BIT #/zp,X/abs,X, `(zp)`, `JMP (abs,X)`, BBR/BBS/RMB/SMB, WAI, STP; CMOS decimal flags and timing; BRK/IRQ/NMI clear D; no `JMP ($xxFF)` bug. The opcode table is generated from x16-emulator's tables with timings corrected to recorded WDC behaviour. See `doc/README-6502.md` §7.
- **Whole-instruction-set tests for the 6502 and 65C02**: `test_cpu_opcode_suites.cpp` runs Klaus Dormann's functional tests and SingleStepTests/65x02 (per opcode: registers, RAM, cycles) when they are present under `../refs`. All pass: Dormann 6502 (NMOS and 65C02) and 65C02 extended; SingleStepTests 239,736 NMOS tests over 244 opcodes (all but the 12 JAM opcodes) and 263,804 65C02 tests over 256 opcodes. They found these NMOS core bugs, now fixed:
  - Indexed stores and read-modify-write instructions took an extra cycle on a page crossing (only reads do).
  - ANC, ALR, ARR, XAA, SBX (immediate illegal opcodes) read their operand from the byte after it and skipped a byte; LAS fetched its address twice.
  - ARR set its flags like ROR (C is bit 6, V is bit 6 ^ bit 5; decimal mode adjusts the nibbles); LXA used LAX; XAA and LXA lacked the $EE "magic" constant.
  - SHA/AHX, TAS, SHY and SHX were stubs that stored nothing.
- **`tests/45gs02/validate.py`** finds `ca45` and `xemu-xmega65` on the `PATH`.
- **KERNAL SAVE to the host folder**: the `cbm.kernal.fileio` intercept (C64, VIC-20) answered SAVE with "device not present". It now writes the file to its host folder (the start address, then the data from the start pointer in A's zero-page address up to X/Y). An existing file is replaced only with an `@:`/`@0:` prefix, as on CBM DOS; without it the file is kept, SAVE returns normally and a warning is logged. A missing name gives KERNAL error 8. Test `kernal_hle_save_writes_host_file`; checked with `SAVE"MYPROG",9` and `LOAD` back on the C64.
- **Peeks have no side effects**: memory dumps, debugger views, `iomap` and the "before" value of a write (taken whenever a debugger is attached) read I/O registers the way the CPU does, so merely looking could clear a CIA's interrupt flags, release a PIA/VIA handshake, clear VIC-II collisions, advance the MEGA65 floppy's data pointer or random number generator, or run a pending floppy command. Devices now have `IOHandler::ioPeek` (default `ioRead`, for devices whose reads change nothing), `IORegistry::dispatchPeek` serves `peek8` on `FlatMemoryBus`, `MapMmu` and the Atari bus, and these devices peek without side effects:
  - **CIA 6526**: ICR not cleared and IRQ not released; TODHR does not latch, TODTEN does not release.
  - **VIA 6522**: ORA/ORB do not clear CA1/CA2/CB1/CB2 or run the handshake; T1CL/T2CL do not clear their flags.
  - **PIA 6520**: ORA/ORB do not clear IRQ flags or drive CA2 (the Atari bus no longer returns `$FF` for the PIA on a peek).
  - **VIC-II, VIC-III, VIC-IV**: `$D01E`/`$D01F` collisions not cleared. **VIC 6560**: no bus-pointer update.
  - **F011**: the registers as they are: no media refresh, no pending command run, `$D087` does not advance, `$D083` keeps WTREQ.
  - **MEGA65 maths unit**: `$D7EF` does not advance the random number generator.
  - **Port devices**: `IPortDevice::peekPort` (the IEC bus device does not advance its handshake).
  - `FlatMemoryBus::write8` took a write's "before" value with a side-effecting I/O read, like `MapMmu` did before #183. CLI `iomap`, the CLI and GUI KEY-register displays and the MEGA65's `$D030` queries now peek too.
  - Tests: `src/libdevices/test/test_io_peek.cpp` (the CIA, VIC-II, F011 and bus tests fail without the change).
- **Intercepts installed by the machine's configuration**: host-side handlers for firmware routines and calls are now listed in the machine JSON, on the machine or on one of its ROMs, instead of being wired in code or attached to every machine (`src/libcore/main/intercept.h`, `machines/README-machines.md`):
  - **PC intercepts** run instead of the instruction at their addresses; the CPU core (6502 and 45GS02) tests a per-machine table before each opcode, so they no longer depend on a debugger observer. On a ROM entry (`cpuAddr` or `overlayAddr`) they fire only while that ROM is visible.
  - **Call intercepts** see a machine's firmware calls first: the MEGA65 asks them about every user-mode hypervisor trap, with `trap` and `functions` selecting which calls they serve.
  - **CBM KERNAL host-folder LOAD** (`cbm.kernal.fileio`, cbm-hle plugin) was a global observer that trapped `$FFD5`/`$FFD8` on every machine (Atari included) with C64 zero-page addresses. It is now installed on the KERNAL ROM in `machines/c64.json` and `machines/vic20.json`, with its addresses and KERNAL variables as settings; the PET, MEGA65 and Atari do not install it. It now leaves units below 8 to the KERNAL, and `LOAD"X",n` (secondary address 0) no longer loads the file's 2-byte header into memory.
  - **MEGA65 HYPPO DOS calls** (`mega65.hdos`) are listed in `machines/mega65.json` (replacing `hdos.paths`), defaulting to the calls the machine has always served from a host folder. setname (`$2E`) and the transfer area (`$3A`) are now actually read (from user memory at page Y, as HYPPO does) and still passed to HYPPO: before, the code to capture them was never called, so findfile, openfile and loadfile never saw a name and readdir wrote no entries. A `filename` setting overrides the name; results now also set Y (it was never written).
  - CLI: `intercept [list]`, `intercept on|off <name>`, `intercept set <name> <setting> <value>`, `intercept types`; `hle on|off|path` now controls the current machine's `cbm.kernal.fileio`.
  - Tests: `src/libcore/test/test_intercept.cpp` (ROM visibility, banked-out ROM, disabled and unhandled intercepts, warnings, call selection, HYPPO setname and the filename override), `kernal_hle_load_sa0_skips_header`, `kernal_hle_leaves_tape_to_kernal`, `mega65_installs_hdos_intercept_from_config`.
- **45GS02 dot-assembly through libca45**: the ca45 backend's `assembleLine()` returned -1, so the CLI's `.<instruction>` (and MCP's line assembly) fell back to the 6502 assembler and refused the 45GS02's own instructions (`MAP`, `EOM`, `NEG`, `ASR`, `LDZ`, quad and `[zp],z` modes, 16-bit branches). It now assembles with libca45 (m65compiler #117), linked into the 45GS02 and MEGA65 plugins when the build finds it (`CA45_DIR`, default `../m65compiler` or `/usr/local`); `lastError()` gives the reason for a -1. Test `src/plugins/45gs02/test/test_ca45_assemble_line.cpp`.
- **`.sid` tunes played far too fast**: CLI `sid load` and MCP `load_sid` called the tune's play routine back to back as fast as the CPU ran, instead of once a frame. That alone made tunes sound horrible: Rob Hubbard's *Commando* matched a sidplayfp rendering with an onset correlation of 0.09. Their loop also sat in zero page (`$0002`), which tunes use. Both now share one loader (`src/libdebug/main/sid_file.cpp`) with a player driver in free RAM:
  - `init` gets the subtune, then `play` is called once per CIA 1 timer period: 50 Hz for VBI songs, or the tune's rate for CIA-speed songs.
  - `$01` is banked for each as sidplayfp does, and tunes without a play routine run from their own IRQ.
  - Against sidplayfp, *Commando* and *Monty on the Run* now match in tempo (1.000 / 0.995) and pitch, with a spectrum correlation of 0.98.
  - Tests cover 50 Hz, CIA-rate timing, banking and driver placement.
- **`recordaudio` / MCP `record_audio` dropped samples**: Both counted CPU instructions as clock cycles, so each batch ran 3-5 times longer than intended. A batch could produce more samples than the sound chip's 8192-sample buffer holds, and the excess was dropped, giving audible skips in longer recordings. They now count the cycles each step reports.
- **Issue #169 - Real-time speed**: The GUI and CLI `run` ran machines as fast as the host allowed (a C64 at about 15× real time). They now keep the machine's device clock in step with the wall clock: the C64 (985,248 Hz), VIC-20 (1,022,727 Hz) and PET (1 MHz) run at real time, so the jiffy clock advances 60 times a second. Control > Speed is now shown for these machines too, with **Real time** and **Max (unbounded)**; CLI `speed [real|max]` and MCP `set_speed` select the same setting. On the MEGA65 the 1/2/3.5/40.5 MHz settings are paced against the ~1 MHz phi clock the devices run on, so the CPU clock changes throughput while devices stay real time; Max (warp) is unpaced. The GUI and CLI start every machine at real time (the MEGA65 at its current clock with warp off); `--speed real|max|<MHz>` on either overrides this. Machines created elsewhere (unit tests, the MCP server) start at Max, so tests run flat out unless they need real time; `tests/mega65_boot_ready_test.py` passes `--speed max`. When emulation falls more than 100 ms behind (slow host, a pause) it resyncs instead of catching up in a burst. The MCP server stays unpaced. Machine JSON gains an optional top-level `clockHz`.
- **Issue #30 - SID oscilloscope**: New SID Scope pane (View > SID Scope) draws a trace for each SID voice and for the mixed output, triggered on a rising zero crossing so steady tones stand still, or free-running, over 2-50 ms. Each voice shows its waveform, frequency and nearest note (with cents), pulse width, ADSR settings, envelope phase and level, filter routing and voice-3-off, with an ADSR diagram highlighting the current phase. On the MEGA65 either SID of the pair can be shown. A new MCP `sid_scope` tool and CLI `sid scope` command draw the same scope to a PNG, or to an animated GIF captured while the machine runs (frames spaced in emulated time); CLI `sid voices` and the MCP tool's reply list each voice's state as text. The SID records the scope history and exposes voice state through a new `IAudioInspect` interface. See `doc/README-SID.md` section 2.6.
- **Graphics pane GTK warnings (#161)**: the Count, Columns, Stride and Palette + spin controls had fixed 70-80 px widths, narrower than a GTK3 spin button's entry plus its - and + buttons, so showing the pane logged `gtk_box_gadget_distribute: assertion 'size >= 0' failed in GtkSpinButton` (8 times per start). Each control is now sized to fit its widest value.
- **Issue #28 - Sprite and character viewer**: New Graphics pane (View > Graphics) shows sprites and characters at any address in hires, multicolour and the VIC-IV 64-wide, 16-colour, FCM and NCM formats, or follows a VIC sprite (pointer, mode and colours) or the current character set. It can read memory as the CPU or as the video chip sees it (C64 character ROM), updates live while running, shows the address of the item under the mouse, opens items in the memory pane and exports PNG. The same decoder backs a new CLI `gfx` command (ASCII art or PNG) and MCP `render_graphics` tool. VIC-II and VIC-IV implement a new `IVideoInspect` interface for this. See `doc/README-graphics-viewer.md`.
- **Issue #117 - Bit-field syntax in expressions**: The expression evaluator (breakpoint conditions, `runto`, CLI/GUI/MCP expressions) accepts `value:N` for bit N and `value:L-H` for bits L..H shifted down (bit 0 = LSB), e.g. `break when SR:0 = 1`, `runto A:6-7 = 2`, `*$D011:7`. Single `=` now compares like `==`, and `SR`/`STATUS` name the CPU's status register. `*addr:16` is still the 16-bit word read (`*addr:16:8-15` takes its high byte).

### Commodore Fixes
- **Removed old SID design documents**: The seven filter, nonlinearity and saturation design notes in `doc/` (`SID6581_FILTER_*`, `SID6581_NONLINEAR_FILTER_DESIGN.md`, `SID_FILTER_SATURATION_DESIGN.md`, `SID_SATURATION_*`) described the replaced sample-rate filter. Also removed: `test_sid_saturation.cpp`, which tested that design and was never built. `doc/README-SID.md` describes the current SID.
- **Issues #120-#123 - SID clocked every cycle, measured filter, digis and filter saturation**: The SID ran its voices and filter once per 44.1 kHz output sample, which stepped envelopes and shifted the noise LFSR at most once per CPU instruction, so results changed with how time was ticked. It now follows reSID 0.16, clocking oscillators, the LFSR, hard sync, envelopes and the filter every cycle and averaging down to the output rate (#123).
  - **Envelopes** use reSID's rate and exponential counters, including the ADSR delay bug.
  - **Filter (#120):** cutoff follows curves measured on real chips instead of an invented log curve. On the 6581 that is 220 Hz to 18 kHz with the drop from 6 kHz to 4.6 kHz at $400; on the 8580, 0 to 12.5 kHz. Resonance is Q = 0.707 + res/15.
  - **Saturation (#121):** the filter integrators are limited softly at the op-amps' measured output swing, so loud resonant sounds compress on the 6581 but not the 8580.
  - **Digis (#122):** the 6581's measured DC offsets are scaled by the master volume, so `$D418`-only sample playback (drums, speech, digis) is audible. The C64's output RC filters remove the DC.
  - **Cleanup:** the old `FilterCurve` approximation and its tests are removed.
  - **Speed:** a C64 at max speed runs about 11× real time.
  - **Full scale:** three voices at full volume, as in reSID. Two voices, the first choice, clipped loud tunes such as Rob Hubbard's Commando.
- **Issue #119 - SID combined waveforms**: Selecting several waveforms on a voice (saw+pulse, triangle+pulse, saw+triangle, all three, pulse+noise) now uses the combined-waveform pulldown model fitted to real chips (reSIDfp's model and parameters: 6581 R3 0486S and 8580 R5 1088), chosen by the SID's chip variant. The previous tables were placeholders that ignored the pulse width and matched real-chip OSC3 samplings no better than chance (12167-15633 of 32768 bits wrong); the model gets 124-1030 wrong, as reSIDfp reports. Pulse now gates combinations (silent while low). Also: noise combined with another waveform writes 0 output bits back into the LFSR, so it locks up as on hardware; noise output bit 5 now comes from LFSR bit 2 (was bit 3); and the triangle's LSB is grounded.
- **Issue #159 - VIC-II sprites**: Multicolour sprites ($D01C) now render as pixel pairs in $D025 / sprite colour / $D026 instead of as hires bits. Sprites are placed at the hardware coordinates (X=24, Y=50 is the top-left of the text area; they were drawn 8 pixels too far left and 14 lines too low), are covered by the border, and honour sprite-background priority ($D01B: behind-background sprites are hidden by foreground pixels, including multicolour 10/11 pairs). Lower-numbered sprites stay on top. Also applies to the VIC-III and the VIC-IV in its VIC-II personality.

### Atari Fixes
- **Atari: cartridges, saved disk writes, GTIA modes, PAL (#10 follow-up)**:
  - **Cartridges:** `.car` and raw 8/16 KB `.rom` images go in through CLI `cart`/`eject`, the GUI's Attach Cartridge and MCP `attach_cartridge`, and cold-start. The supported types are standard, OSS, Williams, Express, Diamond, SpartaDOS X, DB, XEGS and switchable XEGS, MegaCart, Atarimax, Phoenix and Blizzard, with bank switching on `$D5xx` after atari800's `cartridge.c`. On the XL/XE, TRIG3 reads the cartridge's RD5 line.
  - **Disk writes are saved:** sectors written to a disk mounted from a `.atr` go back into the file at once. An unwritable file makes the drive write-protected (status bit 3; writes fail). CLI `disk mount <1-4> <file>`/`disk eject` and the GUI's Drive Status pane now handle D1:-D4: (the pane offers `.atr` files for them).
  - **GTIA modes 9, 10 and 11**, **VDELAY** and **multicolour players** (PRIOR bit 5).
  - **PAL machines:** `atari800-pal`, `atari800xl-pal`, `atari65xe-pal`: 312 lines, 1,773,447 Hz, the GTIA PAL flag and a PAL palette from atari800's PAL colour model.
  - **Tests:** GTIA modes, VDELAY, multicolour and the PAL palette; cartridge banking for each scheme; a cartridge booting on the 800XL and 800 and BASIC returning after eject; SIO writes saved to the file and refused on a read-only one; the PAL 800XL booting with `PALNTS` = 1 and 312 lines. Also checked through the CLI: the OS's `DSKINV` writing a sector to D2:, and GRAPHICS 9 and 11 from BASIC.
- **Issue #10 - Atari 8-bit machines (`atari800`, `atari800xl`, `atari65xe`)**: The Atari now boots to Atari BASIC's READY prompt and runs BASIC programs with graphics and sound, in the GUI and CLI.
  - **Machine plugin** (`mmemu-plugin-atari.so`):
    - A dedicated bus for the 800 map (48 KB, OS-B, BASIC cartridge) and the XL/XE map (64 KB, PORTB banking of the OS, BASIC and the self-test ROM).
    - I/O mirrors, POKEY+PIA IRQ and ANTIC NMI.
    - A scheduler that holds the CPU for WSYNC and the cycles ANTIC's DMA takes.
    - Real-time pacing on ANTIC's cycle count.
  - **Keyboard and joysticks:**
    - GUI and CLI key names, with shift and control.
    - Console keys and RESET, HELP and BREAK on F1-F8.
    - Typed text paced on the OS's key buffer.
    - Joysticks on PIA port A and the GTIA triggers.
  - **ANTIC** was a stub that never drew anything. It is rewritten:
    - Display lists, character modes 2-7 and map modes 8-F, LMS, DLI and JVB.
    - Narrow, normal and wide playfields, HSCROL/VSCROL, CHACTL/CHBASE.
    - Player/missile DMA, DLI and VBI NMIs, NMIST/NMIRES, VCOUNT.
    - WSYNC and the DMA cycles it takes from the CPU.
    - A 384 × 240 frame.
  - **GTIA** composes each line: players and missiles with sizes and the PRIOR priorities (including the fifth player), all 16 collision registers, high-resolution luminance, console keys and triggers.
  - **POKEY** is rewritten:
    - 64 kHz, 15 kHz and 1.79 MHz clocking, 16-bit joins, the polynomial distortions, high-pass filters and volume-only mode.
    - Timer IRQs, keyboard (KBCODE, SKSTAT, BREAK) and RANDOM.
    - A serial transmitter at channel 4's rate, so the OS's disk boot times out properly instead of being faked.
    - Both POKEY and ANTIC previously treated `tick()`'s cycle count as absolute.
  - **Loading software:** `.atr` disk images and `.xex`/`.com` executables load through `load`, the GUI's Load Image and MCP, and boot with BASIC off:
    - **SIO bus:** drives D1:-D4: answer the OS's command frames (read, write, status) through POKEY at 19,200 baud.
    - **Executables:** an executable boots from a generated disk whose 6502 boot loader handles INITAD and RUNAD.
    - **POKEY fix:** a SEROUT byte now enters the shift register at the next bit, not at once. Raising "output needed" immediately ran the OS's interrupt handler before its send routine stored the checksum, so every command frame had a wrong checksum.
  - **6502 decimal mode:** ADC and SBC ignored the D flag on every 6502 machine. They now follow NMOS decimal mode, per Bruce Clark's documentation. Atari BASIC, which does its arithmetic in BCD, printed `2+3*4` as `>`.
  - **Recordings:** `recordaudio` and MCP `record_audio` use the machine's clock (they assumed a PAL C64's).
  - **Removed:** the old Atari boot tests, which used a machine factory that didn't exist.
  - **Tests:** ANTIC, POKEY, decimal mode and machine tests: boot to READY on the 800 and 800XL, BASIC arithmetic, PORTB banking, keys, and the rendered screen. See `doc/README-ATARI.md`.
- **GTIA palette (#160)**: the 256-entry palette is now 0xAARRGGBB, the format every video chip's frames use since #156, instead of 0xRRGGBBAA. The old table was also wrong in layout: each hue had only 10 luminance steps followed by 6 black entries, and the grey row had a red at $05. It is replaced with the full 16-hue × 16-luminance NTSC palette from atari800's palette model ("standard" preset). `GTIA::getRGBA` is renamed `getARGB`.

### MEGA65 Fixes
- **F011 floppy controller: DIR, LOAD and SAVE on the MEGA65's drives**: `$D080-$D09F` was a stub, so drive 8 always reported "drive not ready" and BASIC 65 could only reach disks through the KERNAL host-file trap. The new `F011Fdc` (`src/plugins/devices/sdcard/main/f011.cpp`, after xemu's `f011_core.c`) serves drives 0 and 1 (units 8 and 9) to the ROM's DOS, in MEGA65 and C64 mode:
  - **The SD card's `MEGA65.D81`**, which HYPPO mounts through `$D68B` and the start sector in `$D68C` / `$D690`. `$D68B` bit 2 / 5 means "writable" (`sdcardio.vhdl` returns "not write protected"; the book's D0WP label and xemu have it the other way). `$D68A-$D693` can only be written in the hypervisor.
  - **A host `.d81`** attached with CLI `disk mount 8 <file>`, the GUI's Drive Status pane (now offering `*.d81`) or MCP; writes go to the file, and swapping disks sets the disk-changed signal.
  - **Disk buffers**: the SD card device owns the 4 KB at `$FFD6000` (F011 buffer at `+$C00`, SD buffer at `+$E00`); `$DE00` shows the buffer `$D689` bit 7 selects outside the hypervisor; `$D688`/`$D689` read the F011 buffer pointer.
  - Because the F011 answers for units 8 and 9, the CBM KERNAL HLE now leaves `LOAD`/`SAVE` on them to the ROM's DOS.
- **`$00`/`$01` were the CPU port even with block 0 MAP'd**: the C65 DOS maps its RAM at `$0000` and keeps its BAM pointer at `$00`/`$01`, so it read the CPU port's DDR and data instead, and `DIR` reported 4410 blocks free on an empty disk. The port is now there only while block 0 is not MAP'd (gs4510.vhdl: `reg_map_low(0)='0'`).
- **Writes to I/O registers also read them when a debugger was attached**: `MapMmu::write8` took the old value for the observer through the I/O hooks, so with the CLI or GUI debugger attached every `STA $D087` also read `$D087` and advanced the F011 buffer pointer twice, interleaving the bytes of every sector the DOS wrote. The old value now comes from memory only.
- Tests: `src/plugins/devices/sdcard/test/test_f011.cpp` (F011 reads, writes with SWAP, record not found, disk change, the SD card's D81 and its write-enable bit, hypervisor-only mount registers, `$DE00` BUFSEL, the I/O write and `$00`/`$01` fixes) and `mega65_dload_from_host_d81` (boots through HYPPO, mounts a generated D81 and runs a program `DLOAD`ed from it; skipped without HICKUP.M65 and an SD card image).
- **Cursor keys typed `,` and `;` in the GUI, and LEFT/UP went the wrong way in C64 mode**:
  - The GUI's positional (MEGA65) key mapping passed every key code through `strchr()`, which truncates to `char`: `WXK_RIGHT` (316) matched `'<'` and was sent as `,`, `WXK_LEFT` (314) matched `':'` and was sent as `;`. Only ASCII codes are remapped now (`src/gui/main/main.cpp`).
  - The keyboard matrix put LEFT and UP on the unshifted CRSR keys, so in C64 mode (GO64) they moved right and down. LEFT and UP are now Shift + CRSR RIGHT / CRSR DOWN, as on the C64. BASIC 65 takes cursor keys from the `$D610` queue and was not affected. Test `mega65_keyboard_cursor_left_up_are_shifted`.
- **HYPPO now loads MEGA65.ROM itself; boot no longer depends on the host's ROM file or on KERNAL traps**: booting reached `READY.` only on a computer with the right files in the right places, because:
  - **`[zp],Z` read its pointer from physical memory**: `NOP` + `STA/LDA [zp],Z` fetched the 32-bit pointer from physical `$0xxxx` instead of the base page as the CPU sees it. In the hypervisor (base page `$BF`, hypervisor RAM) HYPPO's pointer to `$0020000` was never read, so `MEGA65.ROM` and `CHARROM.M65` from the SD card went to the wrong addresses while HYPPO reported them loaded. The machine ran only because the emulator preloaded the host's ROM file at `$20000`. The pointer is now read through the CPU's view (`cpu45gs02.cpp`).
  - **ROM banking read the host file**: `$01`/`$D030` banking and the character ROM served bytes from the buffer loaded from the host's ROM file, not the RAM at `$20000-$3FFFF` HYPPO fills. They now read that RAM, and the VIC-IV draws characters from the character WOM at `$FF7E000` (filled by HYPPO). The host ROM file is optional; without it, `romLoad` no longer prints an error and a reset no longer wipes `$20000` with `$FF`.
  - **The F011 stub claimed a disk was inserted** but never found a sector, so BASIC 65's autoboot hung in the ROM's DOS. Booting only worked because the CBM KERNAL HLE trapped the `LOAD` vector (`$FFD5`) first. The stub now reports no disk, so autoboot and `DIR` end with `74,DRIVE NOT READY`, and the boot reaches `READY.` with `hle off`.
  - Tests: `gs02_flat_store_pointer_from_hypervisor_base_page`, `mega65_rom_banking_reads_physical_rom_ram`, and `mega65_hyppo_boot_to_ready` (boots through HYPPO with no host traps; skipped without `HICKUP.M65` and an SD card image). `doc/README-MEGA65.md` 4.4 lists what a boot needs.
- **Issue #172 - Startup warnings shown in the GUI and MCP**: The MEGA65's "No SD card image found" warning (HYPPO then stops at its ROM selection menu) and "HYPPO not found" warning only went to the log, so GUI users saw the boot stop with no explanation. Machines now record such problems in `MachineDescriptor::warnings`. The GUI shows them in a dismissable warning bar above the machine screen, wrapped to the window width, and MCP `create_machine` appends them to its reply. The CLI already printed them.
- **VIC-IV sprites (MEGA65 mode)**: The VIC-IV sprite renderer gets the same fixes as the VIC-II (#159): multicolour sprites with 8-bit `$D025`/`$D026`/sprite colours, clipping to the display window, and `$D01B` sprite-background priority against text, NCM and FCM foreground pixels. Sprite X is placed as in viciv.vhdl: counting starts one physical pixel after `$D067` (sprite first X, reset value 31), or at the raster's left edge with SPR640 (`$D05F` gives X bit 9), relative to TEXTXPOS (`$D04C`), so X=24 (X=80 with SPR640) meets the text area by default. Y expansion no longer copies the background line below a sprite row, and sprite-over-sprite overlap follows sprite number.
- **VIC-IV TEXTXPOS and side border**: As in viciv.vhdl, legacy register writes (`$D011/$D016/$D018/$D031` with hot registers) set TEXTXPOS (`$D04C/$D04D`) to the side border width plus twice the `$D016` X scroll (minus 2 in H640), and `$D05C` resets to 80. TEXTXPOS read 0 at READY before.
- **Graphics pane: narrow 16-colour sprites**: A VIC-IV 16-colour sprite without SPRX64EN is 6 pixels wide (3 bytes per row); the Graphics pane, CLI `gfx vic-sprite` and MCP `render_graphics` showed it as 16 pixels from 8 bytes per row. New `sprite16-6` format.
- **Issue #157 - Boot stops at HYPPO's ROM menu without an SD card image**: Not GUI-specific: HYPPO loads `MEGA65.ROM` from the SD card image, so with no `mega65.img` on the `sdcard.paths` list (e.g. a fresh `$HOME` without xemu's files) it waits at its ROM selection menu. The startup warning now says so and names the usual image location.
- **Screenshot / screen colours swapped red and blue**: Video chips disagreed on the frame pixel format: the VIC-II, VIC-20 and PET rendered 0xAARRGGBB, but the VIC-III/IV palette produced 0xAABBGGRR, so a MEGA65 in MEGA65 mode (and the VIC-IV after leaving its locked VIC-II personality) drew red and blue swapped in the GUI, while `screenshot` (CLI/MCP) wrote the C64's and VIC-20's PNGs swapped. Every `IVideoOutput` frame is now documented and produced as 0xAARRGGBB, and `exportPng` converts to R,G,B,A bytes (`IVideoOutput::toRgbaBytes`). A new test checks the VIC-II and VIC-IV (locked and unlocked) render blue and red identically.
- **Issue #127 - Hypervisor entry/exit per gs4510.vhdl**: Traps save the CPU port, VIC I/O mode and DMA list address into `$D650-$D658`, give the hypervisor port `$3F/$35`, MEGA65 I/O, an 8-bit stack and the upper 32KB mapped to `$FFF8000` (the lower mapping is kept), and restore it all on exit. The non-hardware "TAB leaves the hypervisor" shortcut is removed; HYPPO now leaves only through `$D67F`. As in xemu, a minimal flash-utility stand-in is preloaded at `$50000` when no flash utility file is configured, so HYPPO's boot path completes normally.
- **VIC-IV hot registers**: With `$D05D.7` set, writes to `$D011/$D016/$D018/$D031` re-derive the line step, character count, screen and colour RAM pointers (viciv.vhdl); `$D018` also sets the character set pointer.
- **Issue #129 - Typed text reaches BASIC 65**: CLI `type`, MCP `type_string` and GUI text entry now feed the MEGA65 hardware key queue (`$D610`/`$D611`) as well as the CIA matrix, by routing typed keys through the machine's key handler. Shifted symbols are typed as LSHIFT + base key, `\n` is RETURN, and letter casing follows the C64 (ASCII uppercase = unshifted key).
- **HYPPO import**: The MEGA65 ROM importer (`importmega65` CLI command, `import_mega65_roms` MCP tool, GUI pane) now also installs `roms/mega65/HICKUP.M65`. It copies a `HICKUP.M65` from the source directory when present; otherwise it extracts the HYPPO image built into the installed `xemu-xmega65` executable, located by its trap table. New `--xemu <binary>` option.
- **Issue #130 - Boot speed and debug output**: Unconditional stderr debug prints (MapMmu, MEGA65 machine, 45GS02, CIA, VirtualIEC, IEC, HyperSerial, Mega65IoStub, machine loader/registry, KERNAL HLE) now go through named loggers (`mapmmu`, `mega65`, `45gs02`, `cia`, `iec`, `mega65io`, `hyperserial`, `hle`, `system`) at debug/trace level; enable with `log level <name> debug`. `map log on|mem` tracing still prints at info. Hard-coded boot-investigation address windows are gone. Per-step debugger overhead is cut: no `sscanf` in the 6502/45GS02 `disassembleEntry`, trace entries are filled in place in the ring buffer instead of copied (no per-step allocation), and the kernal/basic loggers are cached. A 3M-step MEGA65 boot drops from 3.1s to 1.6s. The GUI run loop no longer calls `wxYield()` every 50 steps and runs 28ms of each 33ms tick (was 25ms).
- **Lazy trace formatting**: While a debugger is attached, the 6502 and 45GS02 cores now call a new `ICpuDisasm::decodeEntry()` on each step (length, call/return/branch flags, target and a new `DisasmEntry::stackOp`, without text). The trace records the raw instruction bytes and register values and formats the text and register map when an entry is first read, disassembling the recorded bytes, so the trace shows the code that ran even if it was later overwritten. Stack tracking and pause-on-BRK use `stackOp`. The 3M-step MEGA65 boot drops further from 1.6s to 0.7s.
- **CIA timer workarounds removed**: Starting a 6526 timer no longer force-enables its interrupt in the ICR mask, and the 65536-cycle "grace period" before the first underflow is gone (along with `setTimerGracePeriod()`). Both were workarounds for the old HYPPO-skipping MEGA65 boot; with them removed, the MEGA65 (BASIC 65 and GO64) and the C64 boot and run BASIC as before, and CIA2 no longer enables NMIs the ROM did not ask for.
- **Issue #139 - VIC-20 typed text casing**: `type`/`type_string`/GUI text entry on the VIC-20 now follow the C64 rule (ASCII uppercase = unshifted key, lowercase = shifted), so `type PRINT 1\n` works instead of producing graphics characters and `?SYNTAX ERROR`.
- **Issue #138 - MEGA65 keyboard matrix**: The MEGA65 CIA1 keyboard matrix was transposed (pressing A read back as R), so C64 mode (GO64) and anything else scanning `$DC00/$DC01` saw the wrong keys; BASIC 65 was unaffected because it reads the `$D610` key queue. Keys now sit at their standard C64/C65 matrix positions, verified for all 64 keys.
- **Issue #130 - MEGA65 boots to READY in under 1s**: Boot to `READY.` (about 5.8M steps) drops from 1.47s to 0.86s in the CLI with identical results. The SID caches its filter coefficients (recomputed only when cutoff, resonance, variant or sample rate change) and skips filter maths on ticks that produce no audio sample; silent idle voices skip the per-voice tick. The debugger's per-step trace records the CPU's `saveState()` snapshot instead of reading each register, reuses the instruction bytes the decoder already read (new `DisasmEntry::raw`), and skips the Lua cycle-event check when none are registered.
- **Issue #149 - Project templates, Debug layout, BASIC tokenizer**: `mmemu-cli --tokenize <in.bas> <out.prg> [--dialect basic2|basic65] [--start <addr>]` tokenises BASIC text (C64/VIC-20/PET BASIC V2 and MEGA65 BASIC 65 including its $CE/$FE two-byte tokens; petcat-style `{clr}`/`{red}`/`{$xx}` escapes; errors as `file:line: error:`). New-project templates (C64 BASIC, MEGA65 BASIC 65, MEGA65 assembly with ca45, MEGA65 C with cc45) via CLI `project templates` / `project new <template> <dir>` and the GUI's Project > New Project. The GUI switches to a Debug layout (CPU, Breakpoints, Stack, Trace, Memory; Source and Symbols) when a breakpoint stops execution and back on Run (View > Debug Layout on Break; View > Edit / Debug Layout); both layouts are saved. Run now also starts the newest `.prg` when the build was up to date, and machine code on machines with BASIC is started by typing `SYS <address>` (BASIC 65 maps ROM over $2000-$3FFF until SYS).
- **Issue #148 - Makefile projects (Build / Run)**: A project is a directory with a Makefile, plus an optional `.mmsim/project.json` (machine, build/run targets, `load`, `reset`, debug symbols and ca45 source maps, environment). **Run** runs `make run` (with `EMU=true`, so a `$(EMU) game.prg` recipe that would start VICE does nothing), then loads the newest `.prg` the build wrote (or `run.load`) and starts it: the machine is reset and booted to READY, programs at the BASIC start get the end-of-program pointer set and `RUN` typed, anything else starts at its load address; disk images are mounted and loaded with `LOAD"*",8,1`. **Build** runs `make all`. Build output is parsed for errors and warnings (gcc/ca45/64tass/cc45, ca65, acme, KickAssembler formats; follows make's directory changes). New non-GUI `libproject` shared by CLI `project open|info|build|run|close`, MCP `project_open|project_build|project_run`, and the GUI: Project menu (Open Project Ctrl-Shift-O, Build Ctrl-B, Run Project Ctrl-F5, Stop Build, Close), `--project <dir>`, Output and Problems panes (activating a problem opens the file at the line), error/warning line markers in the editor, builds on a worker thread, open sources saved before and reloaded after a build (and when the window is reactivated) if they changed on disk. The Breakpoints pane shortcut moves to Ctrl-Shift-B.
- **Issue #147 - Source editor and source-level debugging**: A Source pane (right-hand dock) shows assembly, BASIC and C files in tabbed editors (wxStyledTextCtrl) with syntax highlighting, line numbers, Ctrl-S save and unsaved markers. Clicking the symbol margin toggles an execution breakpoint at the line's first mapped address; breakpoints show as red dots and the executing line as an arrow with a highlighted background. The pane opens on its own when execution stops on a mapped line. New File > Open Source / Save Source and Debug > Load Source Map; Control > Step Into (F11), Step Over (F10), Step Out (Ctrl-F11) step by source line where the PC is mapped and by instruction otherwise, through the machine scheduler (GUI stepping previously skipped device ticks). Source maps come from ca45 `--source-map` files (`SourceMap::loadCa45SourceMap`, also via the new CLI `srcmap load|list|clear`), including their symbol tables. Stepping is shared in libdebug (`source_stepper`); CLI `next` now steps over subroutine calls (it behaved like `step`). The GUI also loads `machines/rawMega65.json` like the CLI and MCP, and reports unknown machine ids.
- **Issue #146 - Dockable GUI layout**: The GUI window now uses `wxAuiManager` docks instead of fixed splitters: the machine screen fills the centre, and tool panes are tabs in a bottom dock and a right-hand dock that appears only when something is in it. Only Console, CPU (registers beside the disassembly) and Breakpoints open by default; Memory, Stack, Trace, Symbols, Machine Explorer, Devices, I/O Watch, Cartridge, MEGA65 Status and plugin panes (tape, drive, ROM importers) are on a new **View** menu, which also has Reset Layout. Tabs can be dragged between the docks; closing a tab hides the pane. Open panes, their dock and the dock sizes are saved in `~/.mmemu` and restored at start-up. `PluginPaneManager::setHost()` lets the host place plugin panes.
- **CPU speed control (CLI, MCP, GUI; MEGA65)**: CLI `speed`, MCP `set_speed` and the GUI Control > Speed submenu (shown only for machines with a speed model, i.e. the MEGA65; it replaces the Warp checkbox) share one implementation (`libcore` `machine_speed`). CLI `speed` reports the current speed: `max` when warp is on (unbounded; devices advance one cycle per CPU cycle), otherwise the CPU clock in MHz. `speed <MHz>` (1, 2, 3.5 or 40/40.5; a trailing `MHz` is accepted) turns warp off and selects that clock the way software would (MEGA65 speed bits, force_fast cleared); `speed max` turns warp back on. New `MachineDescriptor::setCpuSpeedMHz` / `cpuSpeeds`.
- **Issue #142 - SID filter worked only at low cutoffs**: The FilterCurve cutoff tables filled 448 (6581) / 512 (8580) of their 2048 entries, so for every cutoff from about `$1C0` up the filter coefficient was 0 and filtered voices in LP/BP mode went silent; below that the tables re-applied the cutoff and made the coefficient ~10x too small. The cutoff curve is now a multiplier around 1.0 defined for every value (8580 linear, 6581 sagging up to 12% at the top; an approximation, measured curves remain #120), and the resonance tables are indexed across the whole cutoff range so resonance is no longer ignored above `$117`.
- **MEGA65 CPU speed model and warp**: The MEGA65 now selects 1, 2, 3.5 or 40.5 MHz as gs4510.vhdl does (`$D030`.0 C128 2 MHz bit in VIC-II I/O mode, `$D031`.6 FAST, `$D054`.6 VFAST; full speed in the hypervisor or after `POKE 0,65`). With warp off, the VIC-IV, SIDs, CIAs and keyboard run on the ~1 MHz phi clock in real time relative to the CPU, while DMA and the other 40 MHz devices keep the CPU clock; badline stalls apply only below full speed. Warp is on by default and keeps the previous one-device-cycle-per-CPU-cycle timing. New `warp [on|off]` CLI command, `set_warp` MCP tool and GUI Control > Warp menu item; `IORegistry` gains device-clocked handlers and a two-clock `tickAll()`.
- **MEGA65 timing fixes**: `MOS45GS02::step()` returned 1 for every instruction, so the scheduler advanced the devices one cycle per instruction instead of per CPU cycle (about 2.8x too slow); it now returns the instruction's cycles. `$00` writes of `$40`/`$41` set/clear force_fast instead of overwriting the CPU port DDR. `VIC4::D054_VFAST`/`D054_PALEMU` were swapped (VFAST is bit 6), and the VIC-IV now resets with FAST and VFAST set (40.5 MHz) as in viciv.vhdl.
- **Issue #124 - SID hard sync, ring modulation and OSC3**: Hard sync now follows reSID: all three oscillators advance first, then a voice with SYNC restarts at its source's MSB rising edge, at the right cycle within a multi-cycle tick (previously a "source phase < freq" check that depended on voice update order). Ring modulation applies only when the voice's RING bit is set (it was applied to every triangle) and folds the whole ramp on own MSB XOR source MSB instead of flipping output bit 11. OSC3 (`$D41B`) reads the upper 8 bits of voice 3's waveform output (folded triangle, noise, ...) instead of the raw accumulator.

### SID Validation Fixes
- **Issue #137 - SpectralAnalyzer accuracy**: The transform now covers every input sample (inputs longer than `fftSize` previously wrapped around in time) and uses a radix-2 FFT instead of an O(N²) DFT. Peak frequency and magnitude are interpolated between bins, bin-to-frequency conversion no longer uses `fftSize + 2`, and `harmonicRatio`/`thirdHarmonicRatio` come from the peaks identified as harmonics 2 and 3 rather than the 2nd/3rd largest peaks. `SIDValidationSuite::formatReport()` prints the report summary. Corrected the expected range in the high-resonance spectral-error test to match the documented RMS metric.

### IDE Integration & Debugger Bridges - Issues #31, #88, #92-100
- **Issue #31 - VICE Snapshot (.vsf) Import/Export Foundation**: Infrastructure and comprehensive documentation for loading and saving VICE emulator snapshots enabling cross-emulator compatibility. VICE_SNAPSHOTS.md provides 300+ lines of format specification, architecture design, usage examples, and roadmap. ViceSnapshotLoader/Saver class interfaces designed for CPU/RAM state serialization and extensible module-based device support. Enables importing VICE save states for debugging, exporting mmemu states for validation, and leveraging VICE tool ecosystem. Status: Documentation complete, implementation architecture ready.
- **Issue #88 - VICE Monitor Protocol Support**: Complete VICE remote monitor protocol implementation enabling compatibility with VICE-based debugging tools and IDEs (C64IDE, etc.) as emulation backend. ViceMonitorProtocol class implements command dispatch for register/memory/breakpoint/disassembly operations. ViceMonitorServer provides TCP server on configurable port (default 6510, VICE standard). Supports address parsing (hex/$XXXX, 0xXXXX, decimal, binary), register access through ICore interface, memory operations via IBus, breakpoint management through DebugContext. New `--vice-monitor-port` CLI flag. Comprehensive VICE_PROTOCOL.md documentation. Enables C64IDE, mflash, and other VICE-compatible tools to use mmemu without modification.
- **Issue #92 - C64IDE Symbol Database Import**: Comprehensive 150+ symbol database extracted from C64IDE including KERNAL/BASIC ROM entry points, VIC-II/SID/CIA registers, and special memory locations. New CLI command `sym load-c64ide` automatically loads symbols for current machine (`roms/c64/c64ide_symbols.sym`, `roms/vic20/vic20_symbols.sym`). Enables annotated disassembly and register-aware debugging without external symbol files.
- **Issue #93 - Stack Trace Viewer**: Display call stack with return addresses, function names from symbols, and stack frame boundaries. CLI `stack` command shows function context.
- **Issue #94 - Variable Symbol Table**: Foundation for symbol-aware debugging. VariableSymbolTable maps variable names to memory locations, supports function-scoped and global variables with type information.
- **Issue #95 - Source Location Hyperlinking**: Clickable source links in disassembly and breakpoint output, integrated across CLI/GUI/MCP. Resolves .c/.s files from symbol search paths.
- **Issue #96 - Frame Inspection**: Analyze stack frame layout with `frame` CLI command. Shows variables in memory order with gap detection, uninitialized value tracking, and struct-like visualization. Supports both table and pseudo-C layout formats.
- **Issue #97 - Enhanced Breakpoints** (#97): Conditional breakpoints with expression evaluator (e.g., `break when x == 0x01`), hit count limits (`break $2050 count 5`), and memory value watches (`watch value $2000 4`). Breakpoint display shows conditions, hit counts, and memory watch sizes.
- **Issue #98 - Debug Metadata Format** (#98): Standardized metadata format emitted by cc45 compiler as assembly comments. DebugMetadataParser/Registry classes enable symbol-aware debugging without external debug files. Format: `; .debug_var: function var_name offset=N size=N type=TYPE scope=SCOPE [src_line=N] [src_file=FILE] [name=DISPLAY_NAME]`. Integrated with VariableSymbolTable.
  - **Issue #98 Follow-up - Debug Metadata Tools**: CLI `load-debug-metadata` and `vars` commands, MCP `load_debug_metadata` and `list_variables` tools, GUI VariablePane widget. Complete end-to-end variable inspection across all frontends (CLI/GUI/MCP).
- **Issue #99 - Execution History and Reverse Debugging**: User-facing tools for execution history inspection built on existing TraceBuffer infrastructure. CLI `log` command with filtering options (`log show`, `log show -memory`, `log show -calls`), MCP tools for remote access (`get_execution_history`, `get_memory_access_history`). Enables debugging workflow: hit breakpoint → examine what led to it → step backwards → inspect state.
- **Issue #100 - GDB Protocol IDE Integration** (#100): Enhanced GDB Remote Serial Protocol server with mmemu-specific metadata exchange. New query commands: `qMmemuSymbols` (symbol table), `qMmemuVariables` (variable info), `qMmemuFrame` (frame info). Responses are hex-encoded JSON for compatibility. Enables IDE integration with VS Code, CLion, and other GDB-compatible debuggers. Full documentation for VS Code setup and debugging workflow.

### Hardware & Emulator Cross-Validation Testing Framework
- **Extended Bridge Support**: Added XemuTestBridge for subprocess-based xemu-xmega65 integration. Launches xemu with `-dumpmem` flag, captures memory results. Enables three-way comparison (mmsim vs xemu vs real hardware).
- **Enhanced CrossValidationRunner**: New factory methods `withXemu()` (two-emulator comparison) and `withAll()` (three-way validation). ComparisonResult now includes xemuPass, xemuMemory, xemuOutput fields.
- **Three-Way Validation Logic**: Uses mmsim as reference. Compares against xemu and hardware independently. Helps distinguish emulation bugs (mmsim differs from both) vs hardware-specific quirks (mmsim and xemu agree, hardware differs).
- **Virtual runTest Method**: Allows XemuTestBridge to override test execution via subprocess model.
- **Documentation**: New XEMU_VALIDATION.md with complete examples, factory method reference, result interpretation guide, performance notes.

### Hardware Cross-Validation Testing Framework
- **Hardware Test Runner Bridge**: Unified interface for running test programs on emulator (TCP to SerialMonitorServer) and real MEGA65 hardware (USB-UART serial port). Implements MEGA65 serial monitor protocol (M, S, R, D, G, T commands). Two backends: EmulatorTestBridge (TCP), HardwarePortBridge (serial port with termios configuration).
- **CrossValidationRunner**: High-level test orchestration with factory methods `withEmulator()`, `withHardware()`, `withBoth()`. Supports batch test execution, automatic memory comparison, detailed diff reporting. Gracefully degrades when hardware/emulator unavailable.
- **Test Results Struct**: Captures execution cycles, memory snapshots, serial output, error messages for each test. Comparison identifies emulation bugs vs hardware behavior divergence.
- **API**: `loadMemory()`, `readMemory()`, `readRegister()`, `writeMemory()`, `setPC()`, `step()`, `run()`, `runTest()`. Unified semantics across emulator and hardware.
- **Serial Setup**: USB-to-UART adapter (FTDI/CP2102) connected to MEGA65 JTAG/serial pins 2-3 (RX/TX). Auto-detects `/dev/ttyUSB0` on Linux. Default baud rate 2,000,000 bps.
- **Documentation**: Complete HARDWARE_VALIDATION.md with examples, hardware setup, API reference, debugging guide, integration patterns.
- **Test Suite**: 7 new integration tests validating API structure and factory methods. All 709 tests passing.

### Serial Monitor Server - Issues #112-115
- **Issue #112 - Phase 1: Core Implementation** ✅ Complete: TCP socket listener with register/memory/disassemble/PC commands, text-based protocol over localhost.
- **Issue #113 - Phase 2: Advanced Commands** ✅ Complete: Breakpoint/watchpoint management, trace/history inspection, UART divisor configuration, debug metadata access.
- **Issue #114 - Phase 3: Tool Integration** ✅ Complete: Full command dispatch, Python integration tests, MCP tool bridges.
- **Issue #115 - Phase 4: IDE Integration** ✅ Complete: 
  - **Python Client Library** (`tools/mmemu_client_py/`): Production-ready TCP client with full serial monitor protocol support, address parsing, register/memory/breakpoint/watchpoint/disassembly operations, debug metadata access, and utility functions. Includes `setup.py` for pip installation.
  - **Example Tools**: `memory_dump.py` (memory export), `breakpoint_manager.py` (interactive editor), `variable_inspector.py` (variable display with types).
  - **VS Code Extension** (`tools/vscode-mmemu/`): TypeScript/Node.js client, extension entry point, tree views for variables/memory/breakpoints, Debug Adapter Protocol factory, command integration, keyboard shortcuts.
  - **Protocol Documentation** (`PROTOCOL.md`): Complete reference for serial monitor text-based protocol, command formats, response examples, address parsing, error handling.
  - **Architecture & Integration Guide** (`PHASE4_IMPLEMENTATION.md`): Comprehensive implementation status, file structure, usage examples, testing procedures, future enhancements roadmap.

### MEGA65 Integration & Contention Model
- **Issue #70 - Raw MEGA65 with I/O Hardware** (#70): New machine variant `rawMega65_io` provides minimal MEGA65 configuration for hardware register testing. Includes 45GS02 CPU with VIC-IV, SID (SidPair), CIA1/CIA2, F018B DMA, math accelerator, and RTC at standard I/O addresses. No KERNAL/HYPPO/boot sequence. Enables cc45 compiler hardware register tests and isolated I/O device testing. Configured via JSON machine descriptor with proper device wiring and signal connections (IRQ/NMI).
- **Dual SID (SidPair) wired to MEGA65 machine** (#6): SidPair was included but never created or registered. Now created with PAL clock ($D400/$D420) and registered in IORegistry.
- **MEGA65 keyboard buffer** ($D610/$D619/$D60A/$D611): ASCII/PETSCII typing queue with modifier tracking. PC→MEGA65 function key remapping (PC F5→MEGA65 F1, etc.). Immediate modifier state at $D611.
- **DMA MIX (MINTERM) operation** (#5): Combines source and destination bytes using a 4-entry boolean truth table. Command/subcommand bits 4-7 select which combinations contribute, enabling arbitrary boolean operations (OR, AND, XOR, etc.) between memory regions.
- **DMA IRQ on completion** (#5): Command byte bit 3 fires the DMA IRQ line when the job finishes. Wired via `setIrqLine(ISignalLine*)`.
- **I/O stalls and DMA bus contention** (#20): VIC-II badline detection steals 40-43 cycles from CPU per badline. Shared `phi_backlog` counter between VIC-IV and MEGA65 scheduler matches VHDL `gs4510.vhdl` contention model. Configurable via `setBadlineEnable()` and `setBadlineExtraCycles()` (MEGA65 $D710 bits 0, 4-5).
- **Math accelerator divide-by-zero**: Returns all-ones ($FFFFFFFFFFFFFFFF quotient, $FFFFFFFF remainder) matching MEGA65 hardware behavior.
- **load_image writes to physical bus** (#79, #80): All load operations (CLI, GUI, MCP) now write to the physical bus directly, bypassing MAP translation. Ensures data lands at the literal PRG address regardless of MAP state.
- **Physical-address breakpoints** (#73): `break phys $02CBA5` in CLI, `physical: true` in MCP. Resolves CPU's virtual PC through MapMmu to 28-bit physical address before comparing. Catches the same ROM code regardless of MAP block. MapState moved to `imap_controller.h` with `resolvePhysical()` default implementation.
- **MCP conditional breakpoints** (#18): `condition` parameter on `set_breakpoint` and `set_watchpoint` MCP tools. Conditions shown in `list_breakpoints` output. Supports full expression syntax including `*addr` memory dereference.
- **I/O address map command** (#67): CLI `iomap $D770` shows which device claims an address. `iomap` lists all registered handlers with ranges.
- **Memory dereference operator** (#75): `*$1000` reads byte, `*$1000:16` reads 16-bit LE word. Works in breakpoint conditions, `run_until`, all expression contexts. Binary multiply still works when left operand present.
- **SD card and HDOS config in JSON** (#50): SD card image paths and HDOS root directory paths now fully driven by `mega65.json`. No hardcoded fallbacks in factory.
- **GUI function keys**: All F1-F12 plus ALT key events now passed to machine handlers.
- **MCP performance profiling tools** (#19): `profile_cpu` runs N steps sampling PC to build a frequency histogram, returns top hotspots with symbol annotations, percentages, and disassembly. `measure_region` runs from addr until PC leaves range, returns total cycles, instruction count, and average CPI.
- **MCP plugin tool dispatch fix**: Plugin-registered MCP tools appeared in `tools/list` but calling them returned "Unknown tool". Now routes through `PluginToolRegistry::dispatch()` before the catch-all error.
- **MCP plugin tool integration tests** (#17): Python tests verify plugin tools appear in `tools/list` and exercise `profile_cpu`/`measure_region` with structured JSON validation.
- **CLI commands bridging MCP gaps**: `profile` (hotspot analysis), `measure` (cycle counting for address range), `runto` (run until condition expression true), `devinfo` (device register dump), `undoinfo` (show what backstep would undo).
- **GUI ToolRunnerDialog framework** (#82, #83, #84): Generic wxDialog auto-generating input controls from field definitions, rendering results as summary text + sortable wxListCtrl table. ExpressionTextCtrl with register/symbol autocomplete popup. Tools menu: Profile CPU, Measure Region, Run Until, Device Info. Six existing dialogs (Fill/Copy/Swap Memory, Go To Address, Search Memory, Load Image) converted to ToolRunnerDialog with new `choice` and `file` field types. Old dialog files removed.
- **GUI device register editing** (#8): Double-click or right-click any register in DeviceInfoPane to edit its value. Hex input with validation, writes via `ioRegistry->dispatchWrite()`, auto-refreshes.
- **Memory heat map** (#25): Shared `MemoryHeatMap` data layer in libdebug tracking per-address read/write counts. CLI `heatmap` (top hotspots / ASCII page overview), MCP `get_heatmap`/`heatmap_control`, GUI Tools menu with sortable table. Enable/disable/reset control.
- **Raster beam visualization** (#27): VIC2 raster position exposed via `rasterLine()`/`rasterCycle()` accessors and DeviceInfo state entries. CLI `raster`, MCP `get_raster_position` (JSON with line/cycle/region/mode), GUI Tools dialog. All interfaces use DeviceInfo — works with VIC-II/III/IV without type-specific coupling.
- **C64IDE integration analysis**: Evaluated integration paths with C64IDE (macOS-only Swift IDE). VICE monitor protocol, MCP JSON-RPC, and embedded library approaches documented. Non-UI C64IDE components (BASIC toolchain, assembler, disk parsers, Claude AI, disassembler, hardware deployment) scoped for porting to M65Compiler repo. Debugger protocol client (#88) and ROM symbol import (#92) remain in mmsim.
- **New integration tests** (#6, #7): MAP translation, DMA stall, VIC-IV raster, dual SID, math accelerator, personality switching, DMA MIX/IRQ, plus existing VIC-IV, DMA copy/fill/chain tests. 581 C++ tests total.

### MEGA65 Boot to BASIC
- **MEGA65 boots to READY. prompt** with proper 80-column display, colour palette, rainbow sprite bars, and real-time clock. HYPPO boot stage skipped; starts directly at C65 KERNAL reset vector ($E4B8).
- **Real-Time Clock (RTC) device** (#76): Emulates MEGA65 I2C RTC at $FFD7110-$FFD7115. Returns host system date/time in BCD. Writes create a machine-local offset (does not affect host clock). Boot banner now shows actual date/time instead of "NO-RTC-2000".
- **DMA line drawing mode** (#74): Bresenham-like line rendering via enhanced DMA options $87-$8F/$97-$9F. Slope accumulator with card boundary handling for VIC-IV 8×8 pixel layout.
- **CLI run loop responsiveness** (#72): SIGINT handler for Ctrl-C, decimal cycle count argument (`run 5000000`), status reporting.
- **MEGA65 boot integration test**: Verifies boot completes with banner text and uncorrupted SP (test #551).
- **PHW push order** (fixes boot crash): PHW was using push16() (high-byte-first) but VHDL pushes low-address-byte first. Fixed to push8(lo); push8(hi) matching VHDL PushWordLow/PushWordHigh. This was the root cause of the Get_DOS trampoline crash.
- **JMP ($abs,X)**: Opcode $7C was wrongly implemented as EOM/NOP. Implemented as 65C02 indirect indexed jump, required for KERNAL escape/control character dispatch tables.
- **VIC-IV SCRNPTR default**: $D060-$D062 initialized to $000400 matching VHDL `screen_ram_base := x"0000400"`. Was $000000, causing DMA screen clear to fill zero page (clobbering cbdos pointer at $C8).
- **VIC-IV palette nibble swap**: Palette values expanded using VHDL nibble-swap (low nybl → high output bits, high nybl → low output bits) instead of incorrect `*17` linear scaling.
- **Colour RAM physical bus mapping**: Colour RAM buffer mapped to physical bus at $080000 (DMA attribute fill target) and $0FF80000 (I/O space). DMA fills were writing to SparseMemoryBus, not the shared colour RAM buffer used by VIC-IV rendering.
- **ATTR mode screen RAM**: ATTR ($D031 bit 5) enables extended colour attributes but does NOT change screen RAM to 2-byte per character. Only CHR16 ($D054 bit 0) makes screen codes 2 bytes. The KERNAL uses 1-byte screen codes with ATTR mode.
- **CIA SDR shift register flag**: Set ICR bit 3 (SP) on SDR write when CRA bit 6 is set (output mode), matching xemu's `CIA_OUT_SDR_SETS_ICR_BIT3`. Prevents IEC serial polling loops from hanging (mega65-rom-public#169).
- **KernalHLE simulateRts**: Was truncating 16-bit SP to 8 bits, corrupting SPH on 45GS02. Now checks RegWidth and E flag for correct 8-bit/16-bit stack handling.
- **HDOS getdisksize ($08)**: Virtualized to prevent entering uninitialized HYPPO. Returns dummy disk size.
- **VIC2 PAL timing**: Configurable via setPal(). Default PAL (63 cycles/line, 312 lines). Was hardcoded NTSC (65/263).

### Added
- **Commodore Plus/4 Architecture Plan** (`.plan/plus4.md` & Phase 25 in `.plan/todo.md`): Detailed roadmap covering MOS 7501/8501 CPU, MOS 7360/8360 TED chip, 121-color RGBA video engine, 2-channel audio subsystem, MOS 6551 ACIA, and machine factories for Plus/4, C16, and C116.
- **Commodore 128 Architecture Plan** (`.plan/c128.md` & Phase 34 in `.plan/todo.md`): Detailed roadmap covering MOS 8502 CPU, Zilog Z80A core, MOS 8722 MMU, VDC 8563 80-column video controller, VIC-IIe, and machine factory.
- **MCP test automation tools** (#71): `test_sequence` (batch commands), `test_assert` (load+run+assertions), `test_diagnose` (watchpoint root cause analysis).
- **MCP `stop_on_brk`**: Flag on `run_cpu` and `test_assert` to halt before executing BRK instruction.
- **MCP `run_until` precision**: Per-step condition checking by default. `loose=true` for every-256-step performance mode.
- **45GS02 `setHypervisorMode()`**: Direct flag control for reset override.
- **CIA `ICR_SP` constant**: Serial port shift register flag ($08).

### Fixed
- **`mflash.prg` PRG header loading**: Stopped skipping the 2-byte load address header when loading `mflash.prg` into physical BRAM at `$050000`. The `HYPPO` hypervisor expects the 2-byte header to be present to correctly copy the program to RAM. Skipping it caused a 2-byte alignment shift that misaligned subroutines (such as `pushax` ending up at `$74B2` instead of `$74B4`), resulting in corrupted return addresses and crashes at `$03D3`.
- **`C64BankController` hypervisor condition**: Refined the `inHypervisor()` read condition in `C64BankController::ioRead()` to allow ROM reads at or above `$E000` (block 7) in hypervisor mode. This ensures the trampoline's `JMP ($FFF6)` fetch resolves to the KERNAL reset/boot vector rather than falling through to unmapped RAM.
- **I/O device clock ticking**: Corrected `schedulerStep` in `machine_mega65.cpp` to tick all I/O devices by the actual CPU instruction cycles (`cycles`) instead of a hardcoded `1` cycle. This keeps the VIC4/VIC3 raster line counters in sync with the CPU execution rate.
- **45GS02 E-flag stack wrapping**: In 8-bit stack mode (E flag set), `push8`/`pull8` incorrectly wrapped the stack pointer within the B (base page) register instead of the current stack page (SPH, set via TYS). This caused corrupted return addresses during HYPPO boot where B=$BF and SPH=$BE are intentionally different pages.
- **VIC3 shadowed F011 FDC range**: VIC3 claimed $D080-$D09F and returned $FF, blocking HYPPO's F011 FDC register polling at $D086. Narrowed VIC3 to $D0A0-$D0FF, leaving $D080-$D09F free for the FDC.
- **SD card command $53 (flash read)**: Was returning a hardcoded CSD identification response; real MEGA65 uses $53 as a sector read from flash. Sector 0 returns flash identification ($DE71=$01 for card presence check), non-zero sectors read from the mounted SD card image, enabling HYPPO to load C65 ROMs during boot.
- **Enhanced DMA option parsing**: Options with bit 7 clear ($0A=F018A, $0B=F018B, $06/$07=transparency) were not handled, causing the option parser to misalign job data. Added per-job megabyte options ($80/$81) and per-job F018A revision flag.
- **F018B DMA: CPU halts permanently after DMA job** (fixes #45): The 45GS02 `haltLine` flag was latched on when the bus requested halt (DMA active) and never cleared when the bus released. CPU now re-checks bus halt status each step and clears `haltLine` when DMA completes.
- **45GS02 BRK instruction**: BRK was a no-op that set `haltLine`, halting the CPU. Now properly implemented as a software interrupt: pushes PC+2 and flags (with B flag set), vectors through $FFFE/$FFFF, sets I flag and clears D flag.
- **`isProgramEnd` false positives during DMA**: Removed bus halt check from `isProgramEnd`; `haltLine` alone is sufficient since the scheduler handles transient DMA halts without calling `step()`.
- **MCP `step_cpu` tool**: Now uses `schedulerStep` when available, ensuring DMA ticks are processed during stepping (matching CLI and GUI behavior).
- **Physical bus routing for 32-bit addressing**: The 45GS02's `write8_phys`/`read8_phys` routed through MapMmu, which masked 28-bit addresses to 16 bits. HYPPO's flash read loop (`STA [$18],Z` writing to physical `$0005_8000+`) was truncated to `$8000`, overwriting hypervisor RAM. Now routes directly to SparseMemoryBus via `IMapController::getPhysBus()`.
- **DMA bus clobbered by ioWrite**: The F018B DMA device's `m_bus` was overwritten on every register write, replacing the physical bus (set via `setDmaBus`) with the MapMmu. 28-bit DMA addresses were truncated to 16 bits.
- **DMA megabyte option zero value**: Enhanced DMA option `$80 $00` (srcMB=0) was treated as "not set" because zero is falsy. Added explicit `srcMBset`/`dstMBset` flags. Chained jobs now inherit megabyte settings.
- **C65 ROM banking via $D030**: Added all four ROM banking regions (ROM8/ROMA/ROMC/ROME) using ioRead interception instead of SparseMemoryBus overlays. Overlays were permanently removed when CPU port changed HIRAM. The MEGA65 KERNAL reset at `$E4B8` sets `$D030=$20` (ROMC) and jumps to `$C800` — the MEGA65 extended KERNAL.
- **BRK with uninitialized IRQ vector** (fixes #51): BRK now properly detected as program end when IRQ vector ($FFFE/$FFFF) is `$0000` or `$FFFF`, preventing infinite BRK loops on rawMega65.
- **Hypervisor RAM as physical bus region**: m_hyperRam registered as writable region on SparseMemoryBus at $FFF8000. DMA writes to $FFF8000+ update m_hyperRam directly, keeping CPU overlay and DMA in sync. Fixes longpeek and task_set_pc_to_reset_vector.
- **isProgramEnd skips hypervisor mode**: Never treat hypervisor execution as program end. Also improved RTS empty-stack check to skip when IRQ vector is set (full machine with ROM).
- **Hypervisor RAM restore after mflash**: Workaround for HICKUP.M65/mflash.prg version mismatch. Detects mflash→HYPPO return and restores zeroed hypervisor RAM region.
- **Keyboard buffer $D610**: Write-to-clear semantics. mflash's keyboard flush loop wrote then read $D610, getting back the non-zero value it wrote, causing infinite loop.
- **F011 FDC stubs ($D080-$D09F)**: Status A ($D082) now returns 0 (not busy) instead of $FF. mflash polled $D082 bit 7 and hung when it read $FF (always busy).
- **MAP upper-32K blocked in hypervisor mode**: MAP instruction offset/enable changes for $8000-$FFFF are blocked in hypervisor mode, matching xemu/real hardware. Only megabyte selection allowed.
- **Hypervisor RAM restore after mflash**: Workaround for HICKUP.M65/mflash.prg version mismatch. Detects mflash→HYPPO return and restores zeroed hypervisor RAM region.
- **45GS02 Y register corruption in hypervisor transitions**: Y register was always saved as 0 in `enterHypervisor()` and never restored in `exitHypervisor()`. SYSCALL traps and other hypervisor transitions would corrupt Y, breaking loop control variables and array indices. Now properly saves actual Y value on entry and restores it on exit.
- **45GS02 infinite loops on repeating 0x42 instruction prefixes**: Unbounded prefix parsing loops in `step()`, `disassembleOne()`, and `disassembleEntry()` could hang indefinitely on code with repeating `0x42` bytes (common in compiler-generated binaries, padding, and data sections). Added `MAX_PREFIXES = 16` iteration limit to all three loops, preventing hangs while preserving correct instruction decoding.
- **Disassembler incomplete 32-bit indirect opcode coverage**: `isInfiniteLoop()` and related analysis functions only checked 3 of 8 valid 32-bit indirect addressing opcodes (`0x12`, `0x92`, `0xB2`), missing `0x32`, `0x52`, `0x72`, `0xD2`, `0xF2`. Now checks all 8 opcodes, matching the instruction executor and enabling correct program analysis.
- **PRG loader diagnostic logging**: Added logging to display load address range for all PRG files loaded (format: `"Loaded PRG ($2000-$22C1) 706 bytes"`). Helps debug address conflicts, truncation issues, and data section presence verification.

### Added
- **MCP `run_until` tool**: Run the CPU until a condition expression becomes true, with configurable report output (regs, disasm, stack, mem). Supports compound conditions with `&&`, `||`.
- **Expression evaluator logical operators**: Added `&&` (logical AND) and `||` (logical OR) at lowest precedence.
- **HDOS trap virtualization framework**: HypervisorRegs intercepts trap 0 (DOS) from user mode, checks function code from A register, and can service requests from host filesystem. Initial stubs for get_drive_info, set_filename, find_file, chdir, cdrootdir, closeall.
- **MEGA65 JSON machine descriptor** (`machines/mega65.json`): All ROM paths, BRAM files, SD card paths, I/O defaults defined in JSON. Factory reads config at startup.
- **JsonMachineLoader SparseMemoryBus support**: Bus type field selects FlatMemoryBus or SparseMemoryBus.
- **MCP `load_image` tool address range display**: Enhanced to show complete address information when loading programs. Output format: `"Loaded '<path>' ($<start>-$<end>) <count> bytes"`. Provides consistent visibility across CLI, GUI, and MCP frontends.

### Changed
- **Version tracking**: Single source of truth in `VERSION` file; Makefile reads it to generate `version.h`. Version format changed from `MAJOR.MINOR.PATCH-GITHASH` to `MAJOR.MINOR.PATCH.GITHASH`.

## [0.3.2] - 2026-05-28

### Added
- **CBM Disk Image Format Support** (`src/plugins/cbm-loader/`):
    - D71 (1571 double-sided, 70 tracks, 349,696 bytes)
    - D80 (8050, 77 tracks, 533,248 bytes)
    - D81 (1581, 80 tracks, 819,200 bytes — used by MEGA65)
    - D82 (8250 double-sided, 154 tracks, 1,066,496 bytes)
    - All formats support error-info variants (appended per-sector error bytes)
    - `CbmSectorDisk` base class with geometry-driven shared logic for directory parsing, file chain reading, disk name/ID extraction, and BAM-based free block counting
    - `DiskImageLoader` now dispatches `.d71`, `.d80`, `.d81`, `.d82` extensions
    - 10 new unit tests: format open/read, geometry validation, size rejection, extension dispatch
- **MCP `diff_file` Tool** (`src/mcp/main/main.cpp`):
    - Compare two binary files byte-by-byte
    - Summary: file sizes, changed byte count/percentage, region count
    - 6502 vector table comparison (NMI, RESET, IRQ) with change detection
    - Per-region hex dump with configurable context bytes
    - Optional symbol annotations via `machine_id` (nearest label + offset)
- **MCP Snapshot Tools** (`src/mcp/main/main.cpp`):
    - `snapshot_save`: Capture named snapshot of CPU registers and memory (configurable range)
    - `snapshot_diff`: Compare two snapshots — shows register changes and memory diff regions with symbol annotations
    - `snapshot_list`: List all saved snapshots for a machine instance
    - `snapshot_delete`: Remove a snapshot (or all with `"*"`)
- **MCP `analyze_routine` Tool** (`src/mcp/main/main.cpp`):
    - Control-flow walking disassembler from an entry point
    - Follows branches (both paths), unconditional jumps; stops at RTS/RTI/BRK
    - Detects loops (backward branches), subroutine calls (JSR with dedup + count)
    - Identifies I/O accesses ($D000-$DFFF) as read/write with symbol annotations
    - Reports indirect jumps (JMP ($xxxx)) as unresolvable exit points
    - `recursive` mode: follows into JSR targets to analyze subroutine internals
    - Reports max call depth (deepest JSR nesting level)
    - Configurable max_instructions limit (default 200, max 5000)
- **MCP `generate_tests` Tool** (`src/mcp/main/main.cpp`):
    - Automated test vector generation for 6502 routines
    - Runs a routine with all combinations of input register values
    - Captures output registers after routine returns (RTS/RTI/BRK detection via call-depth tracking)
    - Saves/restores full machine state between test runs
    - Configurable: input/output registers, test values, max steps per run
    - Handles nested JSR calls (tracks call depth, only stops at outermost return)
    - Outputs formatted table with input→output mappings, step count, completion status
- **MCP `record_audio` Tool** (`src/mcp/main/main.cpp`):
    - Run the CPU while recording audio output to a 16-bit PCM WAV file
    - Auto-detects audio device (SID, VIC-I, POKEY) via `IAudioOutput` interface
    - Supports mono (single SID/VIC) and stereo (dual SID / SidPair)
    - Configurable duration (default 1s, max 60s)
    - Periodic sample pulling during CPU execution to avoid ring buffer overflow
- **MCP `load_sid` Tool** (`src/mcp/main/main.cpp`):
    - Load PSID/RSID (.sid) files from the HVSC collection
    - Parses v1/v2 headers: title, author, copyright, load/init/play addresses, song count
    - Loads SID data into machine memory at the correct address
    - Calls init routine with selected subtune in accumulator
    - Installs play loop at $0002 for use with `record_audio`
    - Supports subtune selection (1-based, defaults to startSong from header)
- **Time-Travel Debugging** (`src/libdebug/main/trace_buffer.h/cpp`):
    - `TraceEntry` extended with `memWrites` field recording (addr, old_value) for each bus write
    - `TraceBuffer::reverseStep()` pops the last entry, undoes memory writes in reverse, restores registers
    - `DebugContext::reverseStep()` convenience method
    - `CircularBuffer::popBack()` and `back()` methods added
    - MCP `reverse_step` tool: reverse N instructions with register display
    - MCP `undo_info` tool: buffer size, capacity, memory estimate
    - CLI `backstep` / `bs` command for interactive reverse stepping
    - Tool count: 51 → 62
- **I/O Register Watch Pane** (`src/gui/main/register_watch_pane.h/cpp`):
    - New "I/O Watch" tab in the GUI notebook
    - wxGrid showing all registers for the selected device: Address, Name, Hex, Binary, Decoded
    - Bit-field decoding via new `BitField` struct in `DeviceRegister` (device_info.h)
    - Change highlighting: cells turn yellow when values change between refreshes
    - Device selector dropdown, refreshes only when visible (30 FPS timer)
    - VIC-II registers annotated with bit fields: SCR1 (YSCROLL/RSEL/DEN/BMM/ECM/RST8), SCR2 (XSCROLL/CSEL/MCM), VMEM (CB/VM), IRQ, IRQEN
- **GUI Back Step & Trace Pane** (`src/gui/main/main.cpp`, `trace_pane.h/cpp`):
    - "Back Step" toolbar button (back arrow icon) and menu item (Shift+F11)
    - Calls `DebugContext::reverseStep()` and refreshes all panes
    - New "Trace" notebook tab showing instruction trace buffer as a list
    - Columns: #, PC, Instruction, A, X, Y, SP
    - Right-click "Rewind to here" context menu: repeatedly reverse-steps until the selected trace entry is reached
    - Status bar shows rewind progress
- **GDB Remote Serial Protocol Server** (`src/cli/main/gdb_server.h/cpp`):
    - TCP listener on configurable port (`--gdb-port <port>` CLI flag)
    - Full RSP packet framing with checksums and ACK/NAK
    - Register read/write (`g`/`G`) with 6502 register mapping (A, X, Y, SP, PC, P)
    - Memory read/write (`m`/`M`) via `peek8`/`write8`
    - Single step (`s`) and continue with async interrupt (`c` + Ctrl+C detection)
    - Software breakpoints (`Z0`/`z0`) via `BreakpointList`
    - Query support (`qSupported`, `qAttached`, thread info)
    - Detach (`D`) and kill (`k`) commands
    - Runs in background thread, coexists with CLI
    - 12 Python integration tests (`make test-gdb`)

### Fixed
- **D64 getDiskName()**: Read disk name from wrong sector (18/1 directory instead of 18/0 BAM). Fixed to use geometry-defined header sector.
- **D64 getFreeBlocks()**: BAM entry offset was off by 4 bytes (read from sector start instead of skipping the 4-byte header). Fixed via configurable `bamEntryOffset` in geometry.
- **D64 readFile()**: Removed leftover `std::cerr` debug statements.

## [0.3.0] - 2026-05-19

### Added
- **VIC-III (CSG 4567) Implementation** (`src/plugins/devices/vic3/`):
    - 256-color palette ($D100-$D3FF: R, G, B channels)
    - $D030 banking register (CRAM2K, EXTSYNC, PAL, ROM8/A/C/E, CROM9)
    - $D031 mode control (H640, FAST, ATTR, BPM, V400, H1280, MONO, INT)
    - 80-column text mode (H640 bit) with half-width character cells
    - Bitplane mode (BPM) with up to 8 planes, complement flags, X/Y offsets
    - Extended attributes (ATTR) with 8-bit colour register access
    - Bitplane enable ($D032), addresses ($D033-$D03A), DAT ports ($D040-$D047)
    - Personality lock: C64 mode delegates to VIC-II, C65 mode uses VIC-III
    - Plugin registered as device type "4567"
- **VIC-IV Full Colour Mode (FCM)**:
    - 8×8 character cells with 64 bytes of pixel data (one byte per pixel = palette index)
    - FCLRLO ($D054.1): FCM for character numbers ≤ $FF
    - FCLRHI ($D054.2): FCM for character numbers > $FF
    - CHR16 ($D054.0): 16-bit character numbers from screen RAM
    - Pixel value $FF selects foreground colour from colour RAM
    - $D054 bit constants (CHR16, FCLRLO, FCLRHI, SPRH640, VFAST, PALEMU, ALPHEN)
- **VIC-IV Nibble-Colour Mode (NCM)**:
    - 4 bits per pixel, 16-pixel-wide characters (2 pixels per byte)
    - Lower 4 bits from character data nibble, upper 4 from colour RAM
    - Nibble $F selects full colour RAM value as palette index; $0 = background
    - Per-character selection via colour RAM bit 3 when CHR16 enabled
    - Shares 64-byte character data format with FCM
- **VIC-IV Variable Display Geometry**:
    - $D05E (CHRCOUNT): configurable characters per row (0 = default 40/80)
    - $D07B (DISPROWS): configurable text rows (0 = default 25)
    - $D058-$D059 (LINESTEP): bytes between screen RAM rows (16-bit, 0 = auto)
    - Enables non-contiguous screen RAM layouts
- **VIC-IV Sprite Extensions**:
    - Extended height ($D055 SPRHGTEN per-sprite, $D056 SPRHGHT 0-255px)
    - 16-colour sprites ($D06B SPR16EN): 4 bits/pixel, color = sprite# × 16 + nibble, nibble 0 = transparent
    - 64-pixel wide mode ($D057 SPRX64EN): 8 bytes per row
    - Sprite pointer relocation ($D06C-$D06E SPRPTRADR, 24-bit base)
    - 16-bit sprite pointers ($D06E.7 SPRPTR16)
    - Sprite Y MSBs ($D077 SPRYMSBS): 9-bit Y positioning
- **VIC-IV Display Geometry Registers**:
    - $D048-$D049 (TBDRPOS): top border position (12-bit)
    - $D04A-$D04B (BBDRPOS): bottom border position (12-bit)
    - $D04C-$D04D (TEXTXPOS): text X position (12-bit)
    - $D04E-$D04F (TEXTYPOS): text Y position (12-bit)
    - $D05C-$D05D (SDBDRWD): side border width
- **VIC-IV Palette Banks** ($D070):
    - SPRPALSEL, BTPALSEL, ABTPALSEL, MAPEDPAL (2 bits each)
- **VIC-IV System Flags**:
    - $D054.5 (VFAST): 40 MHz CPU mode
    - $D06F.7 (PALNTSC): PAL/NTSC timing selection
- **VIC-IV 16-Colour Bitplanes** ($D071 BP16ENS):
    - Pairs of bitplanes form 4-bit colour nibbles instead of individual bits
- **MEGA65 Machine Factory**: VIC4 now receives char ROM and colour RAM wiring, fixing C64-mode text rendering
- **MEGA65 Boot Support**: Machine now boots to C64 KERNAL reset vector ($E4B8) and executes MEGA65 KEY unlock sequence, VIC-III banking, and INTERFACE ROM transition
- **Hypervisor Mode** (`src/plugins/45gs02/main/cpu45gs02.cpp`):
    - `enterHypervisor(trapAddr)`: saves full CPU state (A/X/Y/Z/B/SP/P/PC) and MAP state into virtualisation control registers, switches to hypervisor mode with stack at $BE00 and base page at $BF00
    - `exitHypervisor()`: restores saved CPU and MAP state, returns to user mode
    - On reset with HYPPO ROM present, CPU enters hypervisor at $8100 instead of reading the standard reset vector
    - Hypervisor mode maps $8000-$BFFF to HYPPO ROM (reads from ROM, writes ignored)
- **Hypervisor Virtualisation Registers** (`src/plugins/devices/hypervisor/main/hypervisor_regs.cpp`):
    - New `HypervisorRegs` IOHandler at $D640-$D67F (64 bytes)
    - In user mode: writes trigger SYSCALL traps (entry point = $8000 + offset*4)
    - In hypervisor mode: read/write access to saved CPU state (A, X, Z, B, SP, P, PC, MAP state, port $00/$01, VIC mode)
    - $D67F write (ENTEREXIT) exits hypervisor mode
- **HYPPO ROM Loading** (`src/plugins/machines/mega65/main/machine_mega65.cpp`):
    - Searches for 16KB `HICKUP.M65` in `roms/mega65/`, current directory, and `~/.local/share/xemu-lgb/mega65/`
    - Falls back to standard C64 reset vector if not found
- **F018B DMA `getDeviceInfo()`**: Register descriptions (ADDRLSB, ADDRMSB, ADDRBANK, EXECUTE, ADDRMB, ETRIGGER) and runtime state (list address, active flag, enhanced mode, job count)

### Fixed
- **MEGA65 ROM offset mapping**: C64 compatibility regions (BASIC, KERNAL, Char ROM) were loaded from wrong offsets in the 128KB ROM file. Corrected per MEGA65 Book Appendix J (C65 Compatibility ROM Layout): BASIC at file $A000, KERNAL at $E000, Char ROM at $D000.
- **MEGA65 onReset callback**: Machine factory did not set `onReset`, so the CPU was never reset after bus wiring. PC stayed at $0000 instead of reading the reset vector. Added reset callback matching JSON loader pattern.
- **MCP server onReset**: `createMachineInstance()` did not call `onReset` after setup, leaving newly created machines with PC=$0000. Now calls `onReset` after wiring, matching CLI behavior.
- **F018B DMA overlapping copy**: `doCopy()` now detects overlapping source/destination regions and copies backward when destination falls within the source range, preventing data corruption during self-overlapping DMA transfers.

### Changed
- **VIC-IV now extends VIC-III** (`VIC2 → VIC3 → VIC4`): Palette, personality lock, and VIC-III register handling moved from VIC4 into VIC3. VIC4 retains only VIC-IV specific registers ($D048-$D07F), 32KB internal colour RAM, and MEGA65-specific rendering. Net reduction of 133 lines.

### Fixed
- **VIC-IV register address mapping**: Screen RAM pointer was incorrectly mapped to $D04C-$D04F (TEXTXPOS). Fixed to $D060-$D063 (SCRNPTR, 28-bit). Character set pointer fixed from $D050-$D053 to $D068-$D06A (CHARPTR, 24-bit). Colour RAM pointer added at $D064-$D065 (COLPTR).

## [0.2.1] - 2026-05-18

### Added
- **Code Coverage**: `make coverage` target using gcov instrumentation with optional lcov HTML reports.
- **175 New Unit Tests** (309 → 484 total):
    - `test_stack_trace`: Push/pop, recent ordering, clear, type name strings.
    - `test_breakpoint_list`: Exec/read/write watchpoints, enable/disable, conditions, hit counts.
    - `test_source_map`: KickAssembler list parsing, address lookup, missing files, malformed input.
    - `test_tap_parser`: TAP load/save, normal and long pulse decoding, recording roundtrip.
    - `test_mega65_math`: Multiply, divide, divide-by-zero, RNG advancement, reset, out-of-range.
    - `test_datasette`: Mount, play/stop/rewind, recording, signal line wiring, end-of-tape.
    - `test_crtc6545`: Register select/write, read-only registers, counter advancement, reset.
    - `test_sim_config`: Missing config defaults.
    - `test_expression_evaluator`: Condition evaluation, char escapes, error paths (91% → 98%).
    - `test_toolchain`: Named assemblers, getAssemblerNames, resolveAssembler 3-level precedence (53% → 98%).
    - `test_cli`: Registers, memory dump/fill/copy/swap, step, disasm, breakpoints, watchpoints, symbols, search, stack, save, config, inline assemble-execute, no-machine error paths (22% → 61%).
    - `test_cpu45gs02`: Register access (inc. Q), reset, LDA/LDX/LDY/LDZ, stores, transfers, INC/DEC, JMP, JSR/RTS, flags, ADC/SBC, PHA/PLA (10% → 16%).
    - `test_vic2_unit`: Registers, raster counter/IRQ, rendering (all 5 video modes), sprites (Y-expansion), banking, char ROM shadow, device info, logger (48% → 99.7%).
    - `test_vic3`: Registers, palette, locked/unlocked state, 80-col rendering, bitplane rendering, complement flags, DAT ports, ATTR mode, VIC-II backward compat (new, 98.9%).
    - `test_vic4`: Locked/unlocked rendering, tick, register accessors, FCM basic/CHR16/$FF substitution/FCLRLO selection (new + expanded).
    - `test_virtual_iec_unit`: Initial state, readPort, writePort ATN, reset, mount/eject/status, LED activity, device info (14% → 24%).

### Fixed
- **ImportResult ODR violation**: `vice_importer` and `mega65_importer` both defined `struct ImportResult` at global scope with different member layouts (swapped `string`/`vector` fields). This caused a double-free crash when building at `-O0`. Fixed by moving each struct into its respective namespace.

### Changed
- `make clean` now removes coverage artifacts (`.gcno`, `.gcda`, `coverage/`).

## [0.2.0] - 2026-05-14

### Added
- **MEGA65 Phase 21 Completion**:
    - **Machine Factory**: Implemented `Mega65MachineFactory` for the full "mega65" machine preset.
    - **ROM Loading**: Integrated automatic loading of `mega65.rom` (128KB) into physical Banks 2-3 with write protection.
    - **Device Registration**: Wired and registered all core MEGA65 devices: F018B DMA, Math Accelerator, Hyper Serial, and Exit Trap.
    - **Integration Testing**: Added `test_mega65_integration.cpp` verifying 28-bit bus wiring, MMU translation, and I/O personality switching.
    - **MEGA65 Phase 24 (ROM Importer)**:
        - New plugin: `lib/mmemu-plugin-mega65-importer.so`.
        - Automatically discovers MEGA65 ROMs in standard `xemu-xmega65` installation paths across Linux, macOS, and Windows.
        - Added "Manual Selection..." in the GUI to allow users to browse for their `MEGA65.ROM` file.
        - CLI command `importmega65` and MCP tool `import_mega65_roms` for scriptable setup.
        - Namespaced existing `viceImporter` to prevent symbol collisions during static linking in tests.
    - **Build System Refactor**:
 Moved plugin entry points (`mmemuPluginInit`) to separate `plugin_init.cpp` files for Exit Trap, DMA, and Math Unit to prevent linker collisions in test binaries.
- **45GS02 CPU Enhancements**:
    - **Quad immediate modes**: LDQ/ADCQ/SBCQ/CMPQ/ANDQ/ORAQ/EORQ #imm32 now execute (previously halted).
    - **Decimal mode (BCD)**: ADC/SBC now handle FLAG_D correctly via doAdc8/doSbc8 helpers.
    - **Full disassembly**: All opcodes including quad prefix (#imm32 shown as 8-digit hex).
- **28-bit Symbol Table Display**: CLI and GUI adapt address width based on bus (4 digits for 16-bit, 7 for 28-bit) across sym list, memory dump, disasm, and search results.
- **Build System**:
    - Added `make cppcheck` target for static analysis of the codebase.
    - Fixed several One Definition Rule (ODR) violations in test suites by using anonymous namespaces for mock classes.
- **Version string**: Build system generates `version.h` with git hash.

### Changed
- Suppressed "Registering machine:" and plugin load messages to spdlog debug level.
- Refactored all inline 8-bit ADC/SBC to shared doAdc8/doSbc8 helpers (decimal-aware).

### Fixed
- MAP instruction enable bit encoding (was swapped between lower/upper halves).
- EOM incorrectly clearing MAP state.
- GUI plugin pane manager segfault on window destroy in test environment.

## [0.1.2-dev] - 2026-05-09

### Added
- **Pluggable Assembler Infrastructure**:
    - **SimConfig** class loads tool configuration from `config.json` (with search in standard paths)
    - **ToolchainRegistry** extended with name-based assembler registration
    - **resolveAssembler()** function with 3-level precedence: runtime override → machine-preferred → ISA-default
    - **MachineDescriptor** now includes `preferredAssembler` field (loaded from machine JSON)
- **CA45 Assembler Backend**:
    - Integrated CA45 assembler for 45GS02/MEGA65 as pluggable backend
    - Auto-configured via SimConfig tool settings
    - Registered in 45GS02 plugin
- **MCP Server Assembler Tools**:
    - `set_assembler` — Override assembler for a specific machine at runtime
    - `get_assembler` — Query current assembler for a machine
    - Enhanced `asm` tool with fallback from line-by-line to file-based assembly modes
- **MCP Multi-Instance Machine Management**:
    - `list_instances` — List all running machine instances with their type and display name
    - `destroy_machine` — Close and release a machine instance by instance ID
- **Previous MCP Enhancements** (from earlier 0.8.1 work):
    - Code generation tools with error diagnostics
    - Search navigation tools for memory pattern navigation
    - MEGA65-specific address translation and I/O personality control
    - Trace buffer integration

### Changed
- **Multi-Instance Machine Support**: `create_machine` refactored for independent instances
  - `machine_id` parameter renamed to `machine_type` (the registry type: "c64", "rawMega65", etc.)
  - `machine_id` now an optional instance name; auto-generated as `<type>_<n>` if omitted
  - Enables multiple independent instances of the same machine type (e.g., "c64_1", "c64_2")
- **Assembler Handling**: Moved from ISA-only default to configurable per-machine selection
- **MCP Tool Count**: 40 → 53 → 55 tools (multi-instance support adds 2 new tools)

### Technical Details
- **SimConfig**: Searches `./config.json` then standard data paths for tool configuration
- **ToolchainRegistry**: Now supports both ISA-based and name-based assembler factories
- **MachineState (MCP)**: Added `IAssembler* assem` field; global `g_assemblerOverrides` map for per-machine runtime selection

## [0.1.1-dev] - 2026-05-07

### Added
- **Phase 19: Sparse Memory and Memory Management Unit (MEGA65)**:
    - **SparseMemoryBus**: 28-bit address space with 4KB lazy-allocated pages for efficient MEGA65 memory management.
    - Pre-mapped ROM regions for KERNAL, BASIC, and Character ROM with configurable overlays.
    - Snapshot serialization support for sparse memory format.
    - **MapMmu**: Pure address translator implementing MEGA65 memory mapping (MAP instruction support).
    - Full support for memory region translation with snapshot persistence.
    - Unit tests validating both `SparseMemoryBus` and `MapMmu` functionality.
- **Phase 21: MEGA65 Machine Factory (In Progress)**:
    - Wire `MapMmu` as CPU's bus pointer for transparent address translation.
    - Integration with 45GS02 CPU for MAP instruction support.
    - Foundation for ROM loading and I/O personality switching.

### Changed
- **Memory Architecture**: Moved from flat 16-bit memory model to sparse 28-bit addressing for MEGA65 support.

## [0.7.0-dev] - 2026-04-25

### Added
- **Installation Infrastructure**:
    - New `install-local.sh` and `install-system.sh` scripts in `tools/` for easy deployment to `~/.local` or `/usr/local`.
    - **Man Page Generation**: Added a `make man` target using `pandoc` to convert Markdown documentation into system man pages (installed to Section 1 for binaries and Section 7 for plugins/concepts).
- **Resource Discovery System (`PathUtil`)**:
    - Centralized path resolution for plugins, machine configurations, and ROM images.
    - Automatic search in standard locations: `./`, `~/.local/share/mmsim/`, and `/usr/local/share/mmsim/`.
    - Plugins are now automatically discovered in `~/.local/lib/mmsim/plugins` and `/usr/local/lib/mmsim/plugins`.
- **45GS02 CPU Implementation** (Phase 18):
    - Initial implementation of the MEGA65 45GS02 CPU core in `src/plugins/45gs02/`.
    - Support for 65CE02 extensions: `TAZ`, `TZA`, `TAB`, `TBA`, `PHZ`, `PLZ`, `INW`, `DEW`, `ASW`, `ROW`, `PHW`, `BSR`, `RTN`.
    - Support for MEGA65 specifics: `NEG`, `MAP`, `EOM`.
    - Implemented **Quad (Q) pseudo-register** (A+X+Y+Z) and associated 32-bit operations:
        - `LDQ`, `STQ` (Zero Page, Absolute, and 32-bit Indirect addressing).
        - `ADCQ`, `SBCQ`, `CMPQ`, `ANDQ`, `ORQ`, `EORQ`.
        - `ASLQ`, `LSRQ`, `ROLQ`, `RORQ`.
    - Enhanced disassembler with support for all Quad instructions.
    - Integrated `translate()` logic for memory mapping (4-slot MMU).
    - Support for the `B` (Base Page) register in zero-page addressing modes.
    - Hypervisor exit trap support (triggered at `$D6CF`).
- **45GS02 Validation Suite**:
    - Automated cross-validation of the `mmsim` 45GS02 core against the reference `xemu-xmega65` emulator.
    - Test cases for arithmetic, transfers, and advanced CPU features.
    - **Note**: Running these tests may trigger a GUI dialog from `xemu-xmega65` even in headless mode on some systems.
- **IEC Bus Enhancements**:
    - Added comprehensive tests for IEC serial bus communication and `.d64` disk image handling.
- **`rawMega65` Machine Preset**:
    - A minimal machine target for testing the 45GS02 CPU without full MEGA65 chipset complexity.

### Changed
- **Pathing**: Updated `xmega65` path configuration in validation scripts to be less user-specific, improving portability.

### Fixed
- **CLI Cleanup**: Minor code cleanups in `cli_interpreter.cpp` to use modern C++17 `if` with initializer and removed redundant code.

## [0.6.0-dev] - 2026-04-11

### Added
- **Engineering Calculator** (GUI):
    - Pop-up modal calculator accessible via **Tools > Calculator** (**Ctrl-Shift-C**).
    - **28-Button Dynamic Layout**: Key labels and functions adapt automatically based on the selected numerical base.
    - Supports **Floating Point** and **Integer** modes.
    - Supports **Hex**, **Decimal**, **Binary**, and **Octal** bases with automatic formatting.
    - Features **8 persistent memory slots** (`Rcl0`-`Rcl7`) and an `Ans` button for result recall.
    - **Direct Keyboard Entry**: The display field is editable, allowing manual typing of complex expressions.
    - Comprehensive function support: `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `sqrt`, `log`, `exp`, `abs`, `^`, `<<`, `>>`, and bitwise complements.
- **Enhanced Expression Evaluator**:
    - Refactored `ExpressionEvaluator` to use `double` precision for all internal math.
    - Added support for bitwise shift operators (`<<`, `>>`).
    - Added support for power operator (`^`).
    - Integrated library of math functions: `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `sqrt`, `log` (log10), `exp`, `abs`, and `between(n, val, delta)`.
    - Added `defaultBase` support to allow parsing literals without prefixes (e.g., `ffd2` in hex mode).

### Fixed
- **Expression Parsing**: Resolved issue where hex literals like `ffd2` were rejected in Hex mode because they were interpreted as invalid decimals. The evaluator now respects the context-provided default base.
- **UI Layout**: Fixed status line overflow in the calculator dialog by expanding the minimum width and optimizing sizer alignment.

## [0.5.0-dev] - 2026-04-09

### Added
- **Virtual IEC Bus Device** (`src/plugins/devices/virtual_iec/`):
    - `VirtualIECBus` class implementing Level 2 (protocol-level) IEC serial bus emulation.
    - State machine: `IDLE → ATTENTION → ADDRESSING → ACKNOWLEDGE` with correct ATN/CLK/DATA open-collector semantics.
    - Implements `IPortDevice` for direct attachment to CIA #2 Port A (C64) or VIA #2 (VIC-20).
    - `IOHandler` interface satisfied: `tick()`, `reset()`, `mountDisk()`, `ejectDisk()`.
    - Plugin entry point (`plugin_init.cpp`) and `.so` build target (`mmemu-plugin-virtual-iec.so`).
    - JSON machine-loader wiring via new `iecWiring` section in machine specs.
    - Unit test `virtual_iec_handshake` verifying ATN detection and DATA acknowledge within a single tick.
- **`IOHandler` base class**: Added default `mountDisk(int, const std::string&)` and `ejectDisk(int)` virtual methods so plugins exposing disk management don't need to inherit a separate interface.
- **Build system**: `virtual_iec.o` added to `ALL_PLUGIN_OBJS`; `test_virtual_iec.cpp` added to `TEST_SRCS`; test count grows to 162.

### Fixed
- **`VirtualIECBus::tick()` timer reset bug**: Transitioning IDLE→ATTENTION previously reset `m_stateTimer` *after* the tick's cycles had been accumulated, making it impossible for the ATTENTION threshold to be satisfied in the same tick as ATN detection. Fixed by preserving the accumulated cycle count across the transition and processing up to two state changes per tick.
- **Stale-artifact vtable crash**: Adding virtual methods to `IOHandler` without a full rebuild caused a vtable layout mismatch between the statically-linked test binary and the dynamically-loaded `.so` plugins, crashing `c64_tape_load` with `basic_string: construction from null`. Resolved by ensuring all artifacts are rebuilt consistently.

## [0.4.0-dev] - 2026-04-08

### Added
- **Advanced Expression Evaluator**:
    - Support for high byte (`<`) and low byte (`>`) unary operators.
    - Support for logical negation (`!`).
    - Support for multiplication (`*`), division (`/`), and modulus (`%`).
    - Support for comparison operators (`==`, `!=`, `<`, `>`, `<=`, `>=`).
    - Support for parentheses `( )` to control evaluation order and precedence.
    - Support for character literals (e.g., `'a'`, `'\n'`) returning ASCII values.
    - Disambiguation between modulus `%` and binary literal prefix.
- **Enhanced Debugger GUI**:
    - **DisasmPane Context Menu**: Added a comprehensive right-click menu for breakpoint management, navigation (Go to Address/PC, Follow Operand, Set PC, Go up stack frame), and clipboard operations (Copy Address/Disassembly).
    - **Conditional Breakpoints**: Integrated condition support into the Breakpoint Pane, allowing users to set and edit expressions that must be non-zero to trigger a break.
    - **Breakpoint Management**: Added right-click menu to Breakpoint Pane for toggling, editing conditions, and clearing hit counts.
    - **Memory Sync**: "Show address in memory pane" feature to instantly jump the primary memory view to a specific address from the disassembler.
- **Improved Symbol Support**:
    - Enhanced address-entry dialogs and `Ctrl-G` to resolve machine symbols and complex expressions (e.g., `CHROUT`, `start + 5`).

### Changed
- **UI Refactoring**: Replaced magic numbers in GUI event handlers with structured enums for better maintainability.
- **Expression Parsing**: Enforced strict rules for literal prefixes (`$`, `%`) to prevent ambiguity with whitespace.

## [0.3.0-dev] - 2026-04-07

### Added
- **Enhanced Symbol Table Management**:
    - CLI: Added `sym` command with `add`, `del`, `list`, `search`, `load`, and `clear` subcommands.
    - GUI: Integrated a new **Symbols** pane with real-time search, manual management, and double-click navigation.
    - MCP: Added `list_symbols`, `add_symbol`, `remove_symbol`, `load_symbols`, and `clear_symbols` tools.
    - Support for multiple `.sym` file formats (`label = value` or `label value`).
- **Core Expression Evaluator**:
    - Implemented a robust recursive-descent parser for addresses and values.
    - Supported formats: Hex (`$prefix` or `0x`), Binary (`%prefix`), and Decimal.
    - Integrated support for using symbols and CPU registers (e.g., `PC + 5`, `start_addr`) in expressions.
    - Integrated the evaluator into all address-taking CLI commands, GUI dialogs, and MCP tools.
- **Kernal Symbols & Monitoring**:
    - Added standard KERNAL symbol tables for C64, VIC-20, and PET machines.
    - Implemented auto-loading of these symbols upon machine creation via the new `symbolFiles` machine configuration field.
    - Added **Kernal Routine Monitoring**: Setting `log level kernal debug` now logs register states upon entry to Kernal routines and displays result states upon matching `RTS` exit.
- **Testing Expansion**:
    - Added 5 new test suites (totaling 153 passing tests) covering Expression Evaluation, Symbol Management, Kernal Autoloading, and C64 I/O logic.

### Fixed
- **Build System**: Fixed several Makefile syntax errors and redundant variable definitions.
- **Datasette/Tape Pane**: Fixed "No Datasette found" error by ensuring `Datasette` and other plugins correctly implement `setName()` and `name()` to match machine configurations.
- **C64 Logic**: Repaired severely broken bit-manipulation logic in the 6510 I/O port (`cpu6510.cpp`).
- **Stability**: Added null checks and move semantics to MCP machine management to prevent crashes and double-free errors.

## [0.2.0-dev] - 2026-04-07 (2)

### Added
- **CLI/MCP parity with GUI memory operations**:
    - CLI: Added `swap <addr1> <addr2> <len>` command to swap two equal-length memory regions.
    - CLI: Added `findnext` / `findprior` commands to navigate forward and backward through occurrences of the last `search`/`searcha` pattern (wraps around the full address space).
    - CLI: `search` and `searcha` now report **all** matches, save state for `findnext`/`findprior`, and use the bus address mask instead of the hardcoded `0x10000` range.
    - MCP: Added `swap_memory(machine_id, addr1, addr2, size)` tool, matching the GUI Swap Memory operation.

---

## [0.2.0-dev] - 2026-04-07

### Added
- **MemoryPane Enhancements**:
    - Added a context menu to `MemoryPane` for quick access to Fill, Copy, Swap, Go to Address, and Search Memory.
    - Implemented **Swap Memory** functionality (`ID_SWAP_MEM`) with a new `SwapMemoryDialog`.
    - Integrated Fill, Copy, and Swap operations into `MmemuFrame` and `MemoryPane`.
    - Added error handling (try-catch) to `CopyMemoryDialog` and `SwapMemoryDialog` for robust hex input validation.
    - Implemented **in-place editing** of memory cells by clicking on a hex value. Pressing **Return** commits the change, while **Escape** or losing focus cancels it.

## [0.2.0-dev] - 2026-04-05

### Added
- **C64 Video Color Update Test** (`src/plugins/devices/vic2/test/test_c64_video.cpp`): Added an integration test to verify that the C64 VIC-II chip correctly updates screen and border colors after simulating 5 million cycles, ensuring memory management and color rendering are accurate.
- **C64 Boot Screen Content Test** (`src/plugins/devices/vic2/test/test_c64_boot_screen.cpp`): Added a test to verify that the C64 boots correctly and displays non-space characters on the screen after initialization, indicating successful KERNAL ROM execution and screen memory updates.
- **`ExpressionEvaluator`** (`src/libdebug/main/expression_evaluator.h/cpp`): Stub condition evaluator used by `BreakpointList::checkExec/checkWrite/checkRead`; empty condition always matches.
- **CLI breakpoint/watchpoint commands** (`break`, `watch`, `delete`, `enable`, `disable`, `info breaks`) wired to `DebugContext::breakpoints()`.
- **`tests/test_breakpoints.cpp`**: Integration test exercising `create vic20` → assemble JMP loop → `break 0400` → `run 0400` → assert paused at correct PC.

### Changed
- **Test File Location Refactoring**: Moved various tests from the top-level `tests/` directory to their corresponding module-specific `src/plugins/test/<module>/` directories for better organization. Temporarily excluded problematic Atari-specific machine integration tests from the main test executable due to missing machine definitions.

### Fixed
- **Build System**:
    - Repaired corrupted `src/include/util/stb_image_write.h` which had invalid multi-line string literals and macros.
    - Fixed missing initializers for `SimPluginManifest` in multiple plugin initialization files to eliminate compiler warnings.
- `cli_interpreter.cpp`: Removed duplicate `info` and `break` else-if blocks that were unreachable dead code after the `eject` handler.
- `tests/test_plugin_extension.cpp`: Removed duplicate `int refresh;` field in local `TestCtx` struct (caused compile error).
- `tests/test_breakpoints.cpp`: Assembly line used label syntax (`loop: JMP loop`) unsupported by the mini-assembler; replaced with `JMP $0400`.

---

## [0.2.0-dev] - 2026-03-31

### Added
- **Atari 8-bit Video implementation (Phase 26)**:
    - **ANTIC DMA Engine**: Implemented display list interpretation, cycle-accurate timing (114 cycles/line, 262 lines/frame), LMS instruction, WSYNC, and NMI generation (VBI/DLI).
    - **GTIA Color and PMG**: Implemented color palette (256 colors), player-missile graphics positioning, collision detection, and console switches.
    - **POKEY Audio and IO**: Implemented 4-channel audio synthesis, polynomial-counter noise generators, frequency division, joined channels, 3 interval timers with IRQs, and skeletons for keyboard scanning and SIO.
    - Added dedicated documentation for each chip in `doc/README-ANTIC.md`, `doc/README-GTIA.md`, and `doc/README-POKEY.md`.

## [0.2.0-dev] - 2026-03-30

### Changed
- **Plugin ABI Stability (Phase 0.5)**:
    - Refactored `SimPluginHostAPI` to use stable C function pointers (`createCore`, `createDevice`, etc.) instead of passing C++ class pointers.
    - Updated `PluginLoader` to provide host-side wrappers for registry operations.
    - Updated all plugins to use the new host API, removing brittle registry singleton synchronization.
- **Resource Management (Phase 0.5)**:
    - Implemented RAII-based cleanup in `MachineDescriptor` via a new destructor that handles cpus, buses, I/O registry, and ROM buffers.
    - Updated `IORegistry` to support owned handlers, ensuring automatic deletion of machine-specific devices.
    - Added a `deleters` mechanism to `MachineDescriptor` for cleaning up generic machine-resident objects.
    - Fixed memory leaks in CLI, GUI, and integration tests by properly deleting machine instances on switch or shutdown.
- **Undefined Behavior (Phase 0.5)**:
    - Fixed potential undefined behavior in `FlatMemoryBus` address mask calculation for 32-bit address spaces.
- **Interface Segregation (Phase 0.5)**:
    - Refactored `ICore` into `ICpuRegs` (register access) and `ICpuDisasm` (disassembly) interfaces.
    - Refactored `IBus` to be leaner, segregating `ISnapshotable` (state management) and `IBusWriteLog` (write logging) interfaces.
    - Updated all CPU cores (`MOS6502`, `MOS6510`) and memory buses (`FlatMemoryBus`, `PortBus`) to implement the new segregated interfaces.
- **Encapsulation & Security**:
    - Moved `ExecutionObserver* observer` to protected members in `ICore` and `IBus`.
    - Added `setObserver()` and `getObserver()` accessors for safer observer management.
    - Made `IBus::peek8()` pure virtual to guarantee side-effect-free memory reads in all implementations.

### Fixed
- **Build System**: 
    - Fixed `make test` target in `Makefile` which was previously broken (Permission denied).
    - Configured the test binary to correctly link against plugin object files and registry implementations.
    - Fixed naming mismatch for the `vice-importer` plugin in the build system.
- **Hardware Emulation**:
    - Fixed incorrect wired-AND logic in `PIA6520` read-back of Peripheral Registers A and B. It now correctly returns the combination of latch values for output bits and pin values for input bits.
- **Testing**:
    - Fixed missing device registrations in VIC-20 integration tests.
    - Added missing include paths to the test build.

## [0.2.0-dev] - 2026-03-29

### Added
- **Deep Code Review (Critique)**:
    - Performed a comprehensive architectural and implementation review of the Phase 0/1 codebase.
    - Documented critical findings in `critique.md`, including ABI stability risks, memory leaks, encapsulation breaks, and performance bottlenecks.
    - Identified "fat" interfaces and bug-prone `peek8` implementations in `ICore` and `IBus`.
    - Recommended corrective actions for resource ownership, plugin API stability, and interface segregation.

## [0.2.0-dev] - 2026-03-28

### Added
- **Core Loader Infrastructure (Phase 13.1)**:
    - Defined `IImageLoader` and `ICartridgeHandler` interfaces in `src/libcore/main/image_loader.h`.
    - Implemented `ImageLoaderRegistry` singleton for managing loaders and cartridge factories.
    - Implemented `BinLoader` for raw binary images (.bin) at user-specified addresses.
    - Extended `SimPluginHostAPI` and `SimPluginManifest` to support plugin-provided loaders and cartridges.
    - Updated `PluginLoader` to handle automatic registration of plugin image loaders.
- **CBM Loader Plugin (Phase 13.2)**:
    - Implemented `PrgLoader` for Commodore `.prg` files with automatic load address detection.
    - Implemented `CrtParser` for the OpenC64Cart `.crt` format, supporting standard 64-byte headers and CHIP packets.
    - Implemented `CbmCartridgeHandler` for mapping standard 8 KB and 16 KB C64 cartridges into the bus.
    - Registered loaders into the host via `lib/mmemu-plugin-cbm-loader.so`.
- **Snapshot Integration for Cartridges**:
    - Integrated active cartridge tracking into the system snapshot system.
    - Extended `SystemSnapshot` to include the `cartridgePath`.
    - `DebugContext` now automatically reattaches the correct cartridge image upon snapshot restoration.
- **Bus Overlay API Enhancements**:
    - Added `addRomOverlay` and `removeRomOverlay` to the `IBus` interface.
    - Implemented these methods in `FlatMemoryBus` to support dynamic cartridge attachment and ejection.
- **Commodore PET Video (Phases 12.2, 12.3)**:
    - Implemented MOS 6545 / 6845 CRTC emulation with full timing counters and address generation.
    - Implemented PET Video Subsystem supporting PET 2001, 4000, and 8000 series.
    - Added support for character ROM glyph rendering, inverse video, and phosphor simulation.
- **Commodore PET Series (Phases 12.4, 12.5)**:
    - Implemented `IEEE488Bus` interface and `SimpleIEEE488Bus` implementation for PET peripherals.
    - Added `MachineDescriptor` factories for PET 2001, 4032, and 8032 models.
    - Implemented PET keyboard matrix (Graphics and Business layouts) wired to PIA/VIA.
    - Configured model-specific memory maps with RAM and ROM overlays.
- **Tape (Datasette) Support (Phase 14)**:
    - Added a roadmap for .tap pulse-encoded archive support across VIC-20, C64, and PET.
    - Planned core timing-exact decoder and machine-specific signal wiring.
- **IEC Serial Bus and Disk Drive Support (Phase 15)**:
    - Added a roadmap for IEC serial bus emulation and disk image support (.d64, .g64).
    - Planned High-Level Emulation (HLE) via KERNAL trapping and Level 2 virtual bus simulation.
- **Runtime Image and Cartridge Loading (Phase 13)**:
    - Added a roadmap for dynamic loading of `.prg`, `.bin`, and `.crt` images.
    - Planned CLI, GUI, and MCP interfaces for runtime memory injection and cartridge attachment.
- **Commodore 128 Implementation Plan (Phase 16)**:
    - Inserted a comprehensive roadmap for the C128, including the 8502 and Z80 CPUs, the 8722 MMU, and the 8563 VDC.
- **Commodore PET/CBM Implementation Plan (Phase 12)**:
    - Inserted a roadmap for the PET series, including the 6520 PIA, 6545 CRTC, and PET-specific video and memory configurations.
- **MOS 6510 CPU (Phase 11.1)**:
    - Implemented `MOS6510 : public MOS6502` in `src/plugins/6502/main/cpu6510.h/cpp`.
    - Built-in 6-bit I/O port at $0000 (DDR) and $0001 (DATA) using a `PortBus` proxy, since `MOS6502::read/write` are private non-virtual.
    - Power-on defaults: DDR=$00, DATA=$3F — all lines pulled high (KERNAL+BASIC+I/O visible immediately after reset).
    - Three `ISignalLine*` outputs (`signalLoram()`, `signalHiram()`, `signalCharen()`) for the C64 PLA.
    - Registered as core `"6510"` and machine preset `"raw6510"` in `mmemu-plugin-6502.so`.
- **C64 PLA Banking Controller (Phase 11.2)**:
    - Implemented `C64PLA : public IOHandler` in `src/plugins/devices/c64_pla/`.
    - Monitors LORAM/HIRAM/CHAREN signal lines to route BASIC ROM ($A000–$BFFF), KERNAL ROM ($E000–$FFFF), Character ROM or I/O ($D000–$DFFF) on every read.
    - Registered with `baseAddr()=0xA000` so IORegistry sort order places it before $D000 device handlers.
    - Returns `false` for I/O-visible state, allowing VIC-II/SID/CIA handlers to respond.
    - Plugin: `lib/mmemu-plugin-c64-pla.so`; registration name `"c64pla"`.
- **MOS 6526 CIA (Phase 11.3)**:
    - Implemented `CIA6526 : public IOHandler` in `src/plugins/devices/cia6526/`.
    - 16-register interface (`addrMask=0x000F`); configurable base address for CIA #1 ($DC00) and CIA #2 ($DD00).
    - Timer A and Timer B: 16-bit countdown with latches, continuous/one-shot modes; Timer B can count Timer A underflows.
    - TOD BCD clock with freeze/latch behavior on TODHR read and alarm interrupt.
    - ICR set/clear/read-to-clear semantics; IRQ propagated via `ISignalLine`.
    - Peripheral injection via `IPortDevice` for keyboard matrices and joysticks.
    - Plugin: `lib/mmemu-plugin-cia6526.so`; registration name `"6526"`.
- **MOS 6567/6569 VIC-II (Phase 11.4)**:
    - Implemented `VIC2 : public IOHandler, public IVideoOutput` in `src/plugins/devices/vic2/`.
    - Five video modes: Standard/Multicolor Text, Standard/Multicolor Bitmap, Extended Background Color.
    - 8-sprite engine with X/Y expansion, priority, mono/multicolor, hardware sprite-sprite and sprite-BG collision.
    - 384×272 total frame (RGBA8888) with 320×200 active display area and 32/36px borders.
    - Raster IRQ via `ISignalLine`; write-1-to-clear $D019 semantics.
    - VIC-II banking via `setBankBase()`; character ROM always visible at bank offsets $1000 and $9000.
    - DMA reads through dedicated `IBus*`; color RAM read via `m_dmaBus->peek8(0xD800+cellIdx)`.
    - Plugin: `lib/mmemu-plugin-vic2.so`; registration name `"6567"`.
- **MOS 6581 SID (Phase 11.5)**:
    - Implemented `SID6581 : public IOHandler, public IAudioOutput` in `src/plugins/devices/sid6581/`.
    - Three voices: 24-bit phase accumulator, Triangle/Sawtooth/Pulse/Noise waveforms (ANDed when combined).
    - 23-bit LFSR noise (taps 22,17) clocked on phase bit-19 rising edge.
    - ADSR envelope generator with 16 attack and 16 decay/release rate levels.
    - Hard sync (reset by previous voice overflow) and ring modulation (triangle XOR'd with previous voice MSB).
    - Chamberlin state-variable filter: LP/BP/HP individually selectable per $D418 mode bits.
    - `IAudioOutput` pull model: `tick()` fills 8192-sample ring buffer; `pullSamples()` drains it.
    - Plugin: `lib/mmemu-plugin-sid6581.so`; registration name `"6581"`.
- **Documentation (Phase 11.1–11.5)**:
    - Created `doc/README-6510.md` — MOS 6510 I/O port and PortBus proxy.
    - Created `doc/README-C64PLA.md` — C64 PLA banking matrix and signal wiring.
    - Created `doc/README-6526.md` — CIA 6526 register map, timer, TOD, and ICR details.
    - Created `doc/README-VIC2.md` — VIC-II video modes, sprite engine, banking, and register map.
    - Created `doc/README-SID.md` — SID voice architecture, ADSR, filter, and audio output.
    - Updated `doc/README-6502.md` — added MOS 6510 variant section.
    - Updated `doc/README-PLUGINS.md` — added all Phase 11 plugins; updated distribution strategy.
    - Updated `README.md` — expanded quick links and roadmap.

## [0.1.0-dev] - 2026-03-23

### Added
- **Machine Plugin Refactor & Build Cleanup:**
    - Moved the VIC-20 machine descriptor into a dedicated dynamic plugin (`lib/mmemu-plugin-vic20.so`).
    - Standardized the `lib/` directory to contain only dynamic plugins intended for distribution.
    - Relocated internal static archives (`.a` files) to `lib/internal/` to keep them hidden from end-users.
    - Updated the `Makefile` to handle complex cross-plugin dependencies while maintaining test suite stability.
- **VIC-I Video Chip & Standard Video Interface (Phase 10.2):**
    - Defined `IVideoOutput` standard interface for all video-generating plugins.
    - Implemented MOS 6560 (VIC-I) rendering logic, including character fetch, multi-color support, and palette.
    - Integrated VIC-I as a modular device plugin (`lib/mmemu-plugin-vic6560.so`).
    - Wired VIC-I and Color RAM into the VIC-20 machine descriptor.
- **Project Structure Refactoring:**
    - Reorganized all sub-modules into `main` and `test` subdirectories (e.g., `src/libdebug/main` and `src/libdebug/test`).
    - Moved module-specific unit tests from `tests/` to their respective module `test` directories.
    - Updated `Makefile` and all C++ include directives to reflect the new structure.
    - Reserved the top-level `tests/` directory for cross-cutting integration scenarios.
- **Device Infrastructure (Phase 9):**
    - Implemented `IOHandler` abstract base class for memory-mapped devices.
    - Implemented `IORegistry` for centralized device management and I/O dispatching.
    - Added `IPortDevice` interface for parallel I/O peripherals (VIA/CIA support).
    - Added `ISignalLine` interface for hardware signals (IRQ/NMI/Reset).
    - Integrated `IORegistry` into the build system and added unit tests in `tests/test_devices.cpp`.
- **Plugin Extension Host API (Phase 10.5):**
    - Extended `SimPluginHostAPI` with dynamic registration for GUI panes, CLI commands, and MCP tools.
    - Implemented `PluginPaneManager` (GUI) with `wxAuiNotebook` integration for plugin-provided tabs.
    - Implemented `PluginCommandRegistry` (CLI) for dynamically adding commands to the REPL.
    - Implemented `PluginToolRegistry` (MCP) for exposing plugin methods as JSON-RPC tools.
    - Updated `PluginLoader` to automatically wire host registration stubs during plugin initialization.
    - Verified cross-module callback logic with comprehensive unit tests.
- **VIC-20 Machine Integration (Phase 10.3 & 10.4):**
    - Implemented full VIC-20 memory map with support for Character, BASIC, and KERNAL ROM overlays.
    - Integrated `romLoad` utility for validated ROM loading into machine memory.
    - Implemented a standard 5-bit active-low joystick device as an `IPortDevice`.
    - Wired the Joystick to VIA #1 Port B in the VIC-20 machine descriptor.
    - Added `onJoystick` hook to `MachineDescriptor` for external input injection.
    - Updated `MachineDescriptor` to manage ROM memory lifetimes.
- **GUI Advanced Debugger Features (Phase 8.5):**
    - Implemented `ConsolePane` providing an integrated CLI environment within the GUI.
    - Added `FillMemoryDialog` and `CopyMemoryDialog` for easier memory manipulation.
    - Added `AssembleDialog` for on-the-fly instruction assembly and RAM injection.
    - Added `GotoAddressDialog` with optional PC update and "Go to" toolbar button.
    - Added `SearchMemoryDialog` for Hex/ASCII pattern searching in memory.
    - Added CLI `setpc`, `search`, and `searcha` commands for advanced debugging.
    - Added MCP `set_pc` and `search_memory` tools for AI-driven debugging.
    - Refactored GUI layout to include a vertical split for the console and notebook support.
- **GUI Target Implementation (Phase 8):**
    - Implemented a modular graphical user interface using wxWidgets (`src/gui/main.cpp`).
    - Added `MachineSelectorDialog` for dynamic machine preset selection.
    - Implemented `RegisterPane` with automatic change highlighting and support for multiple CPU slots.
    - Implemented `MemoryPane` providing a high-performance hex/ASCII dump with scroll support and side-effect-free reads.
    - Implemented `DisasmPane` with scrollable disassembly view centered on the current program counter.
    - Integrated all core libraries (mem, core, toolchain, debug, plugins) into the GUI frontend.
    - Established GUI standards: fixed-width fonts, asynchronous refresh (30 Hz), and DPI-aware layout using splitters.
- **MCP Target Implementation (Phase 7):**
    - Implemented MCP (Model Context Protocol) server over JSON-RPC 2.0 (`src/mcp/main.cpp`).
    - Created a lightweight, dependency-free JSON library (`src/mcp/minijson.h`).
    - Registered essential tools for AI interaction: `step_cpu`, `read_memory`, `write_memory`, and `read_registers`.
    - Exposed `machine_state` as an MCP resource.
    - Added a Python-based validation harness (`tests/mcp_test.py`) for automated MCP interface testing.
    - Updated `PluginLoader` to use `std::cerr` for logging to keep `stdout` clean for JSON-RPC.
    - Fixed a race condition in the `Makefile` when running `make -j clean all`.
- **libmem — Address Bus Abstraction (Phase 1):**
    - Implemented `IBus` abstract interface for memory and I/O access.
    - Implemented `FlatMemoryBus` with support for heap-allocated storage, configurable address masking, and ROM overlays.
    - Added high-performance write-logging to `FlatMemoryBus` for debugger synchronization.
    - Added state snapshot/restore support to memory buses.
    - Created `tests/test_flatmembus.cpp` with comprehensive coverage for basic R/W, masking, and overlays.
- **libcore — ICore and MOS 6502 (Phase 2):**
    - Implemented `ICore` abstract CPU interface, featuring register descriptors and convenience accessors.
    - Implemented a fully functional `MOS6502` CPU core supporting all official NMOS opcodes and common undocumented instructions.
    - Implemented all 6502 addressing modes including the infamous indirect JMP bug for cycle-accurate behavior.
    - Added `MachineDescriptor`, `CpuSlot`, and `BusSlot` structures for data-driven machine composition.
    - Implemented `MachineRegistry` for dynamic registration and creation of machine presets.
    - Created `tests/test_cpu6502.cpp` to verify instruction accuracy, status flags, and state snapshots.
- **libtoolchain — Disassembler and Assembler (Phase 3):**
    - Implemented `IDisassembler` interface and `DisasmEntry` for detailed instruction metadata.
    - Implemented `Disassembler6502` with support for symbol resolution and control-flow detection.
    - Implemented `IAssembler` interface with support for configurable backend metadata.
    - Implemented `KickAssemblerBackend` for integration with external Java-based tools.
    - Implemented `Assembler6502` native mini-assembler for single-line instruction support.
    - Implemented `SymbolTable` and `SourceMap` for mapping between machine code and source labels/locations.
    - Added `BaseDisassembler` for default delegation to CPU core disassembly.
    - Created `tests/test_disasm6502.cpp` to verify disassembly and symbol resolution.
- **libdebug — Debug Infrastructure (Phase 4):**
    - Implemented `ExecutionObserver` interface for monitoring CPU execution and memory events.
    - Implemented `BreakpointList` supporting EXEC, READ_WATCH, and WRITE_WATCH breakpoints.
    - Implemented `TraceBuffer` for cycle-accurate execution history.
    - Implemented `DebugContext` for managing debug sessions, breakpoints, and system-wide snapshots.
    - Added support for diffing memory states between snapshots.
    - Created `tests/test_debug.cpp` to verify breakpoint logic, tracing, and snapshot integrity.
- **Plugin Architecture & Refactor (Phase 6):**
    - Finalized the `mmemu_plugin_api.h` C-ABI contract for runtime plugins.
    - Implemented `PluginLoader` using `dlopen`/`dlsym` for dynamic loading of `.so` modules.
    - Implemented `CoreRegistry` and `ToolchainRegistry` for centralized management of CPU cores and machine-specific tools.
    - Decoupled the 6502 implementation from the host libraries, moving it into a dedicated `mmemu-plugin-6502.so`.
    - Updated the CLI to automatically discover and load plugins from the `lib/` directory.
- **CLI Target Implementation (Phase 5):**
    - Implemented interactive REPL with command history and parsing.
    - Added support for dynamic machine creation and selection.
    - Implemented core debugging commands: `step`, `regs`, `m` (memory dump), `f` (memory fill), `disasm`.
    - Added direct CPU instruction execution using the `.` prefix (e.g., `.lda #$42`).
- **Utility & Performance:**
    - Implemented a generic `CircularBuffer<T>` template for high-performance fixed-capacity logging.
    - Refactored `FlatMemoryBus` write-log and `TraceBuffer` execution log to use `CircularBuffer`, eliminating $O(N)$ removal overhead.
- **Project Infrastructure:**
    - Unified the test suite into a single `mmemu-tests` binary using `tests/test_main.cpp`.
    - Added `tests/test_harness.h` for simple, lightweight unit testing.
- **Project Foundation (Phase 0):**
    - Created directory skeleton for core libraries: `src/libmem/`, `src/libcore/`, `src/libdevices/`, `src/libtoolchain/`, and `src/libdebug/`.
    - Created `roms/` and `tests/` directories.
    - Added `.gitkeep` and `.gitignore` files to ensure proper tracking of empty directories and ignored ROM files.
- **Library Build System:**
    - Extensively updated `Makefile` to support modular builds.
    - Added targets for building static archives (`make libs`) and running tests (`make test`).
    - Configured binaries (`mmemu-cli`, `mmemu-mcp`, `mmemu-gui`) to link against internal libraries.
- **ROM Loader Utility:**
    - Implemented `romLoad` in `src/libcore/rom_loader.h/cpp` for validated binary loading.
- **Documentation:**
    - Created `GEMINI.md` for project overview and quick-start instructions.
    - Created `STYLEGUIDE.md` to establish project-wide coding conventions.

### Changed
- **Directory Reorganization:**
    - Moved global `include/` directory to `src/include/` to centralize all source-related files.
    - Updated `Makefile` and `GEMINI.md` to reflect the new header search paths.
- **Style Alignment:**
    - Updated all architectural specifications (`.plan/arch.md`) and roadmaps (`.plan/todo.md`) to use `camelCase` for variable and function names as per the new style guide.
    - Refactored placeholder headers in `src/` to follow `camelCase` and `PascalCase` conventions.
    - Renamed several identifiers in internal stubs for consistency.

### Fixed
- Fixed build system to correctly handle library object dependencies and include paths.
- Fixed a bug in the 6502 `Mode::REL` implementation where branch targets were calculated incorrectly.
