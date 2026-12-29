#include "test_harness.h"
#include "plugins/cbm-loader/main/c64_cart.h"
#include "plugins/devices/c64_pla/main/c64_pla.h"
#include "libdevices/main/io_registry.h"
#include "libdevices/main/simple_signal_line.h"
#include "plugins/6502/main/cpu6502.h"
#include <memory>
#include <vector>

using namespace c64cart;

namespace {

// A chip of `size` bytes, each byte its bank number, its last bytes marked
// $C0+bank at offset size-1 so a mirror shows
Chip chip(uint16_t bank, uint16_t load, size_t size = 0x2000) {
    Chip c;
    c.bank = bank;
    c.load = load;
    c.data.assign(size, (uint8_t)bank);
    c.data[0] = (uint8_t)(load >> 8);                 // $80, $A0 or $E0 at the start
    return c;
}

// A PLA on 64 KB of RAM ($11) with BASIC ($BA) and KERNAL ($EE), in a
// registry with the cartridge plugged in; $01 = $37
struct Rig {
    SimpleSignalLine loram, hiram, charen;
    std::vector<uint8_t> ram = std::vector<uint8_t>(0x10000, 0x11);
    std::vector<uint8_t> basic = std::vector<uint8_t>(0x2000, 0xBA), kernal = std::vector<uint8_t>(0x2000, 0xEE),
                         chars = std::vector<uint8_t>(0x1000, 0xC4);
    C64PLA pla;
    IORegistry reg;
    std::unique_ptr<Cartridge> cart;
    std::string err;

    Rig(uint16_t type, const std::vector<Chip>& chips, uint8_t exrom = 0, uint8_t game = 1, uint8_t subtype = 0) {
        pla.setSignals(&loram, &hiram, &charen);
        pla.setBasicRom(basic.data(), 0x2000);
        pla.setKernalRom(kernal.data(), 0x2000);
        pla.setCharRom(chars.data(), 0x1000);
        pla.setRamData(ram.data());
        loram.set(true); hiram.set(true); charen.set(true);
        reg.registerHandler(&pla);
        Header h;
        h.type = type; h.exrom = exrom; h.game = game; h.subtype = subtype;
        cart.reset(Cartridge::fromCrt(h, chips, err));
        if (cart) cart->plug(&reg);
    }
    ~Rig() { if (cart) cart->unplug(); }
    /** A CPU read: the PLA or the cartridge's I/O; -1 if nothing answers. */
    int read(uint16_t a) {
        uint8_t v = 0;
        return reg.dispatchRead(nullptr, a, &v) ? v : -1;
    }
    int peek(uint16_t a) {
        uint8_t v = 0;
        return reg.dispatchPeek(nullptr, a, &v) ? v : -1;
    }
    void write(uint16_t a, uint8_t v) {
        if (!reg.dispatchWrite(nullptr, a, v)) ram[a] = v;
    }
};

// A rig with a freezer connected: a CPU for the hook and the port's lines
struct FreezeRig : Rig {
    MOS6502 cpu;
    SimpleSignalLine irq, nmi;
    bool connected = false;
    FreezeRig(uint16_t type, const std::vector<Chip>& chips) : Rig(type, chips) {
        irq.set(false);                                  // not asserted, as the machine's lines start
        nmi.set(false);
        if (cart) connected = cart->connectFreezer(&cpu, &irq, &nmi);
    }
    ~FreezeRig() {                                       // before the CPU goes
        if (cart) cart->unplug();
        cart.reset();
    }
    /** Press the button and let the CPU take the interrupt. */
    void freeze() {
        cart->pressFreeze();
        cart->vectorPull();
    }
};

// 8 KB chips at $8000, banks 0..n-1
std::vector<Chip> chips8(int n) {
    std::vector<Chip> v;
    for (int b = 0; b < n; b++) v.push_back(chip((uint16_t)b, 0x8000));
    return v;
}

// 16 KB chips at $8000 ($A000 half starts with $A0), banks 0..n-1
std::vector<Chip> chips16(int n) {
    std::vector<Chip> v;
    for (int b = 0; b < n; b++) {
        Chip c = chip((uint16_t)b, 0x8000, 0x4000);
        c.data[0x2000] = 0xA0;
        v.push_back(c);
    }
    return v;
}

}  // namespace

// Normal cartridges: the mode from the header's lines (configure_cart)
TEST_CASE(c64_cart_normal_modes) {
    {
        Rig r(0, {chip(0, 0x8000)}, 0, 1);                  // 8 KB
        ASSERT(r.cart != nullptr);
        EXPECT_EQ(r.cart->typeName(), std::string("Normal cartridge"));
        EXPECT_EQ(r.read(0x8000), 0x80);
        EXPECT_EQ(r.read(0xA000), 0xBA);                    // BASIC
        EXPECT_EQ(r.read(0xDE00), -1);                      // no I/O
    }
    {
        Rig r(0, {chip(0, 0x8000), chip(0, 0xA000)}, 0, 0); // 16 KB
        EXPECT_EQ(r.read(0x8000), 0x80);
        EXPECT_EQ(r.read(0xA000), 0xA0);
        EXPECT_EQ(r.read(0xE000), 0xEE);
    }
    {
        Rig r(0, {chip(0, 0xF000, 0x1000)}, 1, 0);          // Ultimax, 4 KB at $F000
        EXPECT_EQ(r.read(0xE000), 0xF0);                    // mirrored to $E000
        EXPECT_EQ(r.read(0xF000), 0xF0);
        EXPECT_EQ(r.read(0x4000), 0xFF);                    // open
        // The Ultimate's normal cartridge: $DFFF = $4x switches it off for good
        r.write(0xDFFF, 0x40);
        EXPECT_EQ(r.read(0xE000), 0xEE);
        r.reg.resetAll();
        EXPECT_EQ(r.read(0xE000), 0xF0);                    // back after a reset
    }
    {
        Rig r(0, {chip(0, 0x8000)}, 1, 1);
        EXPECT_TRUE(r.cart == nullptr);                     // no mode
    }
}

// Ocean type 1: $DE00 bits 0-5 pick an 8 KB bank at $8000; with $A000
// chips, 16 KB banks (the firmware's Ocean 16K, variant 3)
TEST_CASE(c64_cart_ocean) {
    {
        std::vector<Chip> chips;
        for (int b = 0; b < 4; b++) chips.push_back(chip((uint16_t)b, 0x8000));
        Rig r(5, chips);
        EXPECT_EQ(r.cart->logic(), Logic::Ocean8K);
        EXPECT_EQ(r.read(0x8001), 0);
        r.write(0xDE00, 2);
        EXPECT_EQ(r.read(0x8001), 2);
        r.write(0xDE00, 0x83);                              // bit 7: nothing on Ocean
        EXPECT_EQ(r.read(0x8001), 3);
        r.write(0xDE00, 5);                                 // past 4 banks: wraps
        EXPECT_EQ(r.read(0x8001), 1);
        EXPECT_EQ(r.read(0xA000), 0xBA);
        EXPECT_EQ(r.cart->romSize(), (size_t)0x10000);
    }
    {
        std::vector<Chip> chips;
        for (int b = 0; b < 2; b++) { chips.push_back(chip((uint16_t)b, 0x8000)); chips.push_back(chip((uint16_t)b, 0xA000)); }
        Rig r(5, chips);
        EXPECT_EQ(r.cart->logic(), Logic::Ocean16K);
        EXPECT_EQ(r.read(0xA000), 0xA0);
        r.write(0xDE00, 1);
        EXPECT_EQ(r.read(0x8001), 1);
        EXPECT_EQ(r.read(0xA001), 1);
        r.write(0xDE00, 0x40);                              // variant 3: bit 6 doesn't switch off
        EXPECT_EQ(r.read(0xA001), 0);
    }
}

// Magic Desk/Domark/HES: Ocean 8K whose bit 7 takes the cartridge away
TEST_CASE(c64_cart_magic_desk) {
    std::vector<Chip> chips;
    for (int b = 0; b < 8; b++) chips.push_back(chip((uint16_t)b, 0x8000));
    Rig r(19, chips);
    r.write(0xDE00, 7);
    EXPECT_EQ(r.read(0x8001), 7);
    r.write(0xDE00, 0x80);
    EXPECT_EQ(r.read(0x8001), 0x11);                        // RAM
    r.write(0xDE00, 0x01);
    EXPECT_EQ(r.read(0x8001), 1);
}

// C64 Game System: any access to $DE00+n picks bank n
TEST_CASE(c64_cart_system3) {
    std::vector<Chip> chips;
    for (int b = 0; b < 4; b++) chips.push_back(chip((uint16_t)b, 0x8000));
    Rig r(15, chips);
    r.write(0xDE02, 0);
    EXPECT_EQ(r.read(0x8001), 2);
    r.read(0xDE03);
    EXPECT_EQ(r.read(0x8001), 3);
    EXPECT_EQ(r.peek(0xDE01), -1);                          // a peek changes nothing
    EXPECT_EQ(r.read(0x8001), 3);
}

// Super Games: $DFxx bits 0-1 bank (16 KB), bit 2 off, bit 3 write-protects
TEST_CASE(c64_cart_super_games) {
    std::vector<Chip> chips;
    for (int b = 0; b < 4; b++) { chips.push_back(chip((uint16_t)b, 0x8000)); chips.push_back(chip((uint16_t)b, 0xA000)); }
    Rig r(8, chips);
    EXPECT_EQ(r.read(0xA001), 0);
    r.write(0xDF00, 2);
    EXPECT_EQ(r.read(0x8001), 2);
    EXPECT_EQ(r.read(0xA001), 2);
    r.write(0xDF00, 0x04);                                  // off
    EXPECT_EQ(r.read(0x8001), 0x11);
    r.write(0xDF00, 0x09);                                  // bank 1, locked
    EXPECT_EQ(r.read(0xA001), 1);
    r.write(0xDF00, 0x03);                                  // ignored now
    EXPECT_EQ(r.read(0xA001), 1);
}

// Epyx Fastload: 8 KB while the capacitor holds (512 cycles after the last
// IO1 or ROML access); IO2 shows the ROM's last page
TEST_CASE(c64_cart_epyx) {
    Chip c = chip(0, 0x8000);
    c.data[0x1F42] = 0x5A;
    Rig r(10, {c});
    EXPECT_EQ(r.read(0x8000), 0x80);
    r.reg.tickAll(400);
    EXPECT_EQ(r.read(0x8000), 0x80);                        // recharged
    r.reg.tickAll(511);
    EXPECT_EQ(r.peek(0x8000), 0x80);
    r.reg.tickAll(2);
    EXPECT_EQ(r.read(0x8000), 0x11);                        // gone: RAM
    EXPECT_EQ(r.read(0xDF42), 0x5A);                        // IO2 still served
    r.read(0xDE00);                                         // IO1 charges it
    EXPECT_EQ(r.read(0x8000), 0x80);
    r.reg.tickAll(600);
    EXPECT_EQ(r.read(0x8000), 0x11);
    r.reg.resetAll();
    EXPECT_EQ(r.read(0x8000), 0x80);
}

// Simons' BASIC: 8 KB; a write to IO1 adds ROMH (16 KB), a read takes it away
TEST_CASE(c64_cart_simons_basic) {
    Rig r(4, {chip(0, 0x8000), chip(0, 0xA000)});
    EXPECT_EQ(r.read(0xA000), 0xBA);
    r.write(0xDE00, 0);
    EXPECT_EQ(r.read(0xA000), 0xA0);
    r.read(0xDE00);
    EXPECT_EQ(r.read(0xA000), 0xBA);
    EXPECT_EQ(r.read(0x8000), 0x80);
}

// Westermann: 16 KB; a read of IO2 takes ROMH away (variant 2: ROML stays)
TEST_CASE(c64_cart_westermann) {
    Rig r(11, {chip(0, 0x8000), chip(0, 0xA000)});
    EXPECT_EQ(r.read(0xA000), 0xA0);
    r.read(0xDF00);
    EXPECT_EQ(r.read(0xA000), 0xBA);
    EXPECT_EQ(r.read(0x8000), 0x80);
    r.read(0xDE00);                                         // IO1 doesn't bring it back
    EXPECT_EQ(r.read(0xA000), 0xBA);
}

// Zaxxon: a read of $8000-$8FFF picks ROMH bank 0, of $9000-$9FFF bank 1;
// the 4 KB ROML is in both
TEST_CASE(c64_cart_zaxxon) {
    Rig r(18, {chip(0, 0x8000, 0x1000), chip(0, 0xA000), chip(1, 0xA000)}, 0, 0);
    EXPECT_EQ(r.read(0x9000), 0x80);                        // the 4 KB mirrored
    EXPECT_EQ(r.read(0xA001), 1);
    EXPECT_EQ(r.read(0x8000), 0x80);
    EXPECT_EQ(r.read(0xA001), 0);
    r.peek(0x9000);
    EXPECT_EQ(r.read(0xA001), 0);
}

// EasyFlash: Ultimax at reset; $DE00 bank, $DE02 mode; 256 bytes of RAM at
// $DF00
TEST_CASE(c64_cart_easyflash) {
    std::vector<Chip> chips;
    for (int b = 0; b < 2; b++) { chips.push_back(chip((uint16_t)b, 0x8000)); chips.push_back(chip((uint16_t)b, 0xA000)); }
    Rig r(32, chips, 1, 0);
    EXPECT_EQ(r.read(0xE000), 0xA0);                        // ROMH in Ultimax
    EXPECT_EQ(r.read(0x8000), 0x80);
    r.write(0xDE02, 0x07);                                  // 16 KB
    EXPECT_EQ(r.read(0xE000), 0xEE);
    EXPECT_EQ(r.read(0xA000), 0xA0);
    r.write(0xDE00, 1);
    EXPECT_EQ(r.read(0x8001), 1);
    EXPECT_EQ(r.read(0xA001), 1);
    r.write(0xDE02, 0x04);                                  // off
    EXPECT_EQ(r.read(0x8001), 0x11);
    r.write(0xDF10, 0x77);
    EXPECT_EQ(r.read(0xDF10), 0x77);
    EXPECT_EQ(r.read(0xDE00), -1);                          // registers are write-only
    EXPECT_EQ(r.ram[0xDF10], 0x11);
}

// COMAL 80: Ocean 16K; bit 6 switches it off (not on the grey one)
TEST_CASE(c64_cart_comal80) {
    std::vector<Chip> chips;
    for (int b = 0; b < 4; b++) chips.push_back(chip((uint16_t)b, 0x8000, 0x4000));
    {
        Rig r(21, chips, 0, 0);
        EXPECT_EQ(r.cart->variant(), 0);
        r.write(0xDE00, 0x83);
        EXPECT_EQ(r.read(0x8001), 3);
        EXPECT_EQ(r.read(0xA001), 3);
        r.write(0xDE00, 0x40);
        EXPECT_EQ(r.read(0xA001), 0xBA);
    }
    {
        Rig r(21, chips, 0, 0, 1);                          // grey
        EXPECT_EQ(r.cart->variant(), 2);
        r.write(0xDE00, 0x41);
        EXPECT_EQ(r.read(0xA001), 1);
    }
}

// Pagefox: $DE80 bits 1-2 bank, 3-4 mode; mode 2 maps 2 x 16 KB of RAM
TEST_CASE(c64_cart_pagefox) {
    std::vector<Chip> chips;
    for (int b = 0; b < 2; b++) { chips.push_back(chip((uint16_t)b, 0x8000)); chips.push_back(chip((uint16_t)b, 0xA000)); }
    Rig r(53, chips, 0, 0);
    EXPECT_EQ(r.read(0xA000), 0xA0);
    r.write(0xDE80, 0x02);                                  // bank 1
    EXPECT_EQ(r.read(0xA001), 1);
    r.write(0xDE80, 0x08);                                  // RAM, first 16 KB
    r.write(0x8123, 0x42);
    EXPECT_EQ(r.read(0x8123), 0x42);
    r.write(0xDE80, 0x0A);                                  // RAM, second 16 KB
    EXPECT_EQ(r.read(0x8123), 0x00);
    r.write(0xDE80, 0x10);                                  // off
    EXPECT_EQ(r.read(0xA000), 0xBA);
}

// Types the logic doesn't cover are refused
TEST_CASE(c64_cart_unsupported) {
    Rig r(6, {chip(0, 0x8000)});                            // Expert (not on the Ultimate)
    EXPECT_TRUE(r.cart == nullptr);
    EXPECT_TRUE(r.err.find("not supported") != std::string::npos);
}

// The freeze button only on freezers, and only once connected
TEST_CASE(c64_cart_freezer_button) {
    FreezeRig plain(0, {chip(0, 0x8000)});
    EXPECT_TRUE(!(plain.cart->hasFreezer()));
    EXPECT_TRUE(!(plain.connected));
    EXPECT_TRUE(!(plain.cart->pressFreeze()));
    Rig loose(1, chips8(4));                                 // not connected
    EXPECT_TRUE(loose.cart->hasFreezer());
    EXPECT_TRUE(!(loose.cart->pressFreeze()));
    FreezeRig ar(1, chips8(4));
    ASSERT(ar.connected);
    EXPECT_TRUE(!(ar.nmi.get()));
    EXPECT_TRUE(ar.cart->pressFreeze());
    EXPECT_TRUE(ar.nmi.get());                               // freeze_trig: NMI and IRQ
    EXPECT_TRUE(ar.irq.get());
    EXPECT_TRUE(!(ar.cart->frozen()));                         // till the CPU pushes
    ar.cart->vectorPull();
    EXPECT_TRUE(ar.cart->frozen());
    ar.cart->reset();                                        // a reset ends it
    EXPECT_TRUE(!(ar.cart->frozen()));
    EXPECT_TRUE(!(ar.nmi.get()));
    EXPECT_TRUE(!(ar.irq.get()));
    ar.cart->vectorPull();                                   // a BRK with no press
    EXPECT_TRUE(!(ar.cart->frozen()));
}

// Action Replay: $DE00 = bank (bits 7, 4, 3), mode (bits 5, 1, 0), bit 6
// unfreeze, bit 2 off for good; 8 KB banks, RAM with mode bit 2
TEST_CASE(c64_cart_action_replay) {
    FreezeRig r(1, chips8(4));
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.cart->typeName(), std::string("Action Replay"));
    EXPECT_EQ(r.read(0x8000), 0x80);                         // 8 KB mode, bank 0
    EXPECT_EQ(r.read(0x8001), 0x00);
    EXPECT_EQ(r.read(0xA000), 0xBA);
    r.write(0xDE00, 0x08);                                   // bank 1
    EXPECT_EQ(r.read(0x8001), 0x01);
    EXPECT_EQ(r.read(0xDE10), 0x01);                         // IO1: ROM $1E10
    EXPECT_EQ(r.read(0xDF10), 0x01);
    r.write(0xDE00, 0x98);                                   // bank 3
    EXPECT_EQ(r.read(0x8001), 0x03);
    r.write(0xDE00, 0x01);                                   // 16 KB: ROMH is the same 8 KB
    EXPECT_EQ(r.read(0xA001), 0x00);
    EXPECT_EQ(r.read(0xDE10), -1);                           // mode 1: no I/O
    r.write(0xDE00, 0x20);                                   // RAM at $8000 and IO2
    EXPECT_EQ(r.read(0x8001), 0x00);
    r.write(0x8001, 0x55);
    EXPECT_EQ(r.read(0x8001), 0x55);
    r.write(0xDF20, 0x66);
    EXPECT_EQ(r.read(0xDF20), 0x66);
    EXPECT_EQ(r.read(0x9F20), 0x66);                         // the same RAM ($1F20)
    // Freeze: Ultimax, bank 0, the vector from the ROM
    r.write(0xDE00, 0x04);                                   // off
    EXPECT_EQ(r.read(0x8001), 0x55);                         // the C64's RAM (written too)
    EXPECT_EQ(r.read(0xDE10), -1);
    r.write(0xDE00, 0x00);                                   // ignored now
    EXPECT_EQ(r.read(0x8000), 0x11);                         // still RAM: no cartridge
    r.freeze();
    EXPECT_EQ(r.read(0x8001), 0x00);                         // ROM bank 0
    EXPECT_EQ(r.read(0xE000), 0x80);                         // ROMH = the same bank
    EXPECT_EQ(r.read(0xDE10), -1);                           // no I/O while frozen
    EXPECT_TRUE(r.nmi.get());
    r.write(0xDE00, 0x0A);                                   // no bit 6: still frozen
    EXPECT_TRUE(r.cart->frozen());
    EXPECT_EQ(r.read(0xE000), 0x80);
    r.write(0xDE00, 0x48);                                   // unfreeze, bank 1, 8 KB
    EXPECT_TRUE(!(r.cart->frozen()));
    EXPECT_TRUE(!(r.nmi.get()));
    EXPECT_TRUE(!(r.irq.get()));
    EXPECT_EQ(r.read(0x8001), 0x01);
    EXPECT_EQ(r.read(0xE000), 0xEE);
}

// Retro Replay: registers at $DE00/$DE01 only, RAM in the rest of IO1;
// $DE01 bit 1 banks the RAM in IO, bit 6 takes IO2 away (both for good).
// As a real one: 32 KB, banked at $8000 by bits 3-4 anyway, written there
// only in Ultimax mode
TEST_CASE(c64_cart_retro_replay) {
    FreezeRig r(36, chips8(8));
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.cart->typeName(), std::string("Retro Replay"));
    r.write(0xDE00, 0x20);                                   // RAM, 8 KB
    r.write(0xDE02, 0x12);                                   // IO1 RAM ($1E02)
    EXPECT_EQ(r.read(0xDE02), 0x12);
    EXPECT_EQ(r.read(0x9E02), 0x12);
    r.write(0xDE00, 0x28);                                   // bank 1
    EXPECT_EQ(r.read(0x9E02), 0x00);                         // ROML: bank 1
    EXPECT_EQ(r.read(0xDE02), 0x12);                         // IO: bank 0
    r.write(0x9E02, 0x56);                                   // 8 KB mode: C64 RAM only
    EXPECT_EQ(r.read(0x9E02), 0x00);
    r.write(0xDE00, 0x2B);                                   // Ultimax, bank 1
    r.write(0x9E02, 0x34);
    r.write(0xDE00, 0x28);
    EXPECT_EQ(r.read(0x9E02), 0x34);
    r.write(0xDE01, 0x02);                                   // allow_bank
    EXPECT_EQ(r.read(0xDE02), 0x34);                         // IO: bank 1
    r.write(0xDE00, 0x20);                                   // bank 0 again
    EXPECT_EQ(r.read(0x9E02), 0x12);
    r.write(0xDE00, 0xA0);                                   // bit 7: still bank 0
    EXPECT_EQ(r.read(0x9E02), 0x12);
    r.write(0xDE00, 0x80);
    EXPECT_EQ(r.read(0x8001), 0x04);                         // ROM bank 4
    EXPECT_EQ(r.read(0xDF00), 0x04);
    r.write(0xDE01, 0x40);                                   // no IO2
    EXPECT_EQ(r.read(0xDF00), -1);
    EXPECT_EQ(r.read(0xDE80), 0x04);
}

// Where VICE's tests measured a real cartridge: the Action Replay's RAM
// collides with the C64's at $8000 in mode $22, a Retro Replay with the REU
// compatible mapping reads its register at $DE00/$DE01, and a write to
// IO1/IO2 never reaches the C64's RAM
TEST_CASE(c64_cart_real_hardware_quirks) {
    {
        FreezeRig r(1, chips8(4));
        ASSERT(r.cart != nullptr);
        r.write(0xDE00, 0x23);                               // Ultimax, RAM
        r.write(0x8005, 0x43);
        EXPECT_EQ(r.ram[0x8005], 0x11);
        r.write(0xDE00, 0x22);                               // cartridge lines off
        EXPECT_EQ(r.read(0x8005), 0x53);                     // $11 | $43
        EXPECT_EQ(r.ram[0xDE00], 0x11);
        r.write(0xDE00, 0x02);                               // RAM off
        EXPECT_EQ(r.read(0x8005), 0x11);
    }
    {
        FreezeRig r(36, chips8(4));
        ASSERT(r.cart != nullptr);
        EXPECT_EQ(r.read(0xDE00), 0x00);                     // ROM bank 0, no status
        r.write(0xDE01, 0x40);                               // REU compatible mapping
        EXPECT_EQ(r.read(0xDE00), 0x40);
        EXPECT_EQ(r.read(0xDE01), 0x40);
        EXPECT_EQ(r.ram[0xDE01], 0x11);
    }
}

// Atomic Power (Nordic Power): mode "110" is ROM at $8000, RAM at $A000
// with the C64's RAM left alone; the register reads back at $DE00
TEST_CASE(c64_cart_atomic_power) {
    FreezeRig r(9, chips8(4));
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.read(0xDE00), 0x40);
    r.write(0xDE00, 0x08);
    EXPECT_EQ(r.read(0xDE01), 0x48);
    r.write(0xDE00, 0x22);                                   // "110", bank 0
    EXPECT_EQ(r.read(0x8001), 0x00);                         // ROM
    EXPECT_EQ(r.read(0xA001), 0x00);                         // RAM
    r.write(0xA001, 0x77);
    EXPECT_EQ(r.read(0xA001), 0x77);
    EXPECT_EQ(r.ram[0xA001], 0x11);                          // Ultimax for the write
    r.write(0x8001, 0x99);                                   // ROM: the C64's RAM only
    EXPECT_EQ(r.read(0x8001), 0x00);
    EXPECT_EQ(r.ram[0x8001], 0x99);
}

// Final Cartridge III: $DFFF = bank (1-0), EXROM (4), GAME (5), NMI (6,
// 0 = held), off for good (7); ROM in IO1/IO2
TEST_CASE(c64_cart_final_cartridge3) {
    FreezeRig r(3, chips16(4));
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.cart->variant(), 0);
    EXPECT_EQ(r.read(0x8000), 0x80);                         // 16 KB
    EXPECT_EQ(r.read(0xA000), 0xA0);
    EXPECT_EQ(r.read(0xDE00), 0x00);                         // $1E00 of bank 0
    r.write(0xDFFF, 0x42);                                   // bank 2
    EXPECT_EQ(r.read(0x8001), 0x02);
    EXPECT_EQ(r.read(0xDF00), 0x02);
    EXPECT_TRUE(!(r.nmi.get()));
    r.write(0xDFFF, 0x02);                                   // NMI held
    EXPECT_TRUE(r.nmi.get());
    r.write(0xDFFF, 0x61);                                   // 8 KB? GAME high: bank 1, 8 KB
    EXPECT_TRUE(!(r.nmi.get()));
    EXPECT_EQ(r.read(0x8001), 0x01);
    EXPECT_EQ(r.read(0xA000), 0xBA);
    r.freeze();
    EXPECT_EQ(r.read(0xE000), 0xA0);                         // Ultimax, bank 0's ROMH
    EXPECT_EQ(r.read(0x8001), 0x00);
    EXPECT_TRUE(r.nmi.get());                                // freeze_act, then hold_nmi
    r.write(0xDFFF, 0x40);                                   // unfreeze, NMI released
    EXPECT_TRUE(!(r.cart->frozen()));
    EXPECT_TRUE(!(r.nmi.get()));
    EXPECT_EQ(r.read(0xA000), 0xA0);
    r.write(0xDFFF, 0xC0);                                   // off for good
    EXPECT_EQ(r.read(0xA000), 0xBA);
    EXPECT_EQ(r.read(0xDE00), -1);
    r.write(0xDFFF, 0x40);
    EXPECT_EQ(r.read(0xA000), 0xBA);
    FreezeRig plus(3, chips16(16));                          // FC3+: 256 KB
    EXPECT_EQ(plus.cart->variant(), 1);
    plus.write(0xDFFF, 0x4D);                                // bank 13
    EXPECT_EQ(plus.read(0x8001), 0x0D);
}

// Super Snapshot 5: starts as Ultimax with RAM at $8000; $DE00 = GAME (0),
// EXROM (1, inverted), bank (4, 2), off (3); bit 0 = 0 unfreezes
TEST_CASE(c64_cart_super_snapshot5) {
    FreezeRig r(20, chips16(4));
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.read(0xE000), 0xA0);                         // Ultimax
    r.write(0x8001, 0x5A);
    EXPECT_EQ(r.read(0x8001), 0x5A);                         // its RAM
    EXPECT_EQ(r.read(0xDE00), 0x00);                         // IO1 ROM
    EXPECT_EQ(r.read(0xDF00), -1);                           // no IO2
    r.write(0xDE00, 0x13);                                   // 8 KB, bank 2
    EXPECT_EQ(r.read(0x8001), 0x02);
    EXPECT_EQ(r.read(0xA000), 0xBA);
    r.write(0xDE00, 0x06);                                   // 16 KB, bank 1
    EXPECT_EQ(r.read(0xA000), 0xA0);
    EXPECT_EQ(r.read(0x8001), 0x01);
    r.freeze();
    EXPECT_TRUE(r.irq.get());
    EXPECT_EQ(r.read(0x8001), 0x5A);                         // Ultimax and RAM again
    r.write(0xDE00, 0x01);                                   // bit 0 set: still frozen
    EXPECT_TRUE(r.cart->frozen());
    r.write(0xDE00, 0x02);                                   // bit 0 clear: unfreeze
    EXPECT_TRUE(!(r.cart->frozen()));
    EXPECT_TRUE(!(r.irq.get()));
    r.write(0xDE00, 0x0B);                                   // off for good
    EXPECT_EQ(r.read(0xDE00), -1);
    EXPECT_EQ(r.read(0xA000), 0xBA);
}

// KCS Power Cartridge: IO1 reads pick 8 KB or off (A1), writes 16 KB or
// Ultimax; 128 bytes of RAM in IO2; a read of $DF80-$DFFF unfreezes
TEST_CASE(c64_cart_kcs) {
    FreezeRig r(2, {chip(0, 0x8000), chip(0, 0xA000)});
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.read(0xA000), 0xA0);                         // 16 KB
    EXPECT_EQ(r.read(0xDE00), 0x00);                         // ROM $1E00; now 8 KB
    EXPECT_EQ(r.read(0xA000), 0xBA);
    EXPECT_EQ(r.read(0x8000), 0x80);
    r.read(0xDE02);                                          // off
    EXPECT_EQ(r.read(0x8000), 0x11);
    r.write(0xDE80, 0);                                      // 16 KB
    EXPECT_EQ(r.read(0xA000), 0xA0);
    r.write(0xDE00, 0);                                      // Ultimax
    EXPECT_EQ(r.read(0xE000), 0xA0);
    r.write(0xDF05, 0x42);
    EXPECT_EQ(r.read(0xDF85), 0x42);                         // 128 bytes, mirrored
    r.write(0xDE80, 0);
    r.freeze();
    EXPECT_EQ(r.read(0xE000), 0xA0);                         // "010": Ultimax
    r.write(0xDE80, 0);                                      // held while frozen
    EXPECT_EQ(r.read(0xE000), 0xA0);
    r.read(0xDF00);
    EXPECT_TRUE(r.cart->frozen());
    r.read(0xDF80);                                          // unfreeze
    EXPECT_TRUE(!(r.cart->frozen()));
    EXPECT_TRUE(!(r.nmi.get()));
    r.write(0xDE00, 0);                                      // from "010": 16 KB
    EXPECT_EQ(r.read(0xA000), 0xA0);
    EXPECT_EQ(r.read(0xE000), 0xEE);
}

// Final Cartridge I: any IO1 access switches it off, IO2 on; ROM there
TEST_CASE(c64_cart_final_cartridge) {
    FreezeRig r(13, chips16(1));
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.read(0xA000), 0xA0);                         // 16 KB
    EXPECT_EQ(r.read(0xDE00), 0x00);                         // served, then off
    EXPECT_EQ(r.read(0xA000), 0xBA);
    r.write(0xDF00, 0);                                      // on
    EXPECT_EQ(r.read(0xA000), 0xA0);
    r.write(0xDE00, 0);
    r.freeze();
    EXPECT_EQ(r.read(0xE000), 0xA0);                         // Ultimax
    EXPECT_EQ(r.peek(0xDF00), 0x00);                         // a look changes nothing
    EXPECT_TRUE(r.cart->frozen());
    r.read(0xDF00);                                          // unfreeze, on
    EXPECT_TRUE(!(r.cart->frozen()));
    EXPECT_EQ(r.read(0xA000), 0xA0);
    EXPECT_EQ(r.read(0xE000), 0xEE);
}

namespace {
// GMod2's EEPROM driven as Chester Kollschen's eeprom.s does it ($DE00:
// bit 6 CS, 5 CLK, 4 DI; bit 7 of a read is DO)
struct Gmod2Bus {
    Rig& r;
    uint8_t latch = 0;
    void out(uint8_t v) { latch = v; r.write(0xDE00, v); }
    void cs(bool on) { out(on ? latch | 0x40 : latch & ~0x40); }
    void clk() { out(latch | 0x20); out(latch & ~0x20); }
    void send(uint8_t bits, int n) {
        for (int i = 0; i < n; i++, bits <<= 1) {
            out((bits & 0x80) ? latch | 0x10 : latch & ~0x10);
            clk();
        }
    }
    uint8_t receive() {
        uint8_t v = 0;
        for (int i = 0; i < 8; i++) {
            clk();
            v = (uint8_t)(v << 1 | (r.read(0xDE00) >> 7));
        }
        return v;
    }
    bool waitReady() {
        cs(false); cs(true);
        return (r.read(0xDE00) & 0x80) != 0;
    }
    void command(uint8_t op5, uint8_t low8) { cs(true); send(op5, 5); send(low8, 8); }
    void ewen() { command(0x98, 0); cs(false); }
    void ewds() { command(0x80, 0); cs(false); }
    void write(uint16_t word, uint8_t hi, uint8_t lo) {
        command((uint8_t)(0xA0 | ((word >> 8) & 3) << 3), (uint8_t)word);
        send(hi, 8);
        send(lo, 8);
        waitReady();
        cs(false);
    }
    void readBegin(uint16_t word) { command((uint8_t)(0xC0 | ((word >> 8) & 3) << 3), (uint8_t)word); }
};
}  // namespace

// GMod2: Ocean's 8 KB banks, bit 6 takes the ROM away (it is also the
// EEPROM's CS), and the M93C86 on bits 4-7 (microwire_eeprom.vhd), its
// contents from the CRT's $DE00 chip
TEST_CASE(c64_cart_gmod2) {
    auto chips = chips8(4);
    Chip ee;
    ee.load = 0xDE00;
    ee.data.assign(0x800, 0xFF);
    ee.data[0] = 0x12; ee.data[1] = 0x34; ee.data[2] = 0x56;
    chips.push_back(ee);
    Rig r(60, chips);
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.cart->typeName(), std::string("GMod2"));
    EXPECT_TRUE(r.cart->hasEeprom());
    EXPECT_EQ(r.read(0x8001), 0x00);
    r.write(0xDE00, 0x02);
    EXPECT_EQ(r.read(0x8001), 0x02);                         // bank 2
    EXPECT_EQ(r.read(0xDE00), 0x80);                         // DO: ready
    Gmod2Bus g{r};
    g.readBegin(0);
    EXPECT_EQ(r.read(0x8001), 0x11);                         // CS: the ROM is away
    EXPECT_EQ(g.receive(), 0x12);
    EXPECT_EQ(g.receive(), 0x34);
    EXPECT_EQ(g.receive(), 0x56);                            // reads on
    g.cs(false);
    g.write(100, 0x01, 0x02);                                // not enabled yet
    EXPECT_EQ(r.cart->eeprom().mem[200], 0xFF);
    EXPECT_TRUE(!r.cart->eeprom().dirty);
    g.ewen();
    for (int w = 0; w < 4; w++) g.write((uint16_t)(100 + w), (uint8_t)(2 * w + 1), (uint8_t)(2 * w + 2));
    g.ewds();
    EXPECT_TRUE(r.cart->eeprom().dirty);
    g.readBegin(100);
    for (int i = 1; i <= 8; i++) EXPECT_EQ(g.receive(), i);
    g.cs(false);
    g.write(100, 0xAA, 0xAA);                                // disabled again
    EXPECT_EQ(r.cart->eeprom().mem[200], 0x01);
    r.write(0xDE00, 0x03);
    EXPECT_EQ(r.read(0x8001), 0x03);
}

// Magic Desk Plus: 128 banks of 8 KB, $DE00 bit 7 takes only the ROM
// away; $DE01 page and $DE03 (bit 5 SRAM, bit 0 its 64 KB half) pick
// what the $DF00 window shows of the SRAM or the EEPROM
TEST_CASE(c64_cart_magic_desk_plus) {
    Rig r(87, chips8(8), 0, 1, 1);                           // SRAM + 8 KB EEPROM
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.cart->typeName(), std::string("Magic Desk Plus"));
    EXPECT_TRUE(r.cart->mdpHasSram());
    EXPECT_EQ(r.cart->mdpEepromSize(), 0x2000u);
    r.write(0xDE00, 0x05);
    EXPECT_EQ(r.read(0x8001), 0x05);
    EXPECT_EQ(r.read(0xDF10), 0xFF);                         // erased
    r.write(0xDF10, 0x42);                                   // EEPROM page 0
    r.write(0xDE01, 0x20);                                   // page 32: 8 KB wraps to 0
    EXPECT_EQ(r.read(0xDF10), 0x42);
    r.write(0xDE03, 0x20);                                   // SRAM, page 32
    EXPECT_EQ(r.read(0xDF10), 0xFF);
    r.write(0xDF10, 0x77);
    EXPECT_EQ(r.cart->store()[0x20000 + 0x2010], 0x77);
    r.write(0xDE03, 0x21);                                   // the upper half
    EXPECT_EQ(r.read(0xDF10), 0xFF);
    r.write(0xDE00, 0x80);                                   // ROM off
    EXPECT_EQ(r.read(0x8001), 0x11);
    r.write(0xDE03, 0x20);
    EXPECT_EQ(r.read(0xDF10), 0x77);                         // the window stays
    r.cart->reset();
    EXPECT_EQ(r.read(0xDF10), 0x42);                         // EEPROM, page 0
    Rig bad(87, chips8(2), 0, 1, 5);
    EXPECT_TRUE(bad.cart == nullptr);
    auto chips = chips8(2);
    chips.push_back(chip(0, 0xDF00, 0x100));
    Rig store(87, chips);
    EXPECT_TRUE(store.cart == nullptr);                      // its store belongs beside it
}

// Kingsoft Business Basic: banks 0-2 for $8000, $A000 and $E000. Off (an
// IO1 write, and reset) is Ultimax for $8000-$BFFF and $E000-$FFFF only;
// an IO1 read switches to 16 KB
TEST_CASE(c64_cart_business_basic) {
    Rig r(54, chips8(3));
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.cart->typeName(), std::string("Kingsoft Business Basic"));
    EXPECT_EQ(r.read(0x8001), 0x00);
    EXPECT_EQ(r.read(0xE001), 0x02);                         // ROMH in Ultimax
    EXPECT_EQ(r.read(0xA001), 0xFF);                         // open
    EXPECT_EQ(r.read(0xC000), 0x11);                         // the C64's own map
    EXPECT_EQ(r.read(0x2000), 0x11);
    r.write(0x9000, 0x33);                                   // Ultimax: not the RAM
    EXPECT_EQ(r.ram[0x9000], 0x11);
    r.write(0x4000, 0x33);
    EXPECT_EQ(r.ram[0x4000], 0x33);
    r.read(0xDE00);                                          // 16 KB
    EXPECT_EQ(r.read(0x8001), 0x00);
    EXPECT_EQ(r.read(0xA001), 0x01);
    EXPECT_EQ(r.read(0xE001), 0xEE);                         // the KERNAL
    r.write(0xDE00, 0);
    EXPECT_EQ(r.read(0xE001), 0x02);
}

// EXOS: its 8 KB in place of the KERNAL, where the KERNAL would be
TEST_CASE(c64_cart_exos) {
    Rig r(44, {chip(0, 0xE000)});
    ASSERT(r.cart != nullptr);
    EXPECT_EQ(r.read(0xE000), 0xE0);
    EXPECT_EQ(r.read(0xE001), 0x00);
    EXPECT_EQ(r.read(0x8000), 0x11);                         // nothing else
    EXPECT_EQ(r.read(0xA000), 0xBA);
    r.hiram.set(false);                                      // no KERNAL: RAM
    EXPECT_EQ(r.read(0xE000), 0x11);
}
