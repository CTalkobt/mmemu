#pragma once

#include <cstdint>

/**
 * A cartridge on the C64's expansion port, as the PLA and the VIC-II see it
 * (IOHandler::setCartridge). Its I/O at $DE00-$DFFF (IO1/IO2) it serves as
 * an IOHandler of its own; here are the ROML/ROMH windows and the EXROM/GAME
 * lines.
 *
 * The lines change only through the cartridge, which hands itself to the
 * PLA and the VIC-II again (setCartridge) whenever they do; they keep what
 * exrom()/game() said till then.
 */
/**
 * What a cartridge rules out or needs of the Ultimate's own I/O (the
 * firmware's cart_def prohibit/require bits, software/io/c64/c64.h).
 */
namespace c64cart_io {
constexpr uint16_t ACIA_DE = 0x001, ACIA_DF = 0x002, REU = 0x004, MAXREU = 0x008,
                   UCI = 0x010, UCI_DFFC = 0x020, UCI_DE1C = 0x040, SAMPLER = 0x080;
constexpr uint16_t PROHIBIT_DEXX = ACIA_DE;
constexpr uint16_t PROHIBIT_DFXX = ACIA_DF | REU | MAXREU | UCI | SAMPLER;
constexpr uint16_t PROHIBIT_IO = PROHIBIT_DEXX | PROHIBIT_DFXX;
constexpr uint16_t PROHIBIT_ALL_BUT_REU = PROHIBIT_DEXX | ACIA_DF | SAMPLER;
}  // namespace c64cart_io

class IC64Cartridge {
public:
    virtual ~IC64Cartridge() = default;

    /** True while the cartridge pulls EXROM low. */
    virtual bool exrom() const = 0;
    /** True while the cartridge pulls GAME low. */
    virtual bool game() const = 0;

    /** A read where the PLA selects ROML ($8000-$9FFF). `peek`: a debugger's
     *  look, with no side effects (bank switches by address, timers). */
    virtual uint8_t romlRead(uint16_t addr, bool peek) = 0;
    /** A read where the PLA selects ROMH ($A000-$BFFF, or $E000-$FFFF in
     *  Ultimax mode). */
    virtual uint8_t romhRead(uint16_t addr, bool peek) = 0;
    /**
     * A CPU write to $8000-$BFFF, whatever the PLA maps there (the C64's RAM
     * is written as well), or in Ultimax mode to $8000-$9FFF or $E000-$FFFF
     * (only the cartridge sees it): cartridge RAM, flash. The cartridge
     * decodes the address itself, as the Ultimate's slot logic does.
     * True if the cartridge switched to Ultimax for this write, so that the
     * C64's RAM doesn't take it (Atomic Power's RAM at $A000-$BFFF).
     */
    virtual bool romWrite(uint16_t /*addr*/, uint8_t /*val*/) { return false; }
    /** A read of $1000-$7FFF or $C000-$CFFF in Ultimax mode, where the C64
     *  has nothing: what the cartridge drives, or false for open bus. */
    virtual bool ultimaxRead(uint16_t /*addr*/, uint8_t& /*val*/) { return false; }
    /** A read of the C64's RAM at $8000-$9FFF (ROML not mapped): a cartridge
     *  that drives the bus there anyway changes what the CPU sees. */
    virtual void ramRead(uint16_t /*addr*/, uint8_t& /*val*/) {}
    /** True while the cartridge decodes the CPU's address and pulls GAME low
     *  for some accesses only (Kingsoft Business Basic); ultimaxAt() says
     *  which. Read by the PLA when the lines change (setCartridge). */
    virtual bool dynamicUltimax() const { return false; }
    /** With dynamicUltimax(): this CPU access sees Ultimax mode. */
    virtual bool ultimaxAt(uint16_t /*addr*/) const { return false; }
    /** A read of $E000-$FFFF where the PLA maps the KERNAL: a cartridge that
     *  replaces the KERNAL (EXOS) answers it. */
    virtual bool kernalRead(uint16_t /*addr*/, uint8_t& /*val*/) { return false; }
    /** The VIC-II's fetch of ROMH in Ultimax mode ($x000-$xFFF of its bank,
     *  $1000-$1FFF of ROMH), with no side effects. */
    /** The Ultimate's I/O this cartridge rules out (c64cart_io bits): an
     *  Ultimate device it names is switched off while it is plugged in. */
    virtual uint16_t ioProhibit() const { return 0; }
    /** The Ultimate's I/O it needs (c64cart_io: UCI_DE1C moves the command
     *  interface to $DE18-$DE1F and switches it on). */
    virtual uint16_t ioRequire() const { return 0; }
    virtual uint8_t vicRead(uint16_t romhOffset) { return romhRead((uint16_t)(0xE000 | (romhOffset & 0x1FFF)), true); }
};
