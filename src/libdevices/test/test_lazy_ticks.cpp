#include "test_harness.h"
#include "libdevices/main/io_registry.h"
#include "libdevices/main/isignal_line.h"
#include "plugins/devices/cia6526/main/cia6526.h"
#include <vector>

// Lazy ticking (#490): a handler that says it has nothing to do leaves the
// registry's tick list; the registry keeps count of what it misses and hands
// it over in one tick before any read or write of it, when it asks again,
// or when a parkTicksFor() time comes.

namespace {

// Counts what it is ticked with; parks when told to
class CountingHandler : public IOHandler {
public:
    uint64_t total = 0;
    int ticks = 0;
    int parkAfter = -1;          // park for good after this many ticks
    uint64_t parkFor = 0;        // or park for this many cycles after each tick
    uint32_t base = 0xD700;

    const char* name() const override { return "counter"; }
    uint32_t baseAddr() const override { return base; }
    uint32_t addrMask() const override { return 0x00FF; }
    bool ioRead(IBus*, uint32_t addr, uint8_t* v) override {
        if ((addr & ~0xFFu) != base) return false;
        *v = (uint8_t)total;
        return true;
    }
    bool ioWrite(IBus*, uint32_t addr, uint8_t) override {
        if ((addr & ~0xFFu) != base) return false;
        setTickNeeded(true);
        return true;
    }
    void reset() override {}
    void tick(uint64_t cycles) override {
        total += cycles;
        ++ticks;
        if (parkAfter >= 0 && ticks >= parkAfter) setTickNeeded(false);
        if (parkFor) parkTicksFor(parkFor);
    }
    void wake() { setTickNeeded(true); }
};

// Records the cycles the IRQ output changed in (the CIA sets it true for IRQ)
struct IrqLog : public ISignalLine {
    uint64_t* now;
    std::vector<std::pair<uint64_t, bool>> edges;
    bool level = false;
    explicit IrqLog(uint64_t* n) : now(n) {}
    bool get() const override { return level; }
    void set(bool l) override { if (l != level) edges.push_back({*now, l}); level = l; }
    void pulse() override { set(false); set(true); }
};

}

TEST_CASE(lazy_ticks_parked_handler_catches_up_on_access) {
    IORegistry io;
    CountingHandler h;
    h.parkAfter = 1;
    io.registerHandler(&h);
    io.tickAll(5);                           // ticked, then asks to park
    ASSERT_EQ(h.total, (uint64_t)5);
    for (int i = 0; i < 10; i++) io.tickAll(3);
    ASSERT_EQ(h.ticks, 1);                   // not ticked since
    ASSERT(h.tickParked());
    ASSERT_EQ(h.ticksOwed(), (uint64_t)30);
    uint8_t v = 0;
    ASSERT(io.dispatchRead(nullptr, 0xD700, &v));
    ASSERT_EQ(h.total, (uint64_t)35);        // caught up first, in one tick
    ASSERT_EQ(h.ticks, 2);
    ASSERT_EQ((int)v, 35);
    ASSERT_EQ(h.ticksOwed(), (uint64_t)0);
    // A peek doesn't catch it up
    io.tickAll(4);
    ASSERT(io.dispatchPeek(nullptr, 0xD700, &v));
    ASSERT_EQ(h.total, (uint64_t)35);
    ASSERT_EQ(h.ticksOwed(), (uint64_t)4);
}

TEST_CASE(lazy_ticks_wake_hands_over_missed_cycles) {
    IORegistry io;
    CountingHandler h;
    h.parkAfter = 1;
    io.registerHandler(&h);
    io.tickAll(2);
    io.tickAll(7);
    io.tickAll(7);
    h.parkAfter = -1;
    h.wake();                                // e.g. the host started something
    io.tickAll(1);                           // the missed 14, then this 1
    ASSERT_EQ(h.total, (uint64_t)17);
    ASSERT(!h.tickParked());
    io.tickAll(1);
    ASSERT_EQ(h.total, (uint64_t)18);
    ASSERT_EQ(h.ticks, 4);
    // A write wakes it as well (and catches it up before the write)
    h.parkAfter = 0;
    io.tickAll(1);                           // parks at the end of this tick
    io.tickAll(5);
    ASSERT(io.dispatchWrite(nullptr, 0xD701, 0));
    ASSERT_EQ(h.total, (uint64_t)24);
    h.parkAfter = -1;
    io.tickAll(2);
    ASSERT_EQ(h.total, (uint64_t)26);
}

TEST_CASE(lazy_ticks_park_for_wakes_in_time) {
    IORegistry io;
    CountingHandler h;
    h.parkFor = 10;
    io.registerHandler(&h);
    io.tickAll(1);                           // total 1, parks for 10 (to clock 11)
    ASSERT_EQ(h.ticks, 1);
    for (int i = 0; i < 9; i++) io.tickAll(1);   // clock 10
    ASSERT_EQ(h.ticks, 1);
    io.tickAll(1);                           // reaches 11: missed 9, then this 1
    ASSERT_EQ(h.total, (uint64_t)11);
    ASSERT_EQ(h.ticks, 3);
    // Device cycles: the time counts in them, not CPU cycles
    IORegistry io2;
    CountingHandler d;
    d.parkFor = 4;
    io2.registerHandler(&d);
    io2.setDeviceClocked(&d);
    io2.tickAll(40, 1);                      // one device cycle: parks for 4
    ASSERT_EQ(d.total, (uint64_t)1);
    for (int i = 0; i < 20; i++) io2.tickAll(10, 0);
    ASSERT_EQ(d.ticks, 1);                   // no device cycles went by
    io2.tickAll(40, 1);
    io2.tickAll(40, 1);
    io2.tickAll(40, 1);
    ASSERT_EQ(d.ticks, 1);
    io2.tickAll(40, 1);                      // the 4th
    ASSERT_EQ(d.total, (uint64_t)5);
}

// A CIA ticked through the registry (parking between its events) behaves
// exactly as one ticked every cycle: the same IRQ edges in the same cycles,
// the same timer values seen by peeks and reads
TEST_CASE(lazy_ticks_cia_same_as_ticked_every_cycle) {
    uint64_t now = 0;
    CIA6526 ref{"CIA-ref", 0xDC00}, lazy{"CIA-lazy", 0xDC00};
    IrqLog refIrq(&now), lazyIrq(&now);
    ref.setIrqLine(&refIrq);
    lazy.setIrqLine(&lazyIrq);
    ref.reset();
    lazy.reset();
    IORegistry io;
    io.registerHandler(&lazy);
    auto write = [&](uint32_t a, uint8_t v) {
        ref.ioWrite(nullptr, a, v);
        ASSERT(io.dispatchWrite(nullptr, a, v));
    };
    auto read = [&](uint32_t a) {
        uint8_t r = 0, l = 0;
        ASSERT(ref.ioRead(nullptr, a, &r));
        ASSERT(io.dispatchRead(nullptr, a, &l));
        ASSERT_EQ((int)l, (int)r);
    };
    write(0xDC0D, 0x83);                     // timer A and B interrupts
    write(0xDC04, 0x40); write(0xDC05, 0x01);   // A: $0140
    write(0xDC06, 0x03); write(0xDC07, 0x00);   // B: counts A's underflows
    write(0xDC0E, 0x11);                     // A: load, start, continuous
    write(0xDC0F, 0x51);                     // B: load, start, count A
    int peekChecks = 0;
    for (int c = 0; c < 20000; c++) {
        ++now;
        ref.tick(1);
        io.tickAll(1);
        if (c % 37 == 0) {                   // peeks see the parked CIA's count
            uint8_t r = 0, l = 0;
            for (uint32_t a = 0xDC04; a <= 0xDC07; a++) {
                ASSERT(ref.ioPeek(nullptr, a, &r));
                ASSERT(io.dispatchPeek(nullptr, a, &l));
                ASSERT_EQ((int)l, (int)r);
            }
            ++peekChecks;
        }
        if (refIrq.level && c % 5 == 0) read(0xDC0D);   // acknowledge, a little late
        if (c == 9000) { write(0xDC04, 0x10); write(0xDC0E, 0x11); }   // a new period
    }
    ASSERT(peekChecks > 100);
    ASSERT(refIrq.edges.size() > 20);
    ASSERT_EQ(lazyIrq.edges.size(), refIrq.edges.size());
    for (size_t i = 0; i < refIrq.edges.size(); i++) {
        ASSERT_EQ(lazyIrq.edges[i].first, refIrq.edges[i].first);
        ASSERT_EQ(lazyIrq.edges[i].second, refIrq.edges[i].second);
    }
    ASSERT(lazy.tickParked() || lazy.ticksOwed() == 0);
}
