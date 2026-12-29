#include "test_harness.h"
#include "plugins/cbm-loader/main/c64_cart.h"
#include "plugins/devices/c64_pla/main/c64_pla.h"
#include "libdevices/main/io_registry.h"
#include "libdevices/main/simple_signal_line.h"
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
    Rig r(1, {chip(0, 0x8000)});                            // Action Replay
    EXPECT_TRUE(r.cart == nullptr);
    EXPECT_TRUE(r.err.find("not supported") != std::string::npos);
}
