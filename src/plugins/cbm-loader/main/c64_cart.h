#pragma once

#include "libdevices/main/c64_cartridge.h"
#include "libdevices/main/io_handler.h"
#include "microwire_eeprom.h"
#include <cstdint>
#include <string>
#include <vector>

class IORegistry;
class ICore;
class ISignalLine;

/**
 * The C64's cartridges, after the 1541 Ultimate / Ultimate 64 firmware's
 * cartridge logic (fpga/cart_slot/vhdl_source/all_carts_v5.vhd) and its CRT
 * loader (software/io/c64/c64_crt.cc): the CRT's hardware type picks one of
 * the VHDL's logic classes and a variant, and the CHIP packets are laid out
 * as the firmware lays them out (bank * 16 KB, + 8 KB for $A000).
 *
 * The cartridge serves ROML/ROMH to the PLA (IC64Cartridge) and its
 * registers or RAM at $DE00-$DFFF as an IOHandler of its own.
 *
 * The freezers (freezer.vhd): the button asserts the cartridge's NMI (and
 * for some IRQ); once the CPU has pushed the three bytes of the interrupt
 * (the VHDL counts three write cycles in a row) the cartridge switches in,
 * usually as Ultimax, so that the vector comes from its ROM; a register
 * access the cartridge's own logic defines ends the freeze.
 */
namespace c64cart {

/** The VHDL's cart_logic classes this implements. */
enum class Logic {
    Normal, Epyx, Westermann, SimonsBasic, BlackboxV3,
    Ocean8K, Ocean16K, System3, SuperGames, BlackboxV8, Zaxxon, BlackboxV9, Megabyter,
    Pagefox, EasyFlash, MagicDeskPlus, BusinessBasic,
    Exos,                // a KERNAL replacement (the firmware's CART_KERNAL)
    // The freezers
    FinalCartridge, FinalCartridge3, SuperSnapshot5, ActionReplay, Kcs,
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

    /** GMod2: the Microwire EEPROM at $DE00 bits 4-7 (2 KB). */
    bool hasEeprom() const { return m_logic == Logic::Ocean8K && (m_variant & 2); }
    MicrowireEeprom& eeprom() { return m_eeprom; }

    /** Magic Desk Plus: the parts its header's revision (subtype) fits. */
    bool mdpHasSram() const { return m_subtype == 0 || m_subtype == 1 || m_subtype == 4; }
    uint32_t mdpEepromSize() const {
        return m_subtype == 0 || m_subtype == 2 ? 0x8000 : m_subtype == 1 || m_subtype == 3 ? 0x2000 : 0;
    }
    /** Magic Desk Plus: the store behind the $DF00 window, as the
     *  firmware lays it out: the EEPROM at 0 (up to 32 KB of its 128 KB
     *  area), 128 KB of SRAM at kMdpSramOffset. Erased ($FF) at first. */
    static constexpr uint32_t kMdpSramOffset = 0x20000, kMdpSramSize = 0x20000;
    std::vector<uint8_t>& store() { return m_store; }

    /** The cartridge memory as the CHIP packets fill it (bank * 16 KB,
     *  + 8 KB for $A000): an EasyFlash's flash as programs wrote it. */
    const std::vector<uint8_t>& rom() const { return m_rom; }
    /** EasyFlash: the EAPI the image brought, if the Ultimate's replaced it
     *  at $B800 of bank 0 (768 bytes), else empty. */
    const std::vector<uint8_t>& originalEapi() const { return m_origEapi; }
    /** Written since it was loaded or last saved: the flash (EasyFlash),
     *  the EEPROM (GMod2) or the store (Magic Desk Plus). */
    bool unsaved() const { return m_flashDirty || m_eeprom.dirty || m_storeDirty; }
    /** What unsaved() says is now in the files. */
    void markSaved() { m_flashDirty = m_storeDirty = m_eeprom.dirty = false; }

    /** Plug into the machine: the devices that take it (the PLA, the
     *  VIC-II) and its I/O in `reg`. False if no device takes it. */
    bool plug(IORegistry* reg);
    /** Take it out again. */
    void unplug();

    /** A freezer: the cartridge has a freeze button. */
    bool hasFreezer() const;
    /** Give a freezer the CPU (its interrupt sequence) and the cartridge's
     *  IRQ and NMI lines. Undone by unplug(). False if the CPU can't say
     *  when it pulls a vector or there is no NMI line. */
    bool connectFreezer(ICore* cpu, ISignalLine* irq, ISignalLine* nmi);
    /** Press the freeze button. False if the cartridge has none or isn't
     *  connected; a press while one is under way changes nothing. */
    bool pressFreeze();
    /** The CPU has pushed an interrupt's three bytes (wr_cnt = 3). */
    void vectorPull();
    /** True from the vector pull till the cartridge's logic unfreezes. */
    bool frozen() const { return m_freeze == Freeze::Active; }

    // IC64Cartridge
    bool exrom() const override { return m_exrom; }
    bool game() const override { return m_game; }
    uint8_t romlRead(uint16_t addr, bool peek) override;
    uint8_t romhRead(uint16_t addr, bool peek) override;
    bool romWrite(uint16_t addr, uint8_t val) override;
    void ramRead(uint16_t addr, uint8_t& val) override;
    bool dynamicUltimax() const override;
    bool ultimaxAt(uint16_t addr) const override;
    bool kernalRead(uint16_t addr, uint8_t& val) override;
    uint16_t ioProhibit() const override { return m_prohibit; }
    uint16_t ioRequire() const override { return m_require; }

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
    /** Magic Desk Plus: the store offset of $DFxx (mdp_page_m, mdp_half). */
    uint32_t mdpAddr(uint8_t a) const;

    bool io(uint32_t addr, const uint8_t* wr, uint8_t* rd, bool peek);
    /** What the cartridge drives on a read of IO1/IO2, if anything. */
    bool ioServe(uint16_t addr, uint8_t& out) const;
    /** The VHDL's rom_addr for a bus address, in the image. */
    uint32_t romAddr(uint16_t addr) const;
    uint8_t romAt(uint16_t addr) const { return m_rom[romAddr(addr) & (m_rom.size() - 1)]; }
    /** The cartridge RAM mapped at a ROML/ROMH address (Pagefox, Action
     *  Replay, Super Snapshot), or -1. Also where it may be written. */
    int ramAt(uint16_t addr) const;
    /** Action Replay's ram_addr: bank & A12-A0. A real Retro Replay has
     *  32 KB, banked by bits 3-4 at $8000-$9FFF and in the I/O window only
     *  with allow_bank (VICE's aracidtest test-ramsizedetect, retroreplay
     *  allowbank0/1); the Ultimate banks both only with allow_bank, and bit 7
     *  too, to 64 KB. The Action Replay and Atomic Power have 8 KB. */
    uint32_t actionRam(uint16_t addr) const {
        const bool banked = (m_variant & 1) && (m_allowBank || addr < 0xC000);
        return ((banked ? (m_bankBits >> 14) & 3 : 0) << 13) | (addr & 0x1FFFu);
    }
    /** freezer.vhd's unfreeze input: back to idle if frozen. */
    void unfreeze();
    /** The NMI/IRQ outputs as the VHDL drives them; the lines if changed. */
    void updateInterrupts();
    /** Work out EXROM/GAME again; tell the PLA and VIC-II if they changed. */
    void updateLines();
    /** Epyx: an IO1 or ROML access charges the capacitor again. */
    void epyxTouch();

    Logic m_logic;
    int m_variant;
    std::string m_typeName;
    std::vector<uint8_t> m_rom;      // power of two, mirrored as auto_mirror does
    std::vector<uint8_t> m_origEapi; // EasyFlash: the image's own EAPI
    bool m_flashDirty = false;       // EasyFlash: the flash written
    bool m_storeDirty = false;       // Magic Desk Plus: the store written
    std::vector<uint8_t> m_ram;      // EasyFlash 256 B at $DF00, Pagefox 32 KB, freezers 8/64 KB

    // The VHDL's registers
    uint32_t m_bankBits = 0;         // bank_bits as a byte offset (bits 21-13)
    uint8_t m_mode = 0;              // mode_bits
    uint8_t m_ramBank = 0;           // Pagefox ram_bank(14)
    bool m_cartEn = true;
    bool m_oceanOff = false;
    bool m_efWrite = false;
    int m_romMode = 1;               // bit 0: address bit 13 from the bus, bit 1: bit 14
    bool m_holdNmi = false;          // Final Cartridge III: NMI held by $DFFF bit 6 = 0
    bool m_allowBank = false;        // Retro Replay: $DE01 bit 1 banks the RAM
    bool m_doIo2 = true;             // Retro Replay: $DE01 bit 6 takes IO2 away
    uint8_t m_subtype = 0;           // the header's revision byte
    uint16_t m_prohibit = 0, m_require = 0;   // c64cart_io: the firmware's configure_cart
    MicrowireEeprom m_eeprom;        // GMod2
    std::vector<uint8_t> m_store;    // Magic Desk Plus: EEPROM area + SRAM
    uint8_t m_mdpPage = 0;           // $DE01
    bool m_mdpHalf = false;          // $DE03 bit 0: which 64 KB of the SRAM
    bool m_mdpSram = false;          // $DE03 bit 5: SRAM, else the EEPROM

    // freezer.vhd (the button's own state, waiting for its release, is gone:
    // the button here is pressed and let go at once)
    enum class Freeze { Idle, Triggered, Active };
    Freeze m_freeze = Freeze::Idle;
    ICore* m_cpu = nullptr;
    ISignalLine* m_irqLine = nullptr;
    ISignalLine* m_nmiLine = nullptr;
    bool m_irqOut = false, m_nmiOut = false;

    // Epyx: the capacitor (slot_slave.vhd: 512 phi2 cycles after the last access)
    uint32_t m_epyxLeft = 512;
    bool m_epyxOut = false;

    bool m_exrom = false, m_game = false;   // the lines, true = low
    std::vector<IOHandler*> m_ports;        // the devices that took it
    IORegistry* m_reg = nullptr;
};

}  // namespace c64cart
