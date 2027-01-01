# mmemu — Multi-Machine Emulator / Simulator

**mmsim** (Multi-Machine Simulator) is a universal 8/16-bit emulation platform designed with a modular, plugin-based architecture. It provides a robust host infrastructure that allows different CPU cores, memory models, and I/O devices to be composed into complete machine simulations at runtime.

Help with this development by contributing and buy me a coffee at: https://kodecoffee.com/i/ctalkobt

## 1. Core Architecture

The system is built on a strictly decoupled library system to ensure flexibility and maintainability:

- **libmem**: Abstract memory and address bus models (`IBus`).
- **libcore**: Generic CPU core interfaces (`ICore`) and machine configuration logic.
- **libdevices**: Infrastructure for memory-mapped I/O handlers.
- **libtoolchain**: Multi-ISA assembly and disassembly services.
- **libdebug**: Advanced debugging features including breakpoints, trace history, and system snapshots.

### Plugin System
All processor-specific logic and specialized devices are decoupled from the host and loaded dynamically as `.so` (or `.dll`) modules via the `PluginLoader`. At startup, the system scans the `./lib` directory for modules and registers their capabilities with the core registries.

---

## 2. Plugin Architecture

The **mmsim** ecosystem relies on a modular system where specialized logic is provided by dynamically loadable plugins.

### 2.1 Startup Discovery
At startup, all binaries (`mmemu-cli`, `mmemu-gui`, `mmemu-mcp`) use the `PluginLoader` to scan for resources:
- **Search Path**: `./lib/` relative to the current working directory.
- **Resource Types**: The loader looks for `.so` files (on Linux) that export the required ABI.

### 2.2 The Plugin ABI
Every plugin must export a C-compatible entry point that returns a manifest of its capabilities:
```cpp
extern "C" SimPluginManifest* mmemuPluginInit(const SimPluginHostAPI* host);
```

### 2.3 Supported Resource Types
A single plugin module can provide multiple resources, which are automatically registered upon loading:

- **CPU Cores (`ICore`)**: Implementations of processor logic and register sets (e.g., 6502).
- **Toolchains**: Integrated **Assemblers** and **Disassemblers** for specific ISAs.
- **Machine Presets**: Descriptor factories that define how to compose a CPU, memory bus, and devices into a specific system (e.g., C64, VIC-20).
- **I/O Devices (`IOHandler`)**: Individual memory-mapped hardware components.

---

## 3. Supported Machines

**mmsim** has 99 machine presets in 19 families; `echo list | bin/mmemu-cli` lists them. Each family has its own page under `doc/`.

### Commodore VIC-20
- **Profiles**: `vic20`, `vic20+3k`, `vic20+8k`, `vic20+16k`, `vic20+32k`.
- **Hardware**: MOS 6502 CPU, 6560/6561 VIC-I Video/Sound, dual 6522 VIAs, keyboard matrix, joystick.
- **Symbols**: Standard KERNAL jump table symbols are auto-loaded from `roms/vic20/kernal.sym`.

### Commodore 64
- **Profile**: `c64`.
- **Hardware**: MOS 6510 CPU, 6567/6569 VIC-II Video, 6581 SID Sound, dual 6526 CIAs, PLA banking, keyboard matrix, datasette, cartridges (banked, freezer and flash types), REU, paddles and mice. Drives are mmsim's own DOS or true 1541, 1541-II, 1571 and 1581 drives (with the parallel cable). See `doc/README-C64.md` and `doc/README-1541.md`.

### Commodore 64 Ultimate
- **Profile**: `c64u`.
- **Hardware**: the C64 plus the Ultimate's additions: turbo modes, UltiSID and socket SIDs with stereo panning, its REU and GeoRAM, drives A and B (true 1541/1571/1581 or the Ultimate's DOS), and the command interface with its network, HTTP(S) and Software IEC targets. See `doc/README-C64U.md`.

### MEGA65
- **Profiles**: `mega65`, `rawMega65`, `rawMega65_io`.
- **Hardware**: 45GS02 CPU (1, 2, 3.5 and 40.5 MHz, timed from a simulation of gs4510.vhdl), VIC-IV (VIC-II/III/IV modes, FCM, NCM, the raster rewrite buffer), four SIDs, OPL2, audio DMA, two CIAs, F018B DMA, MAP MMU, the math accelerator, the F011 floppy controller and SD card, the keyboard scanner and virtual keys, buffered UARTs, Ethernet, GeoRAM and the VDC simulation. It boots through the HYPPO hypervisor as the hardware does. See `doc/README-MEGA65.md`.

### Commander X16
- **Profile**: `x16`.
- **Hardware**: WDC 65C02 at 8 MHz, VERA video and sound, YM2151, two 65C22 VIAs, the I2C system management controller and RTC, SD card, after x16-emulator. See `doc/README-X16.md`.
- **Symbols**: Standard KERNAL jump table symbols are auto-loaded from `roms/c64/kernal.sym`.

### Commodore 128
- **Profiles**: `c128`, `c128-ntsc`.
- **Hardware**: Zilog Z80 (boots the machine, runs CP/M 3.0) and MOS 8502 CPU (1/2 MHz), 8722 MMU with 128 KB RAM, shared RAM and page relocation, 8564/8566 VIC-IIe 40-column screen, 6581 SID, two 6526 CIAs, 8563 VDC 80-column screen (the 40/80 key picks the screen shown), keyboard with the C128's extra keys, two joysticks, IEC drive on unit 8, datasette. C128 and C64 modes (GO64, or C= at reset). See `doc/README-C128.md`.

### Commodore PET Series
- **Profiles**: `pet2001`, `pet4032`, `pet8032`.
- **Hardware**: MOS 6502 CPU, 6520 PIA, 6522 VIA, 6545 CRTC (for 4032/8032), discrete video logic (for 2001), IEEE-488 bus.
- **Symbols**: Standard KERNAL jump table symbols are auto-loaded from `roms/pet4032/kernal.sym`.

### Commodore Plus/4 and C16
- **Profiles**: `plus4`, `plus4-ntsc`, `c16`, `c16-ntsc`, `c116`, `c116-ntsc`.
- **Hardware**: 7501/8501 CPU, MOS 7360/8360 TED video/sound/timers, ROM banking (BASIC 3.5, KERNAL, 3-plus-1), keyboard matrix, two joysticks, IEC drive on unit 8, 1531 datasette, 6551 ACIA (Plus/4). See `doc/README-PLUS4.md`.

### Apple II
- **Profiles**: `apple2` (Integer BASIC), `apple2plus` (Applesoft), `apple2e` (128 KB, 80 columns), `apple2e-enhanced` (65C02), `apple2c` (Apple //c; its ROM is downloaded separately, see `doc/README-APPLE2.md`), `apple2gs` and `apple2gs-rom03` (Apple IIgs, 65816).
- **Hardware**: MOS 6502 at 1.02 MHz, 48 KB RAM and a 16 KB language card, the soft switches, keyboard latch, speaker, paddles and buttons, the floating bus, the IIe's 64 KB aux RAM, 80 columns and double hi-res, the NTSC video (text, lo-res, hi-res, mixed) and the Disk II (slot 6, two drives, `.dsk`/`.do`/`.po`/`.nib`/`.woz`, read and write) after AppleWin. See `doc/README-APPLE2.md`.

### BBC Micro
- **Profiles**: `bbca` (Model A, 16 KB), `bbcb` (Model B, OS 1.20, DFS, BASIC 2), `bbcb-6502`, `bbcb-z80`, `bbcb-6809`, `bbcb-arm` (with a Second Processor on the Tube), `electron` (Acorn Electron, after Elkulator; see `doc/README-ELECTRON.md`).
- **Hardware**: MOS 6502 at 2 MHz, 32 KB RAM, sideways ROMs, the 6845, video ULA and SAA5050 teletext (Modes 0-7), the System and User VIAs, the keyboard matrix on the slow data bus, the SN76489, the 1 MHz bus, the 8271 with Acorn DFS and `.ssd`/`.dsd` discs, UEF cassettes and the ADC (analogue joysticks), after b-em. See `doc/README-BBC.md`.

### ZX Spectrum
- **Profiles**: `spectrum48`, `spectrum128`, `spectrumplus2`.
- **Hardware**: Z80 timed per bus cycle against the ULA's contended memory and I/O, the ULA screen and border drawn as the beam passes, the floating bus, port `$FE` (keyboard, border, beeper), Kempston joystick, 128K `$7FFD` paging, after Fuse. See `doc/README-SPECTRUM.md`.

### Atari 2600
- **Profiles**: `atari2600`, `atari2600-pal`.
- **Hardware**: MOS 6507 CPU, TIA video/sound/inputs, RIOT 6532 (RAM, ports, timer), two joysticks, the console switches, bank-switched cartridges (`.a26`/`.bin`: 2K, 4K, F8/F6/F4 with or without Superchip RAM, E0, 3F, FA). See `doc/README-A2600.md`.

### Nintendo Game Boy
- **Profiles**: `gameboy` (also `dmg`), `gameboycolor` (also `gbc`, `cgb`).
- **Hardware**: Sharp SM83 CPU at 4.19 MHz, the DMG PPU (160x144, four shades), APU, timer, OAM DMA, joypad, serial port; cartridges (`.gb`: ROM only, MBC1, MBC2, MBC3 with its clock, MBC5) with battery saves beside the ROM, after Mesen2. The SM83 has full debugger support (registers, step, breakpoints, watchpoints, trace, disassembly with CB opcodes). See `doc/README-GAMEBOY.md`.
- **Symbols**: The hardware registers (`LCDC`, `LY`, `IE`, ...) are auto-loaded from `roms/gameboy/hardware.sym`.

### Atari 8-bit
- **Profiles**: `atari800`, `atari800xl`, `atari65xe`, each with a `-pal` variant.
- **Hardware**: 6502 at 1.79 MHz (PAL 1.77 MHz), ANTIC, GTIA, POKEY, 6520 PIA. See `doc/README-ATARI.md`.

### Nintendo NES and SNES
- **Profiles**: `nes`, `famicom`, `snes`, `superfamicom`.
- **Hardware**: the NES's 2A03, PPU, APU and mappers; the SNES's 65816, PPU, DMA/HDMA, SPC700 sound and the Super Game Boy; after Mesen2. See `doc/README-NES.md` and `doc/README-SNES.md`.

### Tandy TRS-80 Model I, III, 4 and 4P
- **Profiles**: `trs80m1`, `trs80m1l1`, `trs80m3`, `trs80m4`, `trs80m4p`.
- **Hardware**: Z80, the WD17xx floppy controllers (FD1771, FD1793), Level I/II BASIC and the Expansion Interface. See `doc/README-TRS80.md`.

### Tandy Color Computer, Dragon, MC-10 and Matra Alice
- **Profiles**: `coco`, `coco1`, `coco2`, `coco2b`, `coco3`, `coco3h` (HD6309), `coco3p`, `cocopal`; `dragon32`, `dragon64`, `dragon200e`, `dragonpro`, `tano`; `mc10`, `mc10-4k`, `alice`, `alice32`, `alice90`.
- **Hardware**: MC6809E (or HD6309), MC6883 SAM / GIME, MC6847 VDG, MC6821 PIAs, the Dragon's disk cartridges; the MC-10 and Alice on the MC6803 (the Alice 32/90 with the EF9345), after XRoar. See `doc/README-COCO.md`, `doc/README-DRAGON.md` and `doc/README-MC10.md`.

### Tandy Model 100 family
- **Profiles**: `model100` (also `m100`), `model102`, `model200`, `kc85`, `pc8201`, `pc8201a`, `m10`.
- **Hardware**: the 8085 and the Kyocera portables' LCD, keyboard, RTC, sound and serial chips, after VirtualT. See `doc/README-M100.md`.

### Raw CPUs
- **Profiles**: `raw6502`, `raw6510`, `raw65816`, `raw6803`, `raw6809`, `raw6309`, `raw8085`, `rawz80`, `rawarm`, `rawMega65`.
- A CPU and flat RAM, for working on code with no machine around it.

---

## 4. Symbol Management & Expressions

**mmsim** features a robust expression evaluator and symbol management system integrated into all targets.

### 4.1 Expression Evaluator
Anywhere an address or value is required (CLI, GUI dialogs, MCP, Calculator), you can use complex expressions:
- **Literal Formats**:
    - **Hex**: `$1000` or `0x1000`. (No space allowed after prefix)
    - **Binary**: `%10101010`. (No space allowed after prefix)
    - **Octal**: `0777`.
    - **Decimal**: `4096` or `3.14159`.
    - **Character**: `'a'` (returns ASCII 97). Supports escape sequences: `\n`, `\r`, `\t`, `\\`, `\'`.
- **Symbols**: Use any defined label (e.g., `CHROUT`, `start_vector`).
- **Registers**: Use current CPU register names directly (e.g., `PC + 2`, `A`, `X`, `Y`, `P`).
- **Register shorthand** (`@`-prefix): `@A`, `@X`, `@Y`, `@SP`, `@PC` — explicitly reads the named register. Case-insensitive. Useful in expressions to avoid ambiguity with symbol names (e.g., `@A + 1`, `@PC == $C000`).
- **Status flag shorthand** (`.`-prefix): `.C`, `.Z`, `.N`, `.V`, `.I`, `.D`, `.B` — reads a single bit (0 or 1) from the CPU status register by flag letter. Case-insensitive. Useful in breakpoint conditions (e.g., `.Z == 1`, `.C`).
- **Unary Operators**:
    - `<`: High byte of result (e.g., `<$1234` is `$12`).
    - `>`: Low byte of result (e.g., `>$1234` is `$34`).
    - `!`: Logical negation (0 if non-zero, 1 if zero).
- **Binary Operators** (in order of precedence):
    - `^`: Power (exponentiation).
    - `*`, `/`, `%`: Multiplication, Division, Modulus.
        - *Note*: Modulus `%` requires a space or parenthesis if the following operand starts with `0` or `1` (to distinguish from a binary literal).
    - `+`, `-`: Addition, Subtraction.
    - `<<`, `>>`: Bitwise Left and Right shift.
    - `&`: Bitwise AND.
    - `|`: Bitwise OR.
    - `==`, `!=`, `<`, `>`, `<=`, `>=`: Comparisons (return 1 for true, 0 for false).
- **Functions**:
    - `sin(x)`, `cos(x)`, `tan(x)`: Trigonometric functions (radians).
    - `asin(x)`, `acos(x)`, `atan(x)`: Inverse trigonometric functions.
    - `sqrt(x)`: Square root.
    - `log(x)`: Base-10 logarithm.
    - `exp(x)`: Base-e exponential ($e^x$).
    - `abs(x)`: Absolute value.
    - `between(n, val, delta)`: Returns 1 if `n` is in range `[val-delta, val+delta]`, else 0.
- **Parentheses**: Use `(` and `)` to override precedence (e.g., `(PC + 2) & $FF00`).

> **Note on Precision**: The evaluator uses `double` precision for all calculations. When an integer is required (e.g., for memory addresses or register values), the result is truncated to `uint32_t`.

> **Note on Conditions**: When used in a breakpoint or watchpoint condition, any **non-zero** result is treated as `true` (trigger), while a **zero** result is treated as `false`. An empty condition always defaults to `true`.

### 4.2 Symbol Management
Manage symbols via the CLI `sym` command or the GUI **Symbols** pane:
- `sym add <label> <addr>`: Manually add a label.
- `sym del <label>`: Remove a label.
- `sym list`: List all symbols.
- `sym search <query>`: Search for symbols by name.
- `sym load <path>`: Load symbols from a `.sym` file (supports `label = value` and `label value` formats).
- `sym clear`: Clear the current symbol table.

### 4.3 Kernal and BASIC Routine Monitoring
You can monitor the entry and exit points of Kernal and BASIC routines by setting the "kernal" or "basic" logger to DEBUG level:
```bash
log level kernal debug
log level basic debug
```
When enabled, the system will log the routine name and all register states upon entry, and log them again upon exit (detected via the matching `RTS`).

---

## 5. CLI Target (Implemented)

The `mmemu-cli` binary provides an interactive REPL for low-level machine control and debugging.

### 5.1 Command Line Options
Automate startup tasks via command line arguments:
- `-m, --machine <id>`: Automatically create a machine on startup (e.g., `c64`, `vic20`).
- `-i, --mount <path>`: Mount a disk, tape, or program image immediately. On the Commodore machines a disk image goes on the default drive (unit 8), and a PRG waits for the boot to reach READY (the `ready` command), then goes in as LOAD puts it, with BASIC's pointers set; with `--run`, a BASIC program is started with `RUN`.

Disk images may be gzipped (`game.d64.gz`) or in a `.zip` for every disk format: the CLI `disk mount`, the GUI's Mount dialog and MCP `mount_disk` take them, and writes are recompressed back into the archive. A zip holding more than one file mounts read-only.
- `-t, --type <text>`: Type text into the machine virtual keyboard on startup (supports `\n`, `\r`, `\t`); on the Commodore machines, once BASIC is at READY.
- `--run`: Start the loaded program. A BASIC program (typed `RUN` at READY) runs until the machine is back at READY (the `run ready` command: BASIC's main loop reached again, by its IMAIN vector where the machine has one, else `READY.` on the screen), then the CLI reads its commands; another program runs until it ends or a breakpoint. `--steps <n>` caps the run.
- `--screenshot <file.png>`, `--dumpmem <file>`: with `--run`, written when the run stops, then the CLI exits: the screen, and chip RAM `$00000-$5FFFF` read through the machine's physical bus (xemu's `-dumpmem` layout). With them, one command runs a program headless as `xemu-xmega65 -prgexit -dumpmem out.mem -screenshot out.png -prg prog.prg` does:
  `mmemu-cli -m mega65 --speed max -i prog.prg --run --steps 100000000 --dumpmem out.mem --screenshot out.png`
- `-h, -?, --help`: Show available options and exit.

### 5.2 Key Features:
- **Interactive REPL**: Command-driven interface with session management.
- **Machine Lifecycle**: List available machine types and create instances at runtime via the `create <id>` command.
- **Virtual Typing**: Use the `type <string>` command to simulate keystrokes (supports `\n`, `\r`, `\t`).
- **CPU Control**: 
    - `step [n]`: Execute specific number of cycles.
    - `regs`: Detailed register inspection (automatically adapts to the current CPU).
    - `asm <addr>`: **Interactive Assembly** - Enter a continuous assembly session at the specified address (exit with `.`).
    - `.<instr>`: **Direct Execution** - Use the native mini-assembler to instantly execute a single instruction (e.g., `.lda #$42`).
- **Memory Tools**:
    - `m <addr> [len]`: Hex and ASCII memory dump.
    - `f <addr> <val> [len]`: Direct memory modification (supports ranges).
    - `copy <src> <dst> <len>`: Copy memory blocks.
    - `swap <addr1> <addr2> <len>`: Swap two equal-length memory blocks.
    - `search <hex...>`: Search for a hex byte pattern.
    - `findnext` / `findprior`: Navigate search results.
    - `load <path> <addr>`: Binary file injection.
- **Symbol Table**: Full management via the `sym` command.
- **Disassembly**: Multi-ISA disassembly with integrated symbol resolution.
- **Datasette (Tape)**:
    - `tape mount <path>`: Mount a `.tap` file for playback.
    - `tape play` / `tape stop` / `tape rewind`: Playback transport controls.
    - `tape record`: Arm the datasette for recording — the machine's cassette write line is captured into an in-memory buffer. The sense line is asserted so the machine believes a button is pressed.
    - `tape stoprecord`: Stop capturing. The buffer is retained in memory.
    - `tape save <path>`: Write the captured buffer to a `.tap` file in standard `C64-TAPE-RAW` format.
    - Typical save workflow: `tape record` → run the machine's SAVE command → `tape stoprecord` → `tape save output.tap`.

---

## 6. MCP Target (Implemented)

The `mmemu-mcp` binary implements the **Model Context Protocol**, allowing AI agents to interact with the simulator.

### Available Tools:
- `step_cpu(machine_id, count)`: Execute instructions.
- `run_cpu(machine_id, max_steps)`: Run until breakpoint or limit.
- `read_memory(machine_id, addr, size)`: Inspect memory.
- `write_memory(machine_id, addr, bytes)`: Inject data.
- `read_registers(machine_id)`: Inspect CPU state.
- `disassemble(machine_id, addr, count)`: Disassemble instructions.
- `list_symbols`, `add_symbol`, `remove_symbol`, `load_symbols`, `clear_symbols`: Manage symbols.
- `set_breakpoint` / `set_watchpoint` / `delete_breakpoint`: Breakpoint management.
- `get_stack(machine_id, count)`: Show the call stack trace.
- `load_image`, `attach_cartridge`, `freeze_cartridge`, `save_cartridge`, `rom_socket`, `expansion`, `reset_machine`: Lifecycle and media (`freeze_cartridge`: press a C64 freezer cartridge's button; `save_cartridge`: save an EasyFlash's flash, a GMod2's EEPROM or a Magic Desk Plus's store; `expansion`: fit a device in an expansion slot, e.g. a IIe RamWorks III or a C64/C128 REU, or save its memory).
- `mount_tape(machine_id, path)`: Mount a `.tap` file for playback.
- `control_tape(machine_id, operation)`: Transport control — `play`, `stop`, `rewind`, `record`, `stoprecord`.
- `record_tape(machine_id)`: Arm the datasette for recording (equivalent to `control_tape` with `record`).
- `save_tape_recording(machine_id, path)`: Stop recording and write the captured buffer to a `.tap` file.
- `list_machines`, `create_machine`: Machine management.
- `list_loggers`, `set_log_level`: Logging control.

---

## 7. GUI Target (mmemu-gui)

Multi-pane graphical debugging environment built on wxWidgets.

### 7.1 Command Line Options
Automate GUI startup tasks:
- `-m, --machine <id>`: Automatically load the specified machine.
- `-i, --mount <path>`: Mount a disk, tape, or program image on startup.
- `-t, --type "<text>"`: Type text into the machine virtual keyboard upon loading (supports `\n`, `\r`, `\t`).
- `-h, -?, --help`: Show available options and exit.

### 7.2 Toolbar & Menus
- **Ctrl+Y**: Show the Symbol Table pane.
- **Ctrl+B / Ctrl+T / Ctrl+M**: Quick access to Breakpoints, Stack, and Machine tabs.
- **Debug Menu**: Enhanced with memory fill/copy/swap and symbol management.

### 7.2 Panes & Tools
- **Disassembly Pane**: Real-time ISA decoding with symbol resolution.
- **Symbols Pane**: Integrated management of labels with search and "Go To" navigation.
- **Console Pane**: Full parity with `mmemu-cli`.
- **Register Pane**: Real-time inspection of all CPU registers. Status registers (P on the 6502/6510) additionally display individual flag bits in `NV-BDIZC` notation — uppercase letter = bit set, `.` = bit clear — alongside the hex value (e.g. `$36  ..-.IZ.`).
- **Stack Pane**: JSR/RTS tracking with navigation support.
- **Tape Pane**: Datasette controls — Mount, Play, Stop, Rewind, Record, and Save.
- **Screen pane**: **Capture Keyboard** sends host keys to the machine. Below it, buttons for keys a host keyboard lacks hold them while pressed (and for at least 150 ms per click):
  - C64, VIC-20, MEGA65: **RUN/STOP + RESTORE** (the KERNAL's warm start: stops a program, clears the screen, keeps the program) and **RESTORE** (an NMI on its own). Page Up is also RESTORE.
  - PET: **Trigger NMI**, standing in for the NMI pushbutton owners often added. The PET has no RESTORE key, so programs for a stock PET will not expect an NMI.
- **Host controllers**: USB game controllers and joysticks (through SDL2, when it is installed at build time) drive the machine's joystick ports. On CBM machines the D-pad, hat or left stick steers and any face button fires; on the Commander X16 a controller is a SNES pad, with buttons matched by position. The first controller goes to the port most software reads (the C64's and MEGA65's control port 2), the second to the other; **Control > Swap Joystick Ports** swaps them. The status bar shows each controller as it connects. On Linux the controller needs read access to its `/dev/input/event*` device (normally granted to the logged-in user).
- **Engineering Calculator** (**Ctrl-Shift-C**):
    - **28-Button Dynamic Layout**: Key labels and functions adapt automatically based on the current numerical base.
    - **Modes**: Toggles between **Floating Point** and **Integer** precision.
    - **Bases**: Supports **Hex**, **Decimal**, **Binary**, and **Octal**. In Hex mode, `A-F` are primary keys; in other modes, they shift to scientific functions.
    - **Scientific Functions**: `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `sqrt`, `log`, `exp`, `abs`, `^`, `<<`, `>>`.
    - **Memory**: 8 persistent memory slots (`Rcl0`-`Rcl7`) and an `Ans` register for the last result.
    - **Hand-Typing Support**: The display is a fully editable field allowing you to type complex expressions (e.g., `sin(45) * @PC`) directly.
    - **Keyboard Accessible**: All buttons have keyboard shortcuts; the bottom-rightmost key is always mapped to **Enter** for evaluation.

---

## 8. Plugin Ecosystem

For a complete list of supported hardware, see **[doc/README-PLUGINS.md](doc/README-PLUGINS.md)**.

---

## 9. Installation

**mmsim** provides installation scripts to deploy the binaries, plugins, and resources to standard system or user directories.

### 9.1 Installation Scripts
The following scripts are located in the `tools/` directory:

- **Local User Install**: `./tools/install-local.sh`
    - Installs to `$HOME/.local/bin`, `$HOME/.local/lib/mmsim`, and `$HOME/.local/share/mmsim`.
    - Recommended for development and single-user use.
- **System Install**: `sudo ./tools/install-system.sh`
    - Installs to `/usr/local/bin`, `/usr/local/lib/mmsim`, and `/usr/local/share/mmsim`.
    - Requires root privileges.

Both scripts will automatically generate and install **man pages** (via `make man`) if `pandoc` is available on your system.

### 9.2 Search Paths & Resource Discovery
The emulator uses a centralized discovery system to find its components at runtime. It searches the following locations in order:

#### Plugins (`.so` modules)
1. `<binary's directory>/../lib/` (the plugins built with the binary, e.g. `bin/mmemu-cli` → `lib/`; only if it holds `mmemu-plugin-*.so`)
2. `./lib/` (Local development)
3. `$HOME/.local/lib/mmsim/plugins/`
4. `/usr/local/lib/mmsim/plugins/`
5. `/usr/lib/mmsim/plugins/`

A plugin already loaded from an earlier directory is skipped in later ones.

#### Data (ROMs, Machine JSONs)
1. `./` (Local development)
2. `$HOME/.local/share/mmsim/`
3. `/usr/local/share/mmsim/`
4. `/usr/share/mmsim/`

#### Man Pages
1. `$HOME/.local/share/man/`
2. `/usr/local/share/man/`

---

## 10. Build and Test Toolchain

### Assemblers
The **45GS02 test suite** uses **ca45**, a cross-assembler for the 45GS02 CPU:
- **ca45** — Official assembler for 45GS02 and 6502-family processors
- **Project**: [github.com/CTalkobt/m65compiler](https://github.com/CTalkobt/m65compiler) (includes ca45 binary and source)
- **Usage**: Test programs are written in `.s` format and assembled with `ca45 test.s -o test.prg`
- **Test Validation**: The `tests/45gs02/validate.py` script assembles `.s` files and cross-validates output against both **mmsim** and **xmega65** emulators.
- **Dot-assembly** (`.MAP`, `.LDA [$6C],Z` in the CLI, MCP's line assembly): the 45GS02 plugin assembles single lines in-process with **libca45**, ca45's assembler as a C++ library (m65compiler #117). The build uses it when it finds `include/ca45/ca45.hpp` and `libca45.a` under `CA45_DIR` — a built m65compiler checkout (`make libca45`, `lib45/libca45.a`) or an install prefix (`lib/libca45.a`); the default is `../m65compiler`, then `/usr/local`. Without it, dot-assembly falls back to the 6502 assembler (no 45GS02-only instructions).

---

## 11. Getting Started

### Prerequisites
- **C++17 Compiler** (GCC 9+, Clang 10+).
- **Libraries**: `spdlog`, `fmt`, `wxWidgets` (3.0+), `ALSA` (`libasound`), `nlohmann/json`.
- **Optional**: `SDL2` (game controllers in the GUI), `OpenSSL` (HTTPS in the C64 Ultimate's HTTP target; `libssl-dev`).
- **Test Tools**: `ca45` assembler (from [github.com/CTalkobt/m65compiler](https://github.com/CTalkobt/m65compiler)).
- **Documentation**: `pandoc` (optional, required for `make man`).

### Building
```bash
make all      # Build everything
make man      # Generate man pages
make -j 12 test   # Build and run the test suite (2200+ unit tests plus the MCP, GDB and monitor suites)
```

---

## 12. Development Standards
- Adhere to [STYLEGUIDE.md](STYLEGUIDE.md).
- Track updates in [CHANGELOG.md](CHANGELOG.md).
- See [CONTRIBUTING.md](CONTRIBUTING.md) for how to contribute.

---

## 13. License

mmemu is free software, licensed under the **GNU Affero General Public License v3.0 or later** (AGPL-3.0-or-later); see [LICENSE](LICENSE). If you distribute mmemu or a modified version, or run a modified version as a network service (such as the MCP server), you must make its source available under the same licence. Please offer your changes back to the project at https://github.com/CTalkobt/mmemu; see [CONTRIBUTING.md](CONTRIBUTING.md).

Third-party models and data used by the SID and GTIA emulation are credited in [NOTICE](NOTICE). The ROM images under `roms/` are not covered by this licence.
