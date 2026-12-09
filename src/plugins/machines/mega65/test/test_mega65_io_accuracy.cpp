// MEGA65 I/O checked against mega65-core's VHDL and cc45's hardware runs:
// the hardware keyboard scanner ($D60A-$D619, matrix_to_ascii.vhdl), the
// virtual keys ($D615-$D617), $D67D and ROM write protection (gs4510.vhdl),
// the buffered UARTs ($D0E0, buffereduart.vhdl) and RAM kept over a reset.
#include "test_harness.h"
#include "libcore/main/machine_desc.h"
#include "libcore/main/machines/machine_registry.h"
#include "libcore/main/core_registry.h"
#include "libdevices/main/io_registry.h"
#include "plugins/machines/mega65/main/machine_mega65.h"
#include "plugins/devices/keyboard/main/keyboard_matrix_mega65.h"
#include "plugins/devices/mega65_io/main/mega65_key_tables.h"
#include "plugins/devices/mega65_hypervisor/main/hypervisor_regs.h"
#include "plugins/devices/buffered_uart/main/buffered_uart.h"
#include "plugins/devices/serial_endpoint/main/serial_endpoint.h"
#include "cpu45gs02.h"
#include <memory>

namespace {

void registerMega65() {
    static bool done = false;
    if (done) return;
    done = true;
    CoreRegistry::instance().registerCore("45GS02", "MEGA65", "proprietary",
        []() -> ICore* { return new MOS45GS02(); });
    MachineRegistry::instance().registerMachine("mega65",
        []() -> MachineDescriptor* { return Mega65MachineFactory::create(); },
        "MEGA65", "Commodore");
}

/** A mega65 machine with its I/O reachable by address. */
struct M65 {
    MachineDescriptor* d;
    M65() { registerMega65(); d = MachineRegistry::instance().createMachine("mega65"); }
    ~M65() { delete d; }
    uint8_t rd(uint32_t a) { uint8_t v = 0; d->ioRegistry->dispatchRead(nullptr, a, &v); return v; }
    void    wr(uint32_t a, uint8_t v) { d->ioRegistry->dispatchWrite(nullptr, a, v); }
    void    key(const std::string& n, bool down) { d->onKey(n, down); }
    void    tap(const std::string& n) { key(n, true); key(n, false); }
    KbdMega65* kbd() { return dynamic_cast<KbdMega65*>(d->ioRegistry->findHandler("Mega65Keyboard")); }
    MOS45GS02* cpu() { return static_cast<MOS45GS02*>(d->cpus[0].cpu); }
    IBus*      phys() { return d->buses[0].bus; }
    /** Take the presented event: {ascii, petscii}. */
    std::pair<int, int> next() {
        std::pair<int, int> e{rd(0xD610), rd(0xD619)};
        wr(0xD610, 0);
        return e;
    }
};

} // namespace

// The tables are matrix_to_ascii.vhdl's: F-keys are $F1-$FE in ASCII and
// the C64 codes in PETSCII; RUN/STOP is 3; letters are ASCII
TEST_CASE(mega65_scanner_codes_follow_vhdl_tables) {
    M65 m;
    ASSERT(m.d != nullptr);
    struct { const char* key; bool shift; int ascii, petscii; } cases[] = {
        {"A",       false, 0x61, 0x41}, {"A",      true,  0x41, 0xC1},
        {"1",       false, 0x31, 0x31}, {"1",      true,  0x21, 0x21},
        {"RETURN",  false, 0x0D, 0x0D}, {"DEL",    false, 0x14, 0x14},
        {"HOME",    false, 0x13, 0x13}, {"RUNSTOP", false, 0x03, 0x03},
        {"DOWN",    false, 0x11, 0x11}, {"RIGHT",  false, 0x1D, 0x1D},
        {"UP",      false, 0x91, 0x91}, {"LEFT",   false, 0x9D, 0x9D},
        {"F5",      false, 0xF1, 0x85},          // PC F5 = MEGA65 F1
        {"F5",      true,  0xF2, 0x89},          // F2 = SHIFT + F1
        {"F9",      false, 0xF9, 0x10}, {"F10",    false, 0xFA, 0x15},
        {"F11",     false, 0xFB, 0x16}, {"F12",    false, 0xFC, 0x17},
        {"F1",      false, 0x1B, 0x1B},          // PC F1 = ESC
        {"TAB",     false, 0x09, 0x09},
        {"POUND",   false, 0xA3, 0x5C},
    };
    for (auto& c : cases) {
        if (c.shift) m.key("LSHIFT", true);
        m.tap(c.key);
        if (c.shift) m.key("LSHIFT", false);
        auto e = m.next();
        if (e.first != c.ascii || e.second != c.petscii)
            printf("  %s%s: got $%02X/$%02X\n", c.shift ? "SHIFT+" : "", c.key, e.first, e.second);
        ASSERT_EQ(e.first, c.ascii);
        ASSERT_EQ(e.second, c.petscii);
    }
}

// CAPS LOCK locks; it makes letters upper case in ASCII and uses the
// caps-lock PETSCII table; $D611 shows it in bit 6
TEST_CASE(mega65_scanner_caps_lock) {
    M65 m;
    m.tap("F3");                              // PC F3 = CAPS LOCK
    ASSERT_EQ((int)(m.rd(0xD611) & 0x40), 0x40);
    m.tap("A");
    auto e = m.next();
    ASSERT_EQ(e.first, 0x41);
    ASSERT_EQ(e.second, 0xC1);
    m.tap("1");                               // digits are not shifted
    ASSERT_EQ(m.next().first, 0x31);
    m.tap("F3");
    ASSERT_EQ((int)(m.rd(0xD611) & 0x40), 0);
}

// Five events (one presented, four buffered), then keys are lost; an empty
// queue reads $00 / $FF / $00
TEST_CASE(mega65_scanner_queue_depth_and_empty_values) {
    M65 m;
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
    ASSERT_EQ((int)m.rd(0xD619), 0xFF);
    ASSERT_EQ((int)m.rd(0xD60A), 0x00);
    const char* keys[] = {"Q", "W", "E", "R", "T", "Y"};
    for (auto* k : keys) m.tap(k);
    int got[6] = {};
    for (int i = 0; i < 6; i++) got[i] = m.next().first;
    ASSERT_EQ(got[0], 'q'); ASSERT_EQ(got[4], 't');
    ASSERT_EQ(got[5], 0x00);                  // Y was lost
}

// $D60A shows the modifiers held when the event was made; writing bit 7 = 0
// holds the queue empty until bit 7 = 1 (key_queue_flush is a level)
TEST_CASE(mega65_scanner_d60a_mods_and_held_flush) {
    M65 m;
    m.key("RSHIFT", true);
    m.tap("A");
    m.key("RSHIFT", false);
    ASSERT_EQ((int)m.rd(0xD60A), 0x80 | M65_BUCKY_RSHIFT);
    m.wr(0xD60A, 0x00);
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
    m.tap("B");                               // lost: the queue is held empty
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
    m.wr(0xD60A, 0x80);
    m.tap("C");
    ASSERT_EQ(m.next().first, 'c');
}

// $D611 bit 7 turns the modifiers' table selection off (read back in bit 7);
// the modifier bits still show the keys held
TEST_CASE(mega65_scanner_d611_disables_modifiers) {
    M65 m;
    m.wr(0xD611, 0x80);
    m.key("LSHIFT", true);
    ASSERT_EQ((int)m.rd(0xD611), 0x80 | M65_BUCKY_LSHIFT);
    m.tap("A");
    m.key("LSHIFT", false);
    auto e = m.next();
    ASSERT_EQ(e.first, 'a');
    ASSERT_EQ(e.second, 0x41);
    m.wr(0xD611, 0x00);
    ASSERT_EQ((int)m.rd(0xD611), 0x00);
}

// $D60F bits 0-1: the MEGA65's own cursor LEFT / UP keys; bit 5 = 0 (not real hardware)
TEST_CASE(mega65_scanner_d60f_cursor_left_up) {
    M65 m;
    ASSERT_EQ((int)m.rd(0xD60F), 0x00);
    m.key("LEFT", true);
    ASSERT_EQ((int)m.rd(0xD60F), 0x01);
    m.key("UP", true);
    ASSERT_EQ((int)m.rd(0xD60F), 0x03);
    m.key("LEFT", false);
    m.key("UP", false);
    ASSERT_EQ((int)m.rd(0xD60F), 0x00);
}

// $D615-$D617 hold a key by number (cc45's headless key tests): it is in the
// matrix (the CIA scan sees it) and its typing event is queued; $7F
// releases; the registers read back as written
TEST_CASE(mega65_virtual_keys_type_and_hold) {
    M65 m;
    ASSERT_EQ((int)m.rd(0xD615), 0x7F);
    m.wr(0xD615, 10);                         // A
    ASSERT_EQ((int)m.rd(0xD615), 10);
    ASSERT(m.kbd()->isKeyDown(10));
    IPortDevice* pa = m.kbd()->getPort(0);
    IPortDevice* pb = m.kbd()->getPort(1);
    pa->writePort(0xFD);                      // port A line 1
    ASSERT_EQ((int)pb->readPort(), 0xFB);     // bit 2: A
    ASSERT_EQ(m.next().first, 'a');
    m.wr(0xD615, 0x7F);
    ASSERT(!m.kbd()->isKeyDown(10));
    ASSERT_EQ((int)m.rd(0xD610), 0x00);       // a release types nothing

    // SHIFT on $D616, then the letter on $D615: the shifted table
    m.wr(0xD616, 15);
    ASSERT_EQ((int)(m.rd(0xD611) & M65_BUCKY_LSHIFT), M65_BUCKY_LSHIFT);
    m.wr(0xD615, 10);
    auto e = m.next();
    ASSERT_EQ(e.first, 'A');
    ASSERT_EQ(e.second, 0xC1);
    m.wr(0xD615, 0x7F);
    m.wr(0xD616, 0x7F);

    // The C65 row: F9 = key 68, ESC = 71
    m.wr(0xD617, 68);
    ASSERT_EQ(m.next().first, 0xF9);
    m.wr(0xD617, 71);                         // moving the key releases F9
    ASSERT(!m.kbd()->isKeyDown(68));
    ASSERT_EQ(m.next().first, 0x1B);
    m.wr(0xD617, 0x7F);
    // Writing the same key again is not a new press
    m.wr(0xD615, 62);
    m.wr(0xD615, 62);
    ASSERT_EQ(m.next().first, 'q');
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
}

// $D67D: written in the hypervisor, read back there; a program reads $00.
// Bit 2 write-protects $20000-$3FFFF outside the hypervisor
TEST_CASE(mega65_d67d_rom_write_protect) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    IBus* phys = m.phys();
    if (cpu->isHypervisor()) cpu->exitHypervisor();
    ASSERT_EQ((int)m.rd(0xD67D), 0x00);       // user mode

    cpu->enterHypervisor(0x8000);
    ASSERT_EQ((int)m.rd(0xD67D), 0x02);       // JMP32EN on at power-on
    m.wr(0xD67D, 0x6B);                       // HYPPO's reset value (main.asm)
    ASSERT_EQ((int)m.rd(0xD67D), 0x2A);       // bits 6 and 0 read other state
    m.wr(0xD67D, 0x06);                       // ROMPROT
    phys->write8(0x21234, 0x5A);              // the hypervisor may write
    ASSERT_EQ((int)phys->peek8(0x21234), 0x5A);
    cpu->exitHypervisor();

    phys->write8(0x21234, 0xA5);              // a program (CPU or DMA) may not
    ASSERT_EQ((int)phys->peek8(0x21234), 0x5A);
    phys->write8(0x1FFFF, 0x11);              // just below: RAM
    phys->write8(0x40000, 0x22);              // just above
    ASSERT_EQ((int)phys->peek8(0x1FFFF), 0x11);
    ASSERT_EQ((int)phys->peek8(0x40000), 0x22);

    cpu->enterHypervisor(0x8000);
    m.wr(0xD67D, 0x02);                       // rom_writeenable (mem.asm)
    cpu->exitHypervisor();
    phys->write8(0x21234, 0xA5);
    ASSERT_EQ((int)phys->peek8(0x21234), 0xA5);
}

// A reset keeps RAM: a real MEGA65 shows what an earlier program left
// (cc45 #950); only the ROM image is restored
TEST_CASE(mega65_reset_keeps_ram) {
    M65 m;
    IBus* phys = m.phys();
    phys->write8(0xC0C4, 0x01);
    phys->write8(0x4F000, 0x77);
    m.d->onReset(*m.d);
    ASSERT_EQ((int)phys->peek8(0xC0C4), 0x01);
    ASSERT_EQ((int)phys->peek8(0x4F000), 0x77);
}

// ---------------------------------------------------------------------------
// Buffered UARTs ($D0E0-$D0EF)
// ---------------------------------------------------------------------------

namespace {
uint8_t urd(BufferedUart& u, uint32_t a) { uint8_t v = 0; u.ioRead(nullptr, a, &v); return v; }
}

TEST_CASE(mega65_buffered_uart_registers_at_reset) {
    BufferedUart u;
    ASSERT_EQ((int)urd(u, 0xD0E0), 0x00);
    ASSERT_EQ((int)urd(u, 0xD0E1), 0x60);     // RX empty, TX empty
    ASSERT_EQ((int)urd(u, 0xD0E2), 0xFF);
    ASSERT_EQ((int)urd(u, 0xD0E3), 0xFF);
    u.ioWrite(nullptr, 0xD0E0, 0x08);         // UARTs 8-15 don't exist
    ASSERT_EQ((int)urd(u, 0xD0E1), 0xFF);
    ASSERT_EQ((int)urd(u, 0xD0E2), 0xFF);
    ASSERT_EQ((int)urd(u, 0xD0E0), 0x08);
    u.ioWrite(nullptr, 0xD0E0, 0xF3);         // control bits + UART 3
    ASSERT_EQ((int)urd(u, 0xD0E0), 0xF3);
    u.ioWrite(nullptr, 0xD0E4, 0x12);
    u.ioWrite(nullptr, 0xD0E5, 0x34);
    u.ioWrite(nullptr, 0xD0E6, 0x56);
    ASSERT_EQ((int)urd(u, 0xD0E4), 0x12);
    ASSERT_EQ((int)urd(u, 0xD0E6), 0x56);
    u.ioWrite(nullptr, 0xD0E1, 0xFF);         // only the IRQ enables are written
    ASSERT_EQ((int)urd(u, 0xD0E1), 0x67);
}

// Bytes go out through the endpoint at the bit rate and come back into the
// RX ring; $D0E2 presents the oldest, a write acknowledges it
TEST_CASE(mega65_buffered_uart_send_and_receive) {
    BufferedUart u;
    auto lb = std::make_shared<LoopbackSerialEndpoint>();
    u.setEndpoint(0, lb);
    u.ioWrite(nullptr, 0xD0E4, 9);            // a bit = 10 clocks, a byte = 100
    u.ioWrite(nullptr, 0xD0E3, 'H');
    u.ioWrite(nullptr, 0xD0E3, 'i');
    ASSERT_EQ((int)urd(u, 0xD0E3), 'i');
    ASSERT_EQ((int)urd(u, 0xD0EE), 2);        // TX write pointer
    ASSERT_EQ((int)(urd(u, 0xD0E1) & 0x20), 0);
    u.tick(99);
    ASSERT_EQ((int)(urd(u, 0xD0E1) & 0x40), 0x40);  // nothing sent back yet
    u.tick(1);                                // 'H' sent, and echoed
    ASSERT_EQ((int)(urd(u, 0xD0E1) & 0x40), 0);
    ASSERT_EQ((int)urd(u, 0xD0E2), 'H');
    u.tick(200);
    ASSERT_EQ((int)(urd(u, 0xD0E1) & 0x20), 0x20);  // TX empty
    ASSERT_EQ((int)urd(u, 0xD0EC), 2);        // RX write pointer
    ASSERT_EQ((int)urd(u, 0xD0E2), 'H');      // still the first
    u.ioWrite(nullptr, 0xD0E2, 0);
    ASSERT_EQ((int)urd(u, 0xD0E2), 'i');
    u.ioWrite(nullptr, 0xD0E2, 0);
    ASSERT_EQ((int)(urd(u, 0xD0E1) & 0x40), 0x40);
    ASSERT_EQ((int)urd(u, 0xD0E2), 'i');      // the last byte stays presented
}

// Loopback mode: UART i receives what UART 7-i sends
TEST_CASE(mega65_buffered_uart_loopback_mode) {
    BufferedUart u;
    u.ioWrite(nullptr, 0xD0E0, 0x12);         // loopback, UART 2
    u.ioWrite(nullptr, 0xD0E3, 0x42);
    u.tick(100);
    ASSERT_EQ((int)(urd(u, 0xD0E1) & 0x40), 0x40);  // UART 2 got nothing
    u.ioWrite(nullptr, 0xD0E0, 0x15);         // UART 5
    ASSERT_EQ((int)urd(u, 0xD0E2), 0x42);
}

// A ring holds 255 bytes: full when the write pointer is one behind the read one
TEST_CASE(mega65_buffered_uart_tx_ring_full) {
    BufferedUart u;
    for (int i = 0; i < 300; i++) u.ioWrite(nullptr, 0xD0E3, (uint8_t)i);
    ASSERT_EQ((int)urd(u, 0xD0EE), 255);
    ASSERT_EQ((int)(urd(u, 0xD0E1) & 0x08), 0x08);
}

// The mega65 machine has them at $D0E0 in the C65 and MEGA65 I/O
// personalities (in C64 mode $D0E0 is a VIC-II mirror, iomapper.vhdl), and
// `serial uartN:...` wires one
TEST_CASE(mega65_buffered_uart_in_machine) {
    M65 m;
    m.wr(0xD02F, 0x47);
    m.wr(0xD02F, 0x53);                       // MEGA65 I/O
    ASSERT_EQ((int)m.rd(0xD0E1), 0x60);
    auto* bu = dynamic_cast<BufferedUart*>(m.d->ioRegistry->findHandler("BufferedUART"));
    ASSERT(bu != nullptr);
    ASSERT(!bu->attachSerial("loopback"));    // a bare spec is the SwiftLink's
    ASSERT(bu->attachSerial("uart2:loopback"));
    m.wr(0xD0E0, 0x02);
    m.wr(0xD0E3, 0x55);
    bu->tick(10);
    ASSERT_EQ((int)m.rd(0xD0E2), 0x55);
}

// End to end: typed keys reach BASIC 65 through the scanner's $D610 queue.
// Skipped without HICKUP.M65 and an SD card image.
TEST_CASE(mega65_basic65_reads_typed_keys) {
    M65 m;
    if (!m.d->warnings.empty()) {
        printf("  (skipped: %s)\n", m.d->warnings[0].c_str());
        return;
    }
    m.d->onReset(*m.d);
    IBus* phys = m.phys();
    auto screenHas = [&](const std::vector<uint8_t>& codes) {
        for (uint32_t a = 0x0800; a < 0x1000; a++) {
            bool ok = true;
            for (size_t k = 0; k < codes.size() && ok; k++) ok = phys->peek8(a + (uint32_t)k) == codes[k];
            if (ok) return true;
        }
        return false;
    };
    const std::vector<uint8_t> ready = {0x12, 0x05, 0x01, 0x04, 0x19, 0x2E};
    bool booted = false;
    for (long s = 0; s < 10000000 && !booted; s++) {
        m.d->schedulerStep(*m.d);
        if (s % 100000 == 0) booted = screenHas(ready);
    }
    ASSERT(booted);
    m.kbd()->enqueueText("PRINT 6*7\n");
    const std::vector<uint8_t> answer = {0x20, 0x34, 0x32};   // " 42"
    bool found = false;
    for (long s = 0; s < 8000000 && !found; s++) {
        m.d->schedulerStep(*m.d);
        if (s % 100000 == 0) found = screenHas(answer);
    }
    ASSERT(found);
}
