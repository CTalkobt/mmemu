#include "test_harness.h"
#include "libdebug/main/execution_history.h"

// A straight-line instruction at `pc` of `len` bytes
static void push(ExecutionHistory& h, uint32_t pc, uint8_t len) {
    HistoryInstr& r = h.pushInstr(pc);
    r.pc = pc;
    r.len = len;
    r.cycles = pc;
}

TEST_CASE(history_off_until_enabled) {
    ExecutionHistory h;
    ASSERT(!h.enabled());
    HistorySpan<HistoryInstr> s[2];
    ASSERT_EQ(h.readInstrs(0, 0, s), 0);
    h.enable(10, 20);
    ASSERT(h.enabled());
    ASSERT_EQ(h.instrCapacity(), (size_t)16);   // rounded up to a power of two
    ASSERT_EQ(h.writeCapacity(), (size_t)32);
    h.disable();
    ASSERT(!h.enabled());
    ASSERT_EQ(h.instrCapacity(), (size_t)0);
}

TEST_CASE(history_spans_wrap_and_drop) {
    ExecutionHistory h;
    h.enable(16, 16);
    for (uint32_t i = 0; i < 40; i++) push(h, 0x1000 + i, 1);
    ASSERT_EQ(h.nextInstrSeq(), (uint64_t)40);
    HistorySpan<HistoryInstr> s[2];
    uint64_t dropped = 0;
    // From 0: the first 24 were overwritten; 24-39 remain, wrapping in the ring
    int n = h.readInstrs(0, 0x1000 + 40, s, &dropped);
    ASSERT_EQ(dropped, (uint64_t)24);
    ASSERT_EQ(n, 2);
    ASSERT_EQ(s[0].firstSeq, (uint64_t)24);
    ASSERT_EQ(s[0].count + s[1].count, (size_t)16);
    ASSERT_EQ(s[1].firstSeq, (uint64_t)(24 + s[0].count));
    uint64_t seq = 24;
    for (int k = 0; k < n; k++)
        for (size_t i = 0; i < s[k].count; i++, seq++) ASSERT_EQ(s[k].data[i].pc, (uint32_t)(0x1000 + seq));
    // From the middle: no drop, one span or two
    n = h.readInstrs(36, 0x1000 + 40, s, &dropped);
    ASSERT_EQ(dropped, (uint64_t)0);
    size_t total = 0;
    for (int k = 0; k < n; k++) total += s[k].count;
    ASSERT_EQ(total, (size_t)4);
    ASSERT_EQ(s[0].data[0].pc, (uint32_t)(0x1000 + 36));
    // Caught up: nothing
    ASSERT_EQ(h.readInstrs(40, 0x1000 + 40, s, &dropped), 0);
    ASSERT_EQ(dropped, (uint64_t)0);
}

TEST_CASE(history_reenable_drops_old_records) {
    ExecutionHistory h;
    h.enable(16, 16);
    for (uint32_t i = 0; i < 5; i++) push(h, 0x2000 + i, 1);
    h.enable(16, 16);   // afresh: sequence numbers carry on, old records are gone
    push(h, 0x3000, 1);
    HistorySpan<HistoryInstr> s[2];
    uint64_t dropped = 0;
    ASSERT_EQ(h.readInstrs(0, 0x3001, s, &dropped), 1);
    ASSERT_EQ(dropped, (uint64_t)5);
    ASSERT_EQ(s[0].firstSeq, (uint64_t)5);
    ASSERT_EQ(s[0].count, (size_t)1);
    ASSERT_EQ(s[0].data[0].pc, (uint32_t)0x3000);
}

TEST_CASE(history_taken_flag) {
    ExecutionHistory h;
    h.enable(16, 16);
    push(h, 0x1000, 2);   // falls through to $1002
    push(h, 0x1002, 2);   // a branch taken to $1010
    push(h, 0x1010, 3);   // a jump to $2000: still open until read
    HistorySpan<HistoryInstr> s[2];
    ASSERT_EQ(h.readInstrs(0, 0x2000, s), 1);   // the CPU is at $2000 now
    ASSERT_EQ(s[0].count, (size_t)3);
    ASSERT(!(s[0].data[0].flags & HistoryInstr::TAKEN));
    ASSERT(s[0].data[1].flags & HistoryInstr::TAKEN);
    ASSERT(s[0].data[2].flags & HistoryInstr::TAKEN);
    // 16-bit wrap: $FFFF + 1 byte falls through to $0000
    push(h, 0xFFFF, 1);
    push(h, 0x0000, 1);
    ASSERT_EQ(h.readInstrs(3, 0x0001, s), 1);
    ASSERT(!(s[0].data[0].flags & HistoryInstr::TAKEN));
    ASSERT(!(s[0].data[1].flags & HistoryInstr::TAKEN));
}

TEST_CASE(history_interrupt_entry) {
    ExecutionHistory h;
    h.enable(16, 16);
    push(h, 0x1000, 1);
    // An IRQ taken after it: it went on to $1001 (pushed), the handler starts at $FF48
    h.noteInterrupt(1, 0x1001);
    push(h, 0xFF48, 1);
    push(h, 0xFF49, 1);
    HistorySpan<HistoryInstr> s[2];
    ASSERT_EQ(h.readInstrs(0, 0xFF4A, s), 1);
    ASSERT(!(s[0].data[0].flags & HistoryInstr::TAKEN));   // the interrupt isn't its doing
    ASSERT_EQ(s[0].data[0].interruptKind(), 0);
    ASSERT_EQ(s[0].data[1].interruptKind(), 1);            // the handler's first instruction
    ASSERT_EQ(s[0].data[2].interruptKind(), 0);
    // An NMI taken right after a read settled the newest record
    ASSERT_EQ(h.readInstrs(3, 0xFF4A, s), 0);
    h.noteInterrupt(2, 0xFF4A);
    push(h, 0xFE00, 1);
    ASSERT_EQ(h.readInstrs(3, 0xFE01, s), 1);
    ASSERT_EQ(s[0].data[0].interruptKind(), 2);
    ASSERT_EQ(h.readInstrs(2, 0xFE01, s), 1);
    ASSERT(!(s[0].data[0].flags & HistoryInstr::TAKEN));   // $FF49 went on to $FF4A
}

TEST_CASE(history_writes_tagged_with_instruction) {
    ExecutionHistory h;
    h.enable(16, 16);
    push(h, 0x1000, 3);
    h.pushWrite(100, 0xD020, 0x06, 0x01, HistoryWrite::BUS_CPU);
    h.pushWrite(100, 0xFFD3020, 0x06, 0x01, HistoryWrite::BUS_PHYS);
    push(h, 0x1003, 1);
    h.pushWrite(103, 0x0400, 0x20, 0x41, HistoryWrite::BUS_CPU);
    HistorySpan<HistoryWrite> w[2];
    uint64_t dropped = 0;
    ASSERT_EQ(h.readWrites(0, w, &dropped), 1);
    ASSERT_EQ(dropped, (uint64_t)0);
    ASSERT_EQ(w[0].count, (size_t)3);
    ASSERT_EQ(w[0].data[0].instrSeq, (uint64_t)0);
    ASSERT_EQ(w[0].data[0].bus, HistoryWrite::BUS_CPU);
    ASSERT_EQ(w[0].data[1].addr, (uint32_t)0xFFD3020);
    ASSERT_EQ(w[0].data[1].bus, HistoryWrite::BUS_PHYS);
    ASSERT_EQ(w[0].data[2].instrSeq, (uint64_t)1);
    ASSERT_EQ(w[0].data[0].clock, (uint64_t)100);
    ASSERT_EQ(w[0].data[2].clock, (uint64_t)103);
    ASSERT_EQ(w[0].data[2].before, 0x20);
    ASSERT_EQ(w[0].data[2].after, 0x41);
    // The write ring wraps on its own
    for (int i = 0; i < 20; i++) h.pushWrite(200 + i, i, 0, 1, HistoryWrite::BUS_CPU);
    ASSERT(h.readWrites(0, w, &dropped) >= 1);
    ASSERT_EQ(dropped, (uint64_t)7);
}

TEST_CASE(history_map_changes) {
    ExecutionHistory h;
    h.enable(16, 16, 4);
    ASSERT_EQ(h.mapCapacity(), (size_t)16);
    push(h, 0x2000, 1);   // a MAP: the change comes after it
    MapState before{};
    before.offsets[2] = 0x12300;
    before.enables = 0x0C;
    before.megabyteLow = 0x100000;
    h.pushMapChange(500, before);
    HistorySpan<HistoryMapChange> m[2];
    uint64_t dropped = 9;
    ASSERT_EQ(h.readMapChanges(0, m, &dropped), 1);
    ASSERT_EQ(dropped, (uint64_t)0);
    ASSERT_EQ(m[0].count, (size_t)1);
    ASSERT_EQ(m[0].data[0].instrSeq, (uint64_t)1);   // the first instruction under the new map
    ASSERT_EQ(m[0].data[0].clock, (uint64_t)500);
    ASSERT_EQ(m[0].data[0].before.offsets[2], (uint32_t)0x12300);
    ASSERT_EQ(m[0].data[0].before.enables, 0x0C);
    ASSERT_EQ(m[0].data[0].before.megabyteLow, (uint32_t)0x100000);
    for (int i = 0; i < 20; i++) h.pushMapChange(600 + i, before);
    ASSERT(h.readMapChanges(0, m, &dropped) >= 1);
    ASSERT_EQ(dropped, (uint64_t)5);   // 21 changes, 16 kept
}

#include "libdebug/main/debug_context.h"
#include "plugins/6502/main/cpu6502.h"
#include "libmem/main/memory_bus.h"

// Through a DebugContext on a 6502 (no snapshotRegs, no MAP): registers by
// name, physPc = pc, TAKEN and BRK from the decode, writes tagged with the
// instruction, a breakpoint's instruction recorded once, the trace switch.
TEST_CASE(history_through_debug_context_6502) {
    FlatMemoryBus bus("system", 16);
    MOS6502 cpu;
    cpu.setDataBus(&bus);
    DebugContext dbg(&cpu, &bus);
    cpu.setObserver(&dbg);
    bus.setObserver(&dbg);
    dbg.history().enable(64, 64);
    dbg.setTraceEnabled(false);

    // $1000: LDA #$42; STA $10; BNE $1008; NOP; NOP; ($1008) JMP $1000
    const uint8_t prog[] = {0xA9, 0x42, 0x85, 0x10, 0xD0, 0x02, 0xEA, 0xEA, 0x4C, 0x00, 0x10};
    for (int i = 0; i < (int)sizeof(prog); ++i) bus.write8(0x1000 + i, prog[i]);
    cpu.setPc(0x1000);
    cpu.regWrite(1, 0x07);   // X
    dbg.breakpoints().add(0x1002, BreakpointType::EXEC);
    cpu.step();              // LDA
    cpu.step();              // stopped at the STA: not run, not recorded
    ASSERT(dbg.isPaused());
    dbg.resume();
    cpu.step();              // STA
    cpu.step();              // BNE, taken
    cpu.step();              // JMP
    ASSERT_EQ(dbg.trace().size(), (size_t)0);   // the trace is off

    HistorySpan<HistoryInstr> s[2];
    uint64_t dropped = 9;
    ASSERT_EQ(dbg.history().readInstrs(0, cpu.pc(), s, &dropped), 1);
    ASSERT_EQ(dropped, (uint64_t)0);
    ASSERT_EQ(s[0].count, (size_t)4);
    const HistoryInstr* r = s[0].data;
    ASSERT_EQ(r[0].pc, (uint32_t)0x1000);
    ASSERT_EQ(r[0].physPc, (uint32_t)0x1000);
    ASSERT_EQ(r[0].len, 2);
    ASSERT_EQ(r[0].bytes[0], 0xA9);
    ASSERT_EQ(r[0].bytes[1], 0x42);
    ASSERT_EQ(r[0].regs.x, 0x07);
    ASSERT(!(r[0].flags & HistoryInstr::TAKEN));
    ASSERT_EQ(r[1].pc, (uint32_t)0x1002);
    ASSERT_EQ(r[1].regs.a, 0x42);            // A after the LDA, before the STA
    ASSERT_EQ(r[2].pc, (uint32_t)0x1004);
    ASSERT(r[2].flags & HistoryInstr::TAKEN); // BNE to $1008
    ASSERT_EQ(r[3].pc, (uint32_t)0x1008);
    ASSERT(r[3].flags & HistoryInstr::TAKEN); // JMP $1000, settled from the PC on read
    ASSERT(r[1].cycles > r[0].cycles);

    HistorySpan<HistoryWrite> w[2];
    ASSERT_EQ(dbg.history().readWrites(0, w, &dropped), 1);
    bool sawSta = false;
    for (size_t i = 0; i < w[0].count; i++)
        if (w[0].data[i].addr == 0x10 && w[0].data[i].after == 0x42) {
            sawSta = true;
            ASSERT_EQ(w[0].data[i].instrSeq, (uint64_t)1);   // the STA
            ASSERT_EQ(w[0].data[i].bus, HistoryWrite::BUS_CPU);
        }
    ASSERT(sawSta);

    // BRK flagged (with pause-on-BRK, the default, it would stop unrun)
    dbg.setPauseOnBrk(false);
    bus.write8(0x1000, 0x00);
    cpu.step();
    ASSERT_EQ(dbg.history().readInstrs(4, cpu.pc(), s, &dropped), 1);
    ASSERT(s[0].data[0].flags & HistoryInstr::BRK);
}
