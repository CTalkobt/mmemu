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
- The cartridge slot's HDL, which the Ultimate's REU and GeoRAM come from: `fpga/cart_slot/vhdl_source/reu.vhd` and `all_carts_v5.vhd` in the firmware repository.
- The C64 core's HDL isn't public. Where the documentation and firmware don't say, mmsim's behaviour is noted below as unverified, to be checked against a real C64U.

The firmware's defaults make a C64U act as a stock C64: turbo off, every SID at `$D400`, no REU (the `port` slot starts empty), the command interface off. mmsim's `c64u` starts the same way, so at 1 MHz its CPU runs cycle for cycle as the `c64` machine's does (its UltiSIDs default to the 8580 filter curve, as the firmware's do).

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

## SIDs

Two SID sockets and two UltiSIDs (the Ultimate's emulated SIDs), each at an address of its own (the `u64_sids` device, named `SID`). From the firmware's address decoding (`u64_config.cc`: `get_sid_addresses`, `fix_splits`, `auto_mirror`) and `config/multi_sid.rst`.

| Option | Values | Default |
|--------|--------|---------|
| `socket1`, `socket2` | `off`, `6581`, `8580` (a chip fitted and enabled) | `off` |
| `socket1Addr`, `socket2Addr`, `ultisid1Addr`, `ultisid2Addr` | `unmapped`, `$D400`-`$D7E0` or `$DE00`-`$DFE0` in steps of `$20` | `$D400` |
| `socketSplit` (the firmware's Ext DualSID Range Split) | `off`, `a5`-`a9` | `off` |
| `ultisidSplit` (UltiSID Range Split) | `off`, `a5`, `a6`, `a7`, `a8`, `a5a6`, `a5a8`, `a7a8` | `off` |
| `mirroring` (Auto Address Mirroring) | `on`, `off` | `on` |
| `ultisid1Filter`, `ultisid2Filter` | `8580lo`, `8580hi`, `6581`, `6581alt`, `u2low`, `u2mid`, `u2high` | `8580lo` |
| `socket1Vol`, `socket2Vol`, `ultisid1Vol`, `ultisid2Vol` | `off`, `-42` to `6` (dB) | `0` |

```
sids                          the map: each decode's address, base/mask/split, volume
sids ultisid2addr $D420
sids ultisidsplit a7a8        8 SIDs: $D400/$D480/$D500/$D580 and $D420/$D4A0/$D520/$D5A0
sids mirroring off
```

- **Decoding**: A11-A4 of an address in `$D400`-`$D7FF` or `$DE00`-`$DFFF` (`$D400` = `$40`) is compared with each decode's base under its mask (`$FE`: a SID is 32 bytes). A range split takes its address bits out of the mask and picks one of two or four SID engines with them: with `a7a8`, UltiSID 1 at `$D400` has A at `$D400`, B at `$D480`, C at `$D500`, D at `$D580`.
- **Mirroring**: A5-A9 become don't care wherever all four decodes in `$D400`-`$D7FF` agree on them (disabled sockets included, as in the firmware). The default (everything at `$D400`) fills `$D400`-`$D7FF` with mirrors, as a C64's SID does.
- **Writes** reach every decode that matches; **reads** come from the first that matches, in the order socket 1, socket 2, UltiSID 1, UltiSID 2 (unverified: the core isn't public).
- **Sockets** play only when given a chip; mmsim models the chip with its SID.
- **UltiSID filter curves**: the two 6581 curves use mmsim's 6581 filter, the rest its 8580 filter (the U2 curves aren't modelled separately).
- **Mixer**: each source's volume, summed to mono and halved, so the default (both UltiSIDs at `$D400`, playing the same) is as loud as one SID. Panning is left out: the front ends play mono.
- The SID scope and `sid voices` show each playing SID (`UltiSID 1A` ...).

---

## REU and GeoRAM

The menu's RAM Expansion Unit setting (Disabled, Enabled, GeoRAM Mode) is the machine's `port` expansion slot, and REU Size is the option. The REU Preload Image is an image file passed as the option:

```
expansion port reu 16M          REU Size 16 MB
expansion port reu my.reu       a preloaded image (its size sets the REU Size)
expansion port georam 2M        GeoRAM mode
expansion port                  disabled
```

Both default to 2 MB, the menu's default size. They are the Ultimate's own (`"settings": {"model": "ultimate"}` in the machine's JSON), which differ from the `c64` machine's Commodore REU and classic GeoRAM:

- **REU** (`reu.vhd`, `g_extended` false as in every released build):
  - Its registers are at `$DF00`-`$DF1F` only, with no mirrors to `$DFFF`. `$DF0B`-`$DF17` read `$FF`; `$DF18`-`$DF1F` aren't driven.
  - The REU address is masked to the size. Below 512K the bank wraps at the size, so a 256K unit mirrors its lower half (on a 1764 the upper half floats). Above 512K the bank's top five bits come from the bank register as written and the counter wraps within that 512K. The bank reads `11111` and the counter's bits 16-18.
  - A command starts its DMA a cycle late (the start delay, 1 at reset).
  - A verify mismatch stops on the byte that differs: the addresses and length stay on it, with no end of block, no autoload and the `$FF00` bit as written.
  - The IRQ follows the mask, so clearing a mask bit drops it.
  - The DMA moves one byte per phi2 cycle (a swap takes two) whatever the turbo speed.
- **GeoRAM** (`all_carts_v5.vhd`, `c_georam`): sizes from 128K to 16M, the REU's. Writes are ANDed with the size's mask; `$DFFE` bits 0-5 are the page and bits 6-7 the bank's top two bits (used at 8M and 16M), `$DFFF` the 16 KB block.

Unverified: how the DMA shares the bus with the VIC-II on the Ultimate (mmsim keeps the Commodore REU's BA timing, from VICE's and Denise's tests), and whether the C64U's core instantiates the REU with `g_extended` off as the other Ultimate boards do.

---

## Debugging

- `turbo` (CLI) shows the menu's settings and the speed and bad line setting in force.
- `sids` (CLI) shows the SID map; the device view has the turbo's registers (`Turbo`) and the SID map (`SID`).
- `deviceCycles()` (the GDB server's and the CLI's real-time pacing) counts phi cycles; the CPU's own cycle counter counts its cycles at the turbo speed.

---

## Still to do (#425)

- Stereo: the front ends play one mono stream, so the mixer's panning isn't heard.
- The Ultimate Command Interface (`$DF1C`-`$DF1F`): DOS and control targets, file access from the C64 side.
- 1541/1571/1581 drives with images mounted from the host.
- The cartridge slot's cartridge emulation.
