# mmemu C64 Ultimate (`c64u`)

The Commodore 64 Ultimate is an FPGA C64 built on the Ultimate 64 Elite-II: a C64 with the 1541 Ultimate's features built in. mmsim's `c64u` machine is the `c64` machine (6510, VIC-II, SID, CIAs, PLA, drive 8, the same expansions) plus what the C64U adds. This page covers what is there so far (#425).

```bash
./bin/mmemu-cli -m c64u
./bin/mmemu-gui -m c64u
```

It uses the C64's ROMs (`roms/c64/basic.bin`, `kernal.bin`, `char.bin`).

---

## References

- The Ultimate's documentation: `../refs/1541u-documentation` (github.com/GideonZ/1541u-documentation), in particular `config/turbo_mode.rst`.
- The Ultimate's firmware: `../refs/1541ultimate` (github.com/GideonZ/1541ultimate), `software/u64/u64_config.cc` (the menu settings and what they write to the C64 core) and `software/system/u64.h` (the core's registers).
- The C64 core's HDL isn't public. Where the documentation and firmware don't say, mmsim's behaviour is noted below as unverified, to be checked against a real C64U.

The firmware's defaults make a C64U act as a stock C64: turbo off, every SID at `$D400`, no REU, the command interface off. mmsim's `c64u` starts the same way, so at 1 MHz it runs cycle for cycle as the `c64` machine does.

---

## Turbo

The CPU runs 1, 2, 3, 4, 6, 8, 10, 12, 14, 16, 20, 24, 32, 40, 48 or 64 cycles per phi cycle (the Elite-II's table, `speeds_u64ii`). The VIC-II, CIAs, SID and drive keep the phi clock, so raster timing, the TOD clock, jiffies and sound don't change; real-time pacing follows the phi clock too.

### Bad lines

With bad lines on, the CPU halts while the VIC-II holds BA low (bad lines, sprite fetches), as on a C64. With them off it carries on through those cycles. (On the real machine the CPU still waits for BA when it reaches the cartridge port or a real SID socket, which run at 1 MHz; mmsim has no external devices, so it never waits.)

### Turbo control (the menu)

The menu's settings are the turbo device's options: in the machine's JSON (`"options"` of the `u64_turbo` device), or with the CLI's `turbo` command.

| Option | Values | Default |
|--------|--------|---------|
| `control` | `off`, `manual`, `registers`, `enable-bit` | `off` |
| `speed` | MHz from the table above | `1` |
| `badlines` | `on`, `off` | `on` |

```
turbo                        state: the menu's settings and what's in force now
turbo control registers      let programs set the speed
turbo speed 48
turbo badlines off
```

- **off**: 1 MHz with bad lines. The registers below aren't there: `$D030`/`$D031` read as the VIC-II's unused registers (`$FF`).
- **manual**: the menu's speed and bad line setting; programs can't change them.
- **registers** (the firmware's "U64 Turbo Registers"): `$D031`, `$D07A` and `$D07B`.
- **enable-bit** ("TurboEnable Bit"): as registers, plus `$D030`.

### Registers

| Address | Access | Meaning |
|---------|--------|---------|
| `$D031` | read/write | bits 0-3: speed (an index into the table: 0 = 1 MHz ... 15 = 64 MHz); bit 7: 1 = bad lines off. Starts at the menu's settings; a reset returns it there. |
| `$D030` | read/write | enable-bit mode only. Write bit 0: 0 = 1 MHz with bad lines, 1 = `$D031`'s settings. Read bit 0: 1 while the turbo is on. |
| `$D07A` | write | SuperCPU "normal": `$D031`'s speed to 1 MHz. |
| `$D07B` | write | SuperCPU "turbo": `$D031`'s speed to 20 MHz. |

Unverified (not in the documentation or firmware): unused bits of `$D030`/`$D031` read 1; `$D07A`/`$D07B` keep `$D031`'s bad line bit; enable-bit mode starts with the turbo on; the registers are not mirrored.

Not modelled yet: the SuperCPU detect register `$D0BC`.

---

## Debugging

- `turbo` (CLI) shows the menu's settings and the speed and bad line setting in force.
- The device's registers and state are in the device view (`Turbo`).
- `deviceCycles()` (the GDB server's and the CLI's real-time pacing) counts phi cycles; the CPU's own cycle counter counts its cycles at the turbo speed.

---

## Still to do (#425)

- Extra SIDs (UltiSID and the sockets) at the C64U's configurable addresses, with the stereo mix.
- The REU and GeoRAM as the C64U's menu sets them (the `c64` machine's expansions are already there).
- The Ultimate Command Interface (`$DF1C`-`$DF1F`): DOS and control targets, file access from the C64 side.
- 1541/1571/1581 drives with images mounted from the host.
- The cartridge slot's cartridge emulation.
