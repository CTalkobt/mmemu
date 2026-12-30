// MEGA65 I/O checked against mega65-core's VHDL and cc45's hardware runs:
// the hardware keyboard scanner ($D60A-$D619, matrix_to_ascii.vhdl), the
// virtual keys ($D615-$D617), $D67D and ROM write protection (gs4510.vhdl),
// the buffered UARTs ($D0E0, buffereduart.vhdl) and RAM kept over a reset.
#include "plugins/machines/mega65/main/mega65_mouse_input.h"
#include "plugins/devices/amiga_mouse/main/amiga_mouse.h"
#include "plugins/devices/paddles/main/paddles.h"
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
#include "timings_45gs02.h"
#include "plugins/devices/vic4/main/vic4.h"
#include "plugins/devices/mega65_math/main/mega65_math.h"
#include "plugins/devices/opl2/main/opl2.h"
#include "plugins/devices/mega65_ethernet/main/mega65_ethernet.h"
#include "plugins/devices/map_mmu/main/map_mmu.h"
#include "libmem/main/sparse_memory_bus.h"
#include "libdebug/main/execution_observer.h"
#include "plugins/devices/map_mmu/main/key_register.h"
#include "libdevices/main/iaudio_output.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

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
    /** Let `phi` cycles of the ~1 MHz device clock pass (scanner, UARTs). */
    void    wait(uint64_t phi) { d->ioRegistry->tickAll(0, phi); }
    /** Press and release, then wait 1 ms: past the scanner's 0.49 ms debounce. */
    void    tap(const std::string& n) { key(n, true); key(n, false); wait(1000); }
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
    pa->setDdr(0xFF);
    pa->writePort(0xFD);                      // port A line 1
    ASSERT_EQ((int)pb->readPort(), 0xFB);     // bit 2: A
    ASSERT_EQ(m.next().first, 'a');
    m.wr(0xD615, 0x7F);
    ASSERT(!m.kbd()->isKeyDown(10));
    ASSERT_EQ((int)m.rd(0xD610), 0x00);       // a release types nothing
    m.wait(1000);                             // past the debounce time

    // SHIFT on $D616, then the letter on $D615: the shifted table
    m.wr(0xD616, 15);
    ASSERT_EQ((int)(m.rd(0xD611) & M65_BUCKY_LSHIFT), M65_BUCKY_LSHIFT);
    m.wr(0xD615, 10);
    auto e = m.next();
    ASSERT_EQ(e.first, 'A');
    ASSERT_EQ(e.second, 0xC1);
    m.wr(0xD615, 0x7F);
    m.wr(0xD616, 0x7F);
    m.wait(1000);

    // The C65 row: F9 = key 68, ESC = 71
    m.wr(0xD617, 68);
    ASSERT_EQ(m.next().first, 0xF9);
    m.wait(1000);
    m.wr(0xD617, 71);                         // moving the key releases F9
    ASSERT(!m.kbd()->isKeyDown(68));
    ASSERT_EQ(m.next().first, 0x1B);
    m.wr(0xD617, 0x7F);
    m.wait(1000);
    // Writing the same key again is not a new press
    m.wr(0xD615, 62);
    m.wr(0xD615, 62);
    ASSERT_EQ(m.next().first, 'q');
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
}

// matrix_to_ascii.vhdl: a held key repeats after repeat_start_timer scan
// steps (~0.31 s at 40.5 MHz) and then every ~44 ms; releasing it stops the
// repeat. Times in phi cycles (~1 MHz).
TEST_CASE(mega65_scanner_key_repeat) {
    M65 m;
    m.key("A", true);
    ASSERT_EQ(m.next().first, 'a');
    m.wait(300000);                           // 0.30 s: not yet
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
    m.wait(10000);                            // 0.31 s
    ASSERT_EQ(m.next().first, 'a');
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
    m.wait(42000);                            // 2592 steps = ~44.4 ms later
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
    m.wait(2000);
    ASSERT_EQ(m.next().first, 'a');
    // A repeat uses the modifiers held now
    m.key("LSHIFT", true);
    m.wait(44000);
    ASSERT_EQ(m.next().first, 'A');
    m.key("LSHIFT", false);
    m.key("A", false);
    m.wait(500000);
    ASSERT_EQ((int)m.rd(0xD610), 0x00);       // released: no more
}

// A host's auto-repeat (more key-downs without a key-up) types nothing more:
// the scanner does the repeating
TEST_CASE(mega65_host_autorepeat_is_not_typed) {
    M65 m;
    m.key("A", true);
    m.wait(1000);
    m.key("A", true);
    m.wait(1000);
    m.key("A", true);
    ASSERT_EQ(m.next().first, 'a');
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
    m.key("A", false);
}

// A press within cherry_mx_debounce_time (20000 clocks, ~0.49 ms) of the
// last accepted one is a glitch. The VHDL compares the previous event's key
// with the last accepted one (prev_key_num /= cur_key_num), so a press right
// after a refused one gets through.
TEST_CASE(mega65_scanner_debounce) {
    M65 m;
    m.key("A", true); m.key("A", false);
    m.key("A", true); m.key("A", false);      // at once: a glitch
    ASSERT_EQ(m.next().first, 'a');
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
    m.wait(400);                              // 0.41 ms: still one
    m.key("A", true); m.key("A", false);
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
    m.wait(100);                              // 0.51 ms
    m.key("B", true); m.key("B", false);
    ASSERT_EQ(m.next().first, 'b');
    m.key("C", true); m.key("C", false);      // refused
    m.key("D", true); m.key("D", false);      // after a refused C: accepted
    ASSERT_EQ(m.next().first, 'd');
    ASSERT_EQ((int)m.rd(0xD610), 0x00);
}

// $D613 reads segment $D614 of the combined matrix (keys n*8 to n*8+7, 0 =
// down), virtual keys included; segments 9 and up read $FF
TEST_CASE(mega65_keyboard_matrix_peek) {
    M65 m;
    m.wr(0xD614, 1);
    ASSERT_EQ((int)m.rd(0xD614), 1);
    ASSERT_EQ((int)m.rd(0xD613), 0xFF);
    m.key("A", true);                         // key 10: segment 1, bit 2
    ASSERT_EQ((int)m.rd(0xD613), 0xFB);
    m.key("A", false);
    m.wr(0xD615, 71);                         // ESC, by virtual key
    m.wr(0xD614, 8);
    ASSERT_EQ((int)m.rd(0xD613), 0x7F);
    m.wr(0xD614, 9);
    ASSERT_EQ((int)m.rd(0xD613), 0xFF);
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
    ASSERT_EQ((int)m.rd(0xD67D), 0x2A);       // power-on: JMP32EN, ASCFAST, F4502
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

// $D67D bits 3-7: bit 4 is the force_fast POKE 0,65 sets; bit 7 the pending
// NMI; bits 3 and 5 are stored; bit 6 reads the IEC bus (0)
TEST_CASE(mega65_d67d_feature_bits) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    cpu->enterHypervisor(0x8000);
    m.wr(0xD67D, 0x10);
    ASSERT_EQ((int)m.rd(0xD67D), 0x10);
    m.wr(0x0000, 0x40);                       // POKE 0,64 clears force_fast
    ASSERT_EQ((int)m.rd(0xD67D), 0x00);
    m.wr(0x0000, 0x41);
    ASSERT_EQ((int)m.rd(0xD67D), 0x10);
    m.wr(0xD67D, 0x28);                       // ASCFAST, F4502 stored
    ASSERT_EQ((int)m.rd(0xD67D), 0x28);
    m.wr(0xD67D, 0x80);                       // NMI pending, as written
    ASSERT(cpu->nmiPending());
    ASSERT_EQ((int)m.rd(0xD67D), 0x80);
    m.wr(0xD67D, 0x00);                       // HYPPO's "and #$7f": cleared
    ASSERT(!cpu->nmiPending());
}

// gs4510.vhdl takes no interrupt in the hypervisor: an NMI edge there stays
// pending ($D67D bit 7) and is taken after the exit
TEST_CASE(mega65_nmi_waits_for_hypervisor_exit) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    IBus* phys = m.phys();
    // a hypervisor image of the test's own: without HICKUP.M65 installed the
    // machine has none, and hyperRam() is null (#533). (static: the CPU keeps
    // the image to copy again on reset)
    static uint8_t hyppo[16384];
    hyppo[0] = 0xA9;                          // LDA #$00 at $8000 (not single-cycle:
    hyppo[1] = 0x00;                          // an interrupt may follow it)
    cpu->setHypervisorRom(hyppo, sizeof hyppo);
    cpu->enterHypervisor(0x8000);
    cpu->setNmiLine(true);
    cpu->step();
    ASSERT(cpu->isHypervisor());
    ASSERT_EQ((int)cpu->pc(), 0x8002);        // not taken
    ASSERT(cpu->nmiPending());
    ASSERT_EQ((int)(m.rd(0xD67D) & 0x80), 0x80);
    cpu->hyperState().pc = 0x1000;            // return to $1000
    cpu->exitHypervisor();
    phys->write8(0x1000, 0xEA);
    cpu->step();
    ASSERT(!cpu->nmiPending());
    ASSERT(cpu->pc() != 0x1001);              // went to the NMI vector
}

// $D67D bit 6: IRQ/NMI held off while it is 1 and for 65535 clocks (~1594
// phi cycles) after it is cleared
TEST_CASE(mega65_d67d_interrupt_defer_window) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    auto* hr = dynamic_cast<HypervisorRegs*>(m.d->ioRegistry->findHandler("HypervisorRegs"));
    ASSERT(hr != nullptr);
    uint64_t now = 1000;
    hr->setFeatureHooks({ nullptr, nullptr, [&now]() { return now; } });
    cpu->enterHypervisor(0x8000);
    ASSERT(!hr->interruptsDeferred());
    m.wr(0xD67D, 0x40);
    ASSERT(!hr->interruptsDeferred());        // held: irq_defer_active unchanged
    m.wr(0xD67D, 0x00);                       // released: the window starts
    ASSERT(hr->interruptsDeferred());
    now += HypervisorRegs::DEFER_CLOCKS - 1;
    ASSERT(hr->interruptsDeferred());
    now += 1;
    ASSERT(!hr->interruptsDeferred());
    ASSERT_EQ((int)HypervisorRegs::DEFER_CLOCKS, 65535);

    // An IRQ in the window is not taken
    m.wr(0xD67D, 0x40);
    m.wr(0xD67D, 0x00);
    cpu->hyperState().pc = 0x1000;
    cpu->exitHypervisor();
    m.phys()->write8(0x1000, 0x58);           // CLI
    m.phys()->write8(0x1001, 0xEA);
    m.phys()->write8(0x1002, 0xEA);
    cpu->setIrqLine(true);
    cpu->step(); cpu->step();
    ASSERT_EQ((int)cpu->pc(), 0x1002);
    now += HypervisorRegs::DEFER_CLOCKS;
    cpu->step();
    ASSERT(cpu->pc() != 0x1003);              // now it is
    cpu->setIrqLine(false);
}

namespace {
/** Leave the hypervisor, clear MAP and put `code` at $1000; PC = $1000. */
void flatSetup(M65& m, std::initializer_list<uint8_t> code) {
    MOS45GS02* cpu = m.cpu();
    if (cpu->isHypervisor()) cpu->exitHypervisor();
    cpu->getMapMmu()->clearMapState();
    m.wr(0x0000, 0x2F);
    m.wr(0x0001, 0x35);                       // RAM at $1000-$7FFF, I/O on
    uint16_t a = 0x1000;
    for (uint8_t b : code) m.phys()->write8(a++, b);
    cpu->setPc(0x1000);
}
} // namespace

// CLD CLD JMP $nnnnnnnn (gs4510.vhdl Flat32*): the 16 KB page is MAPped in
// at $4000-$7FFF and PC = $4000 + the offset in it. The VHDL does not take
// off the $4000, so the code runs from the address + $4000.
TEST_CASE(mega65_flat32_jmp_absolute) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    flatSetup(m, {0xD8, 0xD8, 0x4C, 0x34, 0x12, 0x05, 0x00});   // JMP $00051234
    m.phys()->write8(0x55234, 0xA9);          // LDA #$42 at $51234 + $4000
    m.phys()->write8(0x55235, 0x42);
    for (int i = 0; i < 4; i++) cpu->step();
    ASSERT_EQ((int)cpu->regRead(0), 0x42);
    ASSERT_EQ((int)cpu->pc(), 0x5236);
    MapState ms = cpu->getMapMmu()->getMapState();
    ASSERT_EQ((int)(ms.enables & 0x0F), 0x0C);
    ASSERT_EQ((int)ms.offsets[2], 0x50000);
    ASSERT_EQ((int)cpu->flat32().pageNumber, 0x51234 >> 14);
}

// One CLD, a CLD with something between, or JMP32EN off: an ordinary JMP
TEST_CASE(mega65_flat32_needs_cld_cld_and_jmp32en) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    flatSetup(m, {0xD8, 0x4C, 0x00, 0x20});
    cpu->step(); cpu->step();
    ASSERT_EQ((int)cpu->pc(), 0x2000);
    flatSetup(m, {0xD8, 0xEA, 0xD8, 0x4C, 0x00, 0x20});
    for (int i = 0; i < 4; i++) cpu->step();
    ASSERT_EQ((int)cpu->pc(), 0x2000);
    cpu->enterHypervisor(0x8000);
    m.wr(0xD67D, 0x00);                       // JMP32EN off
    flatSetup(m, {0xD8, 0xD8, 0x4C, 0x00, 0x20, 0x05, 0x00});
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT_EQ((int)cpu->pc(), 0x2000);
}

// CLD CLD JSR pushes the page number of the last far jump and the low 14
// bits of the PC, one past the next instruction (MSB first); CLD CLD RTS
// pulls them, LSB first, each byte a read late: the low byte is the second
// byte after its $60. RTS does not check JMP32EN. (Real MEGA65, issue #9.)
TEST_CASE(mega65_flat32_jsr_rts) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    flatSetup(m, {0xD8, 0xD8, 0x20, 0x00, 0x00, 0x05, 0x00});   // JSR $00050000
    m.phys()->write8(0x54000, 0xD8);
    m.phys()->write8(0x54001, 0xD8);
    m.phys()->write8(0x54002, 0x60);
    m.phys()->write8(0x54003, 0xEA);
    m.phys()->write8(0x54004, 0x33);          // the RTS's low byte
    uint16_t sp0 = (uint16_t)cpu->sp();
    m.phys()->write8(sp0, 0x00);              // the first push doesn't write it: $00
                                              // there lets the RTS return (see K1)
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT_EQ((int)cpu->pc(), 0x4000);
    ASSERT_EQ((int)cpu->sp(), (int)(uint16_t)(sp0 - 4));
    // pushed: page 0 << 14 | $1008 (the next instruction is at $1007), MSB
    // first; the top byte is left as it was
    ASSERT_EQ((int)m.phys()->peek8(sp0), 0x00);
    ASSERT_EQ((int)m.phys()->peek8((uint16_t)(sp0 - 2)), 0x10);
    ASSERT_EQ((int)m.phys()->peek8((uint16_t)(sp0 - 3)), 0x08);
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT_EQ((int)cpu->sp(), (int)sp0);
    ASSERT_EQ((int)cpu->pc(), 0x5033);        // $1033 (low byte from the stream) + $4000
}

// JSR ($nnnn,X) scales X by 4 and enters the dereference a read late
// (Flat32Dereference1): the address's low byte is the byte after the
// instruction (the last read), the rest the three bytes at $nnnn + 4X
TEST_CASE(mega65_flat32_indirect) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    flatSetup(m, {0xD8, 0xD8, 0x23, 0x00, 0x30, 0x10});         // JSR ($3000,X); $10 after it
    cpu->regWrite(1, 2);                      // X = 2: $3008
    m.phys()->write8(0x3008, 0x00);
    m.phys()->write8(0x3009, 0x06);
    m.phys()->write8(0x300A, 0x00);           // $00060010
    uint16_t sp0 = (uint16_t)cpu->sp();
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT_EQ((int)cpu->pc(), 0x4010);
    ASSERT_EQ((int)cpu->sp(), (int)sp0);      // the indirect JSR pushes nothing (as the VHDL)
    ASSERT_EQ((int)cpu->getMapMmu()->getMapState().offsets[3], 0x60000);
}

// JMP ($nnnn) reads the address a read late: the low byte is the byte after
// the instruction, bytes 1-3 come from $nnnn + 1..3 (as JSR ($nnnn) on a
// real MEGA65, issue #9)
TEST_CASE(mega65_flat32_jmp_indirect) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    flatSetup(m, {0xD8, 0xD8, 0x6C, 0x00, 0x30, 0x20});
    m.phys()->write8(0x3000, 0x99);           // not used
    m.phys()->write8(0x3001, 0x00);
    m.phys()->write8(0x3002, 0x07);
    m.phys()->write8(0x3003, 0x00);           // $00070020
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT_EQ((int)cpu->pc(), 0x4020);
    ASSERT_EQ((int)cpu->getMapMmu()->getMapState().offsets[2], 0x70000);
}

// A far RTS (Flat32RTS) reads from SP + 1 on as one 16-bit address: with E
// set it runs past the stack page, and SP wraps in it. The low byte is the
// second byte after the $60; bytes 1-3 come from SP + 2..4
TEST_CASE(mega65_flat32_rts_stack_page) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    flatSetup(m, {0xD8, 0xD8, 0x60, 0xEA, 0x30});
    cpu->regWrite(5, 0x01FE);
    cpu->regWrite(7, cpu->regRead(7) | 0x20); // E: an 8-bit stack
    m.phys()->write8(0x01FF, 0x30);
    m.phys()->write8(0x0200, 0x00);
    m.phys()->write8(0x0201, 0x05);
    m.phys()->write8(0x0202, 0x00);           // $00050030
    m.phys()->write8(0x0100, 0xEE);           // (where a page wrap would read)
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT_EQ((int)cpu->pc(), 0x4030);
    ASSERT_EQ((int)cpu->sp(), 0x0102);
}

// The issue #9 runs on a real MEGA65 where the VHDL reading differed
TEST_CASE(mega65_flat32_hardware_cases) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    auto at = [&](uint16_t a, std::initializer_list<uint8_t> code) {
        for (uint8_t b : code) m.phys()->write8(a++, b);
    };
    // 2. JSR $00050200 at $250B (next instruction $2510): SP $BFF7 -> $BFF3,
    //    SP+1..4 = 11 25 00 30: the top byte is whatever the stack held
    flatSetup(m, {});
    at(0x2509, {0xD8, 0xD8, 0x20, 0x00, 0x02, 0x05, 0x00});
    cpu->setPc(0x2509);
    cpu->regWrite(5, 0xBFF7);
    m.phys()->write8(0xBFF7, 0x30);
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT_EQ((int)cpu->sp(), 0xBFF3);
    ASSERT_EQ((int)m.phys()->peek8(0xBFF7), 0x30);
    ASSERT_EQ((int)m.phys()->peek8(0xBFF4), 0x11);
    ASSERT_EQ((int)m.phys()->peek8(0xBFF5), 0x25);
    ASSERT_EQ((int)m.phys()->peek8(0xBFF6), 0x00);
    ASSERT_EQ((int)cpu->pc(), 0x4200);
    // K1: PHA/PLA leave $A5 at SP; the far JSR leaves it as the top byte
    flatSetup(m, {0xA9, 0xA5, 0x48, 0x68, 0xD8, 0xD8, 0x20, 0x00, 0x02, 0x05, 0x00});
    cpu->regWrite(5, 0xBFF5);
    for (int i = 0; i < 6; i++) cpu->step();
    ASSERT_EQ((int)cpu->sp(), 0xBFF1);
    ASSERT_EQ((int)m.phys()->peek8(0xBFF5), 0xA5);
    ASSERT_EQ((int)m.phys()->peek8(0xBFF2), 0x0C);         // $100B + 1
    // 4. JSR ($3000) with 06 06 05 00 there and $4C after it: $464C
    flatSetup(m, {0xD8, 0xD8, 0x22, 0x00, 0x30, 0x4C});
    at(0x3000, {0x06, 0x06, 0x05, 0x00});
    const uint16_t sp4 = (uint16_t)cpu->sp();
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT_EQ((int)cpu->pc(), 0x464C);
    ASSERT_EQ((int)cpu->sp(), (int)sp4);      // pushes nothing
    // 6. RTS with SP+1..4 = 08 08 05 00, then JMP $256F: $486F
    flatSetup(m, {0xD8, 0xD8, 0x60, 0x4C, 0x6F, 0x25});
    cpu->regWrite(5, 0xBFEF);
    at(0xBFF0, {0x08, 0x08, 0x05, 0x00});
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT_EQ((int)cpu->pc(), 0x486F);
}

// Bit 31 set: a virtual address, looked up in the page registers
// ($D660-$D66F, written in the hypervisor); a miss traps ($41)
TEST_CASE(mega65_flat32_virtual_pages) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    cpu->enterHypervisor(0x8000);
    m.wr(0xD664, 0x01); m.wr(0xD665, 0x00);  // page 1: logical $0001
    m.wr(0xD666, 0x14); m.wr(0xD667, 0x00);  //         physical $0014 ($50000)
    ASSERT_EQ((int)m.rd(0xD664), 0x01);
    ASSERT_EQ((int)m.rd(0xD666), 0x14);
    flatSetup(m, {0xD8, 0xD8, 0x4C, 0x10, 0x40, 0x00, 0x80});   // JMP $80004010
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT(!cpu->isHypervisor());
    ASSERT_EQ((int)cpu->pc(), 0x4010);
    ASSERT_EQ((int)cpu->getMapMmu()->getMapState().offsets[2], 0x50000);
    ASSERT(cpu->flat32().pageActive);
    ASSERT_EQ((int)cpu->flat32().pageId, 1);

    flatSetup(m, {0xD8, 0xD8, 0x4C, 0x10, 0x40, 0x01, 0x80});   // logical $0005: none
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT(cpu->isHypervisor());
    ASSERT_EQ((int)cpu->pc(), 0x8104);        // trap $41
    // $D65D-$D65F: the page of the faulting address ($80014010 >> 14)
    ASSERT_EQ((int)m.rd(0xD65E), (int)((0x80014010u >> 16) & 0xFF));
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
// RX ring; $D0E2 presents the oldest, a write acknowledges it. The divisor
// counts 40.5 MHz clocks, whatever the CPU speed.
TEST_CASE(mega65_buffered_uart_send_and_receive) {
    BufferedUart u;
    auto lb = std::make_shared<LoopbackSerialEndpoint>();
    u.setEndpoint(0, lb);
    // A bit = 411 clocks, a byte = 4110 clocks of 40.5 MHz: 100 phi cycles
    // (the UART is ticked with the ~1 MHz phi clock; 99 give 4069 clocks)
    u.ioWrite(nullptr, 0xD0E4, 0x9A);
    u.ioWrite(nullptr, 0xD0E5, 0x01);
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

// $D70F bit 7 (DIVBUSY) is set while the divider runs, and the quotient
// changes only when it is done (fast_divide.vhdl: up to 8 clocks)
TEST_CASE(mega65_divbusy_from_a_program) {
    M65 m;
    flatSetup(m, {0xA9, 0x03,             // LDA #3
                  0x8D, 0x74, 0xD7,       // STA $D774: 2 / 3
                  0xAC, 0x6B, 0xD7,       // LDY $D76B: the old quotient
                  0x8D, 0x74, 0xD7,       // STA $D774: start again
                  0xAE, 0x0F, 0xD7,       // LDX $D70F: busy
                  0xEA, 0xEA, 0xEA, 0xEA,
                  0xAD, 0x0F, 0xD7,       // LDA $D70F: done
                  0xAB, 0x6B, 0xD7});     // LDZ $D76B
    m.wr(0x0000, 0x41);                   // force_fast: 40.5 MHz
    m.wr(0xD770, 2);
    MOS45GS02* cpu = m.cpu();
    for (int i = 0; i < 100 && cpu->pc() != 0x1018; i++) m.d->schedulerStep(*m.d);
    ASSERT_EQ((int)cpu->pc(), 0x1018);
    ASSERT_EQ((int)cpu->regRead(2), 0x00);  // Y
    ASSERT_EQ((int)cpu->regRead(1), 0x80);  // X
    ASSERT_EQ((int)cpu->regRead(0), 0x00);  // A
    ASSERT_EQ((int)cpu->regRead(3), 0xAA);  // Z: 2/3 = $0.AAAAAAAB
}

// The divider's busy time counts from the store's last cycle (the write)
// to the load's last cycle (the read): 2 + its steps in clocks at 40.5 MHz
TEST_CASE(mega65_divbusy_from_the_store_cycle) {
    namespace T = timings45gs02;
    int steps = 0;
    Mega65MathDevice::hardwareDivide(2, 3, &steps);
    const int busy = 2 + steps;
    int firstDone = -1;
    for (int nops = 0; nops < 12 && firstDone < 0; nops++) {
        M65 m;
        std::vector<uint8_t> code = {0xA9, 0x03, 0x8D, 0x74, 0xD7};      // LDA #3; STA $D774
        for (int i = 0; i < nops; i++) code.push_back(0xEA);
        code.insert(code.end(), {0xAD, 0x0F, 0xD7});                      // LDA $D70F
        MOS45GS02* cpu = m.cpu();
        if (cpu->isHypervisor()) cpu->exitHypervisor();
        cpu->getMapMmu()->clearMapState();
        m.wr(0x0000, 0x2F); m.wr(0x0001, 0x35);
        for (size_t i = 0; i < code.size(); i++) m.phys()->write8(0x1000 + i, code[i]);
        cpu->setPc(0x1000);
        m.wr(0x0000, 0x41);                                               // 40.5 MHz
        m.wr(0xD770, 2);
        const uint16_t end = (uint16_t)(0x1000 + code.size());
        for (int i = 0; i < 100 && cpu->pc() != end; i++) m.d->schedulerStep(*m.d);
        if (!(cpu->regRead(0) & 0x80)) firstDone = nops;
    }
    // write at the STA's last cycle, read at the LDA's: NOPs + the LDA
    int need = 0;
    while (need * T::FAST[0xEA] + T::FAST[0xAD] < busy) need++;
    ASSERT_EQ(firstDone, need);
}

// $D710 (the CPU's control) resets to $3B and reads 0 in bits 6-7
TEST_CASE(mega65_cpu_control_reset) {
    M65 m;
    ASSERT_EQ((int)m.rd(0xD710), 0x3B);
    m.wr(0xD710, 0xFF);
    ASSERT_EQ((int)m.rd(0xD710), 0x3F);
}

namespace {
/** Phi cycles (CIA 1 timer A) that 400 steps of IRQs into an RTI take at
 *  1 MHz, unwarped, with $D710 = `ctl`. */
int irqPhi(uint8_t ctl) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    m.d->setWarp(false);
    flatSetup(m, {0xEA});
    m.phys()->write8(0x2000, 0x40);                 // RTI
    m.phys()->write8(0xFFFE, 0x00);
    m.phys()->write8(0xFFFF, 0x20);
    static_cast<VIC4*>(m.d->ioRegistry->findHandler("VIC-IV"))->setCpuSpeedSelect(4);  // 1 MHz
    m.wr(0xD710, ctl);
    m.wr(0xDC0D, 0x7F);                             // no CIA IRQs
    m.wr(0xDC04, 0xFF); m.wr(0xDC05, 0xFF);
    m.wr(0xDC0E, 0x11);                             // load, run
    cpu->regWrite(7, cpu->regRead(7) & ~0x04);      // CLI
    cpu->setIrqLine(true);
    int irqs = 0;
    for (int i = 0; i < 400; i++) {
        m.d->schedulerStep(*m.d);
        if (cpu->lastStepKind() == MOS45GS02::StepKind::Interrupt) irqs++;
    }
    cpu->setIrqLine(false);
    ASSERT_EQ(irqs, 200);
    const int phi = 0xFFFF - (m.rd(0xDC04) | (m.rd(0xDC05) << 8));
    return phi;
}
} // namespace

// Below full speed an interrupt is charged 7 cycles with $D710 bit 1 (SLIEN)
// set (gs4510.vhdl InterruptPushPCL). Either way, one taken at a decode
// charges the opcode it pre-empts (here the NOP after each RTI) as well:
// a GHDL run at 1 and 3.5 MHz.
TEST_CASE(mega65_slow_interrupts) {
    const int slow = irqPhi(0x3B);
    const int fast = irqPhi(0x39);
    ASSERT(slow - fast >= 1398 && slow - fast <= 1402);   // 200 interrupts x 7
}

// The VDC simulation answers at $D600 only with $D710 bit 2 set, in the
// MEGA65 (or Ethernet) I/O personality, outside the hypervisor
TEST_CASE(mega65_vdc_sim_conditions) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    if (cpu->isHypervisor()) cpu->exitHypervisor();
    m.wr(0xD02F, 0x47); m.wr(0xD02F, 0x53);         // MEGA65 I/O
    auto vdcReady = [&]() {
        m.wr(0xD600, 0x12);
        m.wr(0xD601, 0x77);                         // a VDC register or not
        return m.rd(0xD600) == 0x80;                // (the I/O RAM behind would read $12)
    };
    m.wr(0xD710, 0x3B);                             // VDCSEN off
    ASSERT(!vdcReady());
    m.wr(0xD710, 0x3F);                             // on
    ASSERT(vdcReady());
    // write a byte through the port: it lands at $40000 + map(0)
    m.wr(0xD600, 0x12); m.wr(0xD601, 0x00);
    m.wr(0xD600, 0x13); m.wr(0xD601, 0x00);
    m.wr(0xD600, 0x1F); m.wr(0xD601, 0x5A);
    ASSERT_EQ((int)m.phys()->read8(0x40000), 0x5A);
    m.wr(0xD02F, 0x00);                             // C64 I/O: gone
    m.wr(0xD600, 0x12); m.wr(0xD601, 0x00);
    m.wr(0xD600, 0x13); m.wr(0xD601, 0x00);
    m.wr(0xD600, 0x1F); m.wr(0xD601, 0x11);
    ASSERT_EQ((int)m.phys()->read8(0x40000), 0x5A);
    m.wr(0xD02F, 0x47); m.wr(0xD02F, 0x53);
    cpu->enterHypervisor(0x8000);                   // the hypervisor: gone
    m.wr(0xD600, 0x1F); m.wr(0xD601, 0x22);
    ASSERT_EQ((int)m.phys()->read8(0x40000), 0x5A);
}

// GeoRAM (gs4510.vhdl): $D670/$D671 are hypervisor registers; $DFFF/$DFFE
// latch the block/page only while they resolve to $FFDxFFx (sector buffer,
// CRAM2K or the Ethernet personality); $D670 reads georam_page(19..12),
// whose bits 13..12 are the masked block's bits 7..6
TEST_CASE(mega65_georam_registers) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    auto* hv = dynamic_cast<HypervisorRegs*>(m.d->ioRegistry->findHandler("HypervisorRegs"));
    ASSERT(hv != nullptr);
    cpu->enterHypervisor(0x8000);
    ASSERT_EQ((int)m.rd(0xD671), 0x08);                     // 128 KB
    m.wr(0xD670, 0x17);                                     // bits 13..12 don't stick
    ASSERT_EQ((int)m.rd(0xD670), 0x14);
    m.wr(0xD671, 0xC0);
    m.wr(0xD680, 0x82);                                     // sector buffer unmapped
    m.wr(0xDFFF, 0xFF);                                     // expansion port: not latched
    ASSERT_EQ((int)m.rd(0xD670), 0x14);
    m.wr(0xD680, 0x81);                                     // mapped at $DE00
    m.wr(0xDFFF, 0xFF);
    m.wr(0xDFFE, 0x7F);
    ASSERT_EQ((int)m.rd(0xD670), 0x17);
    ASSERT_EQ((int)hv->georamPage(), (0x14 << 12) | (0xC0 << 6) | 0x3F);
    // a 28-bit write to any $FFDxFFF/$FFDxFFE latches too (write_long_byte)
    m.wr(0xD680, 0x82);                                     // sector buffer unmapped
    m.phys()->write8(0xFFD7FFF, 0x80);                      // the sector buffer's page
    m.phys()->write8(0xFFD1FFE, 0x05);                      // C65 I/O's $DFFE
    ASSERT_EQ((int)hv->georamPage(), (0x14 << 12) | (0x80 << 6) | 0x05);
    m.phys()->write8(0xFFDEFFE, 0x21);
    ASSERT_EQ((int)(hv->georamPage() & 0x3F), 0x21);
    m.phys()->write8(0xFFE0FFE, 0x07);                      // not $FFDxxxx
    ASSERT_EQ((int)(hv->georamPage() & 0x3F), 0x21);
    cpu->exitHypervisor();
    ASSERT_EQ((int)m.rd(0xD670), 0x00);                     // user mode: not decoded
}

// A 1351 on control port 2 (iomapper.vhdl, multisid.vhdl): $D622/$D623
// read its pots directly; CIA1 port A bits 7..6 = 01 give $D400's SID
// port A (1) and $D440's port B (2), else the other way; nothing on a
// port reads $FF; its left button is the port's fire
TEST_CASE(mega65_mouse_1351_pots) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    if (cpu->isHypervisor()) cpu->exitHypervisor();
    m.wr(0xD02F, 0x47); m.wr(0xD02F, 0x53);                 // MEGA65 I/O
    for (int i = 0; i < 400000 && m.rd(0xD622) != 0xFF; i++) m.d->schedulerStep(*m.d);
    ASSERT_EQ((int)m.rd(0xD622), 0xFF);                     // no mouse (after the first sample)
    MachineDescriptor::ExpansionSlot* slot = nullptr;
    for (auto& es : m.d->expansionSlots) if (es.name == "mouse") slot = &es;
    ASSERT(slot != nullptr);
    std::string err;
    ASSERT(slot->install("1351", "port2", err));
    ASSERT(m.d->onMouse != nullptr);
    m.d->onMouse(5, -3, 1, 0);                              // right 5, up 3, left button
    // the pots show at the input stage's next sample (514 NTSC phi)
    for (int i = 0; i < 400000 && m.rd(0xD622) != 10; i++) m.d->schedulerStep(*m.d);
    ASSERT_EQ((int)m.rd(0xD622), 10);                       // (5 & 63) << 1
    ASSERT_EQ((int)m.rd(0xD623), 6);
    ASSERT_EQ((int)m.rd(0xD620), 0xFF);                     // port 1: nothing
    m.wr(0xDC02, 0xC0);                                     // PA7..6 outputs
    m.wr(0xDC00, 0x40);                                     // 01: $D400 port A, $D440 port B
    ASSERT_EQ((int)m.rd(0xD419), 0xFF);
    ASSERT_EQ((int)m.rd(0xD459), 10);
    m.wr(0xDC00, 0x80);                                     // 10: $D400 port B, $D440 port A
    ASSERT_EQ((int)m.rd(0xD419), 10);
    ASSERT_EQ((int)m.rd(0xD43A), 6);                        // $D420 POTY
    ASSERT_EQ((int)m.rd(0xD459), 0xFF);
    ASSERT_EQ((int)(m.rd(0xDC00) & 0x10), 0);               // left button: fire
    ASSERT(slot->install("", "", err));                     // removed
    ASSERT(m.d->onMouse == nullptr);
    for (int i = 0; i < 400000 && m.rd(0xD622) != 0xFF; i++) m.d->schedulerStep(*m.d);
    ASSERT_EQ((int)m.rd(0xD622), 0xFF);
    ASSERT_EQ((int)(m.rd(0xDC00) & 0x10), 0x10);
}

// The OPL2 (slow_devices.vhdl): $7FEFFFF enables the SFX registers at
// $DF40/$DF50; $FE000xx reaches it directly; its channel_b is mixer
// source 15
TEST_CASE(mega65_opl2_access_and_mix) {
    M65 m;
    auto* opl = dynamic_cast<Opl2*>(m.d->ioRegistry->findHandler("OPL2"));
    ASSERT(opl != nullptr);
    m.wr(0xDF40, 0x20);                             // SFX off: not the OPL's
    ASSERT(!opl->sfxEmulation());
    m.phys()->write8(0x7FEFFFF, 1);
    ASSERT_EQ(m.phys()->read8(0x7FEFFFF) & 1, 1);
    const uint8_t voice[][2] = {
        {0x20, 0x01}, {0x40, 0x3F}, {0x23, 0x21}, {0x43, 0x00},
        {0x63, 0xF0}, {0x83, 0x0F}, {0xA0, 0x44}, {0xB0, 0x32}};
    for (auto& r : voice) { m.wr(0xDF40, r[0]); m.wr(0xDF50, r[1]); }
    ASSERT_EQ((int)opl->reg(0xB0), 0x32);
    m.phys()->write8(0xFE000B8, 0x20);              // channel 8 directly
    ASSERT_EQ((int)opl->reg(0xB8), 0x20);
    for (int i = 0; i < 20000; i++) m.d->schedulerStep(*m.d);
    ASSERT_EQ((int)m.rd(0xDF60), 0x01);
    ASSERT_EQ((int)m.phys()->read8(0xFE00001), 0xFF);
    // the mixer's read-back of source 15 follows channel_b
    m.wr(0xD6F4, 15);
    bool sounding = false;
    for (int i = 0; i < 200 && !sounding; i++) {
        for (int k = 0; k < 50; k++) m.d->schedulerStep(*m.d);
        const int16_t v = (int16_t)(m.rd(0xD6FC) | (m.rd(0xD6FD) << 8));
        sounding = v != 0 && v == opl->channelB();
    }
    ASSERT(sounding);
}

// The audio DMA's IRQ is the CPU's irq_internal: taken when I is clear,
// dropped when the CPU looks with I set
TEST_CASE(mega65_internal_irq_is_one_shot) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    flatSetup(m, {0xA9, 0x00, 0xA9, 0x00});        // LDA #$00 (not single-cycle)
    cpu->regWrite(7, cpu->regRead(7) | 0x04);      // SEI
    cpu->raiseInternalIrq();
    cpu->step();
    ASSERT(!cpu->internalIrqPending());
    ASSERT_EQ((int)cpu->pc(), 0x1002);
    cpu->regWrite(7, cpu->regRead(7) & ~0x04);     // CLI
    cpu->raiseInternalIrq();
    cpu->step();
    ASSERT(!cpu->internalIrqPending());
    ASSERT((cpu->regRead(7) & 0x04) != 0);          // in the IRQ handler
}

// The host finds one audio output, the SIDs', and the audio DMA's mix is in it
TEST_CASE(mega65_audio_dma_plays_through_the_sids) {
    M65 m;
    std::vector<IOHandler*> hs;
    m.d->ioRegistry->enumerate(hs);
    IAudioOutput* out = nullptr;
    int outputs = 0;
    for (auto* h : hs) if (auto* ao = dynamic_cast<IAudioOutput*>(h)) { out = ao; outputs++; }
    ASSERT_EQ(outputs, 1);
    flatSetup(m, {0x4C, 0x00, 0x10});              // JMP $1000
    m.wr(0x0000, 0x41);                             // 40 MHz
    // channel 0: sine at full volume, both sides
    m.wr(0xD722, 0x10); m.wr(0xD727, 0xFF); m.wr(0xD728, 0xFF);
    m.wr(0xD72B, 0x10); m.wr(0xD72C, 0x00);
    m.wr(0xD726, 0x01);                             // a step every 16 µs or so
    m.wr(0xD729, 0xFF); m.wr(0xD71C, 0xFF);
    m.wr(0xD711, 0x80);
    m.wr(0xD720, 0x90);
    std::vector<float> buf(2048);
    float peak = 0;
    for (int round = 0; round < 20; round++) {
        for (int i = 0; i < 20000; i++) m.d->schedulerStep(*m.d);
        int n = out->pullSamples(buf.data(), 1024);
        for (int i = 0; i < n; i++) peak = std::max(peak, std::fabs(buf[i]));
    }
    ASSERT(peak > 0.4f);
}

// The phi clock follows the video standard (pixel_driver.vhdl): 984375 Hz in
// PAL, 1022727 Hz in NTSC; the CIAs count it, and the CPU at 40.5 MHz sees
// more of it in NTSC
TEST_CASE(mega65_ntsc_phi_clock) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    flatSetup(m, {0x4C, 0x00, 0x10});              // JMP $1000
    m.wr(0xD02F, 0x47); m.wr(0xD02F, 0x53);        // MEGA65 I/O
    m.d->setWarp(false);
    m.wr(0x0000, 0x41);                             // 40.5 MHz
    auto ciaTicks = [&]() {
        m.wr(0xDC04, 0xFF); m.wr(0xDC05, 0xFF); m.wr(0xDC0E, 0x11);
        uint64_t start = cpu->cycles();
        while (cpu->cycles() - start < 405000) m.d->schedulerStep(*m.d);
        return 0xFFFF - (m.rd(0xDC04) | (m.rd(0xDC05) << 8));
    };
    m.wr(0xD06F, m.rd(0xD06F) & 0x7F);
    ASSERT_EQ(m.d->clockHz, 984375.0);
    int pal = ciaTicks();                           // 10 ms: 9844 ticks
    ASSERT(pal >= 9838 && pal <= 9845);
    m.wr(0xD06F, m.rd(0xD06F) | 0x80);
    ASSERT_EQ(m.d->clockHz, 1022727.0);
    int ntsc = ciaTicks();                          // 10227 ticks
    ASSERT(ntsc >= 10221 && ntsc <= 10228);
}

namespace {
/** C64 I/O with $D67D bit 5 (force_4502) as given; `code` at $1000. */
void personalitySetup(M65& m, bool force4502, std::initializer_list<uint8_t> code) {
    MOS45GS02* cpu = m.cpu();
    if (!cpu->isHypervisor()) cpu->enterHypervisor(0x8000);
    m.wr(0xD67D, force4502 ? 0x2A : 0x0A);
    flatSetup(m, code);
    dynamic_cast<KeyRegister*>(m.d->ioRegistry->findHandler("KEY"))->setPersonality(IopersonalityMode::C64);
}
} // namespace

// The 6502 personality (gs4510.vhdl emu6502): in C64 I/O with $D67D bit 5
// clear, $AB is LAX #imm (on the 4502 it is LDZ abs), and the VHDL's
// illegal opcodes do what its microcode does: SAX stores X, SLO only shifts
TEST_CASE(mega65_6502_personality_opcodes) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    personalitySetup(m, false, {0xAB, 0x42,          // LAX #$42
                                0xA9, 0x81,          // LDA #$81
                                0x87, 0x20,          // SAX $20: stores X
                                0x07, 0x21,          // SLO $21: ASL only
                                0xEA, 0x0C, 0x00, 0x30}); // NOP; NOP $3000
    m.phys()->write8(0x21, 0xC0);
    for (int i = 0; i < 6; i++) cpu->step();
    ASSERT_EQ((int)cpu->regRead(1), 0x42);
    ASSERT_EQ((int)m.phys()->read8(0x20), 0x42);
    ASSERT_EQ((int)m.phys()->read8(0x21), 0x80);
    ASSERT_EQ((int)cpu->regRead(0), 0x81);           // A untouched by SLO
    ASSERT((cpu->regRead(7) & 0x01) != 0);           // C from the shift
    ASSERT_EQ((int)cpu->pc(), 0x100C);
}

// ARR #imm runs ROR's microcode (mcDelayedWrite): A stays, the flags are
// the operand's ROR, and the result is written to reg_addr. An immediate
// instruction skips Cycle2, so reg_addr is all what earlier instructions
// left: LDA $2500 sets it, SEC leaves it, a branch puts its offset in the
// low byte
TEST_CASE(mega65_6502_personality_arr_writes) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    personalitySetup(m, false, {0xAD, 0x00, 0x25,    // LDA $2500: reg_addr $2500
                                0x38,                // SEC
                                0x6B, 0x31,          // ARR #$31 -> $2500
                                0xB0, 0x01,          // BCS +1: reg_addr $2501
                                0xEA,
                                0x6B, 0x31});        // ARR #$31 -> $2501
    m.phys()->write8(0x2500, 0x77);
    for (int i = 0; i < 3; i++) cpu->step();
    ASSERT_EQ((int)cpu->regRead(0), 0x77);            // A untouched
    ASSERT_EQ((int)m.phys()->read8(0x2500), 0x98);    // $31 ROR with C
    ASSERT_EQ((int)m.phys()->read8(0x2531), 0x00);    // not operand-addressed
    ASSERT((cpu->regRead(7) & 0x81) == 0x81);         // C from bit 0, N set
    cpu->step();                                      // BCS (taken)
    ASSERT_EQ((int)cpu->regAddr(), 0x2501);
    cpu->step();
    ASSERT_EQ((int)m.phys()->read8(0x2501), 0x98);
}

// With $D67D bit 5 set (the default), the 4502 runs: $AB is LDZ abs
TEST_CASE(mega65_6502_personality_needs_f4502_clear) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    personalitySetup(m, true, {0xAB, 0x00, 0x20});
    m.phys()->write8(0x2000, 0x99);
    cpu->step();
    ASSERT_EQ((int)cpu->regRead(3), 0x99);
    ASSERT_EQ((int)cpu->pc(), 0x1003);
}

// MAP on, or the KERNAL test ($3800-$3FFF as the VHDL compares it, with
// HIRAM): the 4502
TEST_CASE(mega65_6502_personality_exceptions) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    personalitySetup(m, false, {0xAB, 0x00, 0x20});
    m.phys()->write8(0x2000, 0x99);
    MapState ms = cpu->getMapMmu()->getMapState();
    ms.enables = 0x10;                                // MAP $8000-$9FFF
    cpu->getMapMmu()->setMapState(ms);
    cpu->step();
    ASSERT_EQ((int)cpu->regRead(3), 0x99);            // LDZ $2000
    cpu->getMapMmu()->clearMapState();
    m.phys()->write8(0x3800, 0xAB);
    m.phys()->write8(0x3801, 0x00);
    m.phys()->write8(0x3802, 0x20);
    cpu->setPc(0x3800);                               // HIRAM off ($01 = $35): a 6502
    cpu->step();
    ASSERT_EQ((int)cpu->regRead(0), 0x00);            // LAX #$00
    ASSERT_EQ((int)cpu->pc(), 0x3802);
    m.wr(0x0001, 0x37);                               // HIRAM on: the 4502
    cpu->setPc(0x3800);
    cpu->regWrite(3, 0);
    cpu->step();
    ASSERT_EQ((int)cpu->regRead(3), 0x99);
    ASSERT_EQ((int)cpu->pc(), 0x3803);
}

// KIL traps to the hypervisor ($47), XAA/AHX/SHX/SHY/TAS too ($46)
TEST_CASE(mega65_6502_personality_traps) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    personalitySetup(m, false, {0x02});
    cpu->step();
    ASSERT(cpu->isHypervisor());
    ASSERT_EQ((int)cpu->pc(), 0x8000 + 0x47 * 4);
    ASSERT_EQ((int)cpu->hyperState().pc, 0x1001);
    personalitySetup(m, false, {0x8B, 0x00});
    cpu->step();
    ASSERT(cpu->isHypervisor());
    ASSERT_EQ((int)cpu->pc(), 0x8000 + 0x46 * 4);
}

// ---------------------------------------------------------------------------
// Fast reads: the MAP unit's page table must follow every change of banking

namespace {
/** LDA $addr through the CPU (the fast path), from code at $1000 */
uint8_t cpuLda(M65& m, uint16_t addr) {
    m.phys()->write8(0x1000, 0xAD);
    m.phys()->write8(0x1001, addr & 0xFF);
    m.phys()->write8(0x1002, addr >> 8);
    m.cpu()->setPc(0x1000);
    m.cpu()->step();
    return (uint8_t)m.cpu()->regRead(0);
}
MapMmu* mmuOf(M65& m) { return dynamic_cast<MapMmu*>(m.cpu()->getMapMmu()); }
/** The CPU's read equals the full (slow) path's, and says whether the page is cached */
bool fastMatchesSlow(M65& m, uint16_t addr) {
    const uint8_t fast = cpuLda(m, addr);
    ASSERT_EQ((int)fast, (int)mmuOf(m)->read8(addr));
    return mmuOf(m)->fastPages()[addr >> 8] != nullptr;
}
struct ReadCounter : ExecutionObserver {
    int reads = 0;
    void onMemoryRead(IBus*, uint32_t, uint8_t) override { reads++; }
};
} // namespace

TEST_CASE(mega65_fast_reads_follow_the_cpu_port_and_d030) {
    M65 m;
    flatSetup(m, {});
    MapMmu* mmu = mmuOf(m);
    ASSERT(mmu != nullptr);
    m.phys()->write8(0xE123, 0x5A);
    m.phys()->write8(0x4567, 0xA5);
    m.wr(0x0001, 0x35);                                  // KERNAL out
    ASSERT_EQ((int)cpuLda(m, 0xE123), 0x5A);
    ASSERT(fastMatchesSlow(m, 0xE123));                  // RAM, cached
    ASSERT(fastMatchesSlow(m, 0x4567));
    ASSERT_EQ((int)cpuLda(m, 0x4567), 0xA5);
    const uint8_t rom = mmu->read8(0xE123);
    m.wr(0x0001, 0x37);                                  // KERNAL in
    const uint8_t rom2 = mmu->read8(0xE123);
    ASSERT_EQ((int)cpuLda(m, 0xE123), (int)rom2);
    fastMatchesSlow(m, 0xE123);
    (void)rom;
    // $D030 ROME with HIRAM off
    m.wr(0x0001, 0x35);
    ASSERT_EQ((int)cpuLda(m, 0xE123), 0x5A);
    m.wr(0xD030, 0x80);
    fastMatchesSlow(m, 0xE123);
    ASSERT_EQ((int)cpuLda(m, 0xE123), (int)mmu->read8(0xE123));
    m.wr(0xD030, 0x00);
    ASSERT_EQ((int)cpuLda(m, 0xE123), 0x5A);
    // A RAM write shows at once (the table points at the RAM itself)
    m.phys()->write8(0xE123, 0x66);
    ASSERT_EQ((int)cpuLda(m, 0xE123), 0x66);
}

TEST_CASE(mega65_fast_reads_follow_map_and_the_hypervisor) {
    M65 m;
    flatSetup(m, {});
    MapMmu* mmu = mmuOf(m);
    m.wr(0x0001, 0x35);
    m.phys()->write8(0x6789, 0x11);
    m.phys()->write8(0x46789, 0x22);
    ASSERT_EQ((int)cpuLda(m, 0x6789), 0x11);
    ASSERT(mmu->fastPages()[0x67] != nullptr);
    MapState ms = mmu->getMapState();
    ms.enables = 0x08;                                   // block 3 ($6000) -> +$40000
    ms.offsets[3] = 0x40000;
    mmu->setMapState(ms);
    ASSERT_EQ((int)cpuLda(m, 0x6789), 0x22);
    fastMatchesSlow(m, 0x6789);
    mmu->clearMapState();
    ASSERT_EQ((int)cpuLda(m, 0x6789), 0x11);
    // In the hypervisor the bank controller banks only $E000-$FFFF
    m.phys()->write8(0xC123, 0x33);
    m.wr(0xD030, 0x20);                                  // ROMC
    fastMatchesSlow(m, 0xC123);
    const uint8_t user = cpuLda(m, 0xC123);
    m.cpu()->enterHypervisor(0x8000);
    m.cpu()->setPc(0x1000);
    ASSERT_EQ((int)cpuLda(m, 0xC123), 0x33);
    fastMatchesSlow(m, 0xC123);
    m.cpu()->exitHypervisor();
    ASSERT_EQ((int)cpuLda(m, 0xC123), (int)user);
    m.wr(0xD030, 0x00);
}

// A debugger watching either bus sees every read: no fast path then
TEST_CASE(mega65_fast_reads_not_while_observed) {
    M65 m;
    flatSetup(m, {});
    m.wr(0x0001, 0x35);
    cpuLda(m, 0x4567);
    ReadCounter obs;
    m.phys()->setObserver(&obs);
    const int before = obs.reads;
    cpuLda(m, 0x4567);
    ASSERT(obs.reads > before);
    m.phys()->setObserver(nullptr);
    ReadCounter obs2;
    mmuOf(m)->setObserver(&obs2);
    cpuLda(m, 0x4567);
    ASSERT(obs2.reads > 0);
    mmuOf(m)->setObserver(nullptr);
}

// A reset frees the memory's pages: the table must not keep pointers into them
TEST_CASE(mega65_fast_reads_survive_a_bus_reset) {
    M65 m;
    flatSetup(m, {});
    m.wr(0x0001, 0x35);
    m.phys()->write8(0x2000000 + 0x10, 0);               // not in RAM: a sparse page
    cpuLda(m, 0x4567);
    ASSERT(mmuOf(m)->fastPages()[0x45] != nullptr);
    static_cast<SparseMemoryBus*>(m.phys())->reset();
    ASSERT(mmuOf(m)->fastPages()[0x45] == nullptr);
}

// The audio mixer at $D6F4/$D6F5 and the CPU's PCM at $D6F8-$D6FB, read back
// through $D6FC/$D6FD (sdcardio.vhdl), ahead of the SD card's registers
TEST_CASE(mega65_audio_mixer_registers) {
    M65 m;
    m.wr(0xD6F4, 0x1F);                             // master left, high byte
    ASSERT_EQ((int)m.rd(0xD6F4), 0x1F);
    m.wr(0xD6F5, 0x80);
    ASSERT_EQ((int)m.rd(0xD6F5), 0x80);
    m.wr(0xD6F8, 0x34);
    m.wr(0xD6F9, 0x12);
    ASSERT_EQ((int)m.rd(0xD6F8), 0x34);
    m.wr(0xD711, 0x00);                             // AUDEN off: the registers play
    m.wr(0xD6F4, 8);                                // source 8: PCM left
    ASSERT_EQ((int)m.rd(0xD6FC), 0x34);
    ASSERT_EQ((int)m.rd(0xD6FD), 0x12);
}

// The Ethernet controller (ethernet.vhdl, iomapper.vhdl): $D6E0-$D6EF in
// the MEGA65 and Ethernet personalities; its buffers at $FFDE800 and, in the
// Ethernet personality, all of $D800-$DFFF (no colour RAM or CIAs there)
TEST_CASE(mega65_ethernet_in_the_machine) {
    M65 m;
    auto* eth = dynamic_cast<Mega65Ethernet*>(m.d->namedDevices["ethernet"]);
    ASSERT(eth != nullptr);
    MOS45GS02* cpu = m.cpu();
    flatSetup(m, {0x4C, 0x00, 0x10});                       // JMP $1000
    m.wr(0xD02F, 0x47); m.wr(0xD02F, 0x53);                 // MEGA65 I/O
    ASSERT_EQ((int)m.rd(0xD6E4), 4);
    m.wr(0xD800, 0x0E);                                     // colour RAM
    std::vector<uint8_t> f(100, 0x33);
    for (int i = 0; i < 6; ++i) f[i] = 0xFF;
    eth->receiveFrame(f.data(), f.size());
    for (int i = 0; i < 2000 && eth->framesReceived() == 0; ++i) m.d->schedulerStep(*m.d);
    ASSERT_EQ((int)eth->framesReceived(), 1);
    ASSERT_EQ((int)(m.rd(0xD6E1) & 0x20), 0x20);
    m.wr(0xD6E1, 0x02);
    ASSERT_EQ((int)m.phys()->read8(0xFFDE800), 104);        // FCS included
    ASSERT_EQ((int)m.phys()->read8(0xFFDE802), 0xFF);
    ASSERT_EQ((int)(m.rd(0xD800) & 0x0F), 0x0E);            // MEGA65 I/O: colour RAM
    m.wr(0xD02F, 0x45); m.wr(0xD02F, 0x54);                 // Ethernet I/O
    ASSERT_EQ((int)m.rd(0xD800), 104);
    ASSERT_EQ((int)m.rd(0xD802 + 50), 0x33);
    m.wr(0xDC0D, 0x7F);                                     // TX buffer, not CIA1
    ASSERT_EQ((int)m.rd(0xDC0D), 0x00);                     // RX buffer byte $40D
    ASSERT_EQ((int)m.rd(0xD6E4), 4);
    m.wr(0xD02F, 0x00);                                     // C64 I/O
    ASSERT(m.rd(0xD6E4) != 4 || m.rd(0xD6E5) != 0x35);       // not decoded
    (void)cpu;
}

// Etherload: with DIP 2 (remote control) and SHIFT+£ (ASCII $E0) toggling
// the enable, a "65GSKEYCODE" frame with $8000 traps to the hypervisor ($48)
TEST_CASE(mega65_ethernet_etherload_trap) {
    M65 m;
    auto* eth = dynamic_cast<Mega65Ethernet*>(m.d->namedDevices["ethernet"]);
    ASSERT(eth != nullptr);
    MOS45GS02* cpu = m.cpu();
    flatSetup(m, {0x4C, 0x00, 0x10});                       // JMP $1000
    eth->setRemoteControl(true);
    m.key("LSHIFT", true);
    m.tap("POUND");
    m.key("LSHIFT", false);
    ASSERT_EQ(m.next().first, 0xE0);                        // also typed
    ASSERT(eth->loadEnabled());
    std::vector<uint8_t> f(120, 0);
    for (int i = 0; i < 6; ++i) f[i] = 0xFF;
    const uint8_t magic[10] = {0x65, 0x47, 0x53, 0x4B, 0x45, 0x59, 0x43, 0x4F, 0x44, 0x45};
    for (int i = 0; i < 10; ++i) f[98 + i] = magic[i];
    f[108] = 0x00; f[109] = 0x80;
    eth->receiveFrame(f.data(), f.size());
    for (int i = 0; i < 5000 && !cpu->isHypervisor(); ++i) m.d->schedulerStep(*m.d);
    ASSERT(cpu->isHypervisor());
    ASSERT(cpu->hyperState().pc >= 0x1000 && cpu->hyperState().pc <= 0x1002);
}

// A keycode frame's other codes are PS/2 scan codes (ps2_to_matrix.vhdl):
// $1C is A, typed through the scanner; bit 12 releases it. NUM LOCK's
// joystick lock puts W on joystick A ($DC01 bit 0). $D612 bit 1 clear
// ignores them.
TEST_CASE(mega65_ethernet_keycodes_reach_keyboard) {
    M65 m;
    auto* eth = dynamic_cast<Mega65Ethernet*>(m.d->namedDevices["ethernet"]);
    ASSERT(eth != nullptr);
    eth->setRemoteControl(true);
    auto send = [&](uint16_t code) {
        std::vector<uint8_t> f(120, 0);
        for (int i = 0; i < 6; ++i) f[i] = 0xFF;
        const uint8_t magic[10] = {0x65, 0x47, 0x53, 0x4B, 0x45, 0x59, 0x43, 0x4F, 0x44, 0x45};
        for (int i = 0; i < 10; ++i) f[98 + i] = magic[i];
        f[108] = (uint8_t)code; f[109] = (uint8_t)(code >> 8);
        eth->receiveFrame(f.data(), f.size());
        for (int i = 0; i < 3000; ++i) m.d->schedulerStep(*m.d);   // its time on the wire
        m.wr(0xD6E1, 0x00); m.wr(0xD6E1, 0x02);              // ack the buffer
        m.wait(1000);
    };
    flatSetup(m, {0x4C, 0x00, 0x10});                       // JMP $1000
    ASSERT_EQ((int)m.rd(0xD612), 0x1F);
    send(0x001C);
    ASSERT(m.kbd()->isKeyDown(10));
    ASSERT_EQ(m.next().first, 0x61);
    send(0x101C);
    ASSERT(!m.kbd()->isKeyDown(10));
    send(0x0077); send(0x1077);                               // NUM LOCK: joystick lock
    m.wr(0xDC02, 0xFF); m.wr(0xDC03, 0x00); m.wr(0xDC00, 0xFF);
    send(0x001D);                                             // W
    ASSERT_EQ((int)(m.rd(0xDC01) & 0x1F), 0x1E);
    send(0x101D);
    ASSERT_EQ((int)(m.rd(0xDC01) & 0x1F), 0x1F);
    m.wr(0xD612, 0x1D);                                       // PS/2 off
    send(0x0077); send(0x1077);
    send(0x001C);
    ASSERT(!m.kbd()->isKeyDown(10));
}

// $D6A0 and $D6A1 are the SD card controller's (sdcardio.vhdl), not the
// catch-all I/O registers': $D6A1 reads its real-drive bits (drive 1 from
// power-on) and a set bit sticks
TEST_CASE(mega65_d6a1_reaches_sd_controller) {
    M65 m;
    ASSERT_EQ((int)(m.rd(0xD6A1) & 0x05), 0x04);
    m.wr(0xD6A1, 0x05);
    ASSERT_EQ((int)(m.rd(0xD6A1) & 0x05), 0x05);
    ASSERT_EQ((int)(m.rd(0xD6A0) & 0x18), 0x18);      // read data and disk changed high
}

// The I/O at its physical addresses (gs4510.vhdl: $FFDxxxx is I/O, the I/O
// mode in bits 13-12): $FFD3xxx is MEGA65 I/O whatever $D02F, $01 or MAP
// select, so a far store or a DMA job without the I/O flag reaches the
// palette ($FFD3100) and the VIC-IV's registers
TEST_CASE(mega65_physical_io_addresses) {
    M65 m;
    auto* vic = dynamic_cast<VIC4*>(m.d->ioRegistry->findHandler("VIC-IV"));
    auto* key = dynamic_cast<KeyRegister*>(m.d->ioRegistry->findHandler("KEY"));
    ASSERT(vic && key);
    key->setPersonality(IopersonalityMode::C64);
    m.wr(0x0001, 0x33);                         // HIRAM, CHAREN = 0: character ROM at $D000

    const uint32_t before = vic->paletteColorInBank(20, 0);
    m.phys()->write8(0xFFD3100 + 20, 0xFF);     // red
    m.phys()->write8(0xFFD3200 + 20, 0x00);     // green
    m.phys()->write8(0xFFD3300 + 20, 0x00);     // blue
    ASSERT_NE(vic->paletteColorInBank(20, 0), before);
    ASSERT_EQ((int)m.phys()->read8(0xFFD3100 + 20), 0xFF);

    m.phys()->write8(0xFFD3020, 0x03);          // border colour
    ASSERT_EQ(m.phys()->read8(0xFFD3020) & 0x0F, 3);
    ASSERT(key->getCurrentPersonality() == IopersonalityMode::C64);   // the CPU's mode is kept
    m.wr(0x0001, 0x37);
    ASSERT_EQ(m.rd(0xD020) & 0x0F, 3);
}


// The control port input stage (mouse_input.vhdl) on its own: pot samples
// every 514 NTSC phi, de-jittered unless "assume Amiga mouse" is set
TEST_CASE(mega65_mouse_input_pot_dejitter) {
    uint64_t clk = 0;
    Mega65MouseInput in;
    in.setClock(&clk);
    auto samples = [&](int n) { clk += (uint64_t)n * Mega65MouseInput::SAMPLE_CLOCKS; in.pot(0, 0); };
    EXPECT_EQ((int)in.pot(0, 0), 0);                        // before the first sample
    samples(1);
    EXPECT_EQ((int)in.pot(0, 0), 255);                      // nothing there
    in.setRawPots(0, 10, 255);
    samples(1);
    EXPECT_EQ((int)in.pot(0, 0), 10);                       // a big jump shows at once
    in.setRawPots(0, 12, 255);
    samples(3);
    EXPECT_EQ((int)in.pot(0, 0), 10);                       // +2: taken for jitter
    in.setRawPots(0, 14, 255);
    samples(1);
    EXPECT_EQ((int)in.pot(0, 0), 10);                       // +4: the direction is noted...
    samples(1);
    EXPECT_EQ((int)in.pot(0, 0), 14);                       // ...and shows a sample later
    in.setRawPots(0, 16, 255);
    samples(1);
    EXPECT_EQ((int)in.pot(0, 0), 16);                       // the same way: at once
    in.setRawPots(0, 14, 255);
    samples(3);
    EXPECT_EQ((int)in.pot(0, 0), 16);                       // back by 2: jitter again
    in.writeControl(0x04);                                  // assume Amiga mouse: no de-jitter
    samples(2);
    EXPECT_EQ((int)in.pot(0, 0), 14);
    EXPECT_EQ((int)in.pot(1, 1), 255);                      // port 2: nothing
}

// An Amiga mouse: detected with $D61B's enable once its pots sit at an
// edge and two opposite lines are low together; its steps then count as
// a 1351's position (+$40), its directions are hidden, its right button
// is up; about 6 s with every line released ends the mode
TEST_CASE(mega65_mouse_input_amiga_mouse) {
    uint64_t clk = 0;
    Mega65MouseInput in;
    in.setClock(&clk);
    AmigaMouse mouse;
    auto present = [&]() { in.setRawPots(0, mouse.pot(0), mouse.pot(1)); in.setLines(0, mouse.lines()); };
    auto move = [&](int dx, int dy, uint8_t b) { mouse.pointer(dx, dy, b, present); };
    present();
    clk += 2 * Mega65MouseInput::SAMPLE_CLOCKS;
    move(2, -2, 0);                                         // not enabled: a joystick to the core
    EXPECT_TRUE(!in.amigaMode(0));
    EXPECT_EQ((int)(in.lines(0) & 0x0F), (int)(mouse.lines() & 0x0F));
    move(-2, 2, 0);
    in.writeControl(0x01);                                  // Amiga mouse on port 1
    move(2, -2, 0);                                         // down and up low together
    EXPECT_TRUE(in.amigaMode(0));
    EXPECT_EQ((int)(in.debug() & 0x03), 0x03);              // port 1: at an edge, Amiga mode
    const int x0 = in.pot(0, 0), y0 = in.pot(0, 1);
    EXPECT_EQ(x0, 0x7F);                                    // from the pots' 255 ($3F + $40)
    EXPECT_EQ(y0, 0x7F + 1);                                // detected a step before the last
    move(5, 0, 0);
    EXPECT_EQ(in.pot(0, 0), x0 + 5);
    move(0, -3, 0);                                         // up
    EXPECT_EQ(in.pot(0, 1), y0 + 3);
    move(-4, 0, 0);
    EXPECT_EQ(in.pot(0, 0), x0 + 1);
    EXPECT_EQ((int)(in.lines(0) & 0x0F), 0x0F);             // the directions are hidden
    move(0, 0, 1);
    EXPECT_EQ((int)(in.lines(0) & 0x10), 0);                // left button: fire
    move(0, 0, 2);                                          // right button: POTX low, up
    clk += 2 * Mega65MouseInput::SAMPLE_CLOCKS;
        EXPECT_EQ((int)(in.lines(0) & 0x01), 0);
    move(0, 0, 0);
    clk += 2 * Mega65MouseInput::SAMPLE_CLOCKS;
    EXPECT_EQ((int)(in.lines(0) & 0x1F), 0x1F);
    // Back to every line released: the mode ends ~6 s later
    while ((mouse.lines() & 0x0A) != 0x0A) move(1, 0, 0);   // down and right high
    while ((mouse.lines() & 0x05) != 0x05) move(0, 1, 0);   // up and left high
    in.setLines(0, mouse.lines());
    clk += Mega65MouseInput::TIMEOUT / 2;
    EXPECT_TRUE(in.amigaMode(0));
    clk += Mega65MouseInput::TIMEOUT;
    EXPECT_TRUE(!in.amigaMode(0));
    // Port 2's right button follows port 1's flags (the VHDL checks
    // ma_amiga_rbutton_flags for both): with no Amiga mouse on port 1 it
    // never shows
    AmigaMouse m2;
    auto present2 = [&]() { in.setRawPots(1, m2.pot(0), m2.pot(1)); in.setLines(1, m2.lines()); };
    in.writeControl(0x02);
    present2();
    clk += 2 * Mega65MouseInput::SAMPLE_CLOCKS;
    m2.pointer(2, -2, 0, present2);
    EXPECT_TRUE(in.amigaMode(1));
    m2.pointer(0, 0, 2, present2);
    clk += 2 * Mega65MouseInput::SAMPLE_CLOCKS;
    EXPECT_EQ((int)(in.lines(1) & 0x01), 1);
}

// Paddles in the mouse slot: their counts on the port's pots, their fire
// buttons on left and right
TEST_CASE(mega65_paddles) {
    M65 m;
    MOS45GS02* cpu = m.cpu();
    if (cpu->isHypervisor()) cpu->exitHypervisor();
    m.wr(0xD02F, 0x47); m.wr(0xD02F, 0x53);                 // MEGA65 I/O
    MachineDescriptor::ExpansionSlot* slot = nullptr;
    for (auto& es : m.d->expansionSlots) if (es.name == "mouse") slot = &es;
    ASSERT(slot != nullptr);
    std::string err;
    ASSERT(slot->install("paddles", "port1", err));
    m.d->onMouse(-28, 20, 0, 0);                            // X 128-28, Y 128-20
    for (int i = 0; i < 400000 && m.rd(0xD620) != 100; i++) m.d->schedulerStep(*m.d);
    EXPECT_EQ((int)m.rd(0xD620), 100);
    EXPECT_EQ((int)m.rd(0xD621), 108);
    EXPECT_EQ((int)m.rd(0xD622), 0xFF);
    m.d->onMouse(0, 0, 3, 0);                               // both fire buttons
    m.wr(0xDC02, 0x00);
    EXPECT_EQ((int)(m.rd(0xDC01) & 0x0C), 0);               // port 1: CIA1 port B, left and right
    ASSERT(slot->install("amiga", "port2", err));
    EXPECT_TRUE(slot->info().find("Amiga") != std::string::npos);
    ASSERT(!slot->install("lightpen", "port1", err));
}
