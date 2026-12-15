// The MEGA65 audio DMA against gs4510.vhdl
#include "test_harness.h"
#include "plugins/devices/audio_dma/main/audio_dma.h"
#include "libmem/main/memory_bus.h"
#include "plugins/45gs02/main/cpu45gs02.h"
#include <vector>

namespace {

struct Fixture {
    FlatMemoryBus  bus{"flat", 24};
    AudioDmaDevice a{0xD710};
    bool           fullSpeed = true;
    int            irqs = 0;

    Fixture() {
        a.setDmaBus(&bus);
        a.setFullSpeed([this]() { return fullSpeed; });
        a.setIrq([this]() { irqs++; });
    }
    uint8_t rd(uint32_t addr) { uint8_t v = 0; a.ioRead(nullptr, addr, &v); return v; }
    void    wr(uint32_t addr, uint8_t v) { a.ioWrite(nullptr, addr, v); }
    void    wr24(uint32_t addr, uint32_t v) { wr(addr, v & 0xFF); wr(addr + 1, (v >> 8) & 0xFF); wr(addr + 2, v >> 16); }
    /** Channel `ch`: base and current address `start`, top `top`, time base `tb`. */
    void    setup(int ch, uint32_t start, uint16_t top, uint32_t tb, uint8_t vol = 0xFF) {
        const uint32_t r = 0xD720 + ch * 0x10;
        wr24(r + 1, start);
        wr24(r + 4, tb);
        wr(r + 7, top & 0xFF);
        wr(r + 8, top >> 8);
        wr(r + 9, vol);
        wr24(r + 0xA, start);
    }
    uint32_t addr(int ch) { const uint32_t r = 0xD72A + ch * 0x10; return rd(r) | (rd(r + 1) << 8) | (rd(r + 2) << 16); }
};

} // namespace

// Power-on: every channel's current address ($050000) is at its top ($0000),
// so stop is set; $D711 bit 5 is on; $D71A/$D71B read $FF
TEST_CASE(audio_dma_power_on) {
    Fixture f;
    ASSERT_EQ((int)f.rd(0xD720), 0x08);
    ASSERT_EQ((int)f.rd(0xD711), 0x20);
    ASSERT_EQ((int)f.rd(0xD72C), 0x05);
    ASSERT_EQ((int)f.rd(0xD723), 0x05);
    ASSERT_EQ((int)f.rd(0xD71A), 0xFF);
    uint8_t v;
    ASSERT(!f.a.ioRead(nullptr, 0xD710, &v));   // the CPU's
    ASSERT(!f.a.ioRead(nullptr, 0xD760, &v));   // the math unit's
}

// The control byte: enable, repeat, signed, sine, stop, valid (read only), width
TEST_CASE(audio_dma_control_byte) {
    Fixture f;
    f.setup(0, 0x1000, 0x2000, 0);
    f.wr(0xD720, 0xF7);
    ASSERT_EQ((int)f.rd(0xD720), 0xF3);         // bit 2 is sample_valid
    f.wr(0xD720, 0x08);                          // stop disables
    ASSERT_EQ((int)f.rd(0xD720), 0x08);
    f.wr(0xD720, 0x80);
    ASSERT_EQ((int)f.rd(0xD720), 0x80);
}

// The current address and timing counter take effect on the last byte
TEST_CASE(audio_dma_address_latches) {
    Fixture f;
    f.setup(0, 0x1000, 0x2000, 0);
    f.wr(0xD72A, 0x34);
    f.wr(0xD72B, 0x12);
    ASSERT_EQ(f.addr(0), (uint32_t)0x1000);
    f.wr(0xD72C, 0x00);
    ASSERT_EQ(f.addr(0), (uint32_t)0x1234);
    f.wr(0xD72D, 0x11);
    f.wr(0xD72E, 0x22);
    ASSERT_EQ((int)f.rd(0xD72D), 0x00);
    f.wr(0xD72F, 0x33);
    ASSERT_EQ((int)f.rd(0xD72D), 0x11);
    ASSERT_EQ((int)f.rd(0xD72F), 0x33);
}

// The time base adds every clock; the clock after the carry, a sample is due.
// $100000 carries every 16 clocks: the first sample after 17
TEST_CASE(audio_dma_timing) {
    Fixture f;
    f.setup(0, 0x1000, 0x2000, 0x100000);
    f.bus.write8(0x1000, 0x40);
    f.wr(0xD720, 0x82);                          // enable, 8-bit
    f.a.advance(16);
    ASSERT_EQ(f.addr(0), (uint32_t)0x1000);
    f.a.advance(1);
    ASSERT_EQ(f.addr(0), (uint32_t)0x1001);      // the fetch starts...
    f.a.advance(3);
    ASSERT_EQ((int)f.a.channelValue(0), 0x4000); // ...and its byte comes 3 clocks on
    f.a.advance(16 * 3 - 3);
    ASSERT_EQ(f.addr(0), (uint32_t)0x1004);
    // a time base of 0 never plays
    f.wr(0xD726, 0x00);
    f.a.advance(1000);
    ASSERT_EQ(f.addr(0), (uint32_t)0x1004);
}

// 16-bit samples are little-endian; 8-bit leaves the low byte; the nybble
// modes take bits 0-3 or 4-7, one per byte; signed flips the sign bit
TEST_CASE(audio_dma_sample_widths) {
    Fixture f;
    const uint8_t data[] = {0x34, 0x12, 0x80, 0x9A, 0x9A};
    for (int i = 0; i < 5; i++) f.bus.write8(0x1000 + i, data[i]);
    f.setup(0, 0x1000, 0x2000, 0x100000);       // due at 17, then every 16
    f.wr(0xD720, 0x83);                          // 16-bit: two fetches, 17-23
    f.a.advance(30);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(0), 0x1234);
    ASSERT_EQ(f.addr(0), (uint32_t)0x1002);
    f.wr(0xD720, 0x82);                          // 8-bit: $80 -> $8034 (33-36)
    f.a.advance(16);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(0), 0x8034);
    f.wr(0xD720, 0x80);                          // low nybble of $9A: $A000
    f.a.advance(16);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(0), 0xA000);
    f.wr(0xD720, 0xA1);                          // high nybble of $9A, signed: $1000
    f.a.advance(16);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(0), 0x1000);
}

// At the top address: stop, or back to the base with repeat
TEST_CASE(audio_dma_top_address) {
    Fixture f;
    f.setup(1, 0x1000, 0x1003, 0x100000);       // due at 17, 33, 49
    f.wr(0xD730, 0x82);
    f.a.advance(60);
    ASSERT_EQ(f.addr(1), (uint32_t)0x1003);
    ASSERT_EQ((int)f.rd(0xD730), 0x0E);          // stopped, valid, 8-bit
    Fixture g;
    g.setup(1, 0x1000, 0x1003, 0x100000);
    g.wr(0xD730, 0xC2);                          // repeat
    g.a.advance(55);
    ASSERT_EQ(g.addr(1), (uint32_t)0x1000);
    ASSERT_EQ((int)(g.rd(0xD730) & 0x80), 0x80);
}

// Sine mode plays the 32-step table at the current address, no fetch
TEST_CASE(audio_dma_sine) {
    Fixture f;
    f.setup(2, 0x1000, 0x2000, 0xFFFFFF);
    f.wr24(0xD74A, 0x1008);
    f.wr(0xD740, 0x90);
    f.a.advance(3);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(2), 0x7F7F);
    f.a.advance(2 * 16);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(2), 0x8181);   // -127
    ASSERT_EQ((int)(f.rd(0xD740) & 0x04), 0x04);
}

// sample_valid is set by the first sample and never reset; fetches wait
// while the CPU is below 40 MHz ($D711 bit 6 shows one waiting)
TEST_CASE(audio_dma_fetch_needs_full_speed) {
    Fixture f;
    f.bus.write8(0x1000, 0x11);
    f.bus.write8(0x1001, 0x22);
    f.setup(3, 0x1000, 0x2000, 0x100000);       // due at 17
    ASSERT_EQ((int)(f.rd(0xD750) & 0x04), 0);
    f.fullSpeed = false;
    f.wr(0xD750, 0x82);
    f.a.advance(20);
    ASSERT_EQ((int)(f.rd(0xD711) & 0x40), 0x40);
    ASSERT_EQ(f.addr(3), (uint32_t)0x1001);      // the address moved on once
    ASSERT_EQ((int)(f.rd(0xD750) & 0x04), 0);
    f.fullSpeed = true;
    f.a.advance(3);                              // its 3 clocks, at 40 MHz
    ASSERT_EQ((int)(f.rd(0xD711) & 0x40), 0);
    ASSERT_EQ((int)(f.rd(0xD750) & 0x04), 0x04);
    f.wr(0xD750, 0x00);
    f.a.reset();
    ASSERT_EQ((int)(f.rd(0xD750) & 0x04), 0x04);
}

// Channels 0/1 left at their volume, right at $D71C/$D71D; 2/3 the other
// way round; $D712 bit 1 swaps; bits 7/6 show clipping
TEST_CASE(audio_dma_mix) {
    Fixture f;
    for (int i = 0; i < 0x100; i++) f.bus.write8(0x1000 + i, 0x40);
    f.setup(0, 0x1000, 0x2000, 0x100000, 0x80);
    f.wr(0xD71C, 0x40);
    f.wr(0xD720, 0x82);
    f.a.advance(20);
    ASSERT_EQ((int)f.a.left(), 0x2000);
    ASSERT_EQ((int)f.a.right(), 0x1000);
    f.wr(0xD712, 0x02);
    ASSERT_EQ((int)f.a.left(), 0x1000);
    ASSERT_EQ((int)f.a.right(), 0x2000);
    ASSERT_EQ((int)f.rd(0xD712), 0x02);
    // all four at $7F00, full volume: the left clips
    f.wr(0xD712, 0x00);
    for (int i = 0; i < 0x100; i++) f.bus.write8(0x1000 + i, 0x7F);
    for (int ch = 0; ch < 4; ch++) {
        f.setup(ch, 0x1000, 0x2000, 0x100000, 0xFF);
        f.wr(0xD71C + ch, 0xFF);
        f.wr(0xD720 + ch * 0x10, 0x82);
    }
    f.a.advance(40);                             // four fetches, one after another
    ASSERT_EQ((int)f.a.left(), 32767);
    ASSERT_EQ((int)(f.rd(0xD712) & 0xC0), 0xC0);
}

// The audio IRQ: once the address's low 16 bits reach (top - offset * 256)
// & $FF00: the flag is set, the enable cleared, the CPU's IRQ raised once
TEST_CASE(audio_dma_irq) {
    Fixture f;
    f.setup(1, 0x0FFE, 0x1100, 0xFFFFFF);
    f.wr(0xD715, 0x01);                          // at $1000
    f.wr(0xD713, 0x04);                          // channel 1's enable
    f.wr(0xD730, 0x82);
    f.a.advance(2);
    ASSERT_EQ(f.irqs, 0);
    f.a.advance(4 + 3);                          // (a fetch takes 3 clocks)
    ASSERT_EQ(f.irqs, 1);
    ASSERT_EQ((int)f.rd(0xD713), 0x40);
    f.a.advance(20);
    ASSERT_EQ(f.irqs, 1);
    f.wr(0xD713, 0x00);
    ASSERT_EQ((int)f.rd(0xD713), 0x00);
}

// The mix goes to the output queue only with $D711 bit 7
TEST_CASE(audio_dma_output) {
    Fixture f;
    f.bus.write8(0x1000, 0x40);
    f.setup(0, 0x1000, 0x2000, 0, 0xFF);
    f.wr24(0xD72A, 0x1000);
    f.wr(0xD720, 0x82);
    f.wr24(0xD724, 0xFFFFFF);
    f.a.advance(3);
    f.wr24(0xD724, 0);
    f.a.advance(40500000 / 44100 * 10);
    std::vector<float> buf(64);
    int n = f.a.pullStereo(buf.data(), 32);
    ASSERT(n >= 9);
    ASSERT_EQ(buf[2 * (n - 1)], 0.0f);
    f.wr(0xD711, 0x80);
    f.a.advance(40500000 / 44100 * 10);
    n = f.a.pullStereo(buf.data(), 32);
    ASSERT(n >= 9);
    ASSERT(buf[2 * (n - 1)] > 0.49f && buf[2 * (n - 1)] < 0.51f);
}

// With a clock source, the machine syncs the device only when nextEvent()
// is due (idle, a millisecond at a time) and register accesses catch it up
// first: the same registers, IRQs and output as ticking it every
// instruction from a clock function
TEST_CASE(audio_dma_clock_source_matches_ticking) {
    Fixture a, b;
    uint64_t clk = 0;
    a.a.setClock([&clk]() { return clk; });
    b.a.setClockSource(&clk);
    for (uint32_t i = 0; i < 0x300; i++) a.bus.write8(0x0F00 + i, (uint8_t)(i * 7));
    for (uint32_t i = 0; i < 0x300; i++) b.bus.write8(0x0F00 + i, (uint8_t)(i * 7));
    auto run = [&](uint64_t clocks) {
        for (uint64_t done = 0; done < clocks;) {
            const uint64_t k = 1 + (done % 5);      // instructions of 1-5 clocks
            clk += k; done += k;
            a.a.tick(0);
            if (clk >= b.a.nextEvent()) b.a.sync();
        }
    };
    auto both = [&](auto fn) { fn(a); fn(b); };
    run(100000);                                 // idle
    both([](Fixture& f) {
        f.wr(0xD711, 0x80);
        f.setup(0, 0x0F00, 0x1180, 0x080000);
        f.wr(0xD714, 0x01);                      // IRQ at $1000
        f.wr(0xD713, 0x08);                      // channel 0's enable
        f.wr(0xD720, 0x82);
    });
    run(300000);
    ASSERT_EQ(a.addr(0), b.addr(0));
    ASSERT_EQ((int)a.rd(0xD713), (int)b.rd(0xD713));
    ASSERT(a.irqs > 0);
    ASSERT_EQ(a.irqs, b.irqs);
    both([](Fixture& f) { f.wr(0xD720, 0x00); });
    run(100000);                                 // idle again
    b.a.sync();
    std::vector<float> sa(8192), sb(8192);
    const int na = a.a.pullStereo(sa.data(), 4096), nb = b.a.pullStereo(sb.data(), 4096);
    ASSERT(na > 500);                             // 500k clocks: ~544 samples
    ASSERT_EQ(na, nb);
    for (int i = 0; i < 2 * na; i++) ASSERT_EQ(sa[i], sb[i]);
}

// A fetch takes 3 clocks (gs4510.vhdl pending_dma_busy .. the byte taken),
// one after another in the order 0, 2, 3, 1; $D711 bit 6 shows one in flight
TEST_CASE(audio_dma_fetch_clocks) {
    Fixture f;
    f.bus.write8(0x1000, 0x11);
    f.bus.write8(0x2000, 0x22);
    f.setup(0, 0x1000, 0x1100, 0x100000);
    f.setup(1, 0x2000, 0x2100, 0x100000);
    f.wr(0xD720, 0x82);
    f.wr(0xD730, 0x82);
    f.a.advance(17);                             // both due: channel 0 first
    ASSERT_EQ((int)(f.rd(0xD711) & 0x40), 0x40);
    f.a.advance(2);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(0), 0);
    f.a.advance(1);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(0), 0x1100);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(1), 0);
    f.a.advance(3);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(1), 0x2200);
    ASSERT_EQ((int)(f.rd(0xD711) & 0x40), 0);
}

// A fetch completes on the first clock from its posting that the CPU left
// chip RAM free, its byte the clock after (gs4510.vhdl, checked in GHDL):
// the CPU's instructions report their free clocks (MOS45GS02::busFree)
TEST_CASE(audio_dma_fetch_waits_for_cpu) {
    Fixture f;
    f.bus.write8(0x1000, 0x11);
    f.bus.write8(0x1001, 0x22);
    f.bus.write8(0x1002, 0x33);
    f.setup(0, 0x1000, 0x1100, 0x100000);
    f.wr(0xD720, 0x82);
    f.a.advance(17);                             // the fetch is posted for 2 clocks on
    f.a.addCpuBus(6, 0x02);                      // INC zp (C.DCWC): free only on clock 1
    f.a.advance(6);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(0), 0);
    ASSERT(f.a.fetchBusy());
    f.a.advance(1);                              // clock 6 free (no instruction): the byte
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(0), 0x1100);
    ASSERT(!f.a.fetchBusy());
    // stores only (four STA abs, CCCW): the next sample, due at clock 33,
    // waits for the free clock after them (clock 40)
    f.a.addCpuBus(16, 0);
    f.a.advance(16);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(0), 0x1100);
    ASSERT(f.a.fetchBusy());
    f.a.advance(1);
    ASSERT_EQ((int)(uint16_t)f.a.channelValue(0), 0x2200);
    // below 40 MHz a fetch is never "busy" for the F018 DMA (it cannot finish)
    f.fullSpeed = false;
    f.a.advance(16);
    ASSERT(!f.a.fetchBusy());
}

// The CPU's instructions hold off the fetches clock by clock: a loop of NOPs,
// loads, read-modify-writes, stores, (zp),Y loads, LDQ and JSR/RTS, with
// channel 0 fetching 16-bit samples as fast as it can. A GHDL simulation of
// gs4510.vhdl takes 548 clocks a pass and fetches 56 bytes in it.
TEST_CASE(audio_dma_fetches_between_cpu_accesses_ghdl) {
    Fixture f;
    MOS45GS02 cpu;
    cpu.setDataBus(&f.bus);
    cpu.reset();
    std::vector<uint8_t> prog = { 0xA0, 0x00, 0x4B };            // LDY #0, TAZ
    const uint16_t loop = 0x1003;
    auto rep = [&](int n, std::vector<uint8_t> b) { for (int i = 0; i < n; i++) prog.insert(prog.end(), b.begin(), b.end()); };
    rep(12, {0xEA});
    rep(12, {0xAD, 0x00, 0x30});
    rep(12, {0xEE, 0x00, 0x30});
    rep(12, {0x8D, 0x00, 0x30});
    rep(12, {0xB1, 0x80});
    rep(12, {0xA5, 0x90});
    rep(8, {0x42, 0x42, 0xA5, 0xA0});
    rep(1, {0xA9, 0x00, 0xA2, 0x00, 0xA0, 0x00, 0x4B});
    rep(12, {0x20, 0x00, 0x50});
    rep(1, {0x4C, (uint8_t)(loop & 0xFF), (uint8_t)(loop >> 8)});
    for (size_t i = 0; i < prog.size(); i++) f.bus.write8(0x1000 + (uint32_t)i, prog[i]);
    f.bus.write8(0x5000, 0x60);                                   // RTS
    f.bus.write8(0x80, 0x00); f.bus.write8(0x81, 0x30);
    for (int r = 0; r < 4; r++) cpu.regWrite(r, 0);
    cpu.regWrite(5, 0x01F0); cpu.regWrite(7, 0x04); cpu.regWrite(6, 0x1000);
    f.setup(0, 0x4000, 0xFFFF, 0xFFFFFF);
    f.wr(0xD720, 0xC3);                                           // on, repeat, 16-bit
    f.wr(0xD711, 0x80);
    std::vector<uint64_t> passClocks, passFetches;
    uint64_t clocks = 0, fetches = 0, lastClk = 0, lastFetch = 0;
    uint32_t prevAddr = f.addr(0);
    for (int i = 0; i < 20000 && passClocks.size() < 8; i++) {
        if ((uint16_t)cpu.regRead(6) == loop) {
            if (lastClk) { passClocks.push_back(clocks - lastClk); passFetches.push_back(fetches - lastFetch); }
            lastClk = clocks; lastFetch = fetches;
        }
        const int cyc = cpu.step();
        f.a.addCpuBus((uint32_t)cyc, cpu.busFree());
        f.a.advance((uint64_t)cyc);
        clocks += (uint64_t)cyc;
        const uint32_t a = f.addr(0);
        fetches += (a - prevAddr) & 0xFFFFFF;                       // one address step a byte
        prevAddr = a;
    }
    ASSERT_EQ((int)passClocks.size(), 8);
    for (size_t k = 1; k < passClocks.size(); k++) {
        ASSERT_EQ((int)passClocks[k], 548);
        ASSERT_EQ((int)passFetches[k], 56);
    }
}
