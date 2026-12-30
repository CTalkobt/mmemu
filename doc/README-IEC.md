# mmemu Virtual IEC Bus Device

> The C64's drive 8 is now `IecDrive` (`iec_drive`, `src/plugins/devices/iec_drive/`): the line-level 1541 the C128 and Plus/4 use, also an `IPortDevice` for a CIA port, registered by the same plugin as `virtual_iec`. Its host-folder DOS tries `<name>.prg` for a name without an extension, as VICE's file-system drive does. `VirtualIECBus` below stays available but no machine uses it; its loads stalled after `LOADING` (#348).

`VirtualIECBus` provides Level 2 (protocol-level) Commodore Serial Bus (IEC) emulation. It handles the ATN/CLK/DATA handshake at the signal level so that standard KERNAL disk routines work without emulating a full 1541 drive internally.

For a faster alternative that bypasses the serial protocol entirely, see the [CBM KERNAL HLE Plugin](README-CBM-HLE.md).

---

## 1. IEC Bus Basics

The Commodore Serial Bus uses open-collector (wired-OR) logic on three primary signal lines:

| Line | Direction | Description |
|------|-----------|-------------|
| **ATN** | Host → Device | Attention: host is broadcasting a command byte. |
| **CLK** | Talker → Listener | Clock: synchronises each data bit. |
| **DATA** | Talker or Listener | Carries data bits; also used for handshake acknowledge. |

A line is logical **True** (1) when pulled low (0 V) and **False** (0) when released high (+5 V). Multiple devices share the same lines; any device can assert True regardless of others.

---

## 2. State Machine

`VirtualIECBus` progresses through the following states on each `tick()` call:

```
IDLE → ATTENTION → ADDRESSING → ACKNOWLEDGE
                                   ↓
                             READY_TO_RECEIVE / READY_TO_SEND
                                   ↓
                             RECEIVING / SENDING
```

| State | Entry condition | Device action |
|-------|-----------------|---------------|
| `IDLE` | ATN released | All lines released |
| `ATTENTION` | ATN asserted by host | Device pulls DATA after ~2000 cycles |
| `ADDRESSING` | ATN still asserted | Receive 8-bit command via CLK/DATA edges |
| `ACKNOWLEDGE` | Command byte received | DATA held low until ATN released |
| `READY_TO_RECEIVE` | LISTEN command for our unit | Wait for data bytes |
| `READY_TO_SEND` | TALK command for our unit | Prepare data for transmission |

The state machine processes up to two transitions per `tick()` call so that accumulated cycles carry across a state boundary (e.g., detecting ATN and satisfying the ATTENTION threshold in a single `tick(3000)` call).

---

## 3. CIA / VIA Port Mapping

### C64 — CIA #2 Port A (`$DD00`)

| Bit | Direction | Signal |
|-----|-----------|--------|
| 3 | Output | ATN OUT |
| 4 | Output | CLK OUT |
| 5 | Output | DATA OUT |
| 6 | Input | CLK IN (bus CLK reflected back) |
| 7 | Input | DATA IN (bus DATA reflected back) |

`writePort(val)` reads bits 3–5 to update the host's contribution to the bus. `readPort()` combines the host's outputs with the virtual device's outputs (wired-OR) and returns bits 6–7.

### VIC-20 — VIA #2

The same bit mapping applies; connect via `iecWiring` in the machine JSON.

---

## 4. JSON Machine Wiring

Add an `iecWiring` section to a machine descriptor to attach `VirtualIECBus` to a CIA or VIA port:

```json
"devices": [
  { "type": "virtual_iec", "name": "IEC", "baseAddr": null }
],
"iecWiring": {
  "device": "IEC",
  "busPort": { "device": "CIA2", "port": "A" }
}
```

The loader casts the named device to `IPortDevice` and calls `setPortADevice()` (or `setPortBDevice()`) on the target CIA/VIA.

Several drives share one bus with `"devices"` in place of `"device"` (the C64 Ultimate's drives A and B):

```json
"iecWiring": {
  "devices": ["DriveA", "DriveB"],
  "busPort": { "device": "CIA2", "port": "A" }
}
```

The computer drives every one of them, and reads CLK and DATA as the wired AND of what each pulls (`CombinedPortDevice`).

`IecDrive` (`iec_drive`, the C64's drive 8) takes the options `unit` (8-11), `power` (on/off: off, it never answers and pulls nothing; on again, it starts afresh) and `type` (1541/1571/1581: a label, since its DOS reads D64, D71 and D81 alike; mounting a D71 or D81 sets it, a D64 turns a 1581 back into a 1541) and `mode` (`dos`, its own DOS; `true`, a true drive of its type, `Drive1541` with its CPU and DOS ROM, answering in its place on the same port: a 1541 or 1571 reads D64/G64/P64, a 1571 D71/G71 too, a 1581 D81; mounting an image picks the model, as the type does in `dos` mode). In true mode the C128's fast serial bytes go to and from the true drive's CIA (README-1541). The CLI's `drives` lists the drives and sets them (`drives b power on`).

---

## 5. C++ API

```cpp
#include "virtual_iec.h"

// Construction
VirtualIECBus iec(8);       // unit number 8 (default)

// IPortDevice — called by the CIA/VIA on every port read/write
uint8_t readPort();          // returns combined CLK-IN / DATA-IN bits
void    writePort(uint8_t);  // sets ATN-IN, CLK-IN, DATA-IN from host bits
void    setDdr(uint8_t);     // data direction register (informational)

// IOHandler lifecycle
void tick(uint64_t cycles);  // advance state machine
void reset();                // return to IDLE, clear all lines

// Disk image management (stubs; full implementation in Phase 15.3)
bool mountDisk(int unit, const std::string& path);
void ejectDisk(int unit);
```

---

## 6. Testing

```
src/plugins/devices/virtual_iec/test/test_virtual_iec.cpp
  virtual_iec_handshake — verifies IDLE→ATTENTION→ADDRESSING cycle.
src/plugins/devices/virtual_iec/test/test_iec_d64.cpp
  iec_d64_mount — verifies .d64 image mounting and sector reading via IEC state machine.
```

Run with `make test`.

---

## 7. Source Layout

```
src/plugins/devices/virtual_iec/
├── main/
│   ├── virtual_iec.h          — class declaration, state enum, port mapping
│   ├── virtual_iec.cpp        — state machine, bit transfer, command dispatch
│   └── plugin_init.cpp        — mmemuPluginInit() entry point
└── test/
    ├── test_virtual_iec.cpp   — handshake unit test
    └── test_iec_d64.cpp       — D64 disk image unit test
```

The plugin is built as `lib/mmemu-plugin-virtual-iec.so` and loaded automatically by the plugin loader.

---

## 8. File types in host folders

**CBM file types in a host folder** (`CbmHostDos::setCbmTypes`, on for the PET's drive and every `IecDrive`; the X16's CMDR-DOS keeps raw names):

| Host file | On the bus |
|-----------|------------|
| `NAME.prg`, `NAME.seq`, `NAME.usr` (any case) | `NAME`, PRG / SEQ / USR |
| `*.P00`, `*.S00`, `*.U00`, `*.R00` with VICE's `C64File` header | the header's name and type (a REL file's record length is in it) |
| anything else | the host name, PRG |

- A read with no type finds any of them but a REL (`NAME`, then `NAME.prg`/`.seq`/`.usr`, then a container); `,P`/`,S`/`,U` take only that type, and a file of another type gives `64,FILE TYPE MISMATCH`.
- A write with no type is a PRG on channels 0 and 1 (SAVE) and a SEQ on the others, as on a 1541. PRGs are written under the name as given (as before), SEQ and USR files as `NAME.seq`/`NAME.usr` (a name that already ends so keeps it). A name is taken by any type: `63,FILE EXISTS` unless `@0:` replaces a file of the same type. `,A` appends, `S0:` scratches and `R0:new=old` renames by the CBM name (an extension goes with the file; a container's header takes the new name).
- REL files: `OPEN 2,8,2,"NAME,L,"+CHR$(n)` makes `NAME.r00` with records of n bytes (an existing one keeps its length). `PRINT#` fills the current record (the rest `$00`) and moves to the next; `P` + `CHR$(96+sa)` + record low/high + byte (from 1) picks one (`50,RECORD NOT PRESENT` past the end, where a write adds records: `$FF` then `$00`s); a read gives a record up to its last non-zero byte, with EOI on it.
- Block counts in the listing are 254 data bytes a block, as on a disk.
- The Ultimate's own firmware names PRGs `NAME.prg` too and lists unknown host files as SEQ; mmsim keeps writing PRGs under the plain name and lists unknown files as PRG, as VICE's file-system device does.

---

## 9. Limitations

- `VirtualIECBus` is one device (unit 8). Several `IecDrive`s share a bus through `"devices"` (section 4), with the KERNAL's timing, EOI included.
- `IecDrive`'s DOS mode answers the KERNAL's protocol only: fast-loaders and drive code (`M-E`/`M-W`) need a true drive (`mode true`, doc/README-1541.md), which runs the drive's own CPU and DOS ROM.
