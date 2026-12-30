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

The firmware's defaults make a C64U act as a stock C64: turbo off, every SID at `$D400`, no REU (the `port` slot starts empty), the command interface off (`uci on` turns it on). mmsim's `c64u` starts the same way, so at 1 MHz its CPU runs cycle for cycle as the `c64` machine's does (its UltiSIDs default to the 8580 filter curve, as the firmware's do).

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
| `socket1Pan`, `socket2Pan`, `ultisid1Pan`, `ultisid2Pan` | `left5` ... `left1`, `center`, `right1` ... `right5` (or `-5` to `5`) | sockets `left3` / `right3`, UltiSIDs `center` |

```
sids                          the map: each decode's address, base/mask/split, volume
sids ultisid2addr $D420
sids ultisidsplit a7a8        8 SIDs: $D400/$D480/$D500/$D580 and $D420/$D4A0/$D520/$D5A0
sids mirroring off
sids ultisid2pan right5       UltiSID 2 on the right only
```

- **Decoding**: A11-A4 of an address in `$D400`-`$D7FF` or `$DE00`-`$DFFF` (`$D400` = `$40`) is compared with each decode's base under its mask (`$FE`: a SID is 32 bytes). A range split takes its address bits out of the mask and picks one of two or four SID engines with them: with `a7a8`, UltiSID 1 at `$D400` has A at `$D400`, B at `$D480`, C at `$D500`, D at `$D580`.
- **Mirroring**: A5-A9 become don't care wherever all four decodes in `$D400`-`$D7FF` agree on them (disabled sockets included, as in the firmware). The default (everything at `$D400`) fills `$D400`-`$D7FF` with mirrors, as a C64's SID does.
- **Writes** reach every decode that matches; **reads** come from the first that matches, in the order socket 1, socket 2, UltiSID 1, UltiSID 2 (unverified: the core isn't public).
- **Sockets** play only when given a chip; mmsim models the chip with its SID.
- **UltiSID filter curves**: the two 6581 curves use mmsim's 6581 filter, the rest its 8580 filter (the U2 curves aren't modelled separately).
- **Mixer** (`U64Config::setMixer`): stereo. Each source plays at its volume and pan. The pan law is the firmware's `pan_ctrl`: left gets `pan_ctrl[10 - pan]` / 256, right `pan_ctrl[pan]` / 256, from 0 to 256, so `center` is 181 on each side (-3 dB). Each source is halved and scaled so that a centred one keeps its level: the default (both UltiSIDs centred at `$D400`, playing the same) is as loud as one SID on each side. The GUI plays it in stereo, and `recordaudio` writes a stereo WAV.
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

## Command interface

The Ultimate Command Interface (UCI) lets a C64 program send commands to the Ultimate's firmware and read the replies. Programs use it for file access, the clock, loading REU images and the network. Like the firmware, mmsim starts with it off, as the menu's Command Interface setting is:

```
uci on                  the menu's Command Interface: Enabled
uci root ~/c64files     the host directory Ultimate DOS sees as /Usb0/
uci volume Usb1         the volume's name (default Usb0)
uci home /Usb0/games/   the home directory (DOS_CMD_COPY_HOME_PATH)
uci network on          the network target on the host's network (off by default)
uci softiec on          the Software IEC drive: uci (UCI only, the default), on (on the bus too), off
uci softiec folder ~/c64   the host folder it serves (default: the folder mmemu runs in)
uci softiec unit 10     its device number, 8-30 (default 11)
uci                     the state, the DOS paths, the volume and the network
```

The machine JSON sets the same options on the `UCI` device (`enabled`, `root`, `volume`, `home`, `network`, `softiec`, `softiecFolder`, `softiecUnit`).

**Registers** (`command_protocol.vhd`):

| Addr | Read | Write |
|------|------|-------|
| `$DF1B` | the Software IEC drive's device number (31 with the drive off) | - |
| `$DF1C` | status: 7 data, 6 status, 5-4 state, 3 error, 2 abort, 1 accepted, 0 new command | control: 7 DMA, 6 trigger, 5 IRQ, 3 clear error, 2 abort, 1 data accepted, 0 push command |
| `$DF1D` | `$C9` (`$49` with the IRQ on) | command byte |
| `$DF1E` | response data (`$00` when empty) | - |
| `$DF1F` | status data (`$00` when empty) | - |

- `$DF18`-`$DF1A` read `$FF`. With the Ultimate's REU fitted, the REU keeps `$DF00`-`$DF17`.
- The states are 00 idle, 01 busy, 10 data (last part) and 11 data (more to come). A push while not idle sets the error bit.
- The queues hold 896 bytes of command (the last byte takes any extra), 896 of response and 256 of status.
- The IRQ (control bit 5, given with the push) is on in the data states until a queue read or a data accept, and is shared with the C64's IRQ line.

**Targets** (the command's first byte, its bit 7 meaning "no reply"):

- **1 and 2: Ultimate DOS** (`dos.cc`). Each has its own path, open file and directory listing. The Ultimate's root `/` holds one volume, `/Usb0/`, which is the host directory. Names match case-blind, as on FAT. Every command is there: open, close, read (512-byte parts), write, seek, file info, stat, delete, rename, copy, change directory, get path, open and read directory, create directory, home path, load and save REU (into the fitted REU's RAM), get and set time, and echo. Status texts are the firmware's (`82,FILE NOT FOUND`) or its file system's (`FILE DOESN'T EXIST`, `FILE EXISTS`, `ACCESS DENIED`).
  - Open flags follow the firmware's code (`FileManager::fopen_impl`): `$04` (create new) refuses an existing file even with `$08`, whatever the manual says about `$0E`.
  - Set time moves the Ultimate's clock as an offset from the host's; the host's clock stays.
  - Mount, unmount and swap disk act on drives A and B (see Drives).
  - **Disk images are directories** (`filesystem_d64.cc`), as on the Ultimate. Change directory into a D64, D71 or D81 (`/Usb0/GAMES.D64/`) and it lists the disk's name first, as a volume entry (attribute `$08`, 24 bytes of the header: name, padding, ID, DOS type). Each file follows in directory order: its PETSCII name with no extension, `$01` if locked, `$10` for a DIR. Names are given in their FAT form, which is the name with `{hex}` for bytes FAT can't hold, then the type in lower case (`HELLO.prg`, `COPY{2F}ALL.prg`). They match case-blind, with `*` and `?`.
    - Stat gives the size as blocks × 254, the entry's date and time, the type as the extension (SEQ, PRG, USR, REL, CBM; CVT for GEOS) and the PETSCII name.
    - Opening a file reads its block chain; a REL file starts with its record size and 0. Read, write, seek and the REU commands then work as on any file.
    - A new or written file (SEQ, PRG or USR; the type comes from the extension, PRG if none) goes back into the image when it is closed. Delete and rename work inside an image. Copy works into and out of one, with the firmware's names. A read-only image answers `WRITE PROTECTED`.
  - Not modelled: creating REL or GEOS files in an image, and GEOS files as CVT (they read as their block chain); D81 partitions and subdirectories; directories created in an image (`ACCESS DENIED`); an image open in a drive and changed here at the same time; the RAM disk commands, which answer `21,UNKNOWN COMMAND`.
- **4: Control** (`control_target.cc`): identify (`CONTROL TARGET V1.1`) and the hardware info's product, `Ultimate 64-II` (the Elite-II board's name; unverified on a C64U). Its other commands act on the Ultimate's own hardware and answer `21,UNKNOWN COMMAND`.
- **3: Network** (`network_target.cc`): TCP and UDP sockets, on the host's own network stack. Off until `uci network on`, because a program then reaches the host's network. See Network below.
- **5: Software IEC** (`softiec_target.cc`): LOAD, SAVE and the channel calls straight into the Software IEC drive, bypassing the serial bus. See Software IEC below.
- **6: HTTP** (`http_target.cc`): HTTP requests built from header and body handles, made on the host's network. See HTTP below.
- **Others** answer as an absent target does: identify gives `NO TARGET`.

Network commands that use a socket run in order on a worker thread, as on the Ultimate, and the state reads busy until each finishes. The rest answer at once. The DMA and trigger bits (the Ultimate holding the C64 while it works) do nothing.

### Network

The network target's commands (the command's second byte):

| Cmd | Name | Command | Reply |
|-----|------|---------|-------|
| `$01` | IDENTIFY | | `ULTIMATE-II NETWORK INTERFACE V1.0` |
| `$02` | GET_INTERFACE_COUNT | | 1 (0 with the network off) |
| `$04` | GET_NETADDR | interface | MAC (6 bytes) |
| `$05` | GET_IPADDR | interface | address, netmask, gateway (12 bytes) |
| `$06` | SET_IPADDR | interface, 12 bytes | |
| `$07` | OPEN_TCP | port LE, host name or address | handle |
| `$08` | OPEN_UDP | port LE, host | handle |
| `$09` | CLOSE_SOCKET | handle | |
| `$0A` | OPEN_UDP_LOCAL | remote port LE, local port LE (0: any), host | handle, bound port LE |
| `$10` | READ_SOCKET | handle, length LE (at most 1472) | count LE (`$FFFF`: none), data |
| `$11` | WRITE_SOCKET | handle, data | count LE |
| `$17` | SEND_TO | handle, a.b.c.d, port LE, data | count LE |
| `$18` | RECV_FROM | handle, length LE | count LE, a.b.c.d, port LE, data |
| `$19` | SET_PEER | handle, a.b.c.d, port LE (0.0.0.0:0 = none) | handle, local port LE |

- **The interface** is the host's first IPv4 interface that is up (not the loopback). GET_IPADDR gives its address, netmask and default gateway (the gateway on Linux only), and GET_NETADDR its MAC. SET_IPADDR changes only what GET_IPADDR reports.
- **Reads never wait.** With nothing queued, READ answers `$FF $FF` and `02,NO DATA: 11`. A read longer than a reply block (895 bytes) comes in several parts (state 11, data more), with the count in the first and the status in the last. On TCP, `01,CONNECTION CLOSED BY HOST` means the peer closed, and the handle is gone. On UDP a datagram longer than the read loses the rest and says `04,DATAGRAM TRUNCATED: <its length>`.
- **UDP.** A socket opened to an address takes datagrams only from it, until SET_PEER `0.0.0.0:0` lets any source in (WRITE then refuses: SEND_TO only). Opened to `0.0.0.0`, it only receives, from any address whose source port is the remote port given. OPEN_UDP_LOCAL refuses the firmware's own ports (64, 68, 53248) and ports in use with `89,PORT IN USE`.
- **Statuses and error numbers** are the firmware's. A host error is shown as newlib's number for it, which is what the Ultimate prints: 11 no data, 9 a bad handle, 121 a send with no destination. A refused connect shows 104, as lwIP reports it.
- **With the network off** there is no interface: a name doesn't resolve (`84,UNRESOLVED HOST`) and a connect to an address fails as with no route (`11,ERROR ON CONNECT: 118`).
- **A C64 reset** closes every socket the program opened. An aborted command is cancelled; a socket it opened is closed.
- Not modelled: the firmware's limit of 8 queued UDP datagrams over all sockets (the host's kernel keeps its own queue), its four job slots, and multicast.

### Software IEC

The Ultimate's Software IEC drive is a drive of its firmware's own that serves files from its storage. mmsim's is a third serial-bus drive, `SoftIEC`, serving a host folder through the same DOS as drives A and B in dos mode. As in the firmware's menu ("IEC Drive"), it is in one of three modes:

- **UCI only** (the default): the command interface's target 5 reaches it; the serial bus doesn't see it.
- **On**: on the serial bus as well, at its device number (default 11, "Soft Drive Bus ID").
- **Off**: neither. Every target 5 command answers `$05`.

`$DF1B` gives its device number while the command interface serves it, and 31 when it is off (`announce_kernal_device`). The Ultimate's HyperSpeed KERNAL reads it to send that device's calls through target 5.

Target 5's commands (the second byte; `doc/uci_softiec_target` v1.0). Its statuses are single bytes:

| Cmd | Name | Command | Reply | Status |
|-----|------|---------|-------|--------|
| `$01` | IDENTIFY | | `SOFTWARE IEC TARGET V1.0` | `00,OK` |
| `$10` | LOAD_SU | sa, verify, address LE, end LE, name | the file's address LE | `$00`, `$01` not found |
| `$11` | LOAD_EX | sa, verify | | `$00` + the end address LE; verify: `$00` or `$80` |
| `$12` | SAVE | verify, sa, start LE, end LE, name | | `$00`, `$02` save error |
| `$13` | OPEN | sa, -, name | | none |
| `$14` | CLOSE | sa | | `00,OK` |
| `$15` | CHKIN | sa | the channel's data | none, then `$00` |
| `$16` | CHKOUT | sa (`$Fx` open, `$Ex` close), -, data | | `00,OK` |

- LOAD_SU opens the file on channel 0 and gives its address. With secondary address 0 the load goes to the address given instead. LOAD_EX then loads the rest into memory (or compares it), up to `$FFFF`, and closes the file. SAVE writes the address and the memory from start up to end. Both move bytes through the C64's address space as the Ultimate's DMA does.
- CHKIN reads ahead: the first part has up to 32 bytes, each later part (data more) up to 256. A program ends a CHKIN by aborting it, and the bytes it didn't read stay for the next CHKIN: the abort tells the target how many it read (the response pointer).
- Not modelled: the firmware's partition and name commands (`$20`-`$23`: add and delete partition, FAT name, IEC name), which aren't in the v1.0 document; they answer `$04`, the target's unknown command.

### HTTP

Target 6 (`http_target.cc`, `doc/uci_http_target`) makes HTTP requests for the C64. A program creates a header from a URL, and optionally a body, then exchanges them with the server. There are 16 header and 16 body handles.

| Cmd | Name | Command | Reply |
|-----|------|---------|-------|
| `$01` | IDENTIFY | | `ULTIMATE HTTP TARGET V1.0` |
| `$10` | FREE_ALL | | |
| `$11` | HEADER_CREATE | verb (1 GET, 2 PUT, 3 POST, 4 PATCH, 5 DELETE, 6 HEAD, 7 OPTIONS, 8 CONNECT, 9 TRACE), URL | handle |
| `$12` | HEADER_FREE | handle | |
| `$13` | HEADER_ADD | handle, `Key: value` (replaces the key) | |
| `$14` | HEADER_QUERY | handle, key | value |
| `$15` | HEADER_LIST | handle, index (0: all) | `Key: value` lines, each ending in CR |
| `$21` | BODY_CREATE | format (1 binary, 2 JSON object, 3 JSON array, 4 URL encoded) | handle |
| `$22` | BODY_FREE | handle | |
| `$23`-`$27` | BODY_ADD_INT, BOOL, STRING, OBJECT, ARRAY | handle, key length, key, value | |
| `$28` | BODY_UP | handle | |
| `$29` | BODY_REMOVE | handle, path | |
| `$2A` | BODY_QUERY | handle, path | type (1 integer, 2 bool, 3 string, 4 object, 5 array), value |
| `$2B` | BODY_MOVE | handle, path | |
| `$2C` | BODY_ADD_BINARY | handle, data | |
| `$2D` | BODY_ADD | handle, typed values (as BODY_QUERY gives them) | |
| `$2E` | BODY_CLEAR | handle | |
| `$31` | DO_EXCHANGE_OBJ | header, body (none if not a body handle) | the response's header and body handles |
| `$32` | DO_EXCHANGE_RAW | header, body | the response body, in parts |

- The statuses are the firmware's texts: `000 OK`, `400 BAD COMMAND`, `400 BAD REQUEST`, `500 BAD FORMAT`, `507 NO HEADER SLOT` and so on. A path error names the path (`400 BAD FORMAT: ELEMENT nope NOT FOUND`).
- A path is names separated by `/`, with a list index as `%n` or `[n]`: `user/cars%2`.
- A JSON body goes out as the firmware renders it, one member a line. A URL encoded body goes out as `name=value&...`. A body adds `Content-Type` and `Content-Length` unless the header has them.
- An object exchange parses the response body as JSON and gives a header handle with the response's lines and a body handle with its JSON. Its status is the response's status line (`200 OK`, `404 Not Found`), or `400 NO VALID JSON`. A raw exchange gives the body as it came, in parts of 895 bytes. The first part's status is the response header (up to 255 bytes); the later parts say `000 OK`.
- An exchange runs on a worker thread while the interface reads Command Busy. One that fails (no connection, a response the firmware's parser refuses, a body cut short, 30 seconds without progress) answers `503 SERVICE UNAVAILABLE`. An abort lets the C64 go at once. Up to four exchanges can wait behind a running one.
- Exchanges go over the host's network, which `uci network on` opens. With it off, every exchange answers 503.
- **HTTPS.** In the firmware, an `https://` URL only chooses port 443: the request still goes out as plain HTTP, so an HTTPS server refuses it. mmsim built with OpenSSL goes beyond the firmware and speaks TLS (1.2 or later). The server's certificate must chain to one the host trusts and name the URL's host (or its address); a failed handshake or certificate answers 503. Built without OpenSSL (the Makefile looks for it with `pkg-config openssl`), mmsim does what the firmware does.
- A response body is kept up to 16383 bytes. Interim `1xx` responses are passed over. A HEAD request's response has no body.
- Not modelled: multipart response bodies (the firmware keeps only the last part's data) and the firmware's limit of 20 response header lines.

---

## Drives

The Ultimate has two drives, A and B (`drive/c1541.cc`). Drive A starts on at unit 8 and drive B off at unit 9, each a 1541. Both sit on the C64's serial bus. Each is an `IecDrive` (README-IEC) in one of two modes:

- `dos` (the default): mmsim's own drive, which answers the serial protocol itself. It is fast, reads D64, D71 and D81, and can serve a host folder.
- `true`: a true drive of the drive's type (`drive1541`, README-1541) with its own 6502 and DOS ROM, as the Ultimate's FPGA drives are (`cpu_part_1571.vhd`, `cpu_part_1581.vhd`). A 1541 or 1571 reads GCR off the disk as it turns: D64, G64 and P64, and on a 1571 D71 and G71 too. A 1581 reads a D81 through its WD1772. Fast loaders and copy protection work. The ROMs are `roms/c64/dos1541.bin`, `dos1571.bin` (310654-05) and `dos1581.bin` (318045-02), the Ultimate's own.

```
drives                  both drives: power, unit, type, what is mounted
drives b power on       the menu's Drive: Enabled
drives a unit 10        Drive Bus ID (8-11)
drives a type 1571      Drive Type (1541, 1541-II, 1571, 1581)
drives a mode true      a true drive of its type (dos: mmsim's own drive)
disk mount 9 game.d64   an image (or a host folder) on unit 9
```

- **Mode**: switching carries the mounted image over when the other mode can read it (a D64, D71 or D81 both ways; a G64 or G71 is dropped on the way back to `dos`), and a changed image is written back first.
- **Type**: mounting an image sets it as the firmware does (a D71 or G71 makes a 1571, a D81 a 1581, a D64 a 1541 unless the drive is a 1571). In `dos` mode it is a label: mmsim's drive reads D64, D71 and D81 whatever its type. In `true` mode it is the drive: setting it loads that model's ROM and resets the drive, keeping the image if the new model takes it.
- **Power**: a drive that is off doesn't answer and pulls nothing. With both off, a LOAD gives `?DEVICE NOT PRESENT`. With one on, a LOAD from the other's unit sets ST to `$80` (the drive that is on answers the ATN bytes, so the LISTEN goes through) and the KERNAL then waits for a talker.
- **Ultimate DOS** (the command interface) mounts on them: `DOS_CMD_MOUNT_DISK` by unit among the drives that are on, or with ID 0 on the drive last mounted on (or A); `DOS_CMD_UMOUNT_DISK`; `DOS_CMD_SWAP_DISK` takes the next image of a set (`GAME1.D64` to `GAME2.D64`; after the last it starts again from `1` or `B`, because the firmware never tries `0` or `A`). A file that isn't D64/D71/D81/G64/G71 answers `89,NOT A DISK IMAGE`; one the drive can't read answers `91,INCOMPATIBLE IMAGE` (G64/G71 in `dos` mode; a true drive takes all five, becoming the model the image needs). The status stays `00,OK` if the mount fails, as in the firmware.
- Not modelled: in `dos` mode a drive with nothing mounted serves the folder mmsim runs in, as the `c64`'s drive 8 does; the 1571's MFM disks; the Ultimate's 1571 leaves its CIA's IRQ unconnected, where mmsim (as the real 1571) connects it.

---

## Cartridges

`cart <file.crt>` plugs a cartridge into the slot, as the Ultimate's menu runs a `.crt`. The types and their banking follow the firmware's cartridge logic (`all_carts_v5.vhd`) and CRT loader (`c64_crt.cc`). The plain C64 uses the same code; see [README-C64.md](README-C64.md) section 2.3.1 for the list. A cartridge's I/O reads at `$DE00-$DFFF` are answered before the REU's or the command interface's. Writes there reach every device.

As the firmware's `configure_cart` does, a cartridge switches off what of the Ultimate's I/O it has no room for while it is plugged in:
- Types with all of IO1/IO2 (Action Replay, Atomic Power, KCS, Epyx, Westermann, Final Cartridge I and III, Blackbox V3/V4, Magic Desk Plus, EasyFlash) switch off the REU (or GeoRAM) and the command interface at `$DF1C`.
- So do Super Games and Blackbox V8, which have `$DFxx` only.
- An EasyFlash needs the command interface: it is on at `$DE1C-$DE1F` (the slot base `$DE18`) even when the menu has it off.
- Subtype 1 of the EasyFlash and the Final Cartridge III leaves room for the REU.
- Types with `$DExx` only (Ocean, GMod2, Retro Replay, ...) leave both on.

When the cartridge goes, the settings rule again. `uci` and the device views say when a cartridge has switched something off. The firmware's ACIA and sampler prohibits have nothing to act on (the SwiftLink in the `rs232` slot is a cartridge of its own, not the Ultimate's modem). A device fitted after the cartridge doesn't learn of it until the cartridge is attached again.

The freezers (Action Replay, Atomic Power, Retro Replay, Final Cartridge I and III, Super Snapshot 5, KCS) freeze with `freeze`, Control > Freeze Cartridge or MCP `freeze_cartridge`, as the Ultimate's freeze button does. The Retro Replay follows the real cartridge where the Ultimate differs (32 KB of RAM, its banking, its `$DE00` read); see README-C64.md.

## Debugging

- `turbo` (CLI) shows the menu's settings and the speed and bad line setting in force.
- `uci` (CLI) shows the command interface's state, including the network's address and open sockets; the device view (`UCI`) has its registers.
- `sids` (CLI) shows the SID map; the device view has the turbo's registers (`Turbo`) and the SID map (`SID`).
- `deviceCycles()` (the GDB server's and the CLI's real-time pacing) counts phi cycles; the CPU's own cycle counter counts its cycles at the turbo speed.

---

## Still to do (#425)

- Nothing listed.
