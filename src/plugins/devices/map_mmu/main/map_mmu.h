#pragma once

#include <atomic>
#include <algorithm>
#include <iterator>

#include "libmem/main/ibus.h"
#include "imap_controller.h"
#include <cstdint>
#include <string>
#include <functional>

class SparseMemoryBus;

/**
 * MEGA65 Memory Address Mapper (MAP) - Address Translation Only
 *
 * MapMmu is a pure address translator that sits between the 45GS02 CPU's 16-bit
 * virtual address space and the SparseMemoryBus's 28-bit physical address space.
 *
 * SCOPE (What MapMmu Does):
 * - Translate 16-bit virtual addresses to 28-bit physical addresses based on MAP state
 * - MAP instruction sets 8 × 8KB block mappings (4 for $0000–$7FFF, 4 for $8000–$FFFF)
 * - When a block's enable bit is set: phys = (offset[block] << 8) | (vaddr & 0x1FFF)
 * - When disabled: passthrough (phys = vaddr for C64 mode)
 * - Preserve all reads/writes through translation
 *
 * OUT OF SCOPE (Machine Factory Responsibilities):
 * - C64 banking ($0001: LORAM/HIRAM/CHAREN): Handled by C64BankController when in C64 mode
 * - I/O personality ($D02F): Managed by machine factory during setup
 * - ROM overlay management: Machine factory loads ROMs and calls SparseMemoryBus::addRegion
 *
 * USAGE:
 * 1. Machine factory creates SparseMemoryBus (28-bit physical bus)
 * 2. Machine factory creates MapMmu pointing to SparseMemoryBus
 * 3. Machine factory sets MapMmu as CPU's IBus pointer
 * 4. When CPU executes MAP instruction, it calls mapMmu->setMapState(newState)
 * 5. All subsequent reads/writes route through MapMmu's translation
 *
 * In C64 MODE (MAP disabled, default):
 * - CPU addresses 0x0000–0xFFFF map directly to physical 0x0000–0xFFFF
 * - SparseMemoryBus overlays (C64 ROM) are pre-wired by machine factory
 * - No MAP state translation occurs
 *
 * In MEGA65 MODE (MAP enabled):
 * - CPU addresses route through MAP block translations
 * - Full 28-bit physical space becomes accessible
 * - C64 ROM overlays are typically disabled
 */

// MapState is defined in imap_controller.h

class MapMmu : public IBus, public IMapController {
public:
    MapMmu(const std::string& name, SparseMemoryBus* physBus);
    virtual ~MapMmu();

    const BusConfig& config() const override { return m_config; }
    const char*      name()   const override { return m_name.c_str(); }

    uint8_t  read8 (uint32_t addr) override;
    void     write8(uint32_t addr, uint8_t val) override;
    uint8_t  peek8(uint32_t addr) override;

    // Direct physical bus access — bypasses MAP translation and hypervisor overlay.
    // Used by 45GS02 for 32-bit indirect long addressing (NOP prefix).
    IBus* getPhysBus() const override;

    void reset() override;

    size_t stateSize()             const override;
    void   saveState(uint8_t *buf) const override;
    void   loadState(const uint8_t *buf) override;

    int  writeCount()                                               const override { return 0; }
    void getWrites(uint32_t *addrs, uint8_t *before,
                            uint8_t *after, int max)                        const override {}
    void clearWriteLog() override {}

    void setMapState(const MapState& state) override;
    const MapState& getMapState() const override { return m_mapState; }
    void clearMapState() override;

    /**
     * Set I/O hooks for the virtual address space (before translation).
     */
    void setIoHooks(std::function<bool(IBus*, uint32_t, uint8_t*)> readFn,
                    std::function<bool(IBus*, uint32_t, uint8_t)>  writeFn,
                    std::function<bool(IBus*, uint32_t, uint8_t*)> peekFn = {});

    /**
     * Set hypervisor overlay so debugger reads see the hypervisor ROM/RAM
     * at $8000-$BFFF when the CPU is in hypervisor mode.
     *
     * @param isActive  Returns true when hypervisor mode is active
     * @param ram       Writable copy of hypervisor ROM (CPU may modify it)
     * @param base      Virtual address base (typically 0x8000)
     * @param size      Size in bytes (typically 16384)
     * @param physBase  Its physical address (typically $FFF8000)
     */
    void setHypervisorOverlay(std::function<bool()> isActive,
                              uint8_t* ram, uint16_t base, uint32_t size,
                              uint32_t physBase = 0x0FFF8000);

    /**
     * The physical address a ROM read of a CPU address comes from, as the
     * machine's banking ($01, $D030) selects it: true and `*phys` set, or
     * false when RAM or I/O answers. Used by resolvePhysical() only.
     */
    void setRomResolver(std::function<bool(uint32_t, uint32_t*)> fn) { m_romResolver = std::move(fn); }

    /**
     * The physical address an instruction fetch from `vaddr` reads: the
     * hypervisor's memory while it runs, the MAP'd block, ROM banked in by
     * $01 or $D030, else the address itself. For physical breakpoints (#443).
     */
    uint32_t resolvePhysical(uint32_t vaddr) const override;
    /** resolvePhysical() without its page cache or the hypervisor overlay
     *  (the reference the cache is tested against). */
    uint32_t resolvePhysicalUncached(uint32_t vaddr) const;

    /**
     * Enable/disable detailed MAP translation logging for debugging.
     * When enabled, logs all address translations and memory access patterns.
     */
    void setLogMapTranslations(bool enabled) { m_logTranslations = enabled; invalidateFastPages(); }
    void setLogMemoryAccess(bool enabled) { m_logMemAccess = enabled; invalidateFastPages(); }

    /**
     * Fast reads: a table of 256 page pointers. An entry, when set, holds the
     * page's 256 bytes exactly as read8() would return them (no I/O, no side
     * effects), except that $0000/$0001 and the hypervisor's overlay must
     * still go through read8(). Entries are filled lazily by read8() from
     * the resolver (nullptr: the page stays slow) and cleared by
     * invalidateFastPages() whenever anything the resolver depends on changes.
     * The resolver sets `*ram` when the page is the RAM MAP translates it to
     * (read8() would read it from the physical bus), false for a ROM.
     */
    void setFastPageResolver(std::function<const uint8_t*(int page, bool* ram)> resolver) {
        m_fastResolver = std::move(resolver);
        invalidateFastPages();
    }
    const uint8_t* const* fastPages() const { return m_fastPage; }
    /** For each fast page: whether it is chip RAM (the first 512 KB, ROM
     *  included), which the audio DMA's fetches share with the CPU. */
    const bool* fastPagesChip() const { return m_fastChip; }
    /** For each fast page: the physical address of its first byte when
     *  read8() would read it from the physical bus, else NOT_PHYS (a ROM,
     *  which read8() takes from the bank controller). A fast read tells the
     *  observers what read8() would have: the physical bus's at this
     *  address, then this bus's. */
    const uint32_t* fastPagesPhys() const { return m_fastPhys; }
    static constexpr uint32_t NOT_PHYS = ~0u;
    static constexpr uint32_t CHIP_RAM_END = 0x80000;   // gs4510.vhdl: shadow RAM below $80000
    /** The physical address of a 16-bit CPU address under the current MAP. */
    uint32_t translate(uint32_t vaddr) const;
    void invalidateFastPages() override {
        std::fill(std::begin(m_fastPage), std::end(m_fastPage), nullptr);
        std::fill(std::begin(m_fastResolved), std::end(m_fastResolved), false);
        m_physGen.fetch_add(1, std::memory_order_relaxed);
    }
    const std::atomic<uint32_t>* physGeneration() const override { return &m_physGen; }
    bool isLoggingTranslations() const { return m_logTranslations; }
    bool isLoggingMemAccess() const { return m_logMemAccess; }

private:
    void noteMapChange(const MapState& next);
    std::string m_name;
    BusConfig   m_config;
    SparseMemoryBus* m_physBus;
    MapState m_mapState;

    std::function<bool(IBus*, uint32_t, uint8_t*)> m_ioRead;
    std::function<bool(IBus*, uint32_t, uint8_t*)> m_ioPeek;   // side-effect free (peek8)
    std::function<bool(IBus*, uint32_t, uint8_t)>  m_ioWrite;

    // Hypervisor overlay (visible to debugger when hypervisor mode is active)
    std::function<bool()> m_hyperActive;
    uint8_t*  m_hyperRam  = nullptr;
    uint16_t  m_hyperBase = 0;
    uint32_t  m_hyperSize = 0;
    uint32_t  m_hyperPhys = 0;
    std::function<bool(uint32_t, uint32_t*)> m_romResolver;
    /** resolvePhysical()'s per-page cache (#500): each entry the generation
     *  it was computed in (high 32 bits) and the page's physical base.
     *  invalidateFastPages() moves to a new generation, so an entry computed
     *  before a change, on any thread, is never used after it. */
    mutable std::atomic<uint64_t> m_physPage[256] = {};
    std::atomic<uint32_t> m_physGen{1};

    // Debug logging control
    bool m_logTranslations = false;
    std::function<const uint8_t*(int, bool*)> m_fastResolver;
    const uint8_t* m_fastPage[256] = {};
    bool m_fastResolved[256] = {};
    bool m_fastChip[256] = {};
    uint32_t m_fastPhys[256] = {};
    void resolveFastPage(int page);
    bool m_logMemAccess = false;

};
