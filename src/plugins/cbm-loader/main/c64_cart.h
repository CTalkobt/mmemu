#pragma once

#include "libdevices/main/c64_cartridge.h"
#include "libdevices/main/io_handler.h"
#include <cstdint>
#include <string>
#include <vector>

class IORegistry;

/**
 * The C64's cartridges, after the 1541 Ultimate / Ultimate 64 firmware's
 * cartridge logic (fpga/cart_slot/vhdl_source/all_carts_v5.vhd) and its CRT
 * loader (software/io/c64/c64_crt.cc): the CRT's hardware type picks one of
 * the VHDL's logic classes and a variant, and the CHIP packets are laid out
 * as the firmware lays them out (bank * 16 KB, + 8 KB for $A000).
 *
 * The cartridge serves ROML/ROMH to the PLA (IC64Cartridge) and its
 * registers or RAM at $DE00-$DFFF as an IOHandler of its own.
 */
namespace c64cart {

/** The VHDL's cart_logic classes this implements. */
enum class Logic {
    Normal, Epyx, Westermann, SimonsBasic, BlackboxV3,
    Ocean8K, Ocean16K, System3, SuperGames, BlackboxV8, Zaxxon, BlackboxV9, Megabyter,
    Pagefox, EasyFlash,
};

/** A CHIP packet of a .crt. */
struct Chip {
    uint16_t type = 0;     // 0 ROM, 1 RAM, 2 flash
    uint16_t bank = 0;
    uint16_t load = 0;
    std::vector<uint8_t> data;
};

/** What the CRT header says: the hardware type and its lines/subtype. */
struct Header {
    uint16_t type = 0;
    uint8_t exrom = 0, game = 0, subtype = 0;
    std::string name;
};

class Cartridge : public IOHandler, public IC64Cartridge {
public:
    /**
     * A cartridge from a .crt's header and CHIP packets; nullptr (with
     * `err`) if the type isn't one the Ultimate's logic implements here or
     * the image doesn't fit it.
     */
    static Cartridge* fromCrt(const Header& hdr, const std::vector<Chip>& chips, std::string& err);

    /** "Ocean type 1", "EasyFlash", ... (the firmware's names). */
    const std::string& typeName() const { return m_typeName; }
    Logic logic() const { return m_logic; }
    int variant() const { return m_variant; }
    /** The ROM image as the cartridge addresses it (a power of two). */
    size_t romSize() const { return m_rom.size(); }

    /** Plug into the machine: the devices that take it (the PLA, the
     *  VIC-II) and its I/O in `reg`. False if no device takes it. */
    bool plug(IORegistry* reg);
    /** Take it out again. */
    void unplug();

    // IC64Cartridge
    bool exrom() const override { return m_exrom; }
    bool game() const override { return m_game; }
    uint8_t romlRead(uint16_t addr, bool peek) override;
    uint8_t romhRead(uint16_t addr, bool peek) override;
    void romWrite(uint16_t addr, uint8_t val) override;

    // IOHandler: IO1 ($DE00-$DEFF) and IO2 ($DF00-$DFFF)
    const char* name() const override { return "Cartridge"; }
    uint32_t baseAddr() const override { return 0xDE00; }
    uint32_t addrMask() const override { return 0x1FF; }
    bool ioRead(IBus*, uint32_t addr, uint8_t* val) override { return io(addr, nullptr, val, false); }
    bool ioPeek(IBus*, uint32_t addr, uint8_t* val) override { return io(addr, nullptr, val, true); }
    bool ioWrite(IBus*, uint32_t addr, uint8_t val) override { return io(addr, &val, nullptr, false); }
    void reset() override;
    void tick(uint64_t cycles) override;

private:
    Cartridge(Logic logic, int variant, std::string typeName, std::vector<uint8_t> rom);

    bool io(uint32_t addr, const uint8_t* wr, uint8_t* rd, bool peek);
    /** The VHDL's rom_addr for a bus address, in the image. */
    uint32_t romAddr(uint16_t addr) const;
    uint8_t romAt(uint16_t addr) const { return m_rom[romAddr(addr) & (m_rom.size() - 1)]; }
    /** The cartridge RAM mapped at a ROML/ROMH address (Pagefox), or -1. */
    int ramAt(uint16_t addr) const;
    /** Work out EXROM/GAME again; tell the PLA and VIC-II if they changed. */
    void updateLines();
    /** Epyx: an IO1 or ROML access charges the capacitor again. */
    void epyxTouch();

    Logic m_logic;
    int m_variant;
    std::string m_typeName;
    std::vector<uint8_t> m_rom;      // power of two, mirrored as auto_mirror does
    std::vector<uint8_t> m_ram;      // EasyFlash 256 B at $DF00, Pagefox 32 KB

    // The VHDL's registers
    uint32_t m_bankBits = 0;         // bank_bits as a byte offset (bits 21-13)
    uint8_t m_mode = 0;              // mode_bits
    uint8_t m_ramBank = 0;           // Pagefox ram_bank(14)
    bool m_cartEn = true;
    bool m_oceanOff = false;
    bool m_efWrite = false;
    int m_romMode = 1;               // bit 0: address bit 13 from the bus, bit 1: bit 14

    // Epyx: the capacitor (slot_slave.vhd: 512 phi2 cycles after the last access)
    uint32_t m_epyxLeft = 512;
    bool m_epyxOut = false;

    bool m_exrom = false, m_game = false;   // the lines, true = low
    std::vector<IOHandler*> m_ports;        // the devices that took it
    IORegistry* m_reg = nullptr;
};

}  // namespace c64cart
