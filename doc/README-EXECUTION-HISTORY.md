# Execution history (bulk instruction, write and memory map records)

`DebugContext::history()` (`src/libdebug/main/execution_history.h`) records every
instruction the CPU runs, every memory write its buses report and every change
to the memory map, as fixed-size records in three rings. A front end that keeps its own history (m65ide's recorder)
reads them in bulk between run slices, so it doesn't need to be an
`ExecutionObserver` called on every instruction.

It is off until `history().enable()` and costs one predictable branch per
instruction while off.

## Records

`HistoryInstr`, 40 bytes, one per instruction that runs (an instruction a
breakpoint stopped is recorded when it runs on resume):

| Field | Meaning |
|-------|---------|
| `cycles` | CPU cycles before it ran (the CPU's own count, at its speed) |
| `clock` | the machine's device clock before it ran (see Raster lines) |
| `pc` | CPU address |
| `physPc` | physical address (the MAP unit's `resolvePhysical`), or `pc` without a MAP |
| `regs` | A X Y Z B P SP before it ran (`CpuRegSnapshot`; 0 where the CPU has none) |
| `len` | length in bytes, prefixes included |
| `bytes[4]` | its first 4 bytes |
| `flags` | `CALL`, `RETURN`, `BRK`, `TAKEN`; bits 4-5 the interrupt kind |

- `TAKEN`: the next instruction wasn't the one after it (a branch or jump
  taken, a call, return or BRK). An interrupt taken after it doesn't count. The
  newest record's `TAKEN` is settled from the CPU's PC when it is read.
- Interrupt kind (`interruptKind()`): 1 IRQ, 2 NMI, 3 trap (the MEGA65
  hypervisor) on the first instruction of the handler, 0 otherwise. The CPU
  reports these through `ExecutionObserver::onInterrupt`; the 45GS02 does.

`HistoryWrite`, 24 bytes, one per write a bus reported:

| Field | Meaning |
|-------|---------|
| `instrSeq` | sequence number of the latest instruction before it |
| `clock` | the device clock: a CPU write carries its instruction's start, a DMA write its own |
| `addr` | the address on that bus |
| `before`, `after` | the byte before and after |
| `bus` | `BUS_CPU` (the CPU's own bus: a CPU address) or `BUS_PHYS` (any other) |

Writes are recorded raw, in the order the buses report them. On the MEGA65 a
CPU write to RAM comes as the physical bus's record and then the CPU bus's
(the MAP unit reports after the write it passes on); I/O register writes come
on the CPU bus. DMA writes come on the physical bus and carry the sequence
number of the last instruction before them.

`HistoryMapChange`, one per change to the memory map (the MEGA65's MapMmu
reports MAP, hypervisor entry and exit, the flat 32-bit jumps, a reset and a
loaded state, through `ExecutionObserver::onMapChange`):

| Field | Meaning |
|-------|---------|
| `instrSeq` | the first instruction that runs under the new map |
| `clock` | the device clock when it changed |
| `before` | the `MapState` until then |

To reverse past instruction `n`, put back `before` from each change with
`instrSeq > n`, newest first.

## Raster lines

`clock` is the machine's `deviceCycleCounter` (the MEGA65's phi clock,
`deviceCycles()`), the clock the VIC-IV's raster runs on, warp or not; 0 on a
machine without one. `MachineDescriptor::rasterPosition` gives the raster now
against it (`RasterPosition`: `clock`, `line`, `cycleInLine`, `cyclesPerLine`,
`linesPerFrame`; 63 or 65 cycles a line, 313 or 263 lines on the MEGA65). A
stamp's line is

    line + floor((cycleInLine + stamp - clock) / cyclesPerLine)   modulo linesPerFrame

and a frame starts where it wraps to 0. `line` is the chip's own count from 0,
not what `$D012` reads (NTSC reads a line behind). Take a `RasterPosition`
when you read the history: within a frame of it the answer is exact while the
video standard stays the same.

## Reading

```cpp
ExecutionHistory& h = dbg.history();
dbg.setHistoryClock(desc->deviceCycleCounter); // onMachineLoad does this too
h.enable(1 << 19, 1 << 17);                    // instructions, writes (map changes: 1024)

HistorySpan<HistoryInstr> s[2];
uint64_t dropped;
int n = h.readInstrs(nextSeq, cpu->pc(), s, &dropped);
for (int k = 0; k < n; k++) {
    copy(s[k].data, s[k].count);               // records s[k].firstSeq ...
    nextSeq = s[k].firstSeq + s[k].count;
}
// readWrites(nextWriteSeq, w, &dropped) and readMapChanges(...) the same way
```

- Sequence numbers count from 0 and keep rising across wraps and re-enables.
  `dropped` says how many of those asked for were already overwritten.
- A read returns up to two spans (two when the ring wraps). They point into the
  rings and stay valid until the CPU runs again: copy them out at once.
- Not thread safe: read on the thread that steps the CPU.
- The writes come from the buses the `DebugContext` observes for writes, so it
  must be the write observer on each (`IBus::setObserver` or
  `setObservers(reads, writes)`).

Capacity: at 40.5 MHz the MEGA65 runs about 270k instructions and 50k writes a
frame at the READY prompt, so `1 << 19` and `1 << 17` hold a 20 ms slice.

## The trace

`DebugContext` also keeps its own trace (`trace()`, `reverseStep()`, the CLI's
`log`). A front end that records from the history can turn it off with
`setTraceEnabled(false)` and save its register snapshot and write list on every
instruction.

m65ide's recorder enables `(1 << 20, 1 << 18, 4096)`, reads at the end of
each run slice, when a ring is half full and before every query (after every
step while a rule can stop the program), and takes one `RasterPosition` per
read.

## Cost

MEGA65 at READY, 40.5 MHz, debugger attached (`MMSIM_BENCH=3
MMSIM_BENCH_DEBUG=1`, `perf stat` cycles):

| Configuration | Cycles |
|---------------|--------|
| trace on, no history | 17.3 G |
| trace off, history on and read every frame | 18.3 G |
| trace off, no history | 15.9 G |

`MMSIM_BENCH_HISTORY=1` turns the history on in the benchmark (read out after
every frame) and `MMSIM_BENCH_NOTRACE=1` turns the trace off.

In m65ide (raster-asm at real time, MEGA65), reading all three rings with no
work on the records keeps 99-100% of real time.
