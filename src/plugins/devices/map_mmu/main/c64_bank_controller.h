#pragma once

#include "libdevices/main/io_handler.h"
#include <cstdint>
#include <functional>

class SparseMemoryBus;
class MapMmu;

/**
 * C64 Bank Controller for MEGA65
 *
 * Provides C64-compatible memory banking in the MEGA65's 28-bit address space.
 * Manages ROM overlay visibility on SparseMemoryBus based on the CPU I/O port
 * at $00/$01 (LORAM/HIRAM/CHAREN bits).
 *
 * Banking regions (same as C64 PLA):
 *   $A000-$BFFF  BASIC ROM     visible when HIRAM=1 && LORAM=1
 *   $D000-$DFFF  Char ROM      visible when HIRAM=1 && CHAREN=0
 *   $D000-$DFFF  I/O devices   visible when HIRAM=1 && CHAREN=1
 *   $E000-$FFFF  KERNAL ROM    visible when HIRAM=1
 *
 * Unlike the C64PLA (which intercepts reads on every access), this controller
 * updates SparseMemoryBus overlays when banking state changes. The $D000-$DFFF
 * char ROM case is handled by intercepting reads (like C64PLA) since it
 * conflicts with I/O handlers.
 *
 * The controller also emulates the 6510-compatible CPU I/O port at $00/$01:
 *   $00 = data direction register
 *   $01 = port value (bits 0-2 = LORAM, HIRAM, CHAREN)
 *
 * Usage:
 *   auto* bc = new C64BankController(physBus);
 *   bc->setBasicRom(data, size);
 *   bc->setKernalRom(data, size);
 *   bc->setCharRom(data, size);
 *   ioRegistry->registerHandler(bc);
 */
class C64BankController : public IOHandler {
public:
    explicit C64BankController(SparseMemoryBus* physBus);
    ~C64BankController() override = default;

    void setBasicRom (const uint8_t* data, uint32_t size) override;
    void setKernalRom(const uint8_t* data, uint32_t size) override;
    void setCharRom  (const uint8_t* data, uint32_t size) override;

    /** Set the MapMmu so we can check MAP enable state. */
    void setMapMmu(MapMmu* mmu) { m_mapMmu = mmu; }

    /** Set full C65 ROM (128KB) for $D030 ROM banking. */
    void setFullRom(const uint8_t* data, uint32_t size) { m_fullRom = data; m_fullRomSize = size; updateOverlays(); }

    /**
     * What ioRead() does for the whole page ($00-$FF) in the present state:
     * 0 it claims none of it (but $0000/$0001, which callers handle apart),
     * 1 it serves all 256 bytes from `*rom`, -1 anything else.
     */
    int pageSource(int page, const uint8_t** rom) const;
    /** Where the full ROM image lives in physical memory (the MEGA65: $20000). */
    void setRomPhysBase(uint32_t phys) { m_romPhys = phys; m_romPhysKnown = true; }
    /**
     * Whether a read of CPU address `addr` comes from the ROM now ($01, $D030,
     * MAP and the hypervisor as ioRead() sees them), and if so its physical
     * address. False for ROM outside the full image or with no base set.
     */
    bool romPhysical(uint32_t addr, uint32_t* phys) const;
    /** Called when anything pageSource() depends on here changes ($00, $01, the ROMs, reset). */
    void setOnChange(std::function<void()> fn) { m_onChange = std::move(fn); }

    /** Set callback to query VIC-III $D030 register for C65 ROM banking. */
    void setD030Query(std::function<uint8_t()> fn) { m_d030Query = std::move(fn); }

    /** Set callback to check if CPU is in hypervisor mode. */
    void setHypervisorQuery(std::function<bool()> fn) { m_hyperQuery = std::move(fn); }

    // IOHandler interface
    const char* name()     const override { return "C64BankCtrl"; }
    uint32_t    baseAddr() const override { return 0x0000; }
    uint32_t    addrMask() const override { return 0xFFFF; }

    bool ioRead (IBus* bus, uint32_t addr, uint8_t* val) override;
    bool ioWrite(IBus* bus, uint32_t addr, uint8_t  val) override;
    void reset() override;
    void tick(uint64_t) override {}

    uint8_t portValue() const { return m_portOut; }
    /** force_fast: set by writing $41 to $00 ("POKE 0,65"), cleared by $40. */
    bool forceFast() const { return m_forceFast; }
    void setForceFast(bool on) { m_forceFast = on; }
    uint8_t portDdr()   const { return m_portDDR; }
    /** Set the CPU port ($00 DDR, $01 data) directly, e.g. on hypervisor entry/exit. */
    void setPort(uint8_t ddr, uint8_t value) { m_portDDR = ddr; m_portOut = value; updateOverlays(); }
    /** While set, $D000-$DFFF is I/O whatever $01 says: an access at the
     *  physical I/O addresses $FFD0000-$FFD3FFF (gs4510.vhdl), not the CPU's. */
    void setIoForced(bool on) { m_ioForced = on; }

private:
    SparseMemoryBus* m_physBus;
    MapMmu*          m_mapMmu = nullptr;

    uint8_t m_portDDR = 0x2F;   // Data direction register ($00)
    bool    m_forceFast = false;
    bool    m_ioForced = false;
    uint8_t m_portOut = 0x37;   // Port output latch ($01)

    const uint8_t* m_basicRom  = nullptr;  uint32_t m_basicSize  = 0;
    const uint8_t* m_kernalRom = nullptr;  uint32_t m_kernalSize = 0;
    const uint8_t* m_charRom   = nullptr;  uint32_t m_charSize   = 0;
    const uint8_t* m_fullRom   = nullptr;  uint32_t m_fullRomSize = 0;

    bool hiram()  const { return (effectivePort() >> 1) & 1; }
    bool loram()  const { return  effectivePort()       & 1; }
    bool charen() const { return (effectivePort() >> 2) & 1; }
    uint8_t effectivePort() const { return m_portOut | ~m_portDDR; }

    uint32_t m_romPhys = 0;
    bool     m_romPhysKnown = false;

    bool isBlockMapped(int block) const;
    /** The ROM byte a read of `addr` gets, or nullptr if the ROM doesn't claim it. */
    const uint8_t* romAt(uint32_t addr) const;
    void updateOverlays();

    std::function<uint8_t()> m_d030Query;
    std::function<bool()>    m_hyperQuery;
    std::function<void()>    m_onChange;
    uint8_t d030() const { return m_d030Query ? m_d030Query() : 0; }
    bool inHypervisor() const { return m_hyperQuery ? m_hyperQuery() : false; }
};
